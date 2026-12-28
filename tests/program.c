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

static void test_bytes(nor_die_t *die, const nor_block_t *block) {
	test_category("Byte ranges");
	memset(expected, 0xFF, sizeof(expected));
	bool is_done = true;
	for (uint32_t i = 0; i < ARRAY_SIZE(RANGES); i++) {
		uint32_t offset = RANGES[i].offset;
		uint32_t size = RANGES[i].size;
		memcpy(expected + offset, source + offset, size);
		nor_result_t result = nor_sync_program(
			die, block->offset + offset, source + offset, size
		);
		is_done &= result.status == NOR_STATUS_DONE;
	}
	test_check("every range is programmed", is_done);
	test_eq_memory("only the ranges changed", expected, flash_get_pointer(die, block->offset), sizeof(expected));
	uint8_t readback[7];
	nor_sync_read(die, block->offset + 123, readback, sizeof(readback));
	test_eq_memory("unaligned read", source + 123, readback, sizeof(readback));
}

static nor_status_t append(nor_die_t *die, uint32_t offset, const void *bytes, uint32_t size) {
	return nor_sync_program(die, offset, bytes, size).status;
}

static void test_append(nor_die_t *die, const nor_block_t *block) {
	uint32_t part = die->append_size;
	uint32_t unit = die->program_unit;
	uint32_t offset = block->offset + 4 * unit;
	const uint8_t *flash = flash_get_pointer(die, offset);

	test_category("Appending to a unit");
	memset(expected, 0xFF, unit);
	memcpy(expected, "\x7F\xFF\x34\x12", 4);
	test_eq_u32("word", NOR_STATUS_DONE, append(die, offset, "\xFF\xFF", 2));
	test_eq_u32("next word", NOR_STATUS_DONE, append(die, offset + 2, "\x34\x12", 2));
	test_eq_u32("clear a bit of the first word", NOR_STATUS_DONE, append(die, offset, "\x7F", 1));
	test_eq_memory("both words", expected, flash, unit);
	memcpy(expected + 2 * part, source, part);
	memcpy(expected + 4 * part + 3, source, 6);
	test_eq_u32("whole part", NOR_STATUS_DONE, append(die, offset + 2 * part, source, part));
	test_eq_u32("unaligned bytes", NOR_STATUS_DONE, append(die, offset + 4 * part + 3, source, 6));
	test_eq_u32("odd part is refused", NOR_STATUS_INVALID, append(die, offset + part, source, 2));
	test_eq_u32("range across parts is refused", NOR_STATUS_INVALID, append(die, offset + part - 2, source, 4));
	test_eq_memory("only the parts changed", expected, flash, unit);
	test_eq_u32("whole unit after an append", NOR_STATUS_REGION_REWRITE, append(die, offset, source, unit));
	test_eq_u32("append to a whole unit", NOR_STATUS_REGION_REWRITE, append(die, block->offset + unit, "\0\0", 2));
	test_eq_u32("same data in a whole unit", NOR_STATUS_DONE, append(die, block->offset + unit, source, 2));
	test_eq_memory("the unit is kept", expected, flash, unit);
	test_eq_memory("the whole unit is kept", source, flash_get_pointer(die, block->offset + unit), unit);
}

static void test_units(nor_die_t *die, const nor_block_t *block) {
	uint32_t unit = die->program_unit;
	test_category("Program units");
	test_eq_u32("range past the die is refused", NOR_STATUS_INVALID,
		nor_sync_program(die, die->size - unit, source, 2 * unit).status);
	test_eq_u32("data in the middle of a unit is refused", NOR_STATUS_INVALID,
		nor_sync_program(die, block->offset + unit / 2, source, unit / 2).status);
	test_eq_u32("two units are programmed", NOR_STATUS_DONE,
		nor_sync_program(die, block->offset + unit, source, 2 * unit).status);
	const uint8_t *flash = flash_get_pointer(die, block->offset);
	test_eq_memory("two units", source, flash + unit, 2 * unit);
	test_check("neighbour units are blank",
		flash_is_blank(die, block->offset, unit) && flash_is_blank(die, block->offset + 3 * unit, unit));
}

static void fill_even_parts(uint8_t *bytes, uint32_t size, uint32_t part) {
	memset(bytes, 0xFF, size);
	for (uint32_t i = 0; i < size; i += 2 * part)
		memcpy(bytes + i, source + i, part);
}

/* sieffs writes the end of a file and its state words like this. */
static void test_parts(nor_die_t *die, const nor_block_t *block) {
	static uint8_t parts[MAX_CHUNK];
	uint32_t part = die->append_size;
	uint32_t unit = die->program_unit;
	uint32_t offset = block->offset + 8 * unit;
	const uint8_t *flash = flash_get_pointer(die, offset);
	uint32_t start = unit / 2 + part / 2;

	test_category("Several parts in one program");
	fill_even_parts(parts, sizeof(parts), part);
	memset(expected, 0xFF, 2 * unit);
	memcpy(expected + start, parts + part / 2, unit - part);
	test_eq_u32("parts across two units", NOR_STATUS_DONE,
		append(die, offset + start, parts + part / 2, unit - part));
	test_eq_memory("both units", expected, flash, 2 * unit);

	memcpy(expected, "\xFC\xFF\xFF\xFF", 4);
	test_eq_u32("state", NOR_STATUS_DONE, append(die, offset, "\xFC\xFF\xFF\xFF", 4));
	memcpy(expected, "\xFC\xFF\xFF\xFF\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0A\x0B\x0C", 16);
	test_eq_u32("record over the state", NOR_STATUS_DONE, append(die, offset, expected, 4 * part));
	expected[0] = 0xF0;
	test_eq_u32("next state", NOR_STATUS_DONE, append(die, offset, "\xF0\xFF\xFF\xFF", 4));
	test_eq_memory("record with the last state", expected, flash, 2 * unit);

	test_category("Unit with a blank end");
	offset += 2 * unit;
	flash += 2 * unit;
	uint32_t size = unit - 3 * part;
	memset(expected, 0xFF, unit);
	memcpy(expected, source, size);
	test_eq_u32("start of a unit", NOR_STATUS_DONE, append(die, offset, source, size));
	test_eq_memory("the end is blank", expected, flash, unit);
	test_eq_u32("the end is refused", NOR_STATUS_REGION_REWRITE, append(die, offset + unit - 2 * part, "\0\0", 2));
	test_eq_memory("the end is still blank", expected, flash, unit);
}

int main(void) {
	test_start("NOR program");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	flash_fill(source, sizeof(source), 0x5A);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		nor_block_t block;
		if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &block)))
			continue;
		test_eq_u32("unlock", NOR_STATUS_DONE, nor_sync_set_lock(die, block.offset, block.size, false));
		if (die->program_unit == 1) {
			test_bytes(die, &block);
		} else {
			test_units(die, &block);
			test_append(die, &block);
			test_parts(die, &block);
		}
		test_eq_u32("erase", NOR_STATUS_DONE, nor_sync_erase(die, &block).status);
		test_check("block is blank", flash_is_blank(die, block.offset, block.size));
	}
	return test_finish();
}
