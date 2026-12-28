#include "flash.h"

#include <pmb887x.h>
#include <string.h>
#include <test.h>

#include "port.h"

#define EBU_FLASH_BASE			0xA0000000
#define EBU_WINDOW_SIZE_LOG2	26
#define EBU_WINDOW_SIZE			(1 << EBU_WINDOW_SIZE_LOG2)
#define EBU_MASK0_SIZE_LOG2		27
#define EBU_BUSAP_MAX_DELAYS	0xFFFFFFFF
/* About 300 ns per access from the 26 MHz oscillator, the largest delays need 5 us. */
#define EBU_BUSAP_FAST ( \
	(2 << EBU_BUSAP_ADDRC_SHIFT) | \
	(1 << EBU_BUSAP_CMDDELAY_SHIFT) | \
	(4 << EBU_BUSAP_WAITRDC_SHIFT) | \
	(4 << EBU_BUSAP_WAITWRC_SHIFT) | \
	(1 << EBU_BUSAP_DATAC_SHIFT) | \
	(2 << EBU_BUSAP_RDRECOVC_SHIFT) | \
	(2 << EBU_BUSAP_WRRECOVC_SHIFT) | \
	(2 << EBU_BUSAP_DTARDWR_SHIFT) | \
	(2 << EBU_BUSAP_DTACS_SHIFT) \
)
#define EBU_MAX_WINDOWS			3

static const uint8_t EBU_FLASH_CHIP_SELECTS[EBU_MAX_WINDOWS] = { 0, 2, 3 };

static uint32_t flash_mapped_sizes[FLASH_MAX_DIES];
nor_die_t flash_dies[FLASH_MAX_DIES];

static void ebu_mount(uint32_t cs, uint32_t address) {
	EBU_ADDRSEL(cs) = EBU_ADDRSEL_REGENAB |
		((EBU_MASK0_SIZE_LOG2 - EBU_WINDOW_SIZE_LOG2) << EBU_ADDRSEL_MASK_SHIFT) |
		((address >> 12) << EBU_ADDRSEL_BASE_SHIFT);
	EBU_BUSCON(cs) = EBU_BUSCON_AALIGN | (1 << EBU_BUSCON_CTYPE_SHIFT) | (1 << EBU_BUSCON_CMULT_SHIFT) |
		EBU_BUSCON_DLOAD | (1 << EBU_BUSCON_BCGEN_SHIFT) | (1 << EBU_BUSCON_PORTW_SHIFT);
	EBU_BUSAP(cs) = EBU_BUSAP_MAX_DELAYS;
}

bool flash_is_mapped(const nor_die_t *die) {
	return flash_mapped_sizes[die - flash_dies] >= die->size;
}

static bool flash_is_next_window(uint32_t count, uint32_t address) {
	if (count == 0)
		return false;
	const nor_die_t *previous = &flash_dies[count - 1];
	const nor_die_t *next = &flash_dies[count];
	bool has_same_id = previous->vid == next->vid && memcmp(previous->pid, next->pid, sizeof(next->pid)) == 0;
	bool is_adjacent = (uintptr_t) previous->base + flash_mapped_sizes[count - 1] == address;
	return has_same_id && is_adjacent && !flash_is_mapped(previous);
}

uint32_t flash_mount(void) {
	uint32_t count = 0;
	for (uint32_t i = 0; i < EBU_MAX_WINDOWS; i++) {
		uint32_t cs = EBU_FLASH_CHIP_SELECTS[i];
		uint32_t address = EBU_FLASH_BASE + (i << EBU_WINDOW_SIZE_LOG2);
		ebu_mount(cs, address);
		if (!nor_probe(&flash_dies[count], (volatile void *) address)) {
			EBU_ADDRSEL(cs) = 0;
			continue;
		}
		EBU_BUSCON(cs) &= ~EBU_BUSCON_CMULT;
		EBU_BUSAP(cs) = EBU_BUSAP_FAST;
		if (flash_is_next_window(count, address)) {
			flash_mapped_sizes[count - 1] += EBU_WINDOW_SIZE;
		} else {
			flash_mapped_sizes[count++] = EBU_WINDOW_SIZE;
		}
	}
	for (uint32_t i = 0; i < count; i++)
		nor_reset(&flash_dies[i]);
	return count;
}

const uint8_t *flash_get_pointer(const nor_die_t *die, uint32_t offset) {
	return (const uint8_t *) die->base + offset;
}

bool flash_is_blank(const nor_die_t *die, uint32_t offset, uint32_t size) {
	const volatile uint16_t *words = (const volatile uint16_t *) flash_get_pointer(die, offset);
	for (uint32_t i = 0; i < size / sizeof(uint16_t); i++) {
		if (words[i] != 0xFFFF)
			return false;
	}
	return true;
}

bool flash_find_blank_blocks_outside(const nor_die_t *die, uint32_t partition, uint32_t count, nor_block_t *first) {
	uint32_t region_offset = 0;
	for (uint32_t i = 0; i < die->region_count; i++) {
		const nor_region_t *region = &die->regions[i];
		uint32_t found = 0;
		for (uint32_t block = region->block_count; block > 0 && region->block_count >= count; block--) {
			uint32_t offset = region_offset + (block - 1) * region->block_size;
			port_keep_alive();
			bool is_free = offset / die->partition_size != partition && flash_is_blank(die, offset, region->block_size);
			found = is_free ? found + 1 : 0;
			bool is_same_partition = offset / die->partition_size ==
				(offset + (count - 1) * region->block_size) / die->partition_size;
			if (found >= count && is_same_partition) {
				*first = (nor_block_t) { .offset = offset, .size = region->block_size };
				return true;
			}
		}
		region_offset += region->block_count * region->block_size;
	}
	return false;
}

bool flash_find_blank_blocks(const nor_die_t *die, uint32_t count, nor_block_t *first) {
	return flash_find_blank_blocks_outside(die, die->size / die->partition_size, count, first);
}

void flash_fill(uint8_t *data, uint32_t size, uint32_t seed) {
	for (uint32_t i = 0; i < size; i++)
		data[i] = (i * 7) ^ (i >> 8) ^ seed;
}
