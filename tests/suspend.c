#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define RACE_STEPS			32
#define SAMPLE_SIZE			1024
#define LIVELOCK_LIMIT_MS	60000
#define QUICK_SUSPENDS		8

static uint8_t data[SAMPLE_SIZE];
static uint8_t other_sample[SAMPLE_SIZE];
static nor_block_t target;
static nor_block_t spare;
static nor_block_t scratch;

static uint32_t now(void) {
	return nor_impl_get_time_us();
}

static nor_result_t wait(nor_die_t *die, nor_operation_type_t type) {
	nor_result_t result;
	do {
		test_watchdog_serve();
		result = nor_poll(die, type, now());
	} while (result.status == NOR_STATUS_BUSY);
	return result;
}

static bool suspend(nor_die_t *die) {
	if (nor_suspend_start(die, now()) != NOR_STATUS_DONE)
		return false;
	while (nor_suspend_poll(die, now()) == NOR_STATUS_BUSY)
		;
	return true;
}

static bool is_equal(const nor_die_t *die, uint32_t offset, const uint8_t *expected) {
	return memcmp(flash_get_pointer(die, offset), expected, die->buffer_size) == 0;
}

static void test_program_in_erase(nor_die_t *die) {
	test_eq_u32("program to another block starts", NOR_STATUS_DONE,
		nor_program_start(die, scratch.offset, data, die->buffer_size));
	test_eq_u32("resume waits for the program", NOR_STATUS_BUSY, nor_resume(die, NOR_OPERATION_ERASE, now()));
	test_eq_u32("program completes", NOR_STATUS_DONE, wait(die, NOR_OPERATION_PROGRAM).status);
	test_check("programmed data", is_equal(die, scratch.offset, data));
}

static void test_erase(nor_die_t *die) {
	uint32_t size = die->buffer_size;
	uint32_t other = (target.offset + die->partition_size) % die->size;
	bool has_partitions = die->partition_size != die->size;
	memcpy(other_sample, flash_get_pointer(die, other), size);

	test_category("Read and program during an erase");
	test_eq_u32("erase starts", NOR_STATUS_DONE, nor_erase_start(die, &target));
	test_eq_u32("same partition needs a suspend", NOR_ACCESS_NEEDS_SUSPEND,
		nor_get_read_access(die, spare.offset, size, now()));
	test_eq_u32("erased block has to wait", NOR_ACCESS_WAIT, nor_get_read_access(die, target.offset, size, now()));
	if (has_partitions) {
		test_eq_u32("other partition is ready", NOR_ACCESS_READY, nor_get_read_access(die, other, size, now()));
		test_check("other partition reads array data", is_equal(die, other, other_sample));
		test_eq_u32("erase still runs", NOR_STATUS_BUSY, nor_poll(die, NOR_OPERATION_ERASE, now()).status);
	}

	test_check("erase suspends", suspend(die));
	test_eq_u32("erase is suspended", NOR_STATUS_SUSPENDED, nor_poll(die, NOR_OPERATION_ERASE, now()).status);
	test_eq_u32("same partition is ready", NOR_ACCESS_READY, nor_get_read_access(die, spare.offset, size, now()));
	test_check("same partition reads array data", is_equal(die, spare.offset, data));
	test_eq_u32("second erase has to wait", NOR_STATUS_BUSY, nor_erase_start(die, &scratch));
	test_eq_u32("program to the erased block has to wait", NOR_STATUS_BUSY,
		nor_program_start(die, target.offset, data, size));
	if (die->can_program_in_erase_suspend) {
		test_program_in_erase(die);
	} else {
		test_eq_u32("program to another block has to wait", NOR_STATUS_BUSY,
			nor_program_start(die, scratch.offset, data, size));
	}
	test_eq_u32("erase resumes", NOR_STATUS_DONE, nor_resume(die, NOR_OPERATION_ERASE, now()));
	uint32_t quick_suspends = 0;
	while (nor_get_read_access(die, spare.offset, size, now()) == NOR_ACCESS_NEEDS_SUSPEND && suspend(die)) {
		nor_resume(die, NOR_OPERATION_ERASE, now());
		quick_suspends++;
	}
	test_eq_u32("the erase gets time to run after quick suspends", QUICK_SUSPENDS, quick_suspends);
	test_eq_u32("erase completes", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	test_check("other blocks are kept", is_equal(die, spare.offset, data) &&
		(!die->can_program_in_erase_suspend || is_equal(die, scratch.offset, data)));
}

static void test_append(nor_die_t *die) {
	test_category("Append during an erase");
	if (die->append_size == 0) {
		test_skip("append", "the chip programs any size");
		return;
	}
	uint32_t offset = scratch.offset + scratch.size / 2;
	test_eq_u32("erase starts", NOR_STATUS_DONE, nor_erase_start(die, &target));
	test_check("erase suspends", suspend(die));
	for (uint32_t i = 0; i < 2; i++) {
		test_eq_u32("append starts", NOR_STATUS_DONE, nor_program_start(die, offset + i * 2, data + i * 2, 2));
		test_eq_u32("append completes", NOR_STATUS_DONE, wait(die, NOR_OPERATION_PROGRAM).status);
	}
	test_eq_u32("erase resumes", NOR_STATUS_DONE, nor_resume(die, NOR_OPERATION_ERASE, now()));
	test_eq_u32("erase completes", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	test_eq_memory("appended words", data, flash_get_pointer(die, offset), 4);
}

static void test_livelock(nor_die_t *die) {
	test_category("Constant suspends");
	uint32_t suspends = 0;
	bool is_readable = true;
	stopwatch_t start = stopwatch_get();
	nor_erase_start(die, &target);
	nor_result_t result;
	do {
		test_watchdog_serve();
		nor_access_t access = nor_get_read_access(die, spare.offset, die->buffer_size, now());
		if (access == NOR_ACCESS_NEEDS_SUSPEND && suspend(die)) {
			suspends++;
			is_readable &= is_equal(die, spare.offset, data);
			nor_resume(die, NOR_OPERATION_ERASE, now());
		}
		result = nor_poll(die, NOR_OPERATION_ERASE, now());
	} while (result.status == NOR_STATUS_BUSY && stopwatch_elapsed_ms(start) < LIVELOCK_LIMIT_MS);
	printf("# %lu suspends in %lu ms\n", suspends, stopwatch_elapsed_ms(start));
	test_eq_u32("erase completes", NOR_STATUS_DONE, result.status);
	test_check("erase was suspended many times", suspends > 100);
	test_check("every read returned array data", is_readable);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
}

static void test_race(nor_die_t *die) {
	uint32_t size = die->buffer_size;
	uint32_t suspended = 0;
	bool is_done = true;
	bool is_readable = true;
	bool is_written = true;

	test_category("Suspend against the end of a program");
	if (!die->can_suspend_program) {
		test_skip("suspend of a program", "the chip cannot do it");
		return;
	}
	for (uint32_t i = 0; i < RACE_STEPS; i++) {
		uint32_t offset = scratch.offset + (i + 1) * size;
		is_done &= nor_program_start(die, offset, data, size) == NOR_STATUS_DONE;
		stopwatch_usleep(die->program_typical_us * i * 3 / (2 * RACE_STEPS));
		suspend(die);
		suspended += die->operations[NOR_OPERATION_PROGRAM].state == NOR_OPERATION_SUSPENDED;
		is_readable &= is_equal(die, spare.offset, data);
		nor_resume(die, NOR_OPERATION_PROGRAM, now());
		is_done &= wait(die, NOR_OPERATION_PROGRAM).status == NOR_STATUS_DONE;
		is_written &= is_equal(die, offset, data);
	}
	printf("# %lu of %u programs were suspended\n", suspended, RACE_STEPS);
	test_check("every program completes", is_done);
	test_check("the partition is readable after every suspend", is_readable);
	test_check("every buffer is written", is_written);
}

int main(void) {
	test_start("NOR suspend");
	test_check("flash found", flash_mount() != 0);
	nor_die_t *die = &flash_dies[0];
	if (!die->can_suspend_erase) {
		test_skip("suspend", "the chip cannot do it");
		return test_finish();
	}
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	scratch = (nor_block_t) { .offset = target.offset + 2 * target.size, .size = target.size };
	nor_set_lock(die, &target, false);
	nor_set_lock(die, &spare, false);
	nor_set_lock(die, &scratch, false);
	flash_fill(data, sizeof(data), 0x35);

	nor_program_start(die, target.offset, data, die->buffer_size);
	test_eq_u32("prepare the erased block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_PROGRAM).status);
	nor_program_start(die, spare.offset, data, die->buffer_size);
	test_eq_u32("prepare the read block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_PROGRAM).status);

	test_erase(die);
	test_append(die);
	test_livelock(die);
	test_race(die);
	nor_erase_start(die, &spare);
	test_eq_u32("clean the read block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	nor_erase_start(die, &scratch);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	return test_finish();
}
