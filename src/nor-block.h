#pragma once

#include "nor-sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Makes the block equal to data: skips equal parts, erases only when needed, verifies the result.
 * Unlocks the block and leaves it unlocked.
 */
nor_result_t nor_block_write(const nor_sync_t *sync, const nor_block_t *block, const uint8_t *data);

#ifdef __cplusplus
}
#endif
