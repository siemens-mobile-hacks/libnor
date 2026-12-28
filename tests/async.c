#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"
#include "timer.h"

#define SAMPLE_SIZE		1024
#define TICK_US			1000
#define REQUEST_TICKS	20
#define LIMIT_MS		20000
#define MAX_REQUESTS	128

enum async_step_t {
	ASYNC_IDLE,
	ASYNC_SUSPENDING,
	ASYNC_PROGRAMMING,
};

typedef enum async_step_t async_step_t;

static uint8_t data[SAMPLE_SIZE];
static nor_die_t *die;
static nor_block_t target;
static nor_block_t spare;
static nor_block_t scratch;
static volatile nor_status_t erase_status = NOR_STATUS_BUSY;
static volatile uint32_t requests;
static volatile bool is_correct = true;
static async_step_t step;
static uint32_t ticks;

static void finish_request(void) {
	step = ASYNC_IDLE;
	requests++;
	nor_resume(die, NOR_OPERATION_ERASE);
}

static void start_program(void) {
	is_correct &= memcmp(flash_get_pointer(die, spare.offset), data, die->buffer_size) == 0;
	uint32_t offset = scratch.offset + requests * die->buffer_size;
	is_correct &= nor_program_start(die, offset, data, die->buffer_size) == NOR_STATUS_DONE;
	step = ASYNC_PROGRAMMING;
}

static void poll_erase(uint32_t now_us) {
	nor_status_t status = nor_poll(die, NOR_OPERATION_ERASE, now_us).status;
	if (status != NOR_STATUS_BUSY) {
		erase_status = status;
		return;
	}
	bool is_requested = ++ticks % REQUEST_TICKS == 0 && requests < MAX_REQUESTS;
	if (is_requested && nor_suspend_start(die, now_us) == NOR_STATUS_DONE)
		step = ASYNC_SUSPENDING;
}

static void on_tick(void) {
	uint32_t now_us = nor_impl_get_time_us();
	switch (step) {
		case ASYNC_IDLE:
			if (erase_status == NOR_STATUS_BUSY)
				poll_erase(now_us);
			break;
		case ASYNC_SUSPENDING:
			if (nor_suspend_poll(die, now_us) == NOR_STATUS_DONE)
				start_program();
			break;
		case ASYNC_PROGRAMMING: {
			nor_status_t status = nor_poll(die, NOR_OPERATION_PROGRAM, now_us).status;
			if (status == NOR_STATUS_BUSY)
				break;
			is_correct &= status == NOR_STATUS_DONE;
			finish_request();
			break;
		}
	}
}

int main(void) {
	test_start("NOR from a timer interrupt");
	port_enable_caches();
	test_check("flash found", flash_mount() != 0);
	die = &flash_dies[0];
	if (!die->can_program_in_erase_suspend) {
		test_skip("programs during an erase", "the chip cannot do it");
		return test_finish();
	}
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	scratch = (nor_block_t) { .offset = target.offset + 2 * target.size, .size = target.size };
	flash_fill(data, sizeof(data), 0x35);
	nor_sync_set_lock(die, target.offset, target.size, false);
	nor_sync_set_lock(die, spare.offset, spare.size, false);
	nor_sync_set_lock(die, scratch.offset, scratch.size, false);
	nor_sync_program(die, target.offset, data, die->buffer_size);
	nor_sync_program(die, spare.offset, data, die->buffer_size);

	test_eq_u32("erase starts", NOR_STATUS_DONE, nor_erase_start(die, &target));
	timer_start(TICK_US, on_tick);
	stopwatch_t start = stopwatch_get();
	while (erase_status == NOR_STATUS_BUSY && stopwatch_elapsed_ms(start) < LIMIT_MS)
		port_keep_alive();
	timer_stop();

	printf("# %lu requests in %lu ms\n", requests, stopwatch_elapsed_ms(start));
	test_eq_u32("erase completes", NOR_STATUS_DONE, erase_status);
	test_check("requests ran during the erase", requests > 5);
	test_check("requests succeeded", is_correct);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	bool is_written = true;
	for (uint32_t i = 0; i < requests; i++)
		is_written &= memcmp(flash_get_pointer(die, scratch.offset + i * die->buffer_size), data, die->buffer_size) == 0;
	test_check("programs are written", is_written);
	test_eq_u32("clean the read block", NOR_STATUS_DONE, nor_sync_erase(die, &spare).status);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(die, &scratch).status);
	return test_finish();
}
