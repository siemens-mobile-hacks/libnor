#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE		1024
#define ERASE_LIMIT_MS	20000

static const uint32_t RESUME_INTERVALS_US[] = { 2000, 1000, 500, 200, 100, 50, 20, 0 };

static uint8_t data[SAMPLE_SIZE];
static nor_block_t target;
static nor_block_t spare;
static uint32_t finished_in_suspend;

static uint32_t now(void) {
	return nor_impl_get_time_us(NULL);
}

static nor_result_t wait(nor_die_t *die, nor_operation_type_t type) {
	nor_result_t result;
	do {
		test_watchdog_serve();
		result = nor_poll(die, type, now());
	} while (result.status == NOR_STATUS_BUSY);
	return result;
}

static uint32_t suspend(nor_die_t *die) {
	stopwatch_t start = stopwatch_get();
	nor_suspend_start(die, now());
	while (nor_suspend_poll(die, now()) == NOR_STATUS_BUSY)
		;
	return stopwatch_elapsed_us(start);
}

static bool prepare_target(nor_die_t *die) {
	nor_program_start(die, target.offset, data, die->buffer_size);
	return wait(die, NOR_OPERATION_PROGRAM).status == NOR_STATUS_DONE;
}

static void measure_erase(nor_die_t *die) {
	stopwatch_t start = stopwatch_get();
	nor_erase_start(die, &target);
	test_eq_u32("erase without suspends", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	printf("# erase %lu us\n", stopwatch_elapsed_us(start));
}

static void measure_resume_interval(nor_die_t *die, uint32_t interval_us) {
	uint32_t suspends = 0;
	uint32_t worst_suspend_us = 0;
	bool is_readable = true;
	prepare_target(die);
	die->min_resume_us = 0;
	stopwatch_t start = stopwatch_get();
	nor_erase_start(die, &target);
	nor_result_t result = nor_poll(die, NOR_OPERATION_ERASE, now());
	while (result.status == NOR_STATUS_BUSY && stopwatch_elapsed_ms(start) < ERASE_LIMIT_MS) {
		test_watchdog_serve();
		stopwatch_usleep(interval_us);
		uint32_t suspend_us = suspend(die);
		worst_suspend_us = MAX(worst_suspend_us, suspend_us);
		suspends++;
		finished_in_suspend += die->operations[NOR_OPERATION_ERASE].state == NOR_OPERATION_FINISHED;
		is_readable &= memcmp(flash_get_pointer(die, spare.offset), data, die->buffer_size) == 0;
		nor_resume(die, NOR_OPERATION_ERASE, now());
		result = nor_poll(die, NOR_OPERATION_ERASE, now());
	}
	printf("# interval %lu us: %s in %lu ms, %lu suspends, worst suspend %lu us\n", interval_us,
		result.status == NOR_STATUS_DONE ? "erased" : "NOT erased", stopwatch_elapsed_ms(start), suspends,
		worst_suspend_us);
	if (result.status == NOR_STATUS_BUSY)
		result = wait(die, NOR_OPERATION_ERASE);
	test_eq_u32("erase completes without further suspends", NOR_STATUS_DONE, result.status);
	test_check("the partition is readable after every suspend", is_readable);
	test_check("block is blank", flash_is_blank(die, target.offset, target.size));
}

int main(void) {
	test_start("NOR suspend timing");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	flash_fill(data, sizeof(data), 0x35);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		uint32_t min_resume_us = die->min_resume_us;
		printf("# die %lu: %04X:%04X\n", i, die->vid, die->pid[0]);
		if (!test_check("two blank blocks found", flash_find_blank_blocks(die, 2, &target)))
			continue;
		spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
		nor_set_lock(die, &target, false);
		nor_set_lock(die, &spare, false);
		nor_program_start(die, spare.offset, data, die->buffer_size);
		test_eq_u32("prepare the read block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_PROGRAM).status);
		test_check("prepare the erased block", prepare_target(die));
		measure_erase(die);

		test_category("Interval between resume and suspend");
		finished_in_suspend = 0;
		for (uint32_t j = 0; j < ARRAY_SIZE(RESUME_INTERVALS_US); j++)
			measure_resume_interval(die, RESUME_INTERVALS_US[j]);
		die->min_resume_us = min_resume_us;
		printf("# %lu erases finished while a suspend was requested\n", finished_in_suspend);
		if (die->command_set != NOR_COMMAND_SET_AMD)
			test_check("a suspend met the end of an erase", finished_in_suspend != 0);
		nor_erase_start(die, &spare);
		test_eq_u32("clean the read block", NOR_STATUS_DONE, wait(die, NOR_OPERATION_ERASE).status);
	}
	return test_finish();
}
