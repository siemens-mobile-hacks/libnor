#pragma once

#include <nor-sync.h>

#define FLASH_MAX_DIES 3

extern nor_die_t flash_dies[FLASH_MAX_DIES];

uint32_t flash_mount(void);
bool flash_is_mapped(const nor_die_t *die);
const uint8_t *flash_get_pointer(const nor_die_t *die, uint32_t offset);
bool flash_is_blank(const nor_die_t *die, uint32_t offset, uint32_t size);
bool flash_find_blank_blocks(const nor_die_t *die, uint32_t count, nor_block_t *first);
bool flash_find_blank_blocks_outside(const nor_die_t *die, uint32_t partition, uint32_t count, nor_block_t *first);
void flash_fill(uint8_t *data, uint32_t size, uint32_t seed);
