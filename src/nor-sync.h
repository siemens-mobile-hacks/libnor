#pragma once

#include "nor.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nor_sync_t nor_sync_t;

/*
 * code_offset and code_size tell which part of the die holds running code, handlers of interrupts included.
 * code_size is 0 when nothing runs from this die. Single core only otherwise.
 *
 * While the partition with the code is busy, everything libnor touches must be in RAM: libnor itself, nor_impl_*() and
 * all they call, the stack, nor_sync_t, nor_die_t, context and the programmed data. The linker script proves it for
 * code and constants, see tests/xip-image.ld. Nothing checks the data.
 * To let an interrupt run while it loads the program buffer, libnor also writes to a block next to the target.
 * nor_probe() and nor_reset() run before nor_sync_t exists, the caller masks interrupts around them.
 */
struct nor_sync_t {
	nor_die_t *die;
	void *context;
	uint32_t code_offset;
	uint32_t code_size;
};

/*
 * The system implements these functions.
 *
 * lock gives the caller the die, unlock returns it. With hides_code lock also masks every interrupt whose handler is in
 * the die, FIQ included, and unlock restores it.
 * sleep_us is called without the lock and may return early. A program without threads serves its watchdog there.
 * is_irq_pending tells that a masked interrupt waits: libnor suspends the operation, unlocks and continues later.
 */
uint32_t nor_impl_get_time_us(void *context);
void nor_impl_sleep_us(void *context, uint32_t us);
void nor_impl_lock(void *context, bool hides_code);
void nor_impl_unlock(void *context, bool hides_code);
bool nor_impl_is_irq_pending(void *context);

nor_status_t nor_sync_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size);
nor_result_t nor_sync_program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size);
nor_result_t nor_sync_erase(const nor_sync_t *sync, const nor_block_t *block);
nor_status_t nor_sync_set_lock(const nor_sync_t *sync, const nor_block_t *block, bool is_locked);
nor_status_t nor_sync_get_lock(const nor_sync_t *sync, const nor_block_t *block, bool *is_locked);

nor_status_t nor_sync_efa_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size);
nor_result_t nor_sync_efa_program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size);
nor_status_t nor_sync_otp_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size);

#ifdef __cplusplus
}
#endif
