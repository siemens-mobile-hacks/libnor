#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "guard.h"
#include "port.h"
#include "test.h"

#define MAX_BLOCK_SIZE 0x40000

static uint8_t data[MAX_BLOCK_SIZE];

static void write_block(const nor_sync_t *sync, const nor_block_t *block, const char *name) {
	guard_enter((uintptr_t) flash_get_pointer(sync->die, block->offset));
	nor_status_t status = nor_block_write(sync, block, data).status;
	guard_leave();
	test_eq_u32(name, NOR_STATUS_DONE, status);
	test_eq_memory("block content", data, flash_get_pointer(sync->die, block->offset), block->size);
}

static void test_die(nor_die_t *die) {
	nor_sync_t sync = { .die = die };
	nor_block_t first;
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &first)))
		return;
	nor_block_t block = { .offset = first.offset + first.size, .size = first.size };
	printf("# block %08lX, size %lX\n", block.offset, block.size);

	flash_fill(data, block.size, 0);
	write_block(&sync, &block, "write to a blank block");
	flash_fill(data, block.size, 0x5A);
	write_block(&sync, &block, "rewrite with an erase");
	memset(data, 0xFF, block.size);
	write_block(&sync, &block, "write back to blank");
	test_check("previous block is untouched", flash_is_blank(die, first.offset, first.size));
	test_check("next block is untouched", flash_is_blank(die, block.offset + block.size, block.size));
}

static void test_window_border(nor_die_t *die) {
	nor_sync_t sync = { .die = die };
	nor_block_t low;
	nor_block_t high;
	nor_get_block(die, die->size / 2 - 1, &low);
	nor_get_block(die, die->size / 2, &high);
	test_category("Blocks around the middle of the die");
	if (!flash_is_blank(die, low.offset, low.size) || !flash_is_blank(die, high.offset, high.size)) {
		test_skip("blocks around the middle", "not blank");
		return;
	}
	flash_fill(data, low.size, 0x11);
	write_block(&sync, &low, "write below the middle");
	flash_fill(data, high.size, 0x22);
	write_block(&sync, &high, "write above the middle");
	test_eq_u32("erase below the middle", NOR_STATUS_DONE, nor_sync_erase(&sync, &low).status);
	test_eq_memory("block above the middle is untouched", data, flash_get_pointer(die, high.offset), high.size);
	test_eq_u32("erase above the middle", NOR_STATUS_DONE, nor_sync_erase(&sync, &high).status);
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
