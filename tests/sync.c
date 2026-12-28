#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE 1024

static uint8_t data[SAMPLE_SIZE];
static nor_sync_t sync;
static nor_block_t target;
static nor_block_t spare;
static nor_block_t scratch;
static uint32_t reads;
static uint32_t programs;
static uint32_t busy_calls;
static bool is_correct = true;

static void read_spare(__attribute__((unused)) uint32_t _sleep_us) {
	static uint8_t readback[SAMPLE_SIZE];
	uint32_t size = sync.die->buffer_size;
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++)
		busy_calls += sync.die->operations[i].state == NOR_OPERATION_RUNNING;
	is_correct &= nor_sync_read(&sync, spare.offset, readback, size) == NOR_STATUS_DONE;
	is_correct &= memcmp(readback, data, size) == 0;
	reads++;
}

static void read_and_program(uint32_t sleep_us) {
	uint32_t size = sync.die->buffer_size;
	read_spare(sleep_us);
	nor_result_t result = nor_sync_program(
		&sync, scratch.offset + programs * size, data, size
	);
	is_correct &= result.status == NOR_STATUS_DONE;
	programs++;
}

static void read_after_program(__attribute__((unused)) uint32_t _sleep_us) {
	static uint8_t readback[SAMPLE_SIZE];
	stopwatch_usleep_wd(4 * sync.die->program_typical_us);
	is_correct &= nor_sync_read(&sync, spare.offset, readback, sync.die->buffer_size) == NOR_STATUS_DONE;
}

static void test_read_keeps_erase_suspended(void) {
	nor_die_t *die = sync.die;
	uint32_t size = die->buffer_size;
	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	test_category("Read at the end of a program inside a suspended erase");
	if (!die->can_suspend_nested_program || size == sizeof(uint16_t)) {
		test_skip("read at the end of a program", "the read cannot suspend the program");
		return;
	}
	nor_erase_start(die, &target);
	nor_suspend_start(die, nor_impl_get_time_us(NULL));
	while (nor_suspend_poll(die, nor_impl_get_time_us(NULL)) == NOR_STATUS_BUSY)
		continue;
	port_set_sleep_hook(read_after_program);
	test_eq_u32("program completes", NOR_STATUS_DONE,
		nor_sync_program(&sync, scratch.offset + programs * size, data, size).status);
	port_set_sleep_hook(NULL);
	test_eq_u32("the erase of another caller stays suspended", NOR_OPERATION_SUSPENDED, erase->state);
	nor_resume(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL));
	while (nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)).status == NOR_STATUS_BUSY)
		test_watchdog_serve();
}

int main(void) {
	test_start("NOR blocking calls with a second user");
	test_check("flash found", flash_mount() != 0);
	sync.die = &flash_dies[0];
	uint32_t size = sync.die->buffer_size;
	if (!test_check("three blank blocks found", flash_find_blank_blocks(sync.die, 3, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	scratch = (nor_block_t) { .offset = target.offset + 2 * target.size, .size = target.size };
	flash_fill(data, sizeof(data), 0x35);
	nor_sync_set_lock(&sync, &target, false);
	nor_sync_set_lock(&sync, &spare, false);
	nor_sync_set_lock(&sync, &scratch, false);
	test_eq_u32("prepare the read block", NOR_STATUS_DONE,
		nor_sync_program(&sync, spare.offset, data, size).status);

	test_category("Reads during a program");
	if (sync.die->can_suspend_program)
		port_set_sleep_hook(read_spare);
	test_eq_u32("program completes", NOR_STATUS_DONE,
		nor_sync_program(&sync, target.offset, data, size).status);
	port_set_sleep_hook(NULL);
	test_eq_memory("programmed data", data, flash_get_pointer(sync.die, target.offset), size);
	if (!sync.die->can_suspend_program) {
		test_skip("reads ran during the program", "the chip cannot suspend it");
	} else if (sync.die->buffer_size > sizeof(uint16_t)) {
		test_check("reads ran during the program", reads != 0 && busy_calls != 0);
	} else {
		test_skip("reads ran during the program", "one word is done before the first sleep");
	}

	test_category("Reads and programs during an erase");
	busy_calls = 0;
	if (sync.die->can_suspend_erase)
		port_set_sleep_hook(sync.die->can_program_in_erase_suspend ? read_and_program : read_spare);
	test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(&sync, &target).status);
	port_set_sleep_hook(NULL);
	printf("# %lu reads, %lu programs, %lu while the chip was busy\n", reads, programs, busy_calls);
	if (!sync.die->can_suspend_erase) {
		test_skip("requests ran during the erase", "the chip cannot suspend it");
	} else {
		test_check("reads ran during the erase", busy_calls > 1);
		test_check("programs ran during the erase", programs > 1 || !sync.die->can_program_in_erase_suspend);
	}
	test_check("erased block is blank", flash_is_blank(sync.die, target.offset, target.size));
	test_check("second user saw correct data", is_correct);
	bool is_written = true;
	for (uint32_t i = 0; i < programs; i++)
		is_written &= memcmp(flash_get_pointer(sync.die, scratch.offset + i * size), data, size) == 0;
	test_check("programs of the second user are written", is_written);
	test_read_keeps_erase_suspended();
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);

	test_eq_u32("clean the read block", NOR_STATUS_DONE, nor_sync_erase(&sync, &spare).status);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(&sync, &scratch).status);
	return test_finish();
}
