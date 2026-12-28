#include "nor-sync.h"

#include <stddef.h>

#include "nor-driver.h"

#define NOR_SYNC_READ_SIZE		1024
#define NOR_SYNC_EFA_READ_SIZE	256
#define NOR_SYNC_RETRY_US		200
#define NOR_SYNC_FIRST_DIVISOR	2
#define NOR_SYNC_NEXT_DIVISOR	16
/* The time a die takes to suspend: typical on Intel, the limit on AMD. */
#define NOR_SYNC_SUSPEND_US		20

__nor_xip static void sync_sleep_unlocked(nor_die_t *die, bool mask_irq, uint32_t us) {
	nor_impl_unlock(die, mask_irq);
	nor_impl_sleep_us(us);
	nor_impl_lock(die, mask_irq);
}

__nor_xip static bool sync_must_mask_irq(const nor_die_t *die, uint32_t offset) {
	uint32_t partition = offset & ~(die->partition_size - 1);
	return nor_impl_is_code(die, partition, die->partition_size);
}

__nor_xip static bool sync_has_readers(const nor_die_t *die, uint32_t offset, uint32_t size) {
	for (uint32_t i = offset >> die->partition_shift; (i << die->partition_shift) < offset + size; i++) {
		if (die->partition_readers[i] != 0)
			return true;
	}
	return false;
}

__nor_xip static void sync_poll_stuck(nor_die_t *die) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		if (die->operations[i].is_stuck)
			nor_poll(die, (nor_operation_type_t) i, nor_impl_get_time_us());
	}
}

/* Called and returns with the lock held. */
__nor_xip static void sync_wait_readers(nor_die_t *die, bool mask_irq, uint32_t offset, uint32_t size) {
	while (sync_has_readers(die, offset, size))
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	sync_poll_stuck(die);
}

__nor_xip static void sync_lock(nor_die_t *die, bool mask_irq, uint32_t offset, uint32_t size) {
	nor_impl_lock(die, mask_irq);
	sync_wait_readers(die, mask_irq, offset, size);
}

__nor_xip static void sync_retry(nor_die_t *die, bool mask_irq, uint32_t offset, uint32_t size) {
	sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
	sync_wait_readers(die, mask_irq, offset, size);
}

__nor_xip static bool sync_is_nearly_done(const nor_operation_t *operation, uint32_t now_us) {
	if (operation->state != NOR_OPERATION_RUNNING)
		return false;
	uint32_t elapsed_us = operation->active_us + (operation->is_timed ? now_us - operation->run_start_us : 0);
	return elapsed_us < operation->typical_us && operation->typical_us - elapsed_us <= NOR_SYNC_SUSPEND_US;
}

/* Called and returns with the lock held. One step towards the access, between the steps others can take the lock. */
__nor_xip static void sync_wait_access(nor_die_t *die, bool mask_irq, nor_access_t access) {
	const nor_operation_t *active = nor_find_active(die);
	bool is_suspending = active != NULL && active->state == NOR_OPERATION_SUSPENDING;
	if (access != NOR_ACCESS_NEEDS_SUSPEND && !is_suspending) {
		sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
		return;
	}

	uint32_t now_us = nor_impl_get_time_us();
	if (access == NOR_ACCESS_NEEDS_SUSPEND && !sync_is_nearly_done(active, now_us)) {
		die->operations[active->type].is_suspended_by_request = true;
		nor_suspend_start(die, now_us);
	}
	nor_suspend_poll(die, now_us);
	nor_impl_unlock(die, mask_irq);
	nor_impl_lock(die, mask_irq);
}

/* Continues what sync_wait_access() has suspended, after the last reader and the last nested program. */
__nor_xip static void sync_resume_requested(nor_die_t *die) {
	for (uint32_t i = 0; i < NOR_OPERATION_COUNT; i++) {
		nor_operation_t *operation = &die->operations[i];
		if (!operation->is_suspended_by_request || operation->state != NOR_OPERATION_SUSPENDED)
			continue;
		if (sync_has_readers(die, operation->block.offset, operation->block.size))
			continue;
		if (nor_resume(die, operation->type) == NOR_STATUS_DONE)
			operation->is_suspended_by_request = false;
	}
}

/* Lets the waiting interrupts run, then continues the operation. */
__nor_xip static void sync_serve_irq(nor_die_t *die, const nor_operation_t *operation) {
	nor_impl_unlock(die, true);
	nor_impl_lock(die, true);
	sync_wait_readers(die, true, operation->block.offset, operation->block.size);
	while (nor_resume(die, operation->type) == NOR_STATUS_BUSY)
		sync_retry(die, true, operation->block.offset, operation->block.size);
}

/* Called and returns with the lock held. With masked interrupts a stuck partition hides code, so there is no return. */
__nor_xip static nor_result_t sync_wait(nor_die_t *die, nor_operation_type_t type, bool mask_irq) {
	const nor_operation_t *operation = &die->operations[type];
	uint32_t delay_us = operation->typical_us / NOR_SYNC_FIRST_DIVISOR;
	uint32_t next_delay_us = operation->typical_us / NOR_SYNC_NEXT_DIVISOR;
	while (true) {
		uint32_t now_us = nor_impl_get_time_us();
		nor_result_t result = nor_poll(die, type, now_us);
		bool is_unfinished = result.status == NOR_STATUS_BUSY || result.status == NOR_STATUS_SUSPENDED;
		if (!is_unfinished && !(mask_irq && result.status == NOR_STATUS_TIMEOUT))
			return result;

		if (mask_irq) {
			if (result.status == NOR_STATUS_SUSPENDED) {
				sync_serve_irq(die, operation);
				continue;
			}
			bool can_sleep = type == NOR_OPERATION_ERASE && operation->state == NOR_OPERATION_RUNNING;
			if (!nor_impl_wait_irq(can_sleep ? next_delay_us : 0))
				continue;
			now_us = can_sleep ? nor_impl_get_time_us() : now_us;
			if (!sync_is_nearly_done(operation, now_us))
				nor_suspend_start(die, now_us);
		} else if (result.status == NOR_STATUS_SUSPENDED) {
			sync_sleep_unlocked(die, mask_irq, NOR_SYNC_RETRY_US);
			sync_poll_stuck(die);
			sync_resume_requested(die);
		} else if (operation->state == NOR_OPERATION_FILLING) {
			nor_impl_unlock(die, mask_irq);
			nor_impl_lock(die, mask_irq);
		} else {
			sync_sleep_unlocked(die, mask_irq, delay_us);
			delay_us = next_delay_us;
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

__nor_xip static void sync_count_reader(nor_die_t *die, uint32_t offset, uint32_t size, int change) {
	for (uint32_t i = offset >> die->partition_shift; (i << die->partition_shift) < offset + size; i++)
		die->partition_readers[i] += change;
}

__nor_xip nor_status_t nor_sync_read_start(nor_die_t *die, uint32_t offset, uint32_t size) {
	if (offset > die->size || size > die->size - offset)
		return NOR_STATUS_INVALID;

	nor_status_t status = NOR_STATUS_DONE;
	nor_access_t access;
	nor_impl_lock(die, false);
	sync_poll_stuck(die);
	while ((access = nor_get_read_access(die, offset, size)) != NOR_ACCESS_READY) {
		if (nor_is_stuck(die)) {
			status = NOR_STATUS_TIMEOUT;
			break;
		}
		sync_wait_access(die, false, access);
	}
	if (status == NOR_STATUS_DONE)
		sync_count_reader(die, offset, size, 1);
	nor_impl_unlock(die, false);
	return status;
}

__nor_xip void nor_sync_read_stop(nor_die_t *die, uint32_t offset, uint32_t size) {
	nor_impl_lock(die, false);
	sync_count_reader(die, offset, size, -1);
	sync_resume_requested(die);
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
		nor_status_t status = nor_sync_read_start(die, offset + position, chunk);
		if (status != NOR_STATUS_DONE)
			return status;
		sync_copy_array(die, offset + position, bytes + position, chunk);
		nor_sync_read_stop(die, offset + position, chunk);
		position += chunk;
	}
	return NOR_STATUS_DONE;
}

__nor_xip static nor_status_t sync_start_program(
	nor_die_t *die,
	nor_space_t space,
	const nor_block_t *target,
	const uint8_t *data
) {
	switch (space) {
		case NOR_SPACE_EFA:
			return nor_efa_program_start(die, target->offset, data, target->size);
		case NOR_SPACE_OTP:
			return nor_otp_program_start(die, target->offset, data, target->size);
		case NOR_SPACE_OTP_LOCK:
			return nor_otp_lock_start(die, target->offset);
		case NOR_SPACE_ARRAY:
			break;
	}
	return nor_program_start_in_parts(die, target->offset, data, target->size);
}

__nor_xip static nor_access_t sync_get_program_access(const nor_die_t *die, const nor_block_t *target, bool mask_irq) {
	bool is_nested = die->operations[NOR_OPERATION_ERASE].state != NOR_OPERATION_IDLE;
	if (mask_irq && is_nested && !die->can_suspend_nested_program)
		return NOR_ACCESS_WAIT;
	return nor_get_access(die, NOR_OPERATION_PROGRAM, target->offset, target->size);
}

__nor_xip static nor_result_t sync_program_once(
	nor_die_t *die,
	nor_space_t space,
	const nor_block_t *target,
	const uint8_t *data
) {
	bool is_otp = space == NOR_SPACE_OTP || space == NOR_SPACE_OTP_LOCK;
	uint32_t address = is_otp ? die->otp_offset : target->offset;
	bool mask_irq = sync_must_mask_irq(die, address);
	nor_result_t result = { .status = NOR_STATUS_BUSY, .offset = target->offset };

	sync_lock(die, mask_irq, address, target->size);
	while (result.status == NOR_STATUS_BUSY) {
		nor_access_t access = NOR_ACCESS_READY;
		if (space == NOR_SPACE_ARRAY)
			access = sync_get_program_access(die, target, mask_irq);
		if (access != NOR_ACCESS_READY && !nor_is_stuck(die)) {
			sync_wait_access(die, mask_irq, access);
			sync_wait_readers(die, mask_irq, address, target->size);
			continue;
		}
		result.status = sync_start_program(die, space, target, data);
		if (result.status == NOR_STATUS_BUSY)
			sync_retry(die, mask_irq, address, target->size);
	}
	if (result.status == NOR_STATUS_DONE)
		result = sync_wait(die, NOR_OPERATION_PROGRAM, mask_irq);
	sync_resume_requested(die);
	nor_impl_unlock(die, mask_irq);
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
		result = sync_program_once(die, space, &target, data + position);
		position += target.size;
	}
	return result;
}

__nor_xip static bool sync_are_parts_blank(nor_die_t *die, uint32_t offset, uint32_t size) {
	uint32_t pair_size = 2 * die->append_size;
	uint32_t end = offset + size + pair_size - 1;
	offset -= offset % pair_size;
	end -= end % pair_size;

	if (nor_sync_read_start(die, offset, end - offset) != NOR_STATUS_DONE)
		return false;
	bool is_blank = true;
	for (uint32_t i = offset; i < end && is_blank; i += sizeof(uint32_t))
		is_blank = *(const volatile uint32_t *) (die->base + i) == 0xFFFFFFFF;
	nor_sync_read_stop(die, offset, end - offset);
	return is_blank;
}

/* Moves position to the first byte that a program changes, or to size. */
__nor_xip static nor_status_t sync_find_change(
	nor_die_t *die,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size,
	uint32_t *position
) {
	uint32_t start = *position;
	nor_status_t status = nor_sync_read_start(die, offset + start, size - start);
	if (status != NOR_STATUS_DONE)
		return status;
	while (*position < size && (die->base[offset + *position] & ~data[*position]) == 0)
		(*position)++;
	nor_sync_read_stop(die, offset + start, size - start);
	return NOR_STATUS_DONE;
}

/* On M18 a buffered program next to data in the same part can time out, single words work. */
__nor_xip static nor_result_t sync_program_changes(
	nor_die_t *die,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	nor_result_t result = { .offset = offset };
	uint32_t position = 0;
	result.status = sync_find_change(die, offset, data, size, &position);
	while (position < size && result.status == NOR_STATUS_DONE) {
		uint32_t target = offset + position;
		uint32_t available = NOR_MIN_PROGRAM_SIZE - target % NOR_MIN_PROGRAM_SIZE;
		uint32_t target_size = size - position < available ? size - position : available;
		result = sync_program(die, NOR_SPACE_ARRAY, target, data + position, target_size);
		position += target_size;
		if (result.status == NOR_STATUS_DONE && position < size)
			result.status = sync_find_change(die, offset, data, size, &position);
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
	uint32_t end = offset + size;
	while (offset < end && result.status == NOR_STATUS_DONE) {
		const nor_otp_region_t *region = nor_find_otp_region(die, offset);
		nor_block_t target = { .offset = offset, .size = NOR_OTP_PROGRAM_SIZE };
		result = sync_program_once(die, NOR_SPACE_OTP_LOCK, &target, NULL);
		if (result.status == NOR_STATUS_LOCKED)
			result.status = NOR_STATUS_DONE;
		offset += region->segment_size - (offset - region->offset) % region->segment_size;
	}
	return result;
}

__nor_xip nor_result_t nor_sync_erase(nor_die_t *die, const nor_block_t *block) {
	nor_block_t target = *block;
	bool mask_irq = sync_must_mask_irq(die, target.offset);
	nor_result_t result = { .offset = target.offset };
	sync_lock(die, mask_irq, target.offset, target.size);
	while ((result.status = nor_erase_start(die, &target)) == NOR_STATUS_BUSY)
		sync_retry(die, mask_irq, target.offset, target.size);
	if (result.status == NOR_STATUS_DONE)
		result = sync_wait(die, NOR_OPERATION_ERASE, mask_irq);
	nor_impl_unlock(die, mask_irq);
	return result;
}

__nor_xip nor_result_t nor_sync_blank_check(nor_die_t *die, const nor_block_t *block) {
	nor_block_t target = *block;
	nor_result_t result = { .offset = target.offset };
	bool mask_irq = nor_impl_is_code(die, 0, die->size);
	sync_lock(die, mask_irq, 0, die->size);
	while ((result.status = nor_blank_check_start(die, &target)) == NOR_STATUS_BUSY)
		sync_retry(die, mask_irq, 0, die->size);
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
		sync_lock(die, mask_irq, block.offset, block.size);
		while ((status = nor_set_lock(die, &block, is_locked)) == NOR_STATUS_BUSY)
			sync_retry(die, mask_irq, block.offset, block.size);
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
	sync_lock(die, mask_irq, target.offset, target.size);
	while ((status = nor_get_lock(die, &target, is_locked)) == NOR_STATUS_BUSY)
		sync_retry(die, mask_irq, target.offset, target.size);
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
		sync_lock(die, mask_irq, 0, die->efa_size);
		while ((status = nor_efa_read(die, offset + position, bytes + position, chunk)) == NOR_STATUS_BUSY)
			sync_retry(die, mask_irq, 0, die->efa_size);
		nor_impl_unlock(die, mask_irq);
	}
	return status;
}

__nor_xip nor_status_t nor_sync_otp_read(nor_die_t *die, uint32_t offset, void *data, uint32_t size) {
	bool mask_irq = sync_must_mask_irq(die, die->otp_offset);
	nor_status_t status;
	sync_lock(die, mask_irq, die->otp_offset, die->otp_size);
	while ((status = nor_otp_read(die, offset, data, size)) == NOR_STATUS_BUSY)
		sync_retry(die, mask_irq, die->otp_offset, die->otp_size);
	nor_impl_unlock(die, mask_irq);
	return status;
}

__nor_xip nor_status_t nor_sync_otp_get_lock(nor_die_t *die, uint32_t offset, bool *is_locked) {
	bool mask_irq = sync_must_mask_irq(die, die->otp_offset);
	nor_status_t status;
	sync_lock(die, mask_irq, die->otp_offset, die->otp_size);
	while ((status = nor_otp_get_lock(die, offset, is_locked)) == NOR_STATUS_BUSY)
		sync_retry(die, mask_irq, die->otp_offset, die->otp_size);
	nor_impl_unlock(die, mask_irq);
	return status;
}
