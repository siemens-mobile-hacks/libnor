#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE		1024
#define RECORD_SIZE		32
#define NEAR_END_US		10
#define MAX_READ_US		100

static uint8_t data[SAMPLE_SIZE];
static uint8_t record[RECORD_SIZE];
static nor_die_t *die;
static nor_block_t target;
static nor_block_t spare;
static bool is_started = true;

static uint32_t read_at(uint32_t active_us) {
	const nor_operation_t *program = &die->operations[NOR_OPERATION_PROGRAM];
	while (nor_impl_get_time_us() - program->run_start_us < active_us)
		continue;
	stopwatch_t start = stopwatch_get();
	nor_status_t status = nor_sync_read_start(die, spare.offset, RECORD_SIZE);
	uint32_t elapsed_us = stopwatch_elapsed_us(start);
	test_eq_u32("read starts", NOR_STATUS_DONE, status);
	memcpy(record, flash_get_pointer(die, spare.offset), RECORD_SIZE);
	test_eq_memory("read data", data, record, RECORD_SIZE);
	return elapsed_us;
}

static void start_program(uint32_t offset) {
	nor_status_t status = nor_program_start(die, offset, data, die->buffer_size);
	stopwatch_usleep(die->status_delay_us);
	nor_poll(die, NOR_OPERATION_PROGRAM, nor_impl_get_time_us());
	is_started &= status == NOR_STATUS_DONE;
}

static nor_status_t wait_program(void) {
	nor_status_t status;
	while ((status = nor_poll(die, NOR_OPERATION_PROGRAM, nor_impl_get_time_us()).status) == NOR_STATUS_BUSY)
		continue;
	return status;
}

static void finish_program(uint32_t offset) {
	nor_status_t status = wait_program();
	test_eq_u32("program completes", NOR_STATUS_DONE, status);
	test_eq_memory("programmed data", data, flash_get_pointer(die, offset), die->buffer_size);
}

/* The CFI only gives a rounded time, a real chip can need less than half of it. */
static void measure_program(void) {
	start_program(target.offset);
	uint32_t start_us = die->operations[NOR_OPERATION_PROGRAM].run_start_us;
	nor_status_t status = wait_program();
	uint32_t program_us = nor_impl_get_time_us() - start_us;
	test_eq_u32("measured program completes", NOR_STATUS_DONE, status);
	printf("# program %lu us, CFI %lu us\n", program_us, die->program_typical_us);
	die->program_typical_us = program_us;
}

int main(void) {
	test_start("NOR choice between a wait and a suspend");
	port_enable_caches();
	test_check("flash found", flash_mount() != 0);
	die = &flash_dies[0];
	if (!die->can_suspend_program || die->buffer_size == sizeof(uint16_t)) {
		test_skip("choice", "the chip cannot suspend a buffered program");
		return test_finish();
	}
	if (!test_check("two blank blocks found", flash_find_blank_blocks(die, 2, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	const nor_operation_t *program = &die->operations[NOR_OPERATION_PROGRAM];
	flash_fill(data, sizeof(data), 0x35);
	nor_sync_set_lock(die, target.offset, target.size, false);
	nor_sync_set_lock(die, spare.offset, spare.size, false);
	test_eq_u32("prepare the read block", NOR_STATUS_DONE,
		nor_sync_program(die, spare.offset, data, die->buffer_size).status);

	measure_program();

	test_category("Read in the middle of a program");
	start_program(target.offset + die->buffer_size);
	uint32_t suspend_us = read_at(program->typical_us / 2);
	test_eq_u32("the program is suspended", NOR_OPERATION_SUSPENDED, program->state);
	nor_sync_read_stop(die, spare.offset, RECORD_SIZE);
	finish_program(target.offset + die->buffer_size);

	test_category("Read at the end of a program");
	start_program(target.offset + 2 * die->buffer_size);
	uint32_t wait_us = read_at(program->typical_us - NEAR_END_US);
	test_eq_u32("the program is finished, not suspended", NOR_OPERATION_FINISHED, program->state);
	nor_sync_read_stop(die, spare.offset, RECORD_SIZE);
	finish_program(target.offset + 2 * die->buffer_size);

	test_check("every program started", is_started);
	printf("# read after a suspend %lu us, after a wait %lu us\n", suspend_us, wait_us);
	test_check("no read waits longer than a suspend", suspend_us < MAX_READ_US && wait_us < MAX_READ_US);
	test_eq_u32("clean the read block", NOR_STATUS_DONE, nor_sync_erase(die, &spare).status);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	return test_finish();
}
