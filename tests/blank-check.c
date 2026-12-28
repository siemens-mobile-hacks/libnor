#include <nor-block.h>
#include <pmb887x.h>

#include "flash.h"
#include "port.h"
#include "test.h"

static nor_die_t *die;
static nor_block_t block;
static nor_access_t read_access;
static nor_status_t suspend_status;
static nor_status_t program_status;

static nor_status_t check(void) {
	return nor_sync_blank_check(die, &block).status;
}

static void look_during_check(__attribute__((unused)) uint32_t _sleep_us) {
	uint32_t now_us = nor_impl_get_time_us();
	uint32_t other_partition = (block.offset + die->partition_size) % die->size;
	read_access = nor_get_read_access(die, other_partition, 2, now_us);
	suspend_status = nor_suspend_start(die, now_us);
	program_status = nor_program_start(die, other_partition, "\0\0", 2);
}

/* The chip starts with half-erased blocks that read as blank, see run.sh. */
static void test_supported(void) {
	nor_sync_set_lock(die, block.offset, block.size, false);
	test_eq_u32("half-erased block does not pass", NOR_STATUS_NOT_BLANK, check());
	test_eq_u32("erase", NOR_STATUS_DONE, nor_sync_erase(die, &block).status);
	port_set_sleep_hook(look_during_check);
	test_eq_u32("erased block is blank", NOR_STATUS_DONE, check());
	port_set_sleep_hook(NULL);
	test_eq_u32("another partition cannot be read", NOR_ACCESS_WAIT, read_access);
	test_eq_u32("the check cannot be suspended", NOR_STATUS_BUSY, suspend_status);
	test_eq_u32("a program has to wait", NOR_STATUS_BUSY, program_status);

	uint32_t last_part = block.offset + block.size - 2 * die->append_size;
	test_eq_u32("program the last part", NOR_STATUS_DONE, nor_sync_program(die, last_part, "\xFE\xFF", 2).status);
	nor_result_t result = nor_sync_blank_check(die, &block);
	test_eq_u32("one bit makes the block not blank", NOR_STATUS_NOT_BLANK, result.status);
	test_eq_u32("offset of the result", block.offset, result.offset);

	nor_sync_set_lock(die, block.offset, block.size, true);
	test_eq_u32("locked block can be checked", NOR_STATUS_NOT_BLANK, check());
	nor_sync_set_lock(die, block.offset, block.size, false);

	test_eq_u32("erase again", NOR_STATUS_DONE, nor_sync_erase(die, &block).status);
	test_eq_u32("block is blank again", NOR_STATUS_DONE, check());
}

int main(void) {
	test_start("NOR blank check");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		die = &flash_dies[i];
		if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &block)))
			continue;
		test_eq_u32("only M18 and M58PR have the check",
			die->command_set == NOR_COMMAND_SET_INTEL_M18, die->can_check_blank);
		if (die->can_check_blank) {
			test_supported();
		} else {
			test_eq_u32("check is unsupported", NOR_STATUS_UNSUPPORTED, check());
		}
	}
	return test_finish();
}
