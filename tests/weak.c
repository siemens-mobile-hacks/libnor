#include <nor-block.h>
#include <pmb887x.h>

#include "flash.h"
#include "port.h"
#include "test.h"

/* The chip is blank, but every erase was interrupted, see run.sh: programs fail until a new erase. */
#define RECOVERED_BLOCKS	4
#define MAX_BLOCK_SIZE	0x40000

static uint8_t data[MAX_BLOCK_SIZE];
static nor_sync_t sync;

static nor_status_t program(uint32_t offset) {
	return nor_sync_program(&sync, offset, data, sync.die->buffer_size).status;
}

static void test_weak_block(const nor_block_t *block, uint32_t index) {
	printf("# weak block %08lX\n", block->offset);
	test_eq_u32("program fails again", NOR_STATUS_PROGRAM_FAILED, program(block->offset + sync.die->buffer_size));
	if (index % 2 == 0) {
		test_eq_u32("block write erases and writes", NOR_STATUS_DONE, nor_block_write(&sync, block, data).status);
		test_eq_memory("content", data, flash_get_pointer(sync.die, block->offset), block->size);
	} else {
		test_eq_u32("erase completes", NOR_STATUS_DONE, nor_sync_erase(&sync, block).status);
		test_check("block is blank", flash_is_blank(sync.die, block->offset, block->size));
		test_eq_u32("program completes after the erase", NOR_STATUS_DONE, program(block->offset));
	}
}

int main(void) {
	test_start("NOR with weakly erased blocks");
	test_check("flash found", flash_mount() != 0);
	sync.die = &flash_dies[0];
	flash_fill(data, sizeof(data), 0x35);
	test_check("chip reads blank", flash_is_blank(sync.die, 0, sync.die->size));

	uint32_t index = 0;
	bool is_failed = true;
	nor_block_t block;
	for (uint32_t offset = 0; offset < sync.die->size; offset += block.size) {
		test_watchdog_serve();
		nor_get_block(sync.die, offset, &block);
		nor_sync_set_lock(&sync, &block, false);
		is_failed &= program(block.offset) == NOR_STATUS_PROGRAM_FAILED;
		if (index < RECOVERED_BLOCKS)
			test_weak_block(&block, index);
		index++;
	}
	test_check("programs fail in every blank block", is_failed);
	return test_finish();
}
