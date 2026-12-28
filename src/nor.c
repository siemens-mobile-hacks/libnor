#include "nor.h"

#include <stddef.h>
#include <string.h>

#include "nor-driver.h"

#define NOR_QUERY_SIGNATURE			0x595251
#define NOR_TIMEOUT_MARGIN			4
#define NOR_MAX_PROGRAM_EXPONENT	28
#define NOR_MAX_ERASE_EXPONENT		20
#define NOR_US_PER_MS				1000
#define NOR_BLANK_CHECK_TYPICAL_US	3200
#define NOR_RESET_AMD				0xF0
#define NOR_RESET_INTEL				0xFF

enum nor_query_word_t {
	NOR_QUERY_SIGNATURE_WORD = 0x10,
	NOR_QUERY_COMMAND_SET = 0x13,
	NOR_QUERY_PRIMARY_TABLE = 0x15,
	NOR_QUERY_WORD_PROGRAM_TYPICAL_US = 0x1F,
	NOR_QUERY_BUFFER_PROGRAM_TYPICAL_US = 0x20,
	NOR_QUERY_BLOCK_ERASE_TYPICAL_MS = 0x21,
	NOR_QUERY_WORD_PROGRAM_MAX_FACTOR = 0x23,
	NOR_QUERY_BUFFER_PROGRAM_MAX_FACTOR = 0x24,
	NOR_QUERY_BLOCK_ERASE_MAX_FACTOR = 0x25,
	NOR_QUERY_DEVICE_SIZE = 0x27,
	NOR_QUERY_WRITE_BUFFER_SIZE = 0x2A,
	NOR_QUERY_REGION_COUNT = 0x2C,
	NOR_QUERY_REGIONS = 0x2D,
};

__nor_xip uint32_t nor_read_query(const nor_die_t *die, uint32_t word, uint32_t byte_count) {
	uint32_t value = 0;
	for (uint32_t i = 0; i < byte_count; i++)
		value |= (uint32_t) (nor_read_word(die, (word + i) * sizeof(uint16_t)) & 0xFF) << (i * 8);
	return value;
}

__nor_xip static void nor_reset_any(const nor_die_t *die) {
	nor_write_word(die, 0, NOR_RESET_AMD);
	nor_write_word(die, 0, NOR_RESET_INTEL);
}

__nor_xip static bool nor_read_geometry(nor_die_t *die) {
	uint32_t size_log2 = nor_read_query(die, NOR_QUERY_DEVICE_SIZE, 1);
	uint32_t buffer_size_log2 = nor_read_query(die, NOR_QUERY_WRITE_BUFFER_SIZE, 2);
	die->region_count = nor_read_query(die, NOR_QUERY_REGION_COUNT, 1);
	if (size_log2 >= 32 || buffer_size_log2 >= size_log2)
		return false;
	if (die->region_count == 0 || die->region_count > NOR_MAX_REGIONS)
		return false;

	die->size = (uint32_t) 1 << size_log2;
	die->buffer_size = buffer_size_log2 == 0 ? NOR_MIN_PROGRAM_SIZE : (uint32_t) 1 << buffer_size_log2;
	uint32_t remaining_size = die->size;
	for (uint32_t i = 0; i < die->region_count; i++) {
		nor_region_t *region = &die->regions[i];
		uint32_t encoded = nor_read_query(die, NOR_QUERY_REGIONS + i * 4, 4);
		region->block_count = (encoded & 0xFFFF) + 1;
		region->block_size = (encoded >> 16) * 256;
		if (region->block_size == 0 || region->block_size % die->buffer_size != 0)
			return false;
		if (region->block_count > remaining_size / region->block_size)
			return false;
		remaining_size -= region->block_count * region->block_size;
	}
	return remaining_size == 0;
}

__nor_xip static bool nor_read_times(nor_die_t *die) {
	bool has_buffer = die->buffer_size > NOR_MIN_PROGRAM_SIZE;
	uint32_t program_typical = nor_read_query(
		die, has_buffer ? NOR_QUERY_BUFFER_PROGRAM_TYPICAL_US : NOR_QUERY_WORD_PROGRAM_TYPICAL_US, 1
	);
	uint32_t program_max = program_typical + nor_read_query(
		die, has_buffer ? NOR_QUERY_BUFFER_PROGRAM_MAX_FACTOR : NOR_QUERY_WORD_PROGRAM_MAX_FACTOR, 1
	);
	uint32_t erase_typical = nor_read_query(die, NOR_QUERY_BLOCK_ERASE_TYPICAL_MS, 1);
	uint32_t erase_max = erase_typical + nor_read_query(die, NOR_QUERY_BLOCK_ERASE_MAX_FACTOR, 1);
	if (program_typical == 0 || program_max > NOR_MAX_PROGRAM_EXPONENT)
		return false;
	if (erase_typical == 0 || erase_max > NOR_MAX_ERASE_EXPONENT)
		return false;

	die->program_typical_us = (uint32_t) 1 << program_typical;
	uint32_t word_typical = nor_read_query(die, NOR_QUERY_WORD_PROGRAM_TYPICAL_US, 1);
	bool has_word_time = word_typical != 0 && word_typical < program_typical;
	die->word_program_typical_us = has_word_time ? (uint32_t) 1 << word_typical : die->program_typical_us;
	die->program_timeout_us = (((uint32_t) 1 << program_max) + NOR_US_PER_MS) * NOR_TIMEOUT_MARGIN;
	die->erase_typical_us = ((uint32_t) 1 << erase_typical) * NOR_US_PER_MS;
	die->erase_timeout_us = ((uint32_t) 1 << erase_max) * NOR_US_PER_MS * NOR_TIMEOUT_MARGIN;
	return true;
}

__nor_xip static const nor_driver_t *nor_find_driver(nor_command_set_t command_set) {
	switch (command_set) {
		case NOR_COMMAND_SET_INTEL_EXTENDED:
		case NOR_COMMAND_SET_INTEL:
		case NOR_COMMAND_SET_INTEL_M18:
			return &nor_intel_driver;
		case NOR_COMMAND_SET_AMD:
			return &nor_amd_driver;
	}
	return NULL;
}

__nor_xip static bool nor_read_cfi(nor_die_t *die) {
	if (nor_read_query(die, NOR_QUERY_SIGNATURE_WORD, 3) != NOR_QUERY_SIGNATURE)
		return false;
	die->command_set = (nor_command_set_t) nor_read_query(die, NOR_QUERY_COMMAND_SET, 2);
	die->driver = nor_find_driver(die->command_set);
	if (die->driver == NULL || !nor_read_geometry(die) || !nor_read_times(die))
		return false;

	die->partition_size = die->size;
	die->program_unit = 1;
	die->driver->read_features(die, nor_read_query(die, NOR_QUERY_PRIMARY_TABLE, 2));
	if (die->size / die->partition_size > NOR_MAX_PARTITIONS)
		die->partition_size = die->size;
	while ((die->partition_size >> die->partition_shift) != 1)
		die->partition_shift++;
	return true;
}

__nor_xip bool nor_probe(nor_die_t *die, volatile void *base) {
	memset(die, 0, sizeof(*die));
	die->base = (volatile uint8_t *) base;
	die->operations[NOR_OPERATION_PROGRAM].type = NOR_OPERATION_PROGRAM;
	die->operations[NOR_OPERATION_ERASE].type = NOR_OPERATION_ERASE;

	nor_reset_any(die);
	nor_write_word(die, NOR_QUERY_OFFSET, NOR_READ_QUERY);
	bool is_supported = nor_read_cfi(die);
	nor_reset_any(die);
	if (is_supported)
		die->driver->read_id(die);
	return is_supported;
}

__nor_xip void nor_reset(nor_die_t *die) {
	for (uint32_t offset = 0; offset < die->size; offset += die->partition_size)
		die->driver->reset(die, offset);
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		die->operations[i].state = NOR_OPERATION_IDLE;
		die->operations[i].is_stuck = false;
	}
}

__nor_xip uint32_t nor_dump_cfi(const nor_die_t *die, uint16_t words[NOR_CFI_DUMP_WORDS]) {
	return die->driver->dump_cfi(die, words);
}

__nor_xip static bool nor_is_active(const nor_operation_t *operation) {
	return operation->state == NOR_OPERATION_FILLING || operation->state == NOR_OPERATION_RUNNING ||
		operation->state == NOR_OPERATION_SUSPENDING;
}

__nor_xip static bool nor_is_unfinished(const nor_operation_t *operation) {
	return nor_is_active(operation) || operation->state == NOR_OPERATION_SUSPENDED;
}

__nor_xip static bool nor_is_idle(const nor_die_t *die) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		if (nor_is_unfinished(&die->operations[i]))
			return false;
	}
	return true;
}

__nor_xip const nor_operation_t *nor_find_active(const nor_die_t *die) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		if (nor_is_active(&die->operations[i]))
			return &die->operations[i];
	}
	return NULL;
}

__nor_xip bool nor_is_stuck(const nor_die_t *die) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		if (die->operations[i].is_stuck)
			return true;
	}
	return false;
}

__nor_xip static nor_status_t nor_get_busy_status(const nor_die_t *die) {
	return nor_is_stuck(die) ? NOR_STATUS_TIMEOUT : NOR_STATUS_BUSY;
}

__nor_xip static bool nor_is_range_valid(uint32_t limit, uint32_t offset, uint32_t size) {
	return size != 0 && offset < limit && size <= limit - offset;
}

__nor_xip static bool nor_is_overlapping(uint32_t first, uint32_t first_size, uint32_t second, uint32_t second_size) {
	return first - second < second_size || second - first < first_size;
}

__nor_xip static bool nor_is_target(const nor_die_t *die, uint32_t offset, uint32_t size) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		const nor_operation_t *operation = &die->operations[i];
		if (!nor_is_unfinished(operation) || operation->space == NOR_SPACE_EFA)
			continue;
		if (nor_is_overlapping(offset, size, operation->block.offset, operation->block.size))
			return true;
	}
	return false;
}

__nor_xip bool nor_get_block(const nor_die_t *die, uint32_t offset, nor_block_t *block) {
	uint32_t region_offset = 0;
	for (uint32_t i = 0; i < die->region_count; i++) {
		const nor_region_t *region = &die->regions[i];
		uint32_t region_size = region->block_count * region->block_size;
		if (offset - region_offset < region_size) {
			block->offset = offset - (offset - region_offset) % region->block_size;
			block->size = region->block_size;
			block->is_efa = false;
			return true;
		}
		region_offset += region_size;
	}
	return false;
}

__nor_xip bool nor_efa_get_block(const nor_die_t *die, uint32_t offset, nor_block_t *block) {
	if (offset >= die->efa_size)
		return false;
	block->offset = offset - offset % die->efa_block_size;
	block->size = die->efa_block_size;
	block->is_efa = true;
	return true;
}

__nor_xip uint32_t nor_get_program_size(const nor_die_t *die, uint32_t offset, uint32_t size) {
	uint32_t available = die->buffer_size - offset % die->buffer_size;
	return size < available ? size : available;
}

__nor_xip static bool nor_can_suspend(const nor_die_t *die, const nor_operation_t *operation) {
	if (operation->state == NOR_OPERATION_FILLING)
		return true;
	if (operation->state != NOR_OPERATION_RUNNING || operation->space != NOR_SPACE_ARRAY || operation->is_stuck)
		return false;
	if (operation->type == NOR_OPERATION_ERASE)
		return die->can_suspend_erase && !operation->is_blank_check;
	bool is_nested = die->operations[NOR_OPERATION_ERASE].state == NOR_OPERATION_SUSPENDED;
	return die->can_suspend_program && (!is_nested || die->can_suspend_nested_program);
}

__nor_xip nor_access_t nor_get_read_access(const nor_die_t *die, uint32_t offset, uint32_t size) {
	if (nor_is_target(die, offset, size))
		return NOR_ACCESS_WAIT;
	const nor_operation_t *active = nor_find_active(die);
	if (active == NULL)
		return NOR_ACCESS_READY;

	uint32_t partition = active->block.offset & ~(die->partition_size - 1);
	if (!nor_is_overlapping(offset, size, partition, die->partition_size))
		return NOR_ACCESS_READY;
	return nor_can_suspend(die, active) ? NOR_ACCESS_NEEDS_SUSPEND : NOR_ACCESS_WAIT;
}

__nor_xip nor_access_t nor_get_access(const nor_die_t *die, nor_operation_type_t type, uint32_t offset, uint32_t size) {
	if (die->operations[type].state != NOR_OPERATION_IDLE)
		return NOR_ACCESS_WAIT;
	if (nor_is_idle(die))
		return NOR_ACCESS_READY;

	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	if (type == NOR_OPERATION_ERASE || !die->can_program_in_erase_suspend || nor_is_target(die, offset, size))
		return NOR_ACCESS_WAIT;
	if (erase->state == NOR_OPERATION_SUSPENDED)
		return NOR_ACCESS_READY;
	return nor_can_suspend(die, erase) ? NOR_ACCESS_NEEDS_SUSPEND : NOR_ACCESS_WAIT;
}

__nor_xip static nor_status_t nor_read_space(
	const nor_die_t *die,
	nor_space_t space,
	uint32_t offset,
	void *data,
	uint32_t size
) {
	bool is_efa = space == NOR_SPACE_EFA;
	if (!nor_is_range_valid(is_efa ? die->efa_size : die->otp_size, offset, size))
		return NOR_STATUS_INVALID;
	if (!nor_is_idle(die))
		return nor_get_busy_status(die);

	uint8_t *bytes = (uint8_t *) data;
	uint32_t base = is_efa ? 0 : die->otp_offset;
	die->driver->space_enter(die, space);
	for (uint32_t i = 0; i < size; i++) {
		uint32_t address = base + offset + i;
		bytes[i] = nor_read_word(die, address & ~(uint32_t) 1) >> ((address & 1) * 8);
	}
	die->driver->space_leave(die, space);
	return NOR_STATUS_DONE;
}

__nor_xip nor_status_t nor_efa_read(const nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	return nor_read_space(die, NOR_SPACE_EFA, offset, data, size);
}

__nor_xip nor_status_t nor_otp_read(const nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	return nor_read_space(die, NOR_SPACE_OTP, offset, data, size);
}

__nor_xip nor_status_t nor_set_lock(nor_die_t *die, const nor_block_t *block, bool is_locked) {
	if (!die->can_lock)
		return is_locked ? NOR_STATUS_UNSUPPORTED : NOR_STATUS_DONE;
	if (!nor_is_idle(die))
		return nor_get_busy_status(die);
	die->driver->set_lock(die, block, is_locked);
	if (die->driver->is_locked(die, block) == is_locked)
		return NOR_STATUS_DONE;
	return is_locked ? NOR_STATUS_INVALID : NOR_STATUS_LOCKED;
}

__nor_xip nor_status_t nor_get_lock(const nor_die_t *die, const nor_block_t *block, bool *is_locked) {
	if (!die->can_lock)
		return NOR_STATUS_UNSUPPORTED;
	if (!nor_is_idle(die))
		return nor_get_busy_status(die);
	*is_locked = die->driver->is_locked(die, block);
	return NOR_STATUS_DONE;
}

__nor_xip static nor_program_t nor_prepare_program(
	const nor_die_t *die,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	uint32_t start = offset & ~(uint32_t) 1;
	uint32_t end = offset + size;
	nor_program_t program = {
		.offset = start,
		.word_count = (end - start + 1) / 2,
		.data = data - (offset - start),
	};
	uint32_t last = start + (program.word_count - 1) * 2;
	bool has_head = offset != start;
	bool has_tail = (end & 1) != 0;

	uint8_t first_low = has_head ? nor_read_word(die, start) & 0xFF : data[0];
	uint8_t last_high = has_tail ? nor_read_word(die, last) >> 8 : data[size - 1];
	uint8_t first_high = has_tail && start == last ? last_high : data[start + 1 - offset];
	uint8_t last_low = has_head && start == last ? first_low : data[last - offset];
	program.first_word = first_low | (first_high << 8);
	program.last_word = last_low | (last_high << 8);
	return program;
}

__nor_xip static bool nor_is_filled(const nor_operation_t *operation) {
	return operation->program.filled_count == operation->program.word_count;
}

__nor_xip static nor_status_t nor_begin_program(nor_die_t *die, nor_operation_t *operation) {
	nor_status_t status = die->driver->program_start(die, operation->space, &operation->program);
	if (status != NOR_STATUS_DONE) {
		operation->state = NOR_OPERATION_IDLE;
	} else {
		operation->state = nor_is_filled(operation) ? NOR_OPERATION_RUNNING : NOR_OPERATION_FILLING;
	}
	return status;
}

__nor_xip static void nor_fill(const nor_die_t *die, nor_operation_t *operation) {
	die->driver->program_fill(die, &operation->program);
	if (nor_is_filled(operation))
		operation->state = NOR_OPERATION_RUNNING;
}

__nor_xip static void nor_fill_all(const nor_die_t *die, nor_operation_t *operation) {
	while (operation->state == NOR_OPERATION_FILLING)
		nor_fill(die, operation);
}

__nor_xip static nor_status_t nor_start_program(
	nor_die_t *die,
	nor_space_t space,
	const nor_block_t *target,
	const void *data
) {
	nor_operation_t *operation = &die->operations[NOR_OPERATION_PROGRAM];
	const nor_operation_t *erase = &die->operations[NOR_OPERATION_ERASE];
	bool is_nested = erase->state == NOR_OPERATION_SUSPENDED && die->can_program_in_erase_suspend &&
		space == NOR_SPACE_ARRAY && !nor_is_target(die, target->offset, target->size);
	if (operation->state != NOR_OPERATION_IDLE || (nor_is_unfinished(erase) && !is_nested))
		return nor_get_busy_status(die);

	nor_program_t *program = &operation->program;
	*program = nor_prepare_program(die, target->offset, (const uint8_t *) data, target->size);
	operation->space = space;
	operation->block = *target;
	operation->result.offset = target->offset;
	operation->status_offset = program->offset + (program->word_count - 1) * 2;
	operation->expected = program->last_word;
	uint32_t words_typical_us = program->word_count * die->word_program_typical_us;
	operation->typical_us = words_typical_us < die->program_typical_us ? words_typical_us : die->program_typical_us;
	operation->active_us = 0;
	operation->is_timed = false;
	operation->is_suspended_by_request = false;
	return nor_begin_program(die, operation);
}

__nor_xip bool nor_is_append(const nor_die_t *die, uint32_t offset, const uint8_t *data, uint32_t size) {
	if (die->append_size == 0)
		return false;
	for (uint32_t i = 0; i < size; i++) {
		bool is_odd_part = ((offset + i) & die->append_size) != 0;
		if (is_odd_part && data[i] != 0xFF)
			return false;
	}
	return true;
}

__nor_xip bool nor_is_program_valid(const nor_die_t *die, uint32_t offset, const uint8_t *data, uint32_t size) {
	if (!nor_is_range_valid(die->size, offset, size) || nor_get_program_size(die, offset, size) != size)
		return false;
	return offset % die->program_unit == 0 || nor_is_append(die, offset, data, size);
}

__nor_xip nor_status_t nor_program_start_in_parts(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	nor_block_t target = { .offset = offset, .size = size };
	return nor_start_program(die, NOR_SPACE_ARRAY, &target, data);
}

__nor_xip nor_status_t nor_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (!nor_is_program_valid(die, offset, (const uint8_t *) data, size))
		return NOR_STATUS_INVALID;
	nor_status_t status = nor_program_start_in_parts(die, offset, data, size);
	if (status == NOR_STATUS_DONE)
		nor_fill_all(die, &die->operations[NOR_OPERATION_PROGRAM]);
	return status;
}

__nor_xip nor_status_t nor_efa_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (!nor_is_range_valid(die->efa_size, offset, size))
		return NOR_STATUS_INVALID;
	if (offset % NOR_EFA_PROGRAM_SIZE != 0 || size != NOR_EFA_PROGRAM_SIZE)
		return NOR_STATUS_INVALID;
	nor_block_t target = { .offset = offset, .size = size, .is_efa = true };
	return nor_start_program(die, NOR_SPACE_EFA, &target, data);
}

__nor_xip const nor_otp_region_t *nor_find_otp_region(const nor_die_t *die, uint32_t offset) {
	for (uint32_t i = 0; i < die->otp_region_count; i++) {
		const nor_otp_region_t *region = &die->otp_regions[i];
		if (offset - region->offset < region->size)
			return region;
	}
	return NULL;
}

__nor_xip bool nor_is_otp_writable(const nor_die_t *die, uint32_t offset, uint32_t size) {
	if (!nor_is_range_valid(die->otp_size, offset, size))
		return false;
	if (offset % NOR_OTP_PROGRAM_SIZE != 0 || size % NOR_OTP_PROGRAM_SIZE != 0)
		return false;
	uint32_t end = offset + size;
	while (offset < end) {
		const nor_otp_region_t *region = nor_find_otp_region(die, offset);
		if (region == NULL)
			return false;
		offset = region->offset + region->size;
	}
	return true;
}

__nor_xip static nor_status_t nor_start_otp_program(
	nor_die_t *die,
	nor_space_t space,
	uint32_t offset,
	uint32_t address,
	const void *data
) {
	nor_operation_t *operation = &die->operations[NOR_OPERATION_PROGRAM];
	nor_block_t target = { .offset = address, .size = NOR_OTP_PROGRAM_SIZE };
	nor_status_t status = nor_start_program(die, space, &target, data);
	if (status == NOR_STATUS_DONE) {
		operation->block.offset = address - address % die->partition_size;
		operation->block.size = die->partition_size;
		operation->result.offset = offset;
	}
	return status;
}

__nor_xip nor_status_t nor_otp_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (size != NOR_OTP_PROGRAM_SIZE || !nor_is_otp_writable(die, offset, size))
		return NOR_STATUS_INVALID;
	return nor_start_otp_program(die, NOR_SPACE_OTP, offset, die->otp_offset + offset, data);
}

__nor_xip nor_status_t nor_otp_get_lock(const nor_die_t *die, uint32_t offset, bool *is_locked) {
	const nor_otp_region_t *region = nor_find_otp_region(die, offset);
	if (region == NULL)
		return NOR_STATUS_INVALID;
	if (!nor_is_idle(die))
		return nor_get_busy_status(die);
	*is_locked = die->driver->is_otp_locked(die, region, offset);
	return NOR_STATUS_DONE;
}

__nor_xip nor_status_t nor_otp_lock_start(nor_die_t *die, uint32_t offset) {
	bool is_locked;
	nor_status_t status = nor_otp_get_lock(die, offset, &is_locked);
	if (status != NOR_STATUS_DONE)
		return status;
	if (is_locked)
		return NOR_STATUS_LOCKED;
	const nor_otp_region_t *region = nor_find_otp_region(die, offset);
	if (!region->can_lock)
		return NOR_STATUS_UNSUPPORTED;

	uint16_t value;
	uint32_t address = die->driver->get_otp_lock_word(die, region, offset, &value);
	const uint8_t data[NOR_OTP_PROGRAM_SIZE] = { value & 0xFF, value >> 8 };
	return nor_start_otp_program(die, NOR_SPACE_OTP_LOCK, offset, address, data);
}

__nor_xip static void nor_begin_erase(nor_die_t *die, const nor_block_t *block) {
	nor_operation_t *operation = &die->operations[NOR_OPERATION_ERASE];
	operation->space = block->is_efa ? NOR_SPACE_EFA : NOR_SPACE_ARRAY;
	operation->block = *block;
	operation->result.offset = block->offset;
	operation->status_offset = block->offset;
	operation->expected = 0xFFFF;
	operation->typical_us = die->erase_typical_us;
	operation->active_us = 0;
	operation->is_timed = false;
	operation->is_blank_check = false;
	operation->is_suspended_by_request = false;
	operation->state = NOR_OPERATION_RUNNING;
}

__nor_xip nor_status_t nor_erase_start(nor_die_t *die, const nor_block_t *block) {
	if (die->operations[NOR_OPERATION_ERASE].state != NOR_OPERATION_IDLE || !nor_is_idle(die))
		return nor_get_busy_status(die);
	die->driver->erase_start(die, block);
	nor_begin_erase(die, block);
	return NOR_STATUS_DONE;
}

__nor_xip nor_status_t nor_blank_check_start(nor_die_t *die, const nor_block_t *block) {
	if (!die->can_check_blank || block->is_efa)
		return NOR_STATUS_UNSUPPORTED;
	nor_operation_t *operation = &die->operations[NOR_OPERATION_ERASE];
	if (operation->state != NOR_OPERATION_IDLE || !nor_is_idle(die))
		return nor_get_busy_status(die);
	die->driver->blank_check_start(die, block);
	nor_begin_erase(die, block);
	operation->block = (nor_block_t) { .offset = 0, .size = die->size };
	operation->typical_us = NOR_BLANK_CHECK_TYPICAL_US;
	operation->is_blank_check = true;
	return NOR_STATUS_DONE;
}

__nor_xip static void nor_finish(nor_operation_t *operation, nor_status_t status, uint16_t device_status) {
	operation->state = NOR_OPERATION_FINISHED;
	operation->is_stuck = false;
	operation->result.status = status;
	operation->result.device_status = device_status;
}

__nor_xip static void nor_run_again(const nor_die_t *die, nor_operation_t *operation) {
	die->driver->resume(die, operation);
	operation->is_timed = false;
	operation->state = NOR_OPERATION_RUNNING;
}

__nor_xip static void nor_update(nor_die_t *die, nor_operation_t *operation, uint32_t now_us) {
	if (!nor_is_active(operation))
		return;
	if (operation->state == NOR_OPERATION_FILLING) {
		nor_fill(die, operation);
		return;
	}

	if (!operation->is_timed) {
		operation->is_timed = true;
		operation->run_start_us = now_us;
	}
	if (now_us - operation->run_start_us < die->status_delay_us)
		return;

	uint16_t device_status = 0;
	nor_status_t status = die->driver->get_status(die, operation, &device_status);
	if (status == NOR_STATUS_SUSPENDED) {
		operation->state = NOR_OPERATION_SUSPENDED;
		operation->active_us += now_us - operation->run_start_us;
		if (operation->is_stuck)
			nor_run_again(die, operation);
		return;
	}
	if (status != NOR_STATUS_BUSY) {
		nor_finish(operation, status, device_status);
		return;
	}

	uint32_t timeout_us = operation->type == NOR_OPERATION_ERASE ? die->erase_timeout_us : die->program_timeout_us;
	if (operation->active_us + (now_us - operation->run_start_us) > timeout_us) {
		operation->is_stuck = true;
		operation->result.device_status = device_status;
	}
}

__nor_xip nor_result_t nor_poll(nor_die_t *die, nor_operation_type_t type, uint32_t now_us) {
	nor_operation_t *operation = &die->operations[type];
	nor_result_t result = { .status = NOR_STATUS_BUSY, .offset = operation->result.offset };

	nor_update(die, operation, now_us);
	switch (operation->state) {
		case NOR_OPERATION_IDLE:
			result.status = NOR_STATUS_INVALID;
			break;
		case NOR_OPERATION_FILLING:
			break;
		case NOR_OPERATION_RUNNING:
		case NOR_OPERATION_SUSPENDING:
			if (operation->is_stuck) {
				result.status = NOR_STATUS_TIMEOUT;
				result.device_status = operation->result.device_status;
			}
			break;
		case NOR_OPERATION_SUSPENDED:
			result.status = NOR_STATUS_SUSPENDED;
			break;
		case NOR_OPERATION_FINISHED:
			result = operation->result;
			operation->state = NOR_OPERATION_IDLE;
			break;
	}
	return result;
}

__nor_xip nor_status_t nor_suspend_start(nor_die_t *die, uint32_t now_us) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		nor_operation_t *operation = &die->operations[i];
		if (die->driver->is_suspend_ambiguous && operation->state == NOR_OPERATION_RUNNING)
			nor_update(die, operation, now_us);
		if (!nor_is_active(operation))
			continue;
		if (!nor_can_suspend(die, operation))
			return NOR_STATUS_BUSY;
		if (operation->state == NOR_OPERATION_FILLING) {
			die->driver->program_abort(die, &operation->program);
			operation->state = NOR_OPERATION_SUSPENDED;
		} else {
			die->driver->suspend(die, operation);
			operation->state = NOR_OPERATION_SUSPENDING;
		}
		return NOR_STATUS_DONE;
	}
	return NOR_STATUS_DONE;
}

__nor_xip nor_status_t nor_suspend_poll(nor_die_t *die, uint32_t now_us) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++)
		nor_update(die, &die->operations[i], now_us);
	return nor_find_active(die) == NULL ? NOR_STATUS_DONE : nor_get_busy_status(die);
}

__nor_xip nor_status_t nor_resume(nor_die_t *die, nor_operation_type_t type) {
	if (nor_find_active(die) != NULL)
		return NOR_STATUS_BUSY;
	if (type == NOR_OPERATION_ERASE && nor_is_unfinished(&die->operations[NOR_OPERATION_PROGRAM]))
		return NOR_STATUS_BUSY;
	nor_operation_t *operation = &die->operations[type];
	if (operation->state != NOR_OPERATION_SUSPENDED)
		return NOR_STATUS_DONE;

	if (type == NOR_OPERATION_PROGRAM && !nor_is_filled(operation)) {
		nor_status_t status = nor_begin_program(die, operation);
		if (status != NOR_STATUS_DONE)
			nor_finish(operation, status, 0);
		return NOR_STATUS_DONE;
	}
	nor_run_again(die, operation);
	return NOR_STATUS_DONE;
}
