#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define MAX_CHUNK 1024

static const struct { uint32_t offset; uint32_t size; } RANGES[] = {
	{ 0, 1 }, { 3, 1 }, { 5, 2 }, { 9, 3 }, { 12, 4 }, { 17, 6 }, { 60, 8 }, { 121, 200 }, { 1000, 1 }, { 1001, 1 },
};

static uint8_t source[4 * MAX_CHUNK];
static uint8_t expected[4 * MAX_CHUNK];

static void test_bytes(const nor_sync_t *sync, const nor_block_t *block) {
	test_category("Byte ranges");
	memset(expected, 0xFF, sizeof(expected));
	bool is_done = true;
	for (uint32_t i = 0; i < ARRAY_SIZE(RANGES); i++) {
		uint32_t offset = RANGES[i].offset;
		uint32_t size = RANGES[i].size;
		memcpy(expected + offset, source + offset, size);
		nor_result_t result = nor_sync_program(
			sync, block->offset + offset, source + offset, size
		);
		is_done &= result.status == NOR_STATUS_DONE;
	}
	test_check("every range is programmed", is_done);
	test_eq_memory("only the ranges changed", expected, flash_get_pointer(sync->die, block->offset), sizeof(expected));
	uint8_t readback[7];
	nor_sync_read(sync, block->offset + 123, readback, sizeof(readback));
	test_eq_memory("unaligned read", source + 123, readback, sizeof(readback));
}

static nor_status_t append(const nor_sync_t *sync, uint32_t offset, const void *bytes, uint32_t size) {
	return nor_sync_program(sync, offset, bytes, size).status;
}

static void test_append(const nor_sync_t *sync, const nor_block_t *block) {
	uint32_t part = sync->die->append_size;
	uint32_t unit = sync->die->program_unit;
	uint32_t offset = block->offset + 4 * unit;
	const uint8_t *flash = flash_get_pointer(sync->die, offset);

	test_category("Appending to a unit");
	memset(expected, 0xFF, unit);
	memcpy(expected, "\x7F\xFF\x34\x12", 4);
	test_eq_u32("word", NOR_STATUS_DONE, append(sync, offset, "\xFF\xFF", 2));
	test_eq_u32("next word", NOR_STATUS_DONE, append(sync, offset + 2, "\x34\x12", 2));
	test_eq_u32("clear a bit of the first word", NOR_STATUS_DONE, append(sync, offset, "\x7F", 1));
	test_eq_memory("both words", expected, flash, unit);
	memcpy(expected + 2 * part, source, part);
	memcpy(expected + 4 * part + 3, source, 6);
	test_eq_u32("whole part", NOR_STATUS_DONE, append(sync, offset + 2 * part, source, part));
	test_eq_u32("unaligned bytes", NOR_STATUS_DONE, append(sync, offset + 4 * part + 3, source, 6));
	test_eq_u32("odd part is refused", NOR_STATUS_INVALID, append(sync, offset + part, source, 2));
	test_eq_u32("range across parts is refused", NOR_STATUS_INVALID, append(sync, offset + part - 2, source, 4));
	test_eq_memory("only the parts changed", expected, flash, unit);
	test_eq_u32("whole unit after an append", NOR_STATUS_REGION_REWRITE, append(sync, offset, source, unit));
	test_eq_u32("append to a whole unit", NOR_STATUS_REGION_REWRITE, append(sync, block->offset + unit, source, 2));
	test_eq_memory("the unit is kept", expected, flash, unit);
	test_eq_memory("the whole unit is kept", source, flash_get_pointer(sync->die, block->offset + unit), unit);
}

static void test_units(const nor_sync_t *sync, const nor_block_t *block) {
	uint32_t unit = sync->die->program_unit;
	test_category("Program units");
	test_eq_u32("part of a unit is refused", NOR_STATUS_INVALID,
		nor_sync_program(sync, block->offset, source, unit / 2).status);
	test_eq_u32("two units are programmed", NOR_STATUS_DONE,
		nor_sync_program(sync, block->offset + unit, source, 2 * unit).status);
	const uint8_t *flash = flash_get_pointer(sync->die, block->offset);
	test_eq_memory("two units", source, flash + unit, 2 * unit);
	test_check("neighbour units are blank",
		flash_is_blank(sync->die, block->offset, unit) && flash_is_blank(sync->die, block->offset + 3 * unit, unit));
}

int main(void) {
	test_start("NOR program");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	flash_fill(source, sizeof(source), 0x5A);
	for (uint32_t i = 0; i < count; i++) {
		nor_sync_t sync = { .die = &flash_dies[i] };
		nor_block_t block;
		if (!test_check("blank block found", flash_find_blank_blocks(sync.die, 1, &block)))
			continue;
		test_eq_u32("unlock", flash_get_unlock_status(sync.die), nor_sync_set_lock(&sync, &block, false));
		if (sync.die->program_unit == 1) {
			test_bytes(&sync, &block);
		} else {
			test_units(&sync, &block);
			test_append(&sync, &block);
		}
		test_eq_u32("erase", NOR_STATUS_DONE, nor_sync_erase(&sync, &block).status);
		test_check("block is blank", flash_is_blank(sync.die, block.offset, block.size));
	}
	return test_finish();
}
