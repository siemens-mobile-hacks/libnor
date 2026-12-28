#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"
#include "timer.h"

#define SAMPLE_SIZE			1024
#define PERIOD_US			5000
#define MAX_LATENESS_US		1000
#define MAX_SLEEP_LATENESS_US	100
#define PROGRAM_CHUNKS		8

typedef uint32_t (*flash_function_t)(uint32_t value);

static const uint32_t FLASH_CODE[] = {
	0xE2800001, /* add r0, r0, #1 */
	0xE12FFF1E, /* bx lr */
};

static uint8_t code_data[SAMPLE_SIZE];
static uint8_t data[SAMPLE_SIZE];
static nor_sync_t sync;
static nor_block_t nested;
static uint32_t programs;
static const uint8_t *flash_code;
static volatile uint32_t irqs;
static volatile uint32_t errors;
static volatile uint32_t worst_lateness_us;

static void on_tick(void) {
	uint32_t lateness_us = timer_get_lateness_us();
	test_watchdog_serve();
	worst_lateness_us = MAX(worst_lateness_us, lateness_us);
	irqs++;
	if (memcmp(flash_code, code_data, sizeof(FLASH_CODE)) != 0 || ((flash_function_t) flash_code)(irqs) != irqs + 1)
		errors++;
}

static void report(const char *name, uint32_t min_irqs, uint32_t max_lateness_us) {
	printf("# %s: %lu interrupts, worst lateness %lu us\n", name, irqs, worst_lateness_us);
	test_check("interrupts ran", irqs >= min_irqs);
	test_eq_u32("code in the flash always ran", 0, errors);
	test_check("interrupts were not late", worst_lateness_us <= max_lateness_us);
	irqs = 0;
	worst_lateness_us = 0;
}

static void program_nested(__attribute__((unused)) uint32_t _sleep_us) {
	if (programs == PROGRAM_CHUNKS)
		return;
	uint32_t size = sync.die->buffer_size;
	if (nor_sync_program(&sync, nested.offset + programs * size, data, size).status != NOR_STATUS_DONE)
		errors++;
	programs++;
}

static void test_other_partition(uint32_t offset) {
	nor_block_t target;
	nor_get_block(sync.die, offset, &target);
	nor_get_block(sync.die, target.offset + target.size, &nested);
	bool is_blank = flash_is_blank(sync.die, target.offset, target.size) &&
		flash_is_blank(sync.die, nested.offset, nested.size);
	if (!test_check("two blocks of another partition are blank", is_blank))
		return;

	test_category("Partition without code");
	timer_start(PERIOD_US, on_tick);
	nor_status_t unlock_status = nor_sync_set_lock(&sync, &target, false);
	nor_status_t nested_unlock_status = nor_sync_set_lock(&sync, &nested, false);
	port_sleeps = 0;
	port_set_sleep_hook(program_nested);
	nor_status_t erase_status = nor_sync_erase(&sync, &target).status;
	port_set_sleep_hook(NULL);
	timer_stop();
	test_eq_u32("unlock", flash_get_unlock_status(sync.die), unlock_status);
	test_eq_u32("unlock the programmed block", flash_get_unlock_status(sync.die), nested_unlock_status);
	test_eq_u32("erase completes", NOR_STATUS_DONE, erase_status);
	test_check("the caller slept", port_sleeps > 1);
	test_check("programs ran during the erase", programs > 1);
	test_check("programs are written",
		memcmp(flash_get_pointer(sync.die, nested.offset), data, sync.die->buffer_size) == 0);
	report("erase and nested programs", 50, MAX_SLEEP_LATENESS_US);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(&sync, &nested).status);
}

int main(void) {
	test_start("NOR that holds running code");
	test_check("flash found", flash_mount() != 0);
	nor_die_t *die = &flash_dies[0];
	if (!die->can_suspend_erase) {
		test_skip("code in the partition that is erased", "the chip cannot suspend an erase");
		return test_finish();
	}
	nor_block_t target;
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &target)))
		return test_finish();
	nor_block_t code = { .offset = target.offset + target.size, .size = target.size };
	sync.die = die;
	sync.code_offset = code.offset;
	sync.code_size = code.size;
	flash_fill(data, sizeof(data), 0x35);
	memcpy(code_data, data, sizeof(code_data));
	memcpy(code_data, FLASH_CODE, sizeof(FLASH_CODE));
	nor_sync_set_lock(&sync, &code, false);
	test_eq_u32("write the code", NOR_STATUS_DONE,
		nor_sync_program(&sync, code.offset, code_data, die->buffer_size * 8).status);
	flash_code = flash_get_pointer(die, code.offset);
	stopwatch_t start = stopwatch_get();
	timer_start(PERIOD_US, on_tick);

	test_eq_u32("unlock", flash_get_unlock_status(die), nor_sync_set_lock(&sync, &target, false));
	for (uint32_t i = 0; i < PROGRAM_CHUNKS; i++) {
		nor_result_t result = nor_sync_program(&sync, target.offset + i * die->program_unit * 2, data, die->program_unit * 2);
		if (result.status != NOR_STATUS_DONE)
			errors++;
	}
	uint32_t erase_start_irqs = irqs;
	nor_result_t result = nor_sync_erase(&sync, &target);
	uint32_t erase_irqs = irqs - erase_start_irqs;
	timer_stop();

	printf("# %lu ms\n", stopwatch_elapsed_ms(start));
	test_eq_u32("erase completes", NOR_STATUS_DONE, result.status);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	report("program and erase", 50, MAX_LATENESS_US);
	test_check("interrupts ran during the erase", erase_irqs >= 50);
	if (target.offset >= die->partition_size)
		test_other_partition(target.offset - die->partition_size);
	test_check("no sleep under the lock", !port_has_lock_error && !port_is_locked);
	test_eq_u32("clean the code block", NOR_STATUS_DONE, nor_sync_erase(&sync, &code).status);
	return test_finish();
}
