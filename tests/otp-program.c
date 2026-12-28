#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"
#include "timer.h"

#define MAX_OTP_SIZE		0x200
/* The emulator puts a serial number into the words before these. */
#define INTEL_USER_OFFSET	0x0A
#define INTEL_SECOND_OFFSET	0x24
/* The emulated AMD chip is a dump of a phone, its customer area is locked. */
#define AMD_USER_OFFSET		0x110
#define PERIOD_US			1000
#define MAX_LATENESS_US		200

static const uint8_t WORDS[] = { 0x34, 0x12, 0xF0, 0xFF, 0x0F, 0x5A };

static uint8_t expected[MAX_OTP_SIZE];
static uint8_t readback[MAX_OTP_SIZE];
static uint8_t array_sample[MAX_OTP_SIZE];
static volatile uint32_t irqs;
static volatile uint32_t worst_lateness_us;

static void on_tick(void) {
	worst_lateness_us = MAX(worst_lateness_us, timer_get_lateness_us());
	test_watchdog_serve();
	irqs++;
}

static nor_status_t program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size) {
	return nor_sync_otp_program(sync, offset, data, size).status;
}

static void check_content(const nor_sync_t *sync, const char *name) {
	const nor_die_t *die = sync->die;
	nor_sync_otp_read(sync, 0, readback, die->otp_size);
	test_eq_memory(name, expected, readback, die->otp_size);
	test_eq_memory("array is readable", array_sample, flash_get_pointer(die, die->otp_offset), die->otp_size);
}

static void test_refused(const nor_sync_t *sync) {
	const nor_die_t *die = sync->die;
	test_category("Refused programs");
	test_eq_u32("odd size", NOR_STATUS_INVALID, program(sync, die->otp_size - 2, WORDS, 1));
	test_eq_u32("odd offset", NOR_STATUS_INVALID, program(sync, die->otp_size - 3, WORDS, 2));
	test_eq_u32("past the end", NOR_STATUS_INVALID, program(sync, die->otp_size - 2, WORDS, 4));
	for (uint32_t i = 0; i < die->otp_lock_count; i++)
		test_eq_u32("lock word", NOR_STATUS_INVALID, program(sync, die->otp_locks[i], WORDS, 2));
	if (die->otp_lock_count > 1)
		test_eq_u32("range over a lock word", NOR_STATUS_INVALID, program(sync, die->otp_locks[1] - 2, WORDS, 6));
	uint32_t factory_offset = die->otp_lock_count != 0 ? 2 : 0;
	nor_result_t result = nor_sync_otp_program(sync, factory_offset, "\0", 2);
	test_eq_u32("factory word is locked", NOR_STATUS_LOCKED, result.status);
	test_eq_u32("error offset", factory_offset, result.offset);
	check_content(sync, "OTP is untouched");
}

static void test_program(const nor_sync_t *sync, uint32_t offset) {
	test_category("Program");
	memcpy(expected + offset, WORDS, sizeof(WORDS));
	test_eq_u32("three words", NOR_STATUS_DONE, program(sync, offset, WORDS, sizeof(WORDS)));
	check_content(sync, "three words are written");
	expected[offset] = 0x04;
	test_eq_u32("clear more bits", NOR_STATUS_DONE, program(sync, offset, expected + offset, 2));
	check_content(sync, "bits are cleared");
}

static void test_access(const nor_sync_t *sync, uint32_t offset, nor_status_t expected_status) {
	nor_die_t *die = sync->die;
	nor_block_t erased;
	test_category("Other operations");
	if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &erased)))
		return;
	nor_sync_set_lock(sync, &erased, false);
	nor_erase_start(die, &erased);
	nor_suspend_start(die, nor_impl_get_time_us(NULL));
	while (nor_suspend_poll(die, nor_impl_get_time_us(NULL)) == NOR_STATUS_BUSY)
		continue;
	test_eq_u32("OTP waits for a suspended erase", NOR_STATUS_BUSY, nor_otp_program_start(die, offset, WORDS, 2));
	nor_resume(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL));
	while (nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us(NULL)).status == NOR_STATUS_BUSY)
		test_watchdog_serve();

	test_eq_u32("start", NOR_STATUS_DONE, nor_otp_program_start(die, offset, WORDS, 2));
	uint32_t partition = die->otp_offset - die->otp_offset % die->partition_size;
	test_eq_u32("its partition waits", NOR_ACCESS_WAIT, nor_get_read_access(die, partition, 2, 0));
	if (die->partition_size != die->size) {
		uint32_t other = (partition + die->partition_size) % die->size;
		test_eq_u32("other partition is ready", NOR_ACCESS_READY, nor_get_read_access(die, other, 2, 0));
	}
	test_eq_u32("suspend is refused", NOR_STATUS_BUSY, nor_suspend_start(die, nor_impl_get_time_us(NULL)));
	nor_result_t result;
	do {
		result = nor_poll(die, NOR_OPERATION_PROGRAM, nor_impl_get_time_us(NULL));
	} while (result.status == NOR_STATUS_BUSY);
	test_eq_u32("finish", expected_status, result.status);
	if (expected_status == NOR_STATUS_DONE)
		memcpy(expected + offset, WORDS, 2);
	check_content(sync, "OTP content");
}

static void test_interrupts(const nor_sync_t *sync, uint32_t offset, uint32_t size) {
	nor_sync_t code_sync = *sync;
	code_sync.code_offset = sync->die->otp_offset;
	code_sync.code_size = 1;
	test_category("Partition with code");
	flash_fill(expected + offset, size, 0x35);
	irqs = 0;
	worst_lateness_us = 0;
	timer_start(PERIOD_US, on_tick);
	nor_status_t status = NOR_STATUS_DONE;
	while (irqs < 10 && status == NOR_STATUS_DONE)
		status = program(&code_sync, offset, expected + offset, size);
	timer_stop();
	printf("# %lu interrupts, worst lateness %lu us\n", irqs, worst_lateness_us);
	test_eq_u32("program", NOR_STATUS_DONE, status);
	test_check("interrupts were not late", worst_lateness_us <= MAX_LATENESS_US);
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);
	check_content(sync, "range is written");
}

int main(void) {
	test_start("NOR OTP program");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		nor_sync_t sync = { .die = die };
		if (die->otp_size == 0) {
			test_eq_u32("die without OTP refuses", NOR_STATUS_INVALID, program(&sync, 0, WORDS, 2));
			continue;
		}
		memcpy(array_sample, flash_get_pointer(die, die->otp_offset), die->otp_size);
		nor_sync_otp_read(&sync, 0, expected, die->otp_size);
		test_refused(&sync);
		if (die->command_set == NOR_COMMAND_SET_AMD) {
			test_eq_u32("customer word is locked", NOR_STATUS_LOCKED, program(&sync, AMD_USER_OFFSET, WORDS, 2));
			test_access(&sync, AMD_USER_OFFSET, NOR_STATUS_LOCKED);
			continue;
		}
		test_program(&sync, INTEL_USER_OFFSET);
		test_access(&sync, INTEL_USER_OFFSET + sizeof(WORDS), NOR_STATUS_DONE);
		if (die->otp_size > INTEL_SECOND_OFFSET)
			test_interrupts(&sync, INTEL_SECOND_OFFSET, 32);
	}
	return test_finish();
}
