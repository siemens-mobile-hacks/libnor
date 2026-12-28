#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "guard.h"
#include "port.h"
#include "test.h"

#define MAX_BLOCK_SIZE 0x40000

static uint8_t data[MAX_BLOCK_SIZE];

static void write_block(nor_die_t *die, const nor_block_t *block, const char *name) {
	guard_enter((uintptr_t) flash_get_pointer(die, block->offset));
	nor_status_t status = nor_block_write(die, block, data).status;
	guard_leave();
	port_keep_alive();
	test_eq_u32(name, NOR_STATUS_DONE, status);
	test_eq_memory("block content", data, flash_get_pointer(die, block->offset), block->size);
}

static void test_lock_range(nor_die_t *die, const nor_block_t *first) {
	uint32_t size = first->size;
	test_category("Lock of a range");
	test_eq_u32("range past the die is refused", NOR_STATUS_INVALID, nor_sync_set_lock(die, die->size - 1, 2, false));
	test_eq_u32("unlock three blocks", NOR_STATUS_DONE, nor_sync_set_lock(die, first->offset, 3 * size, false));
	if (!die->can_lock) {
		test_skip("lock", "the chip has no locks");
		return;
	}
	test_eq_u32("lock two blocks by one byte each", NOR_STATUS_DONE,
		nor_sync_set_lock(die, first->offset + size - 1, 2, true));
	for (uint32_t i = 0; i < 3; i++) {
		nor_block_t block = { .offset = first->offset + i * size, .size = size };
		bool is_locked;
		nor_sync_get_lock(die, &block, &is_locked);
		test_eq_u32("block is locked", i < 2, is_locked);
	}

	nor_block_t locked = { .offset = first->offset + size, .size = size };
	memset(data, 0xFF, size);
	test_eq_u32("equal data needs no unlock", NOR_STATUS_DONE, nor_block_write(die, &locked, data).status);
	flash_fill(data, size, 0);
	test_eq_u32("write to a locked block is refused", NOR_STATUS_LOCKED, nor_block_write(die, &locked, data).status);
	test_check("locked block is untouched", flash_is_blank(die, locked.offset, size));
	test_eq_u32("unlock", NOR_STATUS_DONE, nor_sync_set_lock(die, locked.offset, size, false));
}

static void test_die(nor_die_t *die) {
	nor_block_t first;
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &first)))
		return;
	nor_block_t block = { .offset = first.offset + first.size, .size = first.size };
	printf("# block %08lX, size %lX\n", block.offset, block.size);

	test_lock_range(die, &first);
	test_category("Write");
	flash_fill(data, block.size, 0);
	write_block(die, &block, "write to a blank block");
	flash_fill(data, block.size, 0x5A);
	write_block(die, &block, "rewrite with an erase");
	memset(data, 0xFF, block.size);
	write_block(die, &block, "write back to blank");
	port_keep_alive();
	test_check("previous block is untouched", flash_is_blank(die, first.offset, first.size));
	test_check("next block is untouched", flash_is_blank(die, block.offset + block.size, block.size));
}

static void test_window_border(nor_die_t *die) {
	nor_block_t low;
	nor_block_t high;
	nor_get_block(die, die->size / 2 - 1, &low);
	nor_get_block(die, die->size / 2, &high);
	test_category("Blocks around the middle of the die");
	if (!flash_is_blank(die, low.offset, low.size) || !flash_is_blank(die, high.offset, high.size)) {
		test_skip("blocks around the middle", "not blank");
		return;
	}
	nor_sync_set_lock(die, low.offset, low.size + high.size, false);
	flash_fill(data, low.size, 0x11);
	write_block(die, &low, "write below the middle");
	flash_fill(data, high.size, 0x22);
	write_block(die, &high, "write above the middle");
	test_eq_u32("erase below the middle", NOR_STATUS_DONE, nor_sync_erase(die, &low).status);
	test_eq_memory("block above the middle is untouched", data, flash_get_pointer(die, high.offset), high.size);
	test_eq_u32("erase above the middle", NOR_STATUS_DONE, nor_sync_erase(die, &high).status);
}

int main(void) {
	test_start("NOR block write");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		test_die(&flash_dies[i]);
		test_window_border(&flash_dies[i]);
	}
	return test_finish();
}
