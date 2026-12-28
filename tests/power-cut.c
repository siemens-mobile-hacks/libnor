#include <nor-block.h>
#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

/* The emulated chip loses its power again within 1 to 100 operations, see run.sh. */
#define IMAGES			12
#define IMAGE_PIECES	32
#define MAX_ATTEMPTS	100
#define MAX_BLOCK_SIZE	0x40000

static uint8_t data[MAX_BLOCK_SIZE];
static uint8_t neighbour[MAX_BLOCK_SIZE];
static uint32_t failures;

/* Few pieces are not blank, so that a write has a chance to finish between two power cuts. */
static void fill_image(uint8_t *image, const nor_die_t *die, uint32_t size, uint32_t seed) {
	memset(image, 0xFF, size);
	for (uint32_t i = 0; i < IMAGE_PIECES; i++)
		flash_fill(image + i * (size / IMAGE_PIECES), die->buffer_size, seed + i);
}

static bool write_block(nor_die_t *die, const nor_block_t *block, const uint8_t *image) {
	for (uint32_t i = 0; i < MAX_ATTEMPTS; i++) {
		nor_sync_set_lock(die, block->offset, block->size, false);
		if (nor_block_write(die, block, image).status == NOR_STATUS_DONE)
			return memcmp(flash_get_pointer(die, block->offset), image, block->size) == 0;
		failures++;
		nor_reset(die);
	}
	return false;
}

static void test_die(nor_die_t *die) {
	nor_block_t first;
	if (!test_check("two blank blocks found", flash_find_blank_blocks(die, 2, &first)))
		return;
	nor_block_t block = { .offset = first.offset + first.size, .size = first.size };
	die->erase_timeout_us = 4 * die->erase_typical_us;

	fill_image(neighbour, die, first.size, 0x77);
	test_check("neighbour block is written", write_block(die, &first, neighbour));
	failures = 0;
	for (uint32_t i = 0; i < IMAGES; i++) {
		fill_image(data, die, block.size, i * IMAGE_PIECES);
		test_check("a finished write is correct", write_block(die, &block, data));
	}
	printf("# %lu failed attempts\n", failures);
	test_check("power cuts broke some writes", failures != 0);
	test_eq_memory("neighbour block is kept", neighbour, flash_get_pointer(die, first.offset), first.size);
}

int main(void) {
	test_start("NOR that loses its power");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++)
		test_die(&flash_dies[i]);
	return test_finish();
}
