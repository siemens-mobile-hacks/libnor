#include "xip-image.h"

#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>
#include <test.h>

#include "flash.h"
#include "port.h"
#include "timer.h"

#define PERIOD_US					5000
#define FREQUENT_PROGRAM_PERIOD_US	1000
#define FREQUENT_ERASE_PERIOD_US	300
#define MAX_LATENESS_US				200
#define PROGRAM_CHUNKS				50
#define SLEEPS_PER_TYPICAL_ERASE	16
#define DATA_SIZE					2048
#define NOR_IMAGE_OFFSET			0x100000

static uint8_t data[DATA_SIZE];
static volatile uint32_t irqs;
static volatile uint32_t worst_lateness_us;
static nor_status_t outer_erase_status = NOR_STATUS_BUSY;

static const nor_block_t NOR_BLOCK = { .offset = NOR_IMAGE_OFFSET };

static void on_tick(void) {
	worst_lateness_us = MAX(worst_lateness_us, timer_get_lateness_us());
	test_watchdog_serve();
	irqs++;
}

static nor_status_t program_chunks(
	nor_die_t *die,
	const uint8_t *source,
	uint32_t offset,
	uint32_t size,
	uint32_t step,
	uint32_t period_us
) {
	nor_status_t status = NOR_STATUS_DONE;
	irqs = 0;
	worst_lateness_us = 0;
	timer_start(period_us, on_tick);
	for (uint32_t i = 0; i < PROGRAM_CHUNKS && status == NOR_STATUS_DONE; i++)
		status = nor_sync_program(die, offset + i * step, source, size).status;
	timer_stop();
	printf("# program, period %lu us: %lu interrupts, worst lateness %lu us\n", period_us, irqs, worst_lateness_us);
	return status;
}

static bool are_chunks_written(
	const nor_die_t *die,
	const uint8_t *source,
	uint32_t offset,
	uint32_t size,
	uint32_t step
) {
	for (uint32_t i = 0; i < PROGRAM_CHUNKS; i++) {
		if (memcmp(flash_get_pointer(die, offset + i * step), source, size) != 0)
			return false;
	}
	return true;
}

static void test_append(nor_die_t *die, uint32_t offset) {
	static uint8_t parts[DATA_SIZE];
	uint32_t part = die->append_size;
	if (part == 0) {
		test_skip("append under interrupts", "the chip programs any size");
		return;
	}
	test_eq_u32("append with frequent interrupts", NOR_STATUS_DONE,
		program_chunks(die, data, offset, part, 2 * part, FREQUENT_PROGRAM_PERIOD_US));
	test_check("appended data is written", are_chunks_written(die, data, offset, part, 2 * part));
	test_check("interrupts were not late during the append", worst_lateness_us <= MAX_LATENESS_US);

	offset += PROGRAM_CHUNKS * 2 * part;
	memset(parts, 0xFF, sizeof(parts));
	for (uint32_t i = 0; i < die->program_unit; i += 2 * part)
		memcpy(parts + i, data + i, part);
	test_eq_u32("many parts in one program", NOR_STATUS_DONE,
		program_chunks(die, parts, offset, die->program_unit, die->program_unit, FREQUENT_PROGRAM_PERIOD_US));
	test_check("many parts are written", are_chunks_written(die, parts, offset, die->program_unit, die->program_unit));
	test_check("interrupts were not late during many parts", worst_lateness_us <= MAX_LATENESS_US);
}

static nor_status_t erase_with_interrupts(nor_die_t *die, const nor_block_t *block, uint32_t period_us) {
	irqs = 0;
	worst_lateness_us = 0;
	timer_start(period_us, on_tick);
	nor_status_t status = nor_sync_erase(die, block).status;
	timer_stop();
	printf("# erase, period %lu us: %lu interrupts, worst lateness %lu us\n", period_us, irqs, worst_lateness_us);
	return status;
}

/* Interrupts are off here: timer_stop() leaves them masked. */
__nor_xip __attribute__((noinline)) static bool start_suspended_erase(nor_die_t *die, const nor_block_t *block) {
	if (nor_erase_start(die, block) != NOR_STATUS_DONE)
		return false;
	bool is_suspending = nor_suspend_start(die, nor_impl_get_time_us()) == NOR_STATUS_DONE;
	while (nor_suspend_poll(die, nor_impl_get_time_us()) == NOR_STATUS_BUSY)
		continue;
	return is_suspending;
}

__nor_xip __attribute__((noinline)) static nor_status_t finish_erase(nor_die_t *die) {
	nor_status_t status;
	nor_resume(die, NOR_OPERATION_ERASE, nor_impl_get_time_us());
	do {
		status = nor_poll(die, NOR_OPERATION_ERASE, nor_impl_get_time_us()).status;
	} while (status == NOR_STATUS_BUSY);
	return status;
}

static void finish_outer_erase(__attribute__((unused)) uint32_t _sleep_us) {
	outer_erase_status = finish_erase(&flash_dies[0]);
}

static void test_program_waits_for_erase(nor_die_t *die, const nor_block_t *erased, uint32_t offset, uint32_t size) {
	test_check("erase is suspended", start_suspended_erase(die, erased));
	port_set_sleep_hook(finish_outer_erase);
	test_eq_u32("program after the erase", NOR_STATUS_DONE, nor_sync_program(die, offset, data, size).status);
	port_set_sleep_hook(NULL);
	test_eq_u32("the program waited for the erase", NOR_STATUS_DONE, outer_erase_status);
	test_check("data is written after the erase", memcmp(flash_get_pointer(die, offset), data, size) == 0);
}

static void test_program_in_erase(nor_die_t *die, const nor_block_t *erased, uint32_t offset, uint32_t size) {
	if (!die->can_program_in_erase_suspend) {
		test_skip("program inside a suspended erase", "the chip cannot do it");
		return;
	}
	if (!die->can_suspend_nested_program) {
		test_program_waits_for_erase(die, erased, offset, size);
		return;
	}
	test_check("erase is suspended", start_suspended_erase(die, erased));
	test_eq_u32("program inside the erase", NOR_STATUS_DONE,
		program_chunks(die, data, offset, size, size, FREQUENT_PROGRAM_PERIOD_US));
	test_check("interrupts were not late inside the erase", worst_lateness_us <= MAX_LATENESS_US);
	test_eq_u32("the outer erase completes", NOR_STATUS_DONE, finish_erase(die));
	test_check("data is written inside the erase", are_chunks_written(die, data, offset, size, size));
	test_check("block of the outer erase is blank", flash_is_blank(die, erased->offset, erased->size));
}

void xip_image_run(const nor_block_t *code) {
	nor_die_t *die = &flash_dies[0];
	nor_block_t target = { .offset = code->offset + code->size, .size = code->size };
	port_set_code(code);
	bool is_locked;
	test_eq_u32("block description in the NOR", die->can_lock ? NOR_STATUS_DONE : NOR_STATUS_UNSUPPORTED,
		nor_sync_get_lock(die, &NOR_BLOCK, &is_locked));

	flash_fill(data, sizeof(data), 0x35);
	uint32_t size = die->buffer_size * 2;
	test_eq_u32("unlock", NOR_STATUS_DONE, nor_sync_set_lock(die, target.offset, target.size, false));
	uint32_t max_program_lateness_us = MAX_LATENESS_US;
	if (!die->can_suspend_program)
		max_program_lateness_us += 4 * die->program_typical_us;
	test_eq_u32("program", NOR_STATUS_DONE, program_chunks(die, data, target.offset, size, size, PERIOD_US));
	test_check("data is written", are_chunks_written(die, data, target.offset, size, size));
	test_check("interrupts were not late during the program", worst_lateness_us <= max_program_lateness_us);

	uint32_t second_offset = target.offset + PROGRAM_CHUNKS * size;
	test_eq_u32("program with frequent interrupts", NOR_STATUS_DONE,
		program_chunks(die, data, second_offset, size, size, FREQUENT_PROGRAM_PERIOD_US));
	test_check("data is written with frequent interrupts", are_chunks_written(die, data, second_offset, size, size));
	test_check("frequent interrupts were not late", worst_lateness_us <= max_program_lateness_us);

	test_append(die, second_offset + PROGRAM_CHUNKS * size);

	uint32_t code_tail = code->offset + code->size - PROGRAM_CHUNKS * size;
	test_program_in_erase(die, &target, code_tail, size);

	port_enable_masked_sleep();
	test_eq_u32("fill the block again", NOR_STATUS_DONE, nor_sync_program(die, target.offset, data, size).status);
	test_eq_u32("erase", NOR_STATUS_DONE, erase_with_interrupts(die, &target, PERIOD_US));
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	if (die->can_suspend_erase) {
		test_check("interrupts ran from the NOR during the erase", irqs >= 50);
		test_check("interrupts were not late during the erase", worst_lateness_us <= MAX_LATENESS_US);
	} else {
		test_skip("interrupts during the erase", "the chip cannot suspend it");
	}

	test_eq_u32("fill the block for the last erase", NOR_STATUS_DONE,
		nor_sync_program(die, target.offset, data, size).status);
	test_eq_u32("erase with frequent interrupts", NOR_STATUS_DONE,
		erase_with_interrupts(die, &target, FREQUENT_ERASE_PERIOD_US));
	test_check("block is blank after frequent interrupts", flash_is_blank(die, target.offset, target.size));
	if (die->can_suspend_erase)
		test_check("frequent interrupts were not late during the erase", worst_lateness_us <= MAX_LATENESS_US);

	test_eq_u32("fill the block for the quiet erase", NOR_STATUS_DONE,
		nor_sync_program(die, target.offset, data, size).status);
	port_masked_sleeps = 0;
	stopwatch_t start = stopwatch_get();
	test_eq_u32("erase without interrupts", NOR_STATUS_DONE, nor_sync_erase(die, &target).status);
	uint32_t elapsed_ms = stopwatch_elapsed_ms(start);
	uint32_t max_sleeps = SLEEPS_PER_TYPICAL_ERASE * (elapsed_ms / (die->erase_typical_us / 1000) + 1);
	printf("# quiet erase: %lu ms, %lu sleeps\n", elapsed_ms, port_masked_sleeps);
	test_check("quiet erase slept", port_masked_sleeps > 1 && port_masked_sleeps <= max_sleeps);
	test_check("block is blank after the quiet erase", flash_is_blank(die, target.offset, target.size));
}
