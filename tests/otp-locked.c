#include <pmb887x.h>

#include "flash.h"
#include "test.h"

#define MAX_OTP_SIZE	0x200

/* The user locked the whole OTP before the start, see run.sh. */
static uint8_t expected[MAX_OTP_SIZE];
static uint8_t readback[MAX_OTP_SIZE];

static void test_segment(nor_die_t *die, uint32_t offset) {
	bool is_locked = false;
	printf("# segment %03lX\n", offset);
	test_eq_u32("lock is readable", NOR_STATUS_DONE, nor_sync_otp_get_lock(die, offset, &is_locked));
	test_check("segment is locked", is_locked);
	test_eq_u32("program is refused", NOR_STATUS_LOCKED, nor_sync_otp_program(die, offset, "\0", 2).status);
	test_eq_u32("start reports the lock", NOR_STATUS_LOCKED, nor_otp_lock_start(die, offset));
	test_eq_u32("lock does nothing", NOR_STATUS_DONE, nor_sync_otp_lock(die, offset, 2).status);
}

int main(void) {
	test_start("NOR with a locked OTP");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		if (die->otp_size == 0)
			continue;
		nor_sync_otp_read(die, 0, expected, die->otp_size);
		for (uint32_t j = 0; j < die->otp_region_count; j++) {
			const nor_otp_region_t *region = &die->otp_regions[j];
			for (uint32_t position = 0; position < region->size; position += region->segment_size)
				test_segment(die, region->offset + position);
		}
		nor_sync_otp_read(die, 0, readback, die->otp_size);
		test_eq_memory("OTP is untouched", expected, readback, die->otp_size);
	}
	return test_finish();
}
