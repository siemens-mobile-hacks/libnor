#include <pmb887x.h>
#include <stopwatch.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SHORT_TIMEOUT_US 10000

static nor_result_t wait_erase(nor_die_t *die) {
	nor_result_t result;
	do {
		port_keep_alive();
		result = nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us());
	} while (result.status == NOR_STATUS_BUSY);
	return result;
}

static void test_late_poll(nor_die_t *die, const nor_block_t *block) {
	test_category("Late poll");
	die->erase_timeout_us = SHORT_TIMEOUT_US;
	nor_erase_start(die, block);
	test_eq_u32("erase is running", NOR_STATUS_BUSY, nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status);
	port_keep_alive();
	stopwatch_usleep_wd(4 * die->erase_typical_us);
	test_eq_u32("finished erase is not a timeout", NOR_STATUS_DONE,
		nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status);
}

static void test_suspended_time(nor_die_t *die, const nor_block_t *block) {
	test_category("Suspended time");
	if (!die->can_suspend_erase) {
		test_skip("suspended time", "the chip cannot suspend");
		return;
	}
	die->erase_timeout_us = 2 * die->erase_typical_us;
	nor_erase_start(die, block);
	test_eq_u32("suspend", NOR_STATUS_DONE, nor_suspend_start(die, nor_impl_get_time_us()));
	while (nor_suspend_poll(die, nor_impl_get_time_us()) == NOR_STATUS_BUSY)
		;
	test_eq_u32("erase is suspended", NOR_STATUS_SUSPENDED,
		nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status);
	port_keep_alive();
	stopwatch_usleep_wd(3 * die->erase_typical_us);
	nor_resume(die, NOR_OPERATION_ERASE);
	test_eq_u32("suspended time does not count", NOR_STATUS_DONE, wait_erase(die).status);
}

static void test_timeout(nor_die_t *die, const nor_block_t *block, uint32_t timeout_us) {
	test_category("Real timeout");
	die->erase_timeout_us = SHORT_TIMEOUT_US;
	nor_erase_start(die, block);
	test_eq_u32("running erase times out", NOR_STATUS_TIMEOUT, wait_erase(die).status);
	die->erase_timeout_us = timeout_us;

	uint8_t sample = 0;
	uint32_t other = (block->offset + die->partition_size) % die->size;
	bool is_locked;
	test_eq_u32("next erase is refused", NOR_STATUS_TIMEOUT, nor_erase_start(die, block));
	test_eq_u32("next program is refused", NOR_STATUS_TIMEOUT,
		nor_sync_program(die, block->offset + block->size, &sample, 1).status);
	if (die->can_lock)
		test_eq_u32("a lock command is refused", NOR_STATUS_TIMEOUT, nor_get_lock(die, block, &is_locked));
	test_eq_u32("read of the busy partition is refused", NOR_STATUS_TIMEOUT,
		nor_sync_read(die, block->offset + block->size, &sample, 1));
	if (die->partition_size != die->size)
		test_eq_u32("other partition is readable", NOR_STATUS_DONE, nor_sync_read(die, other, &sample, 1));
	test_eq_u32("the timeout stays", NOR_STATUS_TIMEOUT,
		nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status);

	port_keep_alive();
	stopwatch_usleep_wd(4 * die->erase_typical_us);
	test_eq_u32("the ready chip works again", NOR_STATUS_DONE, nor_sync_read(die, block->offset, &sample, 1));
	test_eq_u32("next erase completes", NOR_STATUS_DONE, nor_sync_erase(die, block).status);
	test_check("block is blank", flash_is_blank(die, block->offset, block->size));
}

int main(void) {
	test_start("NOR timeout");
	test_check("flash found", flash_mount() != 0);
	nor_die_t *die = &flash_dies[0];
	nor_block_t block;
	if (!test_check("two blank blocks found", flash_find_blank_blocks(die, 2, &block)))
		return test_finish();
	test_eq_u32("unlock", NOR_STATUS_DONE, nor_set_lock(die, &block, false));
	uint32_t timeout_us = die->erase_timeout_us;
	test_late_poll(die, &block);
	test_suspended_time(die, &block);
	test_timeout(die, &block, timeout_us);
	return test_finish();
}
