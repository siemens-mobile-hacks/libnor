#include "nor-sync.h"

#include "nor-driver.h"

#define NOR_SYNC_READ_SIZE		1024
#define NOR_SYNC_EFA_READ_SIZE	256
#define NOR_SYNC_RETRY_US		200
#define NOR_SYNC_FIRST_DIVISOR	2
#define NOR_SYNC_NEXT_DIVISOR	16

__nor_xip static uint32_t sync_get_time(const nor_sync_t *sync) {
	return nor_impl_get_time_us(sync->context);
}

__nor_xip static void sync_sleep_unlocked(const nor_sync_t *sync, bool hides_code, uint32_t us) {
	nor_impl_unlock(sync->context, hides_code);
	nor_impl_sleep_us(sync->context, us);
	nor_impl_lock(sync->context, hides_code);
}

__nor_xip static bool sync_hides_code(const nor_sync_t *sync, uint32_t offset) {
	uint32_t partition_size = sync->die->partition_size;
	uint32_t partition = offset - offset % partition_size;
	return sync->code_size != 0 && sync->code_offset < partition + partition_size &&
		partition < sync->code_offset + sync->code_size;
}

__nor_xip static bool sync_suspend(const nor_sync_t *sync) {
	if (nor_suspend_start(sync->die, sync_get_time(sync)) != NOR_STATUS_DONE)
		return false;
	while (nor_suspend_poll(sync->die, sync_get_time(sync)) == NOR_STATUS_BUSY)
		continue;
	return true;
}

/* Called and returns with the lock held. */
__nor_xip static nor_result_t sync_wait(const nor_sync_t *sync, nor_operation_type_t type, bool hides_code) {
	nor_die_t *die = sync->die;
	const nor_operation_t *operation = &die->operations[type];
	uint32_t delay_us = operation->typical_us / NOR_SYNC_FIRST_DIVISOR;
	uint32_t next_delay_us = operation->typical_us / NOR_SYNC_NEXT_DIVISOR;
	while (true) {
		uint32_t now_us = sync_get_time(sync);
		nor_result_t result = nor_poll(die, type, now_us);
		if (result.status != NOR_STATUS_BUSY && result.status != NOR_STATUS_SUSPENDED)
			return result;

		if (!hides_code) {
			sync_sleep_unlocked(sync, hides_code, delay_us);
			delay_us = next_delay_us;
		} else if (result.status == NOR_STATUS_SUSPENDED) {
			nor_impl_unlock(sync->context, hides_code);
			nor_impl_lock(sync->context, hides_code);
			while (nor_resume(die, type, sync_get_time(sync)) == NOR_STATUS_BUSY)
				sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
		} else {
			bool can_sleep = type == NOR_OPERATION_ERASE && operation->state == NOR_OPERATION_RUNNING;
			if (nor_impl_wait_irq(sync->context, can_sleep ? next_delay_us : 0))
				nor_suspend_start(die, can_sleep ? sync_get_time(sync) : now_us);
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

__nor_xip static bool sync_try_read(const nor_sync_t *sync, uint32_t offset, uint8_t *data, uint32_t size) {
	nor_die_t *die = sync->die;
	nor_access_t access = nor_get_read_access(die, offset, size, sync_get_time(sync));
	if (access == NOR_ACCESS_WAIT)
		return false;
	bool is_program_running = die->operations[NOR_OPERATION_PROGRAM].state == NOR_OPERATION_RUNNING;
	if (access == NOR_ACCESS_NEEDS_SUSPEND && !sync_suspend(sync))
		return false;
	sync_copy_array(die, offset, data, size);
	if (access == NOR_ACCESS_NEEDS_SUSPEND)
		nor_resume(die, is_program_running ? NOR_OPERATION_PROGRAM : NOR_OPERATION_ERASE, sync_get_time(sync));
	return true;
}

__nor_xip nor_status_t nor_sync_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size) {
	if (offset > sync->die->size || size > sync->die->size - offset)
		return NOR_STATUS_INVALID;

	uint8_t *bytes = (uint8_t *) data;
	uint32_t position = 0;
	while (position < size) {
		uint32_t remaining = size - position;
		uint32_t chunk = remaining < NOR_SYNC_READ_SIZE ? remaining : NOR_SYNC_READ_SIZE;
		nor_impl_lock(sync->context, false);
		while (!sync_try_read(sync, offset + position, bytes + position, chunk))
			sync_sleep_unlocked(sync, false, NOR_SYNC_RETRY_US);
		nor_impl_unlock(sync->context, false);
		position += chunk;
	}
	return NOR_STATUS_DONE;
}

/* Called and returns with the lock held. */
__nor_xip static nor_result_t sync_try_program(
	const nor_sync_t *sync,
	nor_space_t space,
	const nor_block_t *target,
	const uint8_t *data,
	bool hides_code
) {
	nor_die_t *die = sync->die;
	nor_result_t result = { .status = NOR_STATUS_BUSY, .offset = target->offset };
	bool is_nested = die->operations[NOR_OPERATION_ERASE].state != NOR_OPERATION_IDLE;
	if (hides_code && is_nested && !die->can_suspend_nested_program)
		return result;

	nor_access_t access = NOR_ACCESS_READY;
	if (space == NOR_SPACE_ARRAY)
		access = nor_get_access(die, NOR_OPERATION_PROGRAM, target->offset, target->size, sync_get_time(sync));
	if (access == NOR_ACCESS_NEEDS_SUSPEND && !sync_suspend(sync))
		return result;

	if (space == NOR_SPACE_EFA) {
		result.status = nor_efa_program_start(die, target->offset, data, target->size);
	} else if (space == NOR_SPACE_OTP) {
		result.status = nor_otp_program_start(die, target->offset, data, target->size);
	} else if (hides_code) {
		result.status = nor_program_start_in_parts(die, target->offset, data, target->size);
	} else {
		result.status = nor_program_start(die, target->offset, data, target->size);
	}
	if (result.status == NOR_STATUS_DONE)
		result = sync_wait(sync, NOR_OPERATION_PROGRAM, hides_code);
	if (access == NOR_ACCESS_NEEDS_SUSPEND)
		nor_resume(die, NOR_OPERATION_ERASE, sync_get_time(sync));
	return result;
}

__nor_xip static nor_result_t sync_program(
	const nor_sync_t *sync,
	nor_space_t space,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = offset };
	uint32_t position = 0;
	while (position < size && result.status == NOR_STATUS_DONE) {
		nor_block_t target = { .offset = offset + position, .size = NOR_MIN_PROGRAM_SIZE };
		if (space == NOR_SPACE_ARRAY)
			target.size = nor_get_program_size(sync->die, target.offset, size - position);
		bool hides_code = sync_hides_code(sync, space == NOR_SPACE_OTP ? sync->die->otp_offset : target.offset);
		nor_impl_lock(sync->context, hides_code);
		while ((result = sync_try_program(sync, space, &target, data + position, hides_code)).status == NOR_STATUS_BUSY)
			sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
		nor_impl_unlock(sync->context, hides_code);
		position += target.size;
	}
	return result;
}

__nor_xip nor_result_t nor_sync_program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size) {
	return sync_program(sync, NOR_SPACE_ARRAY, offset, (const uint8_t *) data, size);
}

__nor_xip nor_result_t nor_sync_efa_program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size) {
	if (offset % NOR_EFA_PROGRAM_SIZE != 0 || size % NOR_EFA_PROGRAM_SIZE != 0)
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };
	return sync_program(sync, NOR_SPACE_EFA, offset, (const uint8_t *) data, size);
}

__nor_xip nor_result_t nor_sync_otp_program(const nor_sync_t *sync, uint32_t offset, const void *data, uint32_t size) {
	if (!nor_is_otp_writable(sync->die, offset, size))
		return (nor_result_t) { .status = NOR_STATUS_INVALID, .offset = offset };
	return sync_program(sync, NOR_SPACE_OTP, offset, (const uint8_t *) data, size);
}

__nor_xip nor_result_t nor_sync_erase(const nor_sync_t *sync, const nor_block_t *block) {
	nor_block_t target = *block;
	bool hides_code = sync_hides_code(sync, target.offset);
	nor_impl_lock(sync->context, hides_code);
	while (nor_erase_start(sync->die, &target) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
	nor_result_t result = sync_wait(sync, NOR_OPERATION_ERASE, hides_code);
	nor_impl_unlock(sync->context, hides_code);
	return result;
}

__nor_xip nor_status_t nor_sync_set_lock(const nor_sync_t *sync, const nor_block_t *block, bool is_locked) {
	nor_block_t target = *block;
	bool hides_code = sync->code_size != 0;
	nor_status_t status;
	nor_impl_lock(sync->context, hides_code);
	while ((status = nor_set_lock(sync->die, &target, is_locked)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
	nor_impl_unlock(sync->context, hides_code);
	return status;
}

__nor_xip nor_status_t nor_sync_get_lock(const nor_sync_t *sync, const nor_block_t *block, bool *is_locked) {
	nor_block_t target = *block;
	bool hides_code = sync->code_size != 0;
	nor_status_t status;
	nor_impl_lock(sync->context, hides_code);
	while ((status = nor_get_lock(sync->die, &target, is_locked)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
	nor_impl_unlock(sync->context, hides_code);
	return status;
}

__nor_xip nor_status_t nor_sync_efa_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size) {
	bool hides_code = sync->code_size != 0;
	uint8_t *bytes = (uint8_t *) data;
	nor_status_t status = NOR_STATUS_DONE;
	for (uint32_t position = 0; position < size && status == NOR_STATUS_DONE; position += NOR_SYNC_EFA_READ_SIZE) {
		uint32_t remaining = size - position;
		uint32_t chunk = remaining < NOR_SYNC_EFA_READ_SIZE ? remaining : NOR_SYNC_EFA_READ_SIZE;
		nor_impl_lock(sync->context, hides_code);
		while ((status = nor_efa_read(sync->die, offset + position, bytes + position, chunk)) == NOR_STATUS_BUSY)
			sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
		nor_impl_unlock(sync->context, hides_code);
	}
	return status;
}

__nor_xip nor_status_t nor_sync_otp_read(const nor_sync_t *sync, uint32_t offset, void *data, uint32_t size) {
	bool hides_code = sync->code_size != 0;
	nor_status_t status;
	nor_impl_lock(sync->context, hides_code);
	while ((status = nor_otp_read(sync->die, offset, data, size)) == NOR_STATUS_BUSY)
		sync_sleep_unlocked(sync, hides_code, NOR_SYNC_RETRY_US);
	nor_impl_unlock(sync->context, hides_code);
	return status;
}
