#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE	1024
#define DIE_COUNT	2

static uint8_t data[SAMPLE_SIZE];
static nor_block_t blocks[DIE_COUNT];

static bool is_erase_running(uint32_t die) {
	return flash_dies[die].operations[NOR_OPERATION_ERASE].state == NOR_OPERATION_RUNNING;
}

static uint32_t erase_both(void) {
	stopwatch_t start = stopwatch_get();
	bool is_done = true;
	for (uint32_t i = 0; i < DIE_COUNT; i++)
		is_done &= nor_erase_start(&flash_dies[i], &blocks[i]) == NOR_STATUS_DONE;
	test_check("both erases start", is_done && is_erase_running(0) && is_erase_running(1));
	while (is_erase_running(0) || is_erase_running(1)) {
		test_watchdog_serve();
		for (uint32_t i = 0; i < DIE_COUNT; i++) {
			nor_result_t result = nor_poll(&flash_dies[i], NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL));
			is_done &= result.status == NOR_STATUS_DONE || is_erase_running(i) || result.status == NOR_STATUS_INVALID;
		}
	}
	test_check("both erases complete", is_done);
	return stopwatch_elapsed_ms(start);
}

int main(void) {
	test_start("Two NOR dies at once");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	if (count < DIE_COUNT) {
		test_skip("two dies", "the board has one");
		return test_finish();
	}
	flash_fill(data, sizeof(data), 0x35);
	uint32_t separate_ms = 0;
	for (uint32_t i = 0; i < DIE_COUNT; i++) {
		nor_sync_t sync = { .die = &flash_dies[i] };
		uint32_t size = sync.die->buffer_size;
		if (!test_check("blank block found", flash_find_blank_blocks(sync.die, 1, &blocks[i])))
			return test_finish();
		nor_sync_set_lock(&sync, &blocks[i], false);
		stopwatch_t start = stopwatch_get();
		test_eq_u32("erase alone", NOR_STATUS_DONE, nor_sync_erase(&sync, &blocks[i]).status);
		separate_ms += stopwatch_elapsed_ms(start);
		test_eq_u32("program", NOR_STATUS_DONE,
			nor_sync_program(&sync, blocks[i].offset, data, size).status);
	}

	test_category("One die is read while the other erases");
	nor_die_t *second = &flash_dies[1];
	nor_erase_start(&flash_dies[0], &blocks[0]);
	test_eq_u32("second die is ready", NOR_ACCESS_READY,
		nor_get_read_access(second, blocks[1].offset, second->buffer_size, nor_impl_get_time_us(NULL)));
	test_eq_memory("second die reads array data", data, flash_get_pointer(second, blocks[1].offset), second->buffer_size);
	nor_sync_t first = { .die = &flash_dies[0] };
	test_check("first die still erases", is_erase_running(0));
	while (nor_poll(first.die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)).status == NOR_STATUS_BUSY)
		test_watchdog_serve();

	test_category("Both dies erase");
	uint32_t together_ms = erase_both();
	printf("# separately %lu ms, together %lu ms\n", separate_ms, together_ms);
	test_check("erases overlap in time", together_ms < separate_ms * 3 / 4);
	for (uint32_t i = 0; i < DIE_COUNT; i++)
		test_check("block is blank", flash_is_blank(&flash_dies[i], blocks[i].offset, blocks[i].size));
	return test_finish();
}
