#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

/* The emulated chip fails every 5th program, every 3rd erase and every erase of the bad block, see run.sh. */
#define FAILING_PROGRAM		5
#define FAILING_ERASE		3
#define BAD_BLOCK_OFFSET	0x100000
#define MAX_BLOCK_SIZE		0x40000

static uint8_t data[MAX_BLOCK_SIZE];
static nor_sync_t sync;
static nor_block_t target;
static nor_block_t other;
static uint32_t programs;
static uint32_t erases;

static nor_status_t count_program(void) {
	return ++programs % FAILING_PROGRAM == 0 ? NOR_STATUS_PROGRAM_FAILED : NOR_STATUS_DONE;
}

static nor_status_t count_erase(void) {
	return ++erases % FAILING_ERASE == 0 ? NOR_STATUS_ERASE_FAILED : NOR_STATUS_DONE;
}

static nor_status_t program(uint32_t offset) {
	return nor_sync_program(&sync, offset, data, sync.die->buffer_size).status;
}

static void erase(const nor_block_t *block) {
	nor_status_t expected;
	do {
		expected = count_erase();
		test_eq_u32("erase", expected, nor_sync_erase(&sync, block).status);
	} while (expected != NOR_STATUS_DONE);
	test_check("block is blank", flash_is_blank(sync.die, block->offset, block->size));
}

static void program_until_next_fails(void) {
	for (uint32_t i = 0; programs % FAILING_PROGRAM != FAILING_PROGRAM - 1; i++) {
		count_program();
		program(other.offset + i * sync.die->buffer_size);
	}
}

static void test_programs(void) {
	uint32_t size = sync.die->buffer_size;
	test_category("Failed programs");
	for (uint32_t i = 0; i < 3 * FAILING_PROGRAM; i++) {
		uint32_t offset = target.offset + i * size;
		nor_status_t expected = count_program();
		test_eq_u32("program", expected, program(offset));
		if (expected == NOR_STATUS_DONE)
			test_eq_memory("data", data, flash_get_pointer(sync.die, offset), size);
	}
}

static void test_erases(void) {
	test_category("Failed erases");
	for (uint32_t i = 0; i < FAILING_ERASE; i++)
		erase(&target);
}

static void test_nested_program(void) {
	nor_die_t *die = sync.die;
	test_category("Failed program inside an erase");
	if (!die->can_program_in_erase_suspend) {
		test_skip("program inside an erase", "the chip cannot do it");
		return;
	}
	erase(&other);
	program_until_next_fails();
	while (erases % FAILING_ERASE == FAILING_ERASE - 1)
		erase(&target);

	count_erase();
	nor_erase_start(die, &target);
	nor_suspend_start(die, nor_impl_get_time_us(NULL));
	while (nor_suspend_poll(die, nor_impl_get_time_us(NULL)) == NOR_STATUS_BUSY)
		;
	count_program();
	test_eq_u32("program fails", NOR_STATUS_PROGRAM_FAILED, program(other.offset + other.size / 2));
	test_eq_u32("erase resumes", NOR_STATUS_DONE, nor_resume(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)));
	nor_status_t status;
	while ((status = nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)).status) == NOR_STATUS_BUSY)
		test_watchdog_serve();
	test_eq_u32("erase completes", NOR_STATUS_DONE, status);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
}

static void test_block_write(void) {
	test_category("Block write after a failed program");
	erase(&target);
	erase(&other);
	program_until_next_fails();
	while (erases % FAILING_ERASE == FAILING_ERASE - 1)
		erase(&target);

	memset(data + sync.die->buffer_size, 0xFF, target.size - sync.die->buffer_size);
	count_program();
	count_erase();
	count_program();
	test_eq_u32("block is erased and written again", NOR_STATUS_DONE, nor_block_write(&sync, &target, data).status);
	test_eq_memory("content", data, flash_get_pointer(sync.die, target.offset), target.size);
}

static void test_bad_block(void) {
	nor_block_t bad;
	nor_get_block(sync.die, BAD_BLOCK_OFFSET, &bad);
	test_category("Bad block");
	nor_sync_set_lock(&sync, &bad, false);
	for (uint32_t i = 0; i < 2; i++) {
		count_erase();
		nor_result_t result = nor_sync_erase(&sync, &bad);
		test_eq_u32("erase fails", NOR_STATUS_ERASE_FAILED, result.status);
		test_eq_u32("error offset", bad.offset, result.offset);
	}
	count_erase();
	test_eq_u32("block write fails", NOR_STATUS_ERASE_FAILED, nor_block_write(&sync, &bad, data).status);
	erase(&target);
}

int main(void) {
	test_start("NOR with failing operations");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		sync.die = &flash_dies[i];
		programs = 0;
		erases = 0;
		if (!test_check("two blank blocks found", flash_find_blank_blocks(sync.die, 2, &target)))
			continue;
		other = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
		nor_sync_set_lock(&sync, &target, false);
		nor_sync_set_lock(&sync, &other, false);
		flash_fill(data, sizeof(data), 0x35);
		test_programs();
		test_erases();
		test_nested_program();
		test_block_write();
		test_bad_block();
	}
	return test_finish();
}
