#include <pmb887x.h>
#include <stopwatch.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define LIMIT_FACTOR 4

/* The first operation of the emulated chip never ends, see run.sh. */
int main(void) {
	static uint8_t data[1024];
	test_start("NOR that hangs");
	test_check("flash found", flash_mount() != 0);
	nor_die_t *die = &flash_dies[0];
	nor_sync_t sync = { .die = die };
	nor_block_t block;
	if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &block)))
		return test_finish();
	nor_sync_set_lock(&sync, &block, false);
	die->erase_timeout_us = 2 * die->erase_typical_us;

	stopwatch_t start = stopwatch_get();
	nor_erase_start(die, &block);
	stopwatch_usleep_wd(die->erase_typical_us / 2);
	nor_suspend_start(die, nor_impl_get_time_us(NULL));
	while (nor_suspend_poll(die, nor_impl_get_time_us(NULL)) == NOR_STATUS_BUSY &&
		stopwatch_elapsed_us(start) < LIMIT_FACTOR * die->erase_typical_us) {
		test_watchdog_serve();
	}
	nor_status_t status;
	while ((status = nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)).status) == NOR_STATUS_BUSY)
		test_watchdog_serve();
	test_eq_u32("erase that does not suspend times out", NOR_STATUS_TIMEOUT, status);
	test_check("the timeout is not late", stopwatch_elapsed_us(start) < LIMIT_FACTOR * die->erase_typical_us);

	test_eq_u32("program of the dead chip times out", NOR_STATUS_TIMEOUT,
		nor_sync_program(&sync, block.offset, data, die->buffer_size).status);
	test_eq_u32("erase of the dead chip times out", NOR_STATUS_TIMEOUT, nor_sync_erase(&sync, &block).status);
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);
	return test_finish();
}
