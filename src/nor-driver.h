#pragma once

#include "nor.h"

#define NOR_READ_QUERY			0x98
#define NOR_QUERY_OFFSET		(0x555 * sizeof(uint16_t))
#define NOR_MIN_PROGRAM_SIZE	((uint32_t) sizeof(uint16_t))

struct nor_driver_t {
	/* The status looks the same after the end of an operation and after a suspend. */
	bool is_suspend_ambiguous;
	void (*read_features)(nor_die_t *die, uint32_t primary_table);
	void (*read_id)(nor_die_t *die);
	uint32_t (*dump_cfi)(const nor_die_t *die, uint16_t *words);
	void (*reset)(const nor_die_t *die, uint32_t offset);
	void (*space_enter)(const nor_die_t *die, nor_space_t space);
	void (*space_leave)(const nor_die_t *die, nor_space_t space);
	void (*set_lock)(const nor_die_t *die, const nor_block_t *block, bool is_locked);
	bool (*is_locked)(const nor_die_t *die, const nor_block_t *block);
	bool (*is_otp_locked)(const nor_die_t *die, const nor_otp_region_t *region, uint32_t offset);
	/* Returns the word to program, with value it locks the segment. */
	uint32_t (*get_otp_lock_word)(
		const nor_die_t *die,
		const nor_otp_region_t *region,
		uint32_t offset,
		uint16_t *value
	);
	nor_status_t (*program_start)(const nor_die_t *die, nor_space_t space, nor_program_t *program);
	void (*program_fill)(const nor_die_t *die, nor_program_t *program);
	void (*program_abort)(const nor_die_t *die, const nor_program_t *program);
	void (*erase_start)(const nor_die_t *die, const nor_block_t *block);
	void (*blank_check_start)(const nor_die_t *die, const nor_block_t *block);
	nor_status_t (*get_status)(const nor_die_t *die, const nor_operation_t *operation, uint16_t *device_status);
	void (*suspend)(const nor_die_t *die, const nor_operation_t *operation);
	void (*resume)(const nor_die_t *die, const nor_operation_t *operation);
};

extern const nor_driver_t nor_intel_driver;
extern const nor_driver_t nor_amd_driver;

/*
 * Like nor_program_start(), but leaves a large buffer to nor_poll(), which writes one part per call and needs data until
 * then. The caller checks the data with nor_is_program_valid() before it masks interrupts, the check of a whole unit is
 * slow. nor_suspend_start() drops an unfinished buffer with a write to the neighbouring block, nor_resume() starts it
 * again.
 */
nor_status_t nor_program_start_in_parts(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);

bool nor_is_program_valid(const nor_die_t *die, uint32_t offset, const uint8_t *data, uint32_t size);
bool nor_is_append(const nor_die_t *die, uint32_t offset, const uint8_t *data, uint32_t size);
const nor_operation_t *nor_find_active(const nor_die_t *die);
bool nor_is_stuck(const nor_die_t *die);
const nor_otp_region_t *nor_find_otp_region(const nor_die_t *die, uint32_t offset);
bool nor_is_otp_writable(const nor_die_t *die, uint32_t offset, uint32_t size);

uint32_t nor_read_query(const nor_die_t *die, uint32_t word, uint32_t byte_count);

__nor_xip static inline uint16_t nor_read_word(const nor_die_t *die, uint32_t offset) {
	return *(volatile uint16_t *) (die->base + offset);
}

__nor_xip static inline void nor_write_word(const nor_die_t *die, uint32_t offset, uint16_t value) {
	*(volatile uint16_t *) (die->base + offset) = value;
}

__nor_xip static inline uint16_t nor_get_program_word(const nor_program_t *program, uint32_t index) {
	if (index == 0)
		return program->first_word;
	if (index == program->word_count - 1)
		return program->last_word;
	return program->data[index * 2] | (program->data[index * 2 + 1] << 8);
}
