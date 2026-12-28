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

static bool is_filled(const uint8_t *bytes, uint32_t size, uint8_t value) {
	for (uint32_t i = 0; i < size; i++) {
		if (bytes[i] != value)
			return false;
	}
	return true;
}

static void test_otp(const nor_sync_t *sync) {
	uint32_t size = sync->die->otp_size;
	test_category("OTP");
	if (size == 0) {
		test_eq_u32("read is refused", NOR_STATUS_INVALID, nor_sync_otp_read(sync, 0, readback, 1));
		return;
	}
	test_eq_u32("read", NOR_STATUS_DONE, nor_sync_otp_read(sync, 0, readback, size));
	test_check("OTP is not array data", memcmp(readback, main_sample, sizeof(main_sample)) != 0);
	uint8_t byte;
	nor_sync_otp_read(sync, 3, &byte, 1);
	test_eq_u32("byte read", readback[3], byte);
}

static void write_efa(const nor_sync_t *sync, const nor_block_t *block, const char *name) {
	test_eq_u32(name, NOR_STATUS_DONE, nor_block_write(sync, block, data).status);
	nor_sync_efa_read(sync, block->offset, readback, block->size);
	test_eq_memory("EFA content", data, readback, block->size);
}

static void test_efa(const nor_sync_t *sync) {
	nor_block_t block;
	test_category("EFA");
	if (!nor_efa_get_block(sync->die, 0, &block)) {
		test_skip("EFA", "the die has none");
		return;
	}
	nor_sync_efa_read(sync, 0, readback, block.size);
	if (!is_filled(readback, block.size, 0xFF)) {
		test_skip("EFA write", "the block is not blank");
		return;
	}
	test_eq_u32("half a word is refused", NOR_STATUS_INVALID, nor_sync_efa_program(sync, 0, data, 1).status);
	flash_fill(data, block.size, 0);
	write_efa(sync, &block, "write to a blank block");
	flash_fill(data, block.size, 0x5A);
	write_efa(sync, &block, "rewrite with an erase");
	memset(data, 0xFF, block.size);
	write_efa(sync, &block, "write back to blank");
}

int main(void) {
	test_start("NOR OTP and EFA");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		nor_sync_t sync = { .die = &flash_dies[i] };
		memcpy(main_sample, flash_get_pointer(sync.die, 0), sizeof(main_sample));
		test_otp(&sync);
		test_efa(&sync);
		test_eq_memory("array data is back", main_sample, flash_get_pointer(sync.die, 0), sizeof(main_sample));
	}
	return test_finish();
}
