#include "nor-sync.h"

#include <stddef.h>

#include "nor-driver.h"

#define NOR_SYNC_READ_SIZE		1024
#define NOR_SYNC_EFA_READ_SIZE	256
#define NOR_SYNC_RETRY_US		200
#define NOR_SYNC_FIRST_DIVISOR	2
#define NOR_SYNC_NEXT_DIVISOR	16

__nor_xip static void sync_sleep_unlocked(nor_die_t *die, bool mask_irq, uint32_t us) {
	nor_impl_unlock(die, mask_irq);
	nor_impl_sleep_us(us);
	nor_impl_lock(die, mask_irq);
}

__nor_xip static bool sync_must_mask_irq(const nor_die_t *die, uint32_t offset) {
	uint32_t partition = offset - offset % die->partition_size;
	return nor_impl_is_code(die, partition, die->partition_size);
}

__nor_xip static bool sync_suspend(nor_die_t *die) {
	if (nor_suspend_start(die, nor_impl_get_time_us()) != NOR_STATUS_DONE)
		return false;
	while (nor_suspend_poll(die, nor_impl_get_time_us()) == NOR_STATUS_BUSY)
		continue;
	return true;
}

/* Called and returns with the lock held. */
__nor_xip static nor_result_t sync_wait(nor_die_t *die, nor_operation_type_t type, bool mask_irq) {
	const nor_operation_t *operation = &die->operations[type];
	uint32_t delay_us = operation->typical_us / NOR_SYNC_FIRST_DIVISOR;
	uint32_t next_delay_us = operation->typical_us / NOR_SYNC_NEXT_DIVISOR;
	while (true) {
		uint32_t now_us = nor_impl_get_time_us();
		nor_result_t result = nor_poll(die, type, now_us);
		if (result.status != NOR_STATUS_BUSY && result.status != NOR_STATUS_SUSPENDED)
			return result;

		if (!mask_irq) {
			sync_sleep_unlocked(die, mask_irq, delay_us);
			delay_us = next_delay_us;
		} else if (result.status == NOR_STATUS_SUSPENDED) {
			nor_impl_unlock(die, mask_irq);
			nor_impl_lock(die, mask_irq);
			while (nor_resume(die, type) == NOR_STATUS_BUSY)
				sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		} else {
			bool can_sleep = type == NOR_OPERATION_ERASE && operation->state == NOR_OPERATION_RUNNING;
			if (nor_impl_wait_irq(can_sleep ? next_delay_us : 0))
				nor_suspend_start(die, can_sleep ? nor_impl_get_time_us() : now_us);
		}
	}
}

__nor_xip static void sync_copy_array(const nor_die_t *die, uint32_t offset, uint8_t *data, uint32_t size) {
	const volatile uint8_t *source = die->base + offset;
	uint32_t position = 0;
	if ((offset | (uintptr_t) data) % sizeof(uint32_t) == 0) {
		for (; size - position >= sizeof(uint32_t); position += sizeof(uint32_t))
			*(uint32_t *) (data + position) = *(const volatile uint32_t *) (source + position);
	}
	for (; position < size; position++)
		data[position] = source[position];
}

/* Called and returns with the lock held. */
__nor_xip static bool sync_try_read_start(nor_die_t *die, uint32_t offset, uint32_t size) {
	nor_access_t access = nor_get_read_access(die, offset, size);
	if (access != NOR_ACCESS_NEEDS_SUSPEND)
		return access == NOR_ACCESS_READY;

	nor_operation_t *program = &die->operations[NOR_OPERATION_PROGRAM];
	bool is_program_running = program->state == NOR_OPERATION_RUNNING;
	if (!sync_suspend(die))
		return false;
	die->suspended_by_read = is_program_running ? program : &die->operations[NOR_OPERATION_ERASE];
	return true;
}

__nor_xip nor_status_t nor_sync_read_start(nor_die_t *die, uint32_t offset, uint32_t size) {
	if (offset > die->size || size > die->size - offset)
		return NOR_STATUS_INVALID;
	nor_impl_lock(die, false);
	while (!sync_try_read_start(die, offset, size))
		sync_sleep_unlocked(die, false, NOR_SYNC_RETRY_US);
	return NOR_STATUS_DONE;
}

__nor_xip void nor_sync_read_stop(nor_die_t *die) {
	if (die->suspended_by_read != NULL) {
		nor_resume(die, die->suspended_by_read->type);
		die->suspended_by_read = NULL;
	}
	nor_impl_unlock(die, false);
}

__nor_xip nor_status_t nor_sync_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	if (offset > die->size || size > die->size - offset)
		return NOR_STATUS_INVALID;

	uint8_t *bytes = (uint8_t *) data;
	uint32_t position = 0;
	while (position < size) {
		uint32_t remaining = size - position;
		uint32_t chunk = remaining < NOR_SYNC_READ_SIZE ? remaining : NOR_SYNC_READ_SIZE;
		nor_sync_read_start(die, offset + position, chunk);
		sync_copy_array(die, offset + position, bytes + position, chunk);
		nor_sync_read_stop(die);
		position += chunk;
	}
	return NOR_STATUS_DONE;
}

/* Called and returns with the lock held. */
__nor_xip static nor_result_t sync_try_program(
	nor_die_t *die,
	nor_space_t space,
	const nor_block_t *target,
	const uint8_t *data,
	bool mask_irq
) {
	nor_result_t result = { .status = NOR_STATUS_BUSY, .offset = target->offset };
	bool is_nested = die->operations[NOR_OPERATION_ERASE].state != NOR_OPERATION_IDLE;
	if (mask_irq && is_nested && !die->can_suspend_nested_program)
		return result;

	nor_access_t access = NOR_ACCESS_READY;
	if (space == NOR_SPACE_ARRAY)
		access = nor_get_access(die, NOR_OPERATION_PROGRAM, target->offset, target->size);
	if (access == NOR_ACCESS_NEEDS_SUSPEND && !sync_suspend(die))
		return result;

	if (space == NOR_SPACE_EFA) {
		result.status = nor_efa_program_start(die, target->offset, data, target->size);
	} else if (space == NOR_SPACE_OTP) {
		result.status = nor_otp_program_start(die, target->offset, data, target->size);
	} else if (space == NOR_SPACE_OTP_LOCK) {
		result.status = nor_otp_lock_start(die, target->offset);
	} else if (mask_irq) {
		result.status = nor_program_start_in_parts(die, target->offset, data, target->size);
	} else {
		result.status = nor_program_start(die, target->offset, data, target->size);
	}
	if (result.status == NOR_STATUS_DONE)
		result = sync_wait(die, NOR_OPERATION_PROGRAM, mask_irq);
	if (access == NOR_ACCESS_NEEDS_SUSPEND)
		nor_resume(die, NOR_OPERATION_ERASE);
	return result;
}

__nor_xip static nor_result_t sync_program(
	nor_die_t *die,
	nor_space_t space,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = offset };
	uint32_t position = 0;
	while (position < size && result.status == NOR_STATUS_DONE) {
		nor_block_t target = { .offset = offset + position, .size = NOR_MIN_PROGRAM_SIZE };
		if (space == NOR_SPACE_ARRAY) {
			target.size = nor_get_program_size(die, target.offset, size - position);
			if (!nor_is_program_valid(die, target.offset, data + position, target.size))
				return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = target.offset };
		}
		bool mask_irq = sync_must_mask_irq(die, space == NOR_SPACE_OTP ? die->otp_offset : target.offset);
		nor_impl_lock(die, mask_irq);
		while ((result = sync_try_program(die, space, &target, data + position, mask_irq)).status == NOR_STATUS_BUSY)
			sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		nor_impl_unlock(die, mask_irq);
		position += target.size;
	}
	return result;
}

__nor_xip static bool sync_are_parts_blank(nor_die_t *die, uint32_t offset, uint32_t size) {
	uint32_t pair_size = 2 * die->append_size;
	uint32_t end = offset + size + pair_size - 1;
	offset -= offset % pair_size;
	end -= end % pair_size;

	bool is_blank = true;
	nor_sync_read_start(die, offset, end - offset);
	for (uint32_t i = offset; i < end && is_blank; i += sizeof(uint32_t))
		is_blank = *(const volatile uint32_t *) (die->base + i) == 0xFFFFFFFF;
	nor_sync_read_stop(die);
	return is_blank;
}

/* Returns the position of the first byte that a program changes, or size. */
__nor_xip static uint32_t sync_find_change(nor_die_t *die, uint32_t offset, const uint8_t *data, uint32_t size) {
	uint32_t position = 0;
	nor_sync_read_start(die, offset, size);
	while (position < size && (die->base[offset + position] & ~data[position]) == 0)
		position++;
	nor_sync_read_stop(die);
	return position;
}

/* On M18 a buffered program next to data in the same part can time out, single words work. */
__nor_xip static nor_result_t sync_program_changes(
	nor_die_t *die,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = offset };
	uint32_t position = sync_find_change(die, offset, data, size);
	while (position < size && result.status == NOR_STATUS_DONE) {
		uint32_t target = offset + position;
		uint32_t available = NOR_MIN_PROGRAM_SIZE - target % NOR_MIN_PROGRAM_SIZE;
		uint32_t target_size = size - position < available ? size - position : available;
		result = sync_program(die, NOR_SPACE_ARRAY, target, data + position, target_size);
		position += target_size;
		position += sync_find_change(die, offset + position, data + position, size - position);
	}
	return result;
}

__nor_xip nor_result_t nor_sync_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (offset > die->size || size > die->size - offset)
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };
	const uint8_t *bytes = (const uint8_t *) data;
	if (die->append_size == 0)
		return sync_program(die, NOR_SPACE_ARRAY, offset, bytes, size);

	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = offset };
	uint32_t position = 0;
	while (position < size && result.status == NOR_STATUS_DONE) {
		uint32_t target = offset + position;
		uint32_t target_size = nor_get_program_size(die, target, size - position);
		bool is_append = nor_is_append(die, target, bytes + position, target_size);
		if (is_append && !sync_are_parts_blank(die, target, target_size)) {
			result = sync_program_changes(die, target, bytes + position, target_size);
		} else {
			result = sync_program(die, NOR_SPACE_ARRAY, target, bytes + position, target_size);
		}
		position += target_size;
	}
	return result;
}

__nor_xip nor_result_t nor_sync_efa_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (offset % NOR_EFA_PROGRAM_SIZE != 0 || size % NOR_EFA_PROGRAM_SIZE != 0)
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };
	return sync_program(die, NOR_SPACE_EFA, offset, (const uint8_t *) data, size);
}

__nor_xip nor_result_t nor_sync_otp_program(nor_die_t *die, uint32_t offset, const void *data, uint32_t size) {
	if (!nor_is_otp_writable(die, offset, size))
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };
	return sync_program(die, NOR_SPACE_OTP, offset, (const uint8_t *) data, size);
}

__nor_xip nor_result_t nor_sync_otp_lock(nor_die_t *die, uint32_t offset, uint32_t size) {
	if (!nor_is_otp_writable(die, offset, size))
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };

	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = offset };
	bool mask_irq = sync_must_mask_irq(die, die->otp_offset);
	uint32_t end = offset + size;
	while (offset < end && result.status == NOR_STATUS_DONE) {
		const nor_otp_region_t *region = nor_find_otp_region(die, offset);
		nor_block_t target = { .offset = offset, .size = NOR_OTP_PROGRAM_SIZE };
		nor_impl_lock(die, mask_irq);
		while ((result = sync_try_program(die, NOR_SPACE_OTP_LOCK, &target, NULL, mask_irq)).status == NOR_STATUS_BUSY)
			sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		nor_impl_unlock(die, mask_irq);
		if (result.status == NOR_STATUS_LOCKED)
			result.status = NOR_STATUS_DONE;
		offset += region->segment_size - (offset - region->offset) % region->segment_size;
	}
	return result;
}

__nor_xip nor_result_t nor_sync_erase(nor_die_t *die, const nor_block_t *block) {
	nor_block_t target = *block;
	bool mask_irq = sync_must_mask_irq(die, target.offset);
	nor_impl_lock(die, mask_irq);
	while (nor_erase_start(die, &target) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	nor_result_t result = sync_wait(die, NOR_OPERATION_ERASE, mask_irq);
	nor_impl_unlock(die, mask_irq);
	return result;
}

__nor_xip nor_result_t nor_sync_blank_check(nor_die_t *die, const nor_block_t *block) {
	nor_block_t target = *block;
	nor_result_t result = { .offset = target.offset };
	bool mask_irq = nor_impl_is_code(die, 0, die->size);
	nor_impl_lock(die, mask_irq);
	while ((result.status = nor_blank_check_start(die, &target)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	if (result.status == NOR_STATUS_DONE)
		result = sync_wait(die, NOR_OPERATION_ERASE, mask_irq);
	nor_impl_unlock(die, mask_irq);
	return result;
}

__nor_xip static nor_status_t sync_set_lock(
	nor_die_t *die,
	nor_space_t space,
	uint32_t offset,
	uint32_t size,
	bool is_locked
) {
	bool is_efa = space == NOR_SPACE_EFA;
	uint32_t space_size = is_efa ? die->efa_size : die->size;
	if (offset > space_size || size > space_size - offset)
		return NOR_STATUS_INVALID;

	uint32_t end = offset + size;
	nor_status_t status = NOR_STATUS_DONE;
	nor_block_t block;
	while (offset < end && status == NOR_STATUS_DONE) {
		if (!(is_efa ? nor_efa_get_block(die, offset, &block) : nor_get_block(die, offset, &block)))
			return NOR_STATUS_INVALID;
		bool mask_irq = sync_must_mask_irq(die, block.offset);
		nor_impl_lock(die, mask_irq);
		while ((status = nor_set_lock(die, &block, is_locked)) == NOR_STATUS_BUSY)
			sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		nor_impl_unlock(die, mask_irq);
		offset = block.offset + block.size;
	}
	return status;
}

__nor_xip nor_status_t nor_sync_set_lock(nor_die_t *die, uint32_t offset, uint32_t size, bool is_locked) {
	return sync_set_lock(die, NOR_SPACE_ARRAY, offset, size, is_locked);
}

__nor_xip nor_status_t nor_sync_efa_set_lock(nor_die_t *die, uint32_t offset, uint32_t size, bool is_locked) {
	return sync_set_lock(die, NOR_SPACE_EFA, offset, size, is_locked);
}

__nor_xip nor_status_t nor_sync_get_lock(nor_die_t *die, const nor_block_t *block, bool *is_locked) {
	nor_block_t target = *block;
	bool mask_irq = sync_must_mask_irq(die, target.offset);
	nor_status_t status;
	nor_impl_lock(die, mask_irq);
	while ((status = nor_get_lock(die, &target, is_locked)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	nor_impl_unlock(die, mask_irq);
	return status;
}

__nor_xip nor_status_t nor_sync_efa_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	bool mask_irq = sync_must_mask_irq(die, offset);
	uint8_t *bytes = (uint8_t *) data;
	nor_status_t status = NOR_STATUS_DONE;
	for (uint32_t position = 0; position < size && status == NOR_STATUS_DONE; position += NOR_SYNC_EFA_READ_SIZE) {
		uint32_t remaining = size - position;
		uint32_t chunk = remaining < NOR_SYNC_EFA_READ_SIZE ? remaining : NOR_SYNC_EFA_READ_SIZE;
		nor_impl_lock(die, mask_irq);
		while ((status = nor_efa_read(die, offset + position, bytes + position, chunk)) == NOR_STATUS_BUSY)
			sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		nor_impl_unlock(die, mask_irq);
	}
	return status;
}

__nor_xip nor_status_t nor_sync_otp_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	bool mask_irq = sync_must_mask_irq(die, die->otp_offset);
	nor_status_t status;
	nor_impl_lock(die, mask_irq);
	while ((status = nor_otp_read(die, offset, data, size)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	nor_impl_unlock(die, mask_irq);
	return status;
}

__nor_xip nor_status_t nor_sync_otp_get_lock(nor_die_t *die, uint32_t offset, bool *is_locked) {
	bool mask_irq = sync_must_mask_irq(die, die->otp_offset);
	nor_status_t status;
	nor_impl_lock(die, mask_irq);
	while ((status = nor_otp_get_lock(die, offset, is_locked)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	nor_impl_unlock(die, mask_irq);
	return status;
}
