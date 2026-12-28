#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define MAX_EFA_BLOCK_SIZE	0x2000
#define SAMPLE_SIZE			256

static uint8_t data[MAX_EFA_BLOCK_SIZE];
static uint8_t readback[MAX_EFA_BLOCK_SIZE];
static uint8_t main_sample[SAMPLE_SIZE];
static nor_die_t *busy_die;
static uint32_t erase_suspends;

static bool is_filled(const uint8_t *bytes, uint32_t size, uint8_t value) {
	for (uint32_t i = 0; i < size; i++) {
		if (bytes[i] != value)
			return false;
	}
	return true;
}

static void test_otp(nor_die_t *die) {
	uint32_t size = die->otp_size;
	test_category("OTP");
	if (size == 0) {
		test_eq_u32("read is refused", NOR_STATUS_INVALID, nor_sync_otp_read(die, 0, readback, 1));
		return;
	}
	test_eq_u32("read", NOR_STATUS_DONE, nor_sync_otp_read(die, 0, readback, size));
	test_check("OTP is not array data", memcmp(readback, main_sample, sizeof(main_sample)) != 0);
	uint8_t byte;
	nor_sync_otp_read(die, 3, &byte, 1);
	test_eq_u32("byte read", readback[3], byte);
}

static void write_efa(nor_die_t *die, const nor_block_t *block, const char *name) {
	test_eq_u32(name, NOR_STATUS_DONE, nor_block_write(die, block, data).status);
	nor_sync_efa_read(die, block->offset, readback, block->size);
	test_eq_memory("EFA content", data, readback, block->size);
}

static void poll_erase(__attribute__((unused)) uint32_t _sleep_us) {
	erase_suspends += busy_die->operations[NOR_OPERATION_ERASE].state == NOR_OPERATION_SUSPENDED;
	nor_poll(busy_die, NOR_OPERATION_ERASE, nor_impl_get_time_us());
}

static void test_efa_during_erase(nor_die_t *die, uint32_t offset) {
	nor_block_t block;
	if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &block)))
		return;
	nor_sync_set_lock(die, block.offset, block.size, false);
	busy_die = die;
	nor_erase_start(die, &block);
	port_set_sleep_hook(poll_erase);
	test_eq_u32("EFA program waits for the erase", NOR_STATUS_DONE,
		nor_sync_efa_program(die, offset, data, NOR_EFA_PROGRAM_SIZE).status);
	port_set_sleep_hook(NULL);
	test_eq_u32("it does not suspend the erase", 0, erase_suspends);
}

static void test_efa(nor_die_t *die) {
	nor_block_t block;
	test_category("EFA");
	if (!nor_efa_get_block(die, 0, &block)) {
		test_skip("EFA", "the die has none");
		return;
	}
	nor_sync_efa_read(die, 0, readback, block.size);
	if (!is_filled(readback, block.size, 0xFF)) {
		test_skip("EFA write", "the block is not blank");
		return;
	}
	test_eq_u32("half a word is refused", NOR_STATUS_INVALID, nor_sync_efa_program(die, 0, data, 1).status);
	flash_fill(data, block.size, 0);
	test_eq_u32("lock past the end is refused", NOR_STATUS_INVALID,
		nor_sync_efa_set_lock(die, 0, die->efa_size + 1, false));
	test_eq_u32("lock", NOR_STATUS_DONE, nor_sync_efa_set_lock(die, 0, block.size, true));
	test_eq_u32("write to a locked block is refused", NOR_STATUS_LOCKED, nor_block_write(die, &block, data).status);
	test_eq_u32("unlock", NOR_STATUS_DONE, nor_sync_efa_set_lock(die, 0, block.size, false));
	write_efa(die, &block, "write to a blank block");
	test_efa_during_erase(die, block.offset);
	flash_fill(data, block.size, 0x5A);
	write_efa(die, &block, "rewrite with an erase");
	memset(data, 0xFF, block.size);
	write_efa(die, &block, "write back to blank");
}

int main(void) {
	test_start("NOR OTP and EFA");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		memcpy(main_sample, flash_get_pointer(die, 0), sizeof(main_sample));
		test_otp(die);
		test_efa(die);
		test_eq_memory("array data is back", main_sample, flash_get_pointer(die, 0), sizeof(main_sample));
	}
	return test_finish();
}
