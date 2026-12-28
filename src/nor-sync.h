#pragma once

#include "nor.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * These functions wait for the result. Several threads may call them for one die, interrupt handlers may not.
 *
 * Code can run from the die on a single core only. While a partition with code is busy, everything libnor touches must
 * be in RAM: libnor itself, nor_impl_*() and all they call, the stack, nor_die_t, its context and the programmed data.
 * The linker script proves it for code and constants, see tests/xip-image.ld. Nothing checks the data.
 * To let an interrupt run while it loads the program buffer, libnor also writes to a block next to the target.
 * nor_probe() and nor_reset() do not lock the die, the caller masks interrupts around them.
 */

/* The system implements nor_impl_*(). The clock is free-running, 32 bits wide, and runs while interrupts are masked. */
uint32_t nor_impl_get_time_us(void);

/* Called without the lock, may return early. A program without threads serves its watchdog there. */
void nor_impl_sleep_us(uint32_t us);

/* Tells whether anything runs from this range, handlers of interrupts included. Always false without code in the die. */
bool nor_impl_is_code(const nor_die_t *die, uint32_t offset, uint32_t size);

/*
 * lock gives the caller the die, unlock returns it. With mask_irq lock also masks every interrupt whose handler is in
 * the die, FIQ included, and unlock restores the mask.
 */
void nor_impl_lock(nor_die_t *die, bool mask_irq);
void nor_impl_unlock(nor_die_t *die, bool mask_irq);

/*
 * Called with the interrupts masked. Tells whether one of them waits: libnor suspends the operation, unlocks and
 * continues later. It may sleep up to us before the answer, for example in WFI, which a masked interrupt ends too. The
 * die does not signal the end of an erase, so a sleep needs a timer. With us 0 it answers at once.
 */
bool nor_impl_wait_irq(uint32_t us);

/*
 * After NOR_STATUS_DONE from nor_sync_read_start() the caller reads the range directly from memory until
 * nor_sync_read_stop(). A program or an erase in the same partition is suspended for this time, in another partition it
 * goes on. The caller keeps the lock of the die: no other libnor call for it in between, and other threads that need the
 * die wait. A read of the block that is erased or of the data that is programmed waits for the end of the operation.
 */
nor_status_t nor_sync_read_start(nor_die_t *die, uint32_t offset, uint32_t size);
void nor_sync_read_stop(nor_die_t *die);

/* Copies the range in parts of 1 KB. Between the parts other threads can use the die. */
nor_status_t nor_sync_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size);
nor_result_t nor_sync_erase(nor_die_t *die, const nor_block_t *block);

/*
 * Programs any range the die can take and chooses the commands. On dies with append_size it splits the range at units
 * and changes data in place word by word, unchanged words are skipped. NOR_STATUS_INVALID and NOR_STATUS_REGION_REWRITE
 * mean that a unit cannot take its data, see nor_program_start(). The parts before the offset of the result are done.
 */
nor_result_t nor_sync_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);

/*
 * NOR_STATUS_DONE means that the block is completely erased, NOR_STATUS_NOT_BLANK that it needs an erase. With code in
 * the die the interrupts stay masked for the whole check, about 3 ms.
 */
nor_result_t nor_sync_blank_check(nor_die_t *die, const nor_block_t *block);

/*
 * Only these functions change the protection of blocks. They cover every block that the range touches and stop at the
 * first error. Many dies lock all blocks at power-on and after a hardware reset.
 */
nor_status_t nor_sync_set_lock(nor_die_t *die, uint32_t offset, uint32_t size, bool is_locked);
nor_status_t nor_sync_efa_set_lock(nor_die_t *die, uint32_t offset, uint32_t size, bool is_locked);
nor_status_t nor_sync_get_lock(nor_die_t *die, const nor_block_t *block, bool *is_locked);

nor_status_t nor_sync_efa_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size);
nor_result_t nor_sync_efa_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);
nor_status_t nor_sync_otp_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size);
nor_result_t nor_sync_otp_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);

/* Locks every OTP segment that the range touches forever, skips locked ones and stops at the first error. */
nor_result_t nor_sync_otp_lock(nor_die_t *die, uint32_t offset, uint32_t size);
nor_status_t nor_sync_otp_get_lock(nor_die_t *die, uint32_t offset, bool *is_locked);

#ifdef __cplusplus
}
#endif
