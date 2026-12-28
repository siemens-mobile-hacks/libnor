#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE		1024
#define RECORD_SIZE		32
#define RECORD_COUNT	4
#define LARGE_SIZE		8192
#define MAX_LOCK_US		200
#define MAX_PROGRAMS	64

static uint8_t data[SAMPLE_SIZE];
static uint8_t large[LARGE_SIZE];
static nor_die_t *die;
static nor_block_t target;
static nor_block_t spare;
static nor_block_t scratch;
static uint32_t reads;
static uint32_t programs;
static uint32_t busy_calls;
static uint32_t records_us;
static uint32_t large_us;
static uint32_t read_sleeps;
static uint32_t direct_reads;
static bool is_correct = true;

static void read_spare(__attribute__((unused)) uint32_t _sleep_us) {
	static uint8_t readback[SAMPLE_SIZE];
	uint32_t size = die->buffer_size;
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++)
		busy_calls += die->operations[i].state == NOR_OPERATION_RUNNING;
	is_correct &= nor_sync_read(die, spare.offset, readback, size) == NOR_STATUS_DONE;
	is_correct &= memcmp(readback, data, size) == 0;
	reads++;
}

static void read_and_program(uint32_t sleep_us) {
	uint32_t size = die->buffer_size;
	read_spare(sleep_us);
	if (programs == MAX_PROGRAMS)
		return;
	nor_result_t result = nor_sync_program(
		die, scratch.offset + programs * size, data, size
	);
	is_correct &= result.status == NOR_STATUS_DONE;
	programs++;
}

static void read_after_program(__attribute__((unused)) uint32_t _sleep_us) {
	static uint8_t readback[SAMPLE_SIZE];
	stopwatch_usleep_wd(4 * die->program_typical_us);
	is_correct &= nor_sync_read(die, spare.offset, readback, die->buffer_size) == NOR_STATUS_DONE;
}

static void test_read_keeps_erase_suspended(void) {
	uint32_t size = die->buffer_size;
	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	test_category("Read at the end of a program inside a suspended erase");
	if (!die->can_suspend_nested_program || size == sizeof(uint16_t)) {
		test_skip("read at the end of a program", "the read cannot suspend the program");
		return;
	}
	nor_erase_start(die, &target);
	nor_suspend_start(die, nor_impl_get_time_us());
	while (nor_suspend_poll(die, nor_impl_get_time_us()) == NOR_STATUS_BUSY)
		continue;
	port_set_sleep_hook(read_after_program);
	test_eq_u32("program completes", NOR_STATUS_DONE,
		nor_sync_program(die, scratch.offset + programs * size, data, size).status);
	port_set_sleep_hook(NULL);
	test_eq_u32("the erase of another caller stays suspended", NOR_OPERATION_SUSPENDED, erase->state);
	nor_resume(die, NOR_OPERATION_ERASE);
	while (nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status == NOR_STATUS_BUSY)
		port_keep_alive();
}

static void read_records(__attribute__((unused)) uint32_t _sleep_us) {
	static uint8_t record[RECORD_SIZE];
	if (die->operations[NOR_OPERATION_ERASE].state != NOR_OPERATION_RUNNING || records_us != 0)
		return;
	uint32_t sleeps = port_sleeps;
	stopwatch_t start = stopwatch_get();
	for (uint32_t i = 0; i < RECORD_COUNT; i++) {
		is_correct &= nor_sync_read(die, spare.offset, record, RECORD_SIZE) == NOR_STATUS_DONE;
		is_correct &= memcmp(record, data, RECORD_SIZE) == 0;
	}
	records_us = stopwatch_elapsed_us(start);
	start = stopwatch_get();
	is_correct &= nor_sync_read(die, spare.offset, large, sizeof(large)) == NOR_STATUS_DONE;
	large_us = stopwatch_elapsed_us(start);
	read_sleeps = port_sleeps - sleeps;
	is_correct &= memcmp(large, data, RECORD_SIZE) == 0;
}

static void read_directly(__attribute__((unused)) uint32_t _sleep_us) {
	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	if (erase->state != NOR_OPERATION_RUNNING)
		return;
	uint32_t other = (target.offset + die->partition_size) % die->size;
	if (other != target.offset) {
		is_correct &= nor_sync_read_start(die, other, RECORD_SIZE) == NOR_STATUS_DONE;
		is_correct &= erase->state == NOR_OPERATION_RUNNING;
		nor_sync_read_stop(die, other, RECORD_SIZE);
	}
	is_correct &= nor_sync_read_start(die, spare.offset, spare.size) == NOR_STATUS_DONE;
	is_correct &= erase->state != NOR_OPERATION_RUNNING;
	is_correct &= memcmp(flash_get_pointer(die, spare.offset), data, die->buffer_size) == 0;
	is_correct &= flash_is_blank(die, spare.offset + spare.size / 2, RECORD_SIZE);
	nor_sync_read_stop(die, spare.offset, spare.size);
	is_correct &= erase->state != NOR_OPERATION_SUSPENDED;
	direct_reads++;
}

static void read_in_parallel(__attribute__((unused)) uint32_t _sleep_us) {
	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	uint32_t other = (target.offset + die->partition_size) % die->size;
	if (erase->state != NOR_OPERATION_RUNNING)
		return;
	is_correct &= nor_sync_read_start(die, spare.offset, RECORD_SIZE) == NOR_STATUS_DONE;
	is_correct &= nor_sync_read_start(die, scratch.offset, RECORD_SIZE) == NOR_STATUS_DONE;
	if (other != target.offset)
		is_correct &= nor_sync_read_start(die, other, RECORD_SIZE) == NOR_STATUS_DONE;
	bool is_suspended = erase->state == NOR_OPERATION_SUSPENDED;
	nor_sync_read_stop(die, spare.offset, RECORD_SIZE);
	is_correct &= !is_suspended || erase->state == NOR_OPERATION_SUSPENDED;
	nor_sync_read_stop(die, scratch.offset, RECORD_SIZE);
	is_correct &= erase->state != NOR_OPERATION_SUSPENDED;
	if (other != target.offset)
		nor_sync_read_stop(die, other, RECORD_SIZE);
	direct_reads++;
}

static void test_parallel_reads(void) {
	test_category("Several readers during an erase");
	if (!die->can_suspend_erase) {
		test_skip("several readers", "the chip cannot suspend the erase");
		return;
	}
	is_correct = true;
	direct_reads = 0;
	uint32_t sleeps = port_sleeps;
	port_set_sleep_hook(read_in_parallel);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	port_set_sleep_hook(NULL);
	test_check("parallel reads ran", direct_reads > 1);
	test_check("the last reader of the partition continues the erase", is_correct);
	test_check("no reader slept", port_sleeps - sleeps <= 2 * direct_reads + 2);
}

static void test_short_locks(void) {
	test_category("Time under the lock");
	port_measures_locks = true;
	if (die->can_suspend_program)
		port_set_sleep_hook(read_spare);
	uint32_t offset = scratch.offset + scratch.size / 2;
	test_eq_u32("program completes", NOR_STATUS_DONE, nor_sync_program(die, offset, data, die->buffer_size).status);
	if (die->can_suspend_erase)
		port_set_sleep_hook(read_spare);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	port_set_sleep_hook(NULL);
	port_measures_locks = false;
	printf("# longest lock %lu us\n", port_longest_lock_us);
	test_check("others get the die while the buffer fills and the chip works", port_longest_lock_us < MAX_LOCK_US);
}

static void test_direct_read(void) {
	test_category("Direct reads during an erase");
	if (!die->can_suspend_erase) {
		test_skip("direct reads", "the chip cannot suspend the erase");
		return;
	}
	is_correct = true;
	port_set_sleep_hook(read_directly);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	port_set_sleep_hook(NULL);
	test_check("direct reads ran", direct_reads > 1);
	test_check("only reads of the same partition suspend the erase", is_correct);
	test_eq_u32("a range behind the end is refused", NOR_STATUS_INVALID, nor_sync_read_start(die, die->size, 1));
}

static void test_read_speed(void) {
	test_category("Speed of reads during an erase");
	if (!die->can_suspend_erase) {
		test_skip("reads during an erase", "the chip cannot suspend it");
		return;
	}
	is_correct = true;
	port_set_sleep_hook(read_records);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	port_set_sleep_hook(NULL);
	printf("# %u records in %lu us, %u bytes in %lu us\n", RECORD_COUNT, records_us, sizeof(large), large_us);
	test_check("reads ran during the erase", records_us != 0 && large_us != 0);
	test_check("records are correct", is_correct);
	test_eq_u32("reads never wait for the erase", 0, read_sleeps);
}

int main(void) {
	test_start("NOR blocking calls with a second user");
	port_enable_caches();
	test_check("flash found", flash_mount() != 0);
	die = &flash_dies[0];
	uint32_t size = die->buffer_size;
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	scratch = (nor_block_t) { .offset = target.offset + 2 * target.size, .size = target.size };
	flash_fill(data, sizeof(data), 0x35);
	nor_sync_set_lock(die, target.offset, target.size, false);
	nor_sync_set_lock(die, spare.offset, spare.size, false);
	nor_sync_set_lock(die, scratch.offset, scratch.size, false);
	test_eq_u32("prepare the read block", NOR_STATUS_DONE,
		nor_sync_program(die, spare.offset, data, size < RECORD_SIZE ? RECORD_SIZE : size).status);

	test_category("Reads during a program");
	if (die->can_suspend_program)
		port_set_sleep_hook(read_spare);
	test_eq_u32("program completes", NOR_STATUS_DONE,
		nor_sync_program(die, target.offset, data, size).status);
	port_set_sleep_hook(NULL);
	test_eq_memory("programmed data", data, flash_get_pointer(die, target.offset), size);
	if (!die->can_suspend_program) {
		test_skip("reads ran during the program", "the chip cannot suspend it");
	} else if (die->buffer_size > sizeof(uint16_t)) {
		test_check("reads ran during the program", reads != 0 && busy_calls != 0);
	} else {
		test_skip("reads ran during the program", "one word is done before the first sleep");
	}

	test_category("Reads and programs during an erase");
	busy_calls = 0;
	if (die->can_suspend_erase)
		port_set_sleep_hook(die->can_program_in_erase_suspend ? read_and_program : read_spare);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	port_set_sleep_hook(NULL);
	printf("# %lu reads, %lu programs, %lu while the chip was busy\n", reads, programs, busy_calls);
	if (!die->can_suspend_erase) {
		test_skip("requests ran during the erase", "the chip cannot suspend it");
	} else {
		test_check("reads ran during the erase", busy_calls > 1);
		test_check("programs ran during the erase", programs > 1 || !die->can_program_in_erase_suspend);
	}
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	test_check("second user saw correct data", is_correct);
	bool is_written = true;
	for (uint32_t i = 0; i < programs; i++)
		is_written &= memcmp(flash_get_pointer(die, scratch.offset + i * size), data, size) == 0;
	test_check("programs of the second user are written", is_written);
	test_read_keeps_erase_suspended();
	test_read_speed();
	test_direct_read();
	test_parallel_reads();
	test_short_locks();
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);

	test_eq_u32("clean the read block", NOR_STATUS_DONE, nor_sync_erase(die, &spare).status);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(die, &scratch).status);
	return test_finish();
}
