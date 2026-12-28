#include <nor-block.h>
#include <pmb887x.h>

#include "flash.h"
#include "port.h"
#include "test.h"

/* A chip of the wear level 4 fails single operations and has blocks that never erase, see run.sh. */
#define BLOCKS			96
#define PROGRAMS		1000
#define MAX_BUFFER_SIZE	1024

static uint8_t data[MAX_BUFFER_SIZE];
static nor_sync_t sync;

static nor_status_t erase(uint32_t offset, nor_block_t *block) {
	nor_get_block(sync.die, offset, block);
	nor_sync_set_lock(&sync, block, false);
	return nor_sync_erase(&sync, block).status;
}

static void test_erases(uint32_t offset) {
	uint32_t recovered = 0;
	uint32_t bad = 0;
	bool is_expected = true;

	test_category("Erases");
	for (uint32_t i = 0; i < BLOCKS; i++) {
		nor_block_t block;
		nor_status_t status = erase(offset, &block);
		if (status != NOR_STATUS_DONE) {
			is_expected &= status == NOR_STATUS_ERASE_FAILED;
			if (erase(offset, &block) == NOR_STATUS_DONE) {
				recovered++;
			} else {
				bad++;
			}
		}
		offset += block.size;
	}
	printf("# %lu blocks recovered, %lu blocks are bad\n", recovered, bad);
	test_check("every failure is an erase failure", is_expected);
	test_check("a repeated erase recovers some blocks", recovered > 0);
	test_check("some blocks never erase, most do", bad > 0 && bad < BLOCKS / 4);
}

static void test_programs(uint32_t offset) {
	uint32_t size = sync.die->buffer_size;
	uint32_t programs = 0;
	uint32_t failures = 0;
	bool is_expected = true;

	test_category("Programs");
	while (programs < PROGRAMS) {
		nor_block_t block;
		bool is_erased = erase(offset, &block) == NOR_STATUS_DONE;
		for (uint32_t i = 0; is_erased && i < block.size && programs < PROGRAMS; i += size, programs++) {
			nor_status_t status = nor_sync_program(&sync, offset + i, data, size).status;
			failures += status != NOR_STATUS_DONE;
			is_expected &= status == NOR_STATUS_DONE || status == NOR_STATUS_PROGRAM_FAILED;
		}
		offset += block.size;
	}
	test_check("every failure is a program failure", is_expected);
	test_eq_u32("failed programs", 1, failures);
}

int main(void) {
	test_start("NOR of a worn chip");
	test_check("flash found", flash_mount() != 0);
	sync.die = &flash_dies[0];
	uint32_t offset = sync.die->size / 16;
	flash_fill(data, sizeof(data), 0x35);
	test_erases(offset);
	test_programs(offset);
	return test_finish();
}
