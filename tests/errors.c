#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

static uint8_t data[1024];
static uint8_t blank[1024];
static uint8_t other_data[1024];

static nor_result_t program(nor_die_t *die, uint32_t offset, const uint8_t *source) {
	return nor_sync_program(die, offset, source, die->buffer_size);
}

static void test_arguments(nor_die_t *die, const nor_block_t *block) {
	uint32_t size = die->buffer_size;
	test_category("Arguments");
	test_eq_u32("range across a buffer", NOR_STATUS_INVALID,
		nor_program_start(die, block->offset + size / 2, data, size));
	test_eq_u32("range past the die", NOR_STATUS_INVALID, nor_program_start(die, die->size, data, size));
	test_eq_u32("EFA program across a word", NOR_STATUS_INVALID, nor_efa_program_start(die, 1, data, 2));
	test_eq_u32("EFA program past the end", NOR_STATUS_INVALID, nor_efa_program_start(die, die->efa_size, data, 2));
	test_eq_u32("poll without an operation", NOR_STATUS_INVALID, nor_poll(die, NOR_OPERATION_ERASE, 0).status);
	test_check("block is untouched", flash_is_blank(die, block->offset, block->size));
}

static void test_locked(nor_die_t *die, const nor_block_t *block) {
	const uint8_t *flash = flash_get_pointer(die, block->offset);
	uint32_t size = die->buffer_size;
	bool is_locked = false;

	test_category("Locked block");
	if (!die->can_lock) {
		test_skip("locked block", "the chip has no locks");
		test_eq_u32("program", NOR_STATUS_DONE, program(die, block->offset, data).status);
		return;
	}
	test_eq_u32("unlock", NOR_STATUS_DONE, nor_sync_set_lock(die, block->offset, block->size, false));
	test_eq_u32("program", NOR_STATUS_DONE, program(die, block->offset, data).status);
	test_eq_u32("lock", NOR_STATUS_DONE, nor_sync_set_lock(die, block->offset, block->size, true));
	nor_get_lock(die, block, &is_locked);
	test_check("block reads as locked", is_locked);
	nor_result_t result = program(die, block->offset + size, data);
	test_eq_u32("program is refused", NOR_STATUS_LOCKED, result.status);
	test_eq_u32("error offset", block->offset + size, result.offset);
	test_eq_u32("erase is refused", NOR_STATUS_LOCKED, nor_sync_erase(die, block).status);
	test_eq_memory("data is kept", data, flash, size);
	test_check("the rest is blank", flash_is_blank(die, block->offset + size, block->size - size));
	test_eq_u32("unlock again", NOR_STATUS_DONE, nor_sync_set_lock(die, block->offset, block->size, false));
	test_eq_u32("program after the error", NOR_STATUS_DONE, program(die, block->offset + size, data).status);
	test_eq_memory("data after the error", data, flash + size, size);
}

static void test_unsupported_lock(nor_die_t *die, const nor_block_t *block) {
	static uint8_t image[256 * 1024];
	bool is_locked;
	test_category("Die with unknown lock commands");
	flash_fill(image, block->size, 0x11);
	bool can_lock = die->can_lock;
	die->can_lock = false;
	test_eq_u32("unlock has nothing to do", NOR_STATUS_DONE,
		nor_sync_set_lock(die, block->offset, block->size, false));
	test_eq_u32("lock is unsupported", NOR_STATUS_UNSUPPORTED,
		nor_sync_set_lock(die, block->offset, block->size, true));
	test_eq_u32("lock state is unsupported", NOR_STATUS_UNSUPPORTED, nor_sync_get_lock(die, block, &is_locked));
	test_eq_u32("block is written all the same", NOR_STATUS_DONE, nor_block_write(die, block, image).status);
	test_eq_memory("block content", image, flash_get_pointer(die, block->offset), block->size);
	die->can_lock = can_lock;
}

static void test_rewrite(nor_die_t *die, const nor_block_t *block) {
	test_category("Rewrite without an erase");
	switch (die->command_set) {
		case NOR_COMMAND_SET_INTEL_M18:
			test_eq_u32("region rewrite is refused", NOR_STATUS_REGION_REWRITE,
				program(die, block->offset, other_data).status);
			break;
		case NOR_COMMAND_SET_AMD:
			test_eq_u32("0 to 1 fails", NOR_STATUS_PROGRAM_FAILED, program(die, block->offset, blank).status);
			break;
		case NOR_COMMAND_SET_INTEL:
		case NOR_COMMAND_SET_INTEL_EXTENDED:
			test_eq_u32("0 to 1 is ignored", NOR_STATUS_DONE, program(die, block->offset, blank).status);
			break;
	}
	test_eq_memory("data is kept", data, flash_get_pointer(die, block->offset), die->buffer_size);
}

int main(void) {
	test_start("NOR errors");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	flash_fill(data, sizeof(data), 0);
	flash_fill(other_data, sizeof(other_data), 0x5A);
	memset(blank, 0xFF, sizeof(blank));
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		nor_block_t block;
		if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &block)))
			continue;
		test_arguments(die, &block);
		test_locked(die, &block);
		test_rewrite(die, &block);
		test_unsupported_lock(die, &block);
		test_eq_u32("erase after the errors", NOR_STATUS_DONE, nor_sync_erase(die, &block).status);
		test_check("block is blank", flash_is_blank(die, block.offset, block.size));
	}
	return test_finish();
}
