#pragma once

#include "nor-sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Makes the block equal to data: skips equal parts, erases only when needed, verifies the result.
 * Returns NOR_STATUS_LOCKED if a locked block needs a change.
 */
nor_result_t nor_block_write(nor_die_t *die, const nor_block_t *block, const uint8_t *data);

#ifdef __cplusplus
}
#endif
