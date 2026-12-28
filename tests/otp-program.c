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
#define INTEL_SECOND_LOCK	0x12
#define INTEL_SEGMENT_SIZE	0x10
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

static nor_status_t program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	return nor_sync_otp_program(die, offset, data, size).status;
}

static nor_status_t lock(nor_die_t *die, uint32_t offset, uint32_t size) {
	return nor_sync_otp_lock(die, offset, size).status;
}

static bool is_locked(nor_die_t *die, uint32_t offset) {
	bool result = false;
	test_eq_u32("lock is readable", NOR_STATUS_DONE, nor_sync_otp_get_lock(die, offset, &result));
	return result;
}

static void check_content(nor_die_t *die, const char *name) {
	nor_sync_otp_read(die, 0, readback, die->otp_size);
	test_eq_memory(name, expected, readback, die->otp_size);
	test_eq_memory("array is readable", array_sample, flash_get_pointer(die, die->otp_offset), die->otp_size);
}

static void test_refused(nor_die_t *die) {
	test_category("Refused programs");
	test_eq_u32("odd size", NOR_STATUS_INVALID, program(die, die->otp_size - 2, WORDS, 1));
	test_eq_u32("odd offset", NOR_STATUS_INVALID, program(die, die->otp_size - 3, WORDS, 2));
	test_eq_u32("past the end", NOR_STATUS_INVALID, program(die, die->otp_size - 2, WORDS, 4));
	bool is_intel = die->command_set != NOR_COMMAND_SET_AMD;
	if (is_intel)
		test_eq_u32("lock word", NOR_STATUS_INVALID, program(die, 0, WORDS, 2));
	if (is_intel && die->otp_size > INTEL_SECOND_LOCK) {
		test_eq_u32("second lock word", NOR_STATUS_INVALID, program(die, INTEL_SECOND_LOCK, WORDS, 2));
		test_eq_u32("range over a lock word", NOR_STATUS_INVALID, program(die, INTEL_SECOND_LOCK - 2, WORDS, 6));
		test_eq_u32("lock over a lock word", NOR_STATUS_INVALID, lock(die, INTEL_SECOND_LOCK - 2, 6));
	}
	test_eq_u32("lock past the end", NOR_STATUS_INVALID, lock(die, die->otp_size - 2, 4));
	uint32_t factory_offset = is_intel ? 2 : 0;
	nor_result_t result = nor_sync_otp_program(die, factory_offset, "\0", 2);
	test_eq_u32("factory word is locked", NOR_STATUS_LOCKED, result.status);
	test_eq_u32("error offset", factory_offset, result.offset);
	check_content(die, "OTP is untouched");
}

static void test_program(nor_die_t *die, uint32_t offset) {
	test_category("Program");
	memcpy(expected + offset, WORDS, sizeof(WORDS));
	test_eq_u32("three words", NOR_STATUS_DONE, program(die, offset, WORDS, sizeof(WORDS)));
	check_content(die, "three words are written");
	expected[offset] = 0x04;
	test_eq_u32("clear more bits", NOR_STATUS_DONE, program(die, offset, expected + offset, 2));
	check_content(die, "bits are cleared");
}

static void test_access(nor_die_t *die, uint32_t offset, nor_status_t expected_status) {
	nor_block_t erased;
	test_category("Other operations");
	if (!test_check("blank block found", flash_find_blank_blocks(die, 1, &erased)))
		return;
	nor_sync_set_lock(die, erased.offset, erased.size, false);
	nor_erase_start(die, &erased);
	nor_suspend_start(die, nor_impl_get_time_us());
	while (nor_suspend_poll(die, nor_impl_get_time_us()) == NOR_STATUS_BUSY)
		continue;
	test_eq_u32("OTP waits for a suspended erase", NOR_STATUS_BUSY, nor_otp_program_start(die, offset, WORDS, 2));
	nor_resume(die, NOR_OPERATION_ERASE, nor_impl_get_time_us());
	while (nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status == NOR_STATUS_BUSY)
		test_watchdog_serve();

	test_eq_u32("start", NOR_STATUS_DONE, nor_otp_program_start(die, offset, WORDS, 2));
	uint32_t partition = die->otp_offset - die->otp_offset % die->partition_size;
	test_eq_u32("its partition waits", NOR_ACCESS_WAIT, nor_get_read_access(die, partition, 2, 0));
	if (die->partition_size != die->size) {
		uint32_t other = (partition + die->partition_size) % die->size;
		test_eq_u32("other partition is ready", NOR_ACCESS_READY, nor_get_read_access(die, other, 2, 0));
	}
	test_eq_u32("suspend is refused", NOR_STATUS_BUSY, nor_suspend_start(die, nor_impl_get_time_us()));
	nor_result_t result;
	do {
		result = nor_poll(die, NOR_OPERATION_PROGRAM, nor_impl_get_time_us());
	} while (result.status == NOR_STATUS_BUSY);
	test_eq_u32("finish", expected_status, result.status);
	if (expected_status == NOR_STATUS_DONE)
		memcpy(expected + offset, WORDS, 2);
	check_content(die, "OTP content");
}

static void test_interrupts(nor_die_t *die, uint32_t offset, uint32_t size) {
	port_set_code(&(nor_block_t) { .offset = die->otp_offset, .size = 1 });
	test_category("Partition with code");
	flash_fill(expected + offset, size, 0x35);
	irqs = 0;
	worst_lateness_us = 0;
	timer_start(PERIOD_US, on_tick);
	nor_status_t status = NOR_STATUS_DONE;
	while (irqs < 10 && status == NOR_STATUS_DONE)
		status = program(die, offset, expected + offset, size);
	timer_stop();
	port_set_code(&(nor_block_t) { 0 });
	printf("# %lu interrupts, worst lateness %lu us\n", irqs, worst_lateness_us);
	test_eq_u32("program", NOR_STATUS_DONE, status);
	test_check("interrupts were not late", worst_lateness_us <= MAX_LATENESS_US);
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);
	check_content(die, "range is written");
}

static void test_locked(nor_die_t *die, uint32_t offset) {
	test_check("segment is locked", is_locked(die, offset));
	test_eq_u32("program is refused", NOR_STATUS_LOCKED, program(die, offset, "\0", 2));
	test_eq_u32("start reports the lock", NOR_STATUS_LOCKED, nor_otp_lock_start(die, offset));
	test_eq_u32("second lock does nothing", NOR_STATUS_DONE, lock(die, offset, 2));
	check_content(die, "content is the same");
}

static void test_first_lock(nor_die_t *die, uint32_t offset) {
	test_category("Lock of the first user segment");
	test_check("segment is open", !is_locked(die, offset));
	test_eq_u32("lock", NOR_STATUS_DONE, lock(die, offset, 2));
	if (die->command_set != NOR_COMMAND_SET_AMD)
		expected[0] = 0xFC;
	test_locked(die, offset);
}

static void test_second_locks(nor_die_t *die) {
	uint32_t next = INTEL_SECOND_OFFSET + 2 * INTEL_SEGMENT_SIZE;
	test_category("Lock of numbered segments");
	port_set_code(&(nor_block_t) { .offset = die->otp_offset, .size = 1 });
	test_eq_u32("two segments", NOR_STATUS_DONE, lock(die, INTEL_SECOND_OFFSET + 2, INTEL_SEGMENT_SIZE));
	port_set_code(&(nor_block_t) { 0 });
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);
	expected[INTEL_SECOND_LOCK] = 0xF9;
	test_locked(die, INTEL_SECOND_OFFSET);
	test_locked(die, INTEL_SECOND_OFFSET + INTEL_SEGMENT_SIZE);

	test_check("segment before is open", !is_locked(die, INTEL_SECOND_OFFSET - 2));
	test_check("segment after is open", !is_locked(die, next));
	expected[next] = 0x34;
	test_eq_u32("segment after is writable", NOR_STATUS_DONE, program(die, next, expected + next, 2));
	check_content(die, "segment after is written");

	test_eq_u32("start", NOR_STATUS_DONE, nor_otp_lock_start(die, next));
	bool ignored;
	test_eq_u32("lock is not readable now", NOR_STATUS_BUSY, nor_otp_get_lock(die, next, &ignored));
	nor_result_t result;
	do {
		result = nor_poll(die, NOR_OPERATION_PROGRAM, nor_impl_get_time_us());
	} while (result.status == NOR_STATUS_BUSY);
	test_eq_u32("finish", NOR_STATUS_DONE, result.status);
	test_eq_u32("result offset", next, result.offset);
	expected[INTEL_SECOND_LOCK] = 0xF1;
	test_locked(die, next);
}

int main(void) {
	test_start("NOR OTP program");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		nor_die_t *die = &flash_dies[i];
		if (die->otp_size == 0) {
			test_eq_u32("die without OTP refuses", NOR_STATUS_INVALID, program(die, 0, WORDS, 2));
			test_eq_u32("die without OTP has no lock", NOR_STATUS_INVALID, lock(die, 0, 2));
			continue;
		}
		memcpy(array_sample, flash_get_pointer(die, die->otp_offset), die->otp_size);
		nor_sync_otp_read(die, 0, expected, die->otp_size);
		test_refused(die);
		test_locked(die, die->command_set == NOR_COMMAND_SET_AMD ? 0 : 2);
		if (die->command_set == NOR_COMMAND_SET_AMD) {
			if (!is_locked(die, AMD_USER_OFFSET)) {
				test_program(die, AMD_USER_OFFSET);
				test_first_lock(die, AMD_USER_OFFSET);
			}
			test_locked(die, AMD_USER_OFFSET);
			test_access(die, AMD_USER_OFFSET, NOR_STATUS_LOCKED);
			continue;
		}
		test_program(die, INTEL_USER_OFFSET);
		test_access(die, INTEL_USER_OFFSET + sizeof(WORDS), NOR_STATUS_DONE);
		if (die->otp_size > INTEL_SECOND_OFFSET)
			test_interrupts(die, INTEL_SECOND_OFFSET, 32);
		test_first_lock(die, INTEL_USER_OFFSET);
		if (die->otp_size > INTEL_SECOND_OFFSET)
			test_second_locks(die);
	}
	return test_finish();
}
