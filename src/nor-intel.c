#include "nor-driver.h"

#define INTEL_EFA_SIZE					0x8000
#define INTEL_EFA_BLOCK_SIZE			0x2000
#define INTEL_LOCK_STATUS_OFFSET		(0x02 * sizeof(uint16_t))
#define INTEL_LOCK_STATUS_LOCKED		(1 << 0)
#define INTEL_LOCK_STATUS_EFA_LOCKED	(1 << 4)
#define INTEL_BUFFER_READY_READS		1000
#define INTEL_FILL_WORDS				32
#define INTEL_OTHER_BLOCK_DISTANCE		0x40000
#define INTEL_M18_APPEND_SIZE			16

#define INTEL_STATUS_BLOCK_LOCKED		(1 << 1)
#define INTEL_STATUS_PROGRAM_SUSPENDED	(1 << 2)
#define INTEL_STATUS_VPP_LOW			(1 << 3)
#define INTEL_STATUS_PROGRAM_ERROR		(1 << 4)
#define INTEL_STATUS_ERASE_ERROR		(1 << 5)
#define INTEL_STATUS_ERASE_SUSPENDED	(1 << 6)
#define INTEL_STATUS_READY				(1 << 7)
#define INTEL_STATUS_REGION_ERRORS		((1 << 8) | (1 << 9))

#define INTEL_FEATURE_SUSPEND_ERASE		(1 << 1)
#define INTEL_FEATURE_SUSPEND_PROGRAM	(1 << 2)
#define INTEL_FEATURE_LOCKING			(1 << 5)
#define INTEL_FEATURE_OTP				(1 << 6)
#define INTEL_FEATURE_SIMULTANEOUS		(1 << 9)
#define INTEL_FEATURE_EFA				(1 << 10)
#define INTEL_SUSPEND_COMMAND_PROGRAM	(1 << 0)

enum intel_command_t {
	INTEL_LOCK = 0x01,
	INTEL_ERASE_SETUP = 0x20,
	INTEL_EFA_ERASE_SETUP = 0x24,
	INTEL_WORD_PROGRAM = 0x40,
	INTEL_M18_WORD_PROGRAM = 0x41,
	INTEL_EFA_PROGRAM = 0x44,
	INTEL_CLEAR_STATUS = 0x50,
	INTEL_LOCK_SETUP = 0x60,
	INTEL_EFA_LOCK_SETUP = 0x64,
	INTEL_READ_STATUS = 0x70,
	INTEL_READ_ID = 0x90,
	INTEL_READ_EFA = 0x94,
	INTEL_SUSPEND = 0xB0,
	INTEL_BLANK_CHECK_SETUP = 0xBC,
	INTEL_OTP_PROGRAM = 0xC0,
	INTEL_CONFIRM = 0xD0,
	INTEL_RESUME = 0xD0,
	INTEL_BUFFERED_PROGRAM = 0xE8,
	INTEL_M18_BUFFERED_PROGRAM = 0xE9,
	INTEL_READ_ARRAY = 0xFF,
};

enum intel_primary_table_t {
	INTEL_PRIMARY_FEATURES = 0x05,
	INTEL_PRIMARY_SUSPEND_COMMANDS = 0x09,
	INTEL_PRIMARY_PROTECTION_FIELDS = 0x0E,
	INTEL_PRIMARY_FIRST_PROTECTION_BYTES = 4,
	INTEL_PRIMARY_NEXT_PROTECTION_BYTES = 10,
	INTEL_PRIMARY_PARTITION_OPERATIONS_BYTES = 3,
	INTEL_PRIMARY_ERASE_REGION_BYTES = 8,
	INTEL_PRIMARY_M18_REGION_LENGTH_BYTES = 2,
	INTEL_PRIMARY_M18_ERASE_REGION_BYTES = 14,
};

typedef enum intel_command_t intel_command_t;

__nor_xip static uint32_t intel_read_partition_size(const nor_die_t *die, uint32_t cursor) {
	bool is_m18 = die->command_set == NOR_COMMAND_SET_INTEL_M18;
	uint32_t region_count = nor_read_query(die, cursor++, 1);
	uint32_t partition_size = 0;
	uint32_t total_size = 0;
	for (uint32_t i = 0; i < region_count; i++) {
		cursor += is_m18 ? INTEL_PRIMARY_M18_REGION_LENGTH_BYTES : 0;
		uint32_t partition_count = nor_read_query(die, cursor, 2);
		cursor += 2 + INTEL_PRIMARY_PARTITION_OPERATIONS_BYTES;
		uint32_t erase_region_count = nor_read_query(die, cursor++, 1);
		uint32_t size = 0;
		for (uint32_t j = 0; j < erase_region_count; j++) {
			uint32_t block_count = nor_read_query(die, cursor, 2) + 1;
			size += block_count * nor_read_query(die, cursor + 2, 2) * 256;
			cursor += is_m18 ? INTEL_PRIMARY_M18_ERASE_REGION_BYTES : INTEL_PRIMARY_ERASE_REGION_BYTES;
		}
		if (size == 0 || (partition_size != 0 && size != partition_size))
			return die->size;
		partition_size = size;
		total_size += partition_count * size;
	}
	return total_size == die->size ? partition_size : die->size;
}

__nor_xip static uint32_t intel_get_otp_partition(const nor_die_t *die) {
	bool is_bottom = die->region_count > 1 && die->regions[0].block_size < die->regions[1].block_size;
	return is_bottom ? 0 : die->size - die->partition_size;
}

__nor_xip static void intel_add_otp_region(nor_die_t *die, const nor_otp_region_t *region) {
	if (region->size == 0 || die->otp_region_count == NOR_MAX_OTP_REGIONS)
		return;
	die->otp_regions[die->otp_region_count++] = *region;
	die->otp_size = region->offset + region->size;
}

/* The first field describes one factory and one user segment with a short lock address, the others count them. */
__nor_xip static uint32_t intel_read_otp_fields(nor_die_t *die, uint32_t cursor, uint32_t field_count) {
	uint32_t base = nor_read_query(die, cursor, 2);
	for (uint32_t i = 0; i < field_count; i++) {
		uint32_t lock = base;
		uint32_t factory_count = 1;
		uint32_t user_count = 1;
		nor_otp_region_t factory = { 0 };
		nor_otp_region_t user = { .can_lock = true };
		if (i == 0) {
			factory.segment_size = (uint32_t) 1 << nor_read_query(die, cursor + 2, 1);
			user.segment_size = (uint32_t) 1 << nor_read_query(die, cursor + 3, 1);
			cursor += INTEL_PRIMARY_FIRST_PROTECTION_BYTES;
		} else {
			lock = nor_read_query(die, cursor, 4);
			factory_count = nor_read_query(die, cursor + 4, 2);
			factory.segment_size = (uint32_t) 1 << nor_read_query(die, cursor + 6, 1);
			user_count = nor_read_query(die, cursor + 7, 2);
			user.segment_size = (uint32_t) 1 << nor_read_query(die, cursor + 9, 1);
			cursor += INTEL_PRIMARY_NEXT_PROTECTION_BYTES;
		}
		factory.lock_offset = (lock - base) * sizeof(uint16_t);
		factory.offset = factory.lock_offset + NOR_OTP_PROGRAM_SIZE;
		factory.size = factory_count * factory.segment_size;
		user.lock_offset = factory.lock_offset;
		user.first_lock_bit = factory_count;
		user.offset = factory.offset + factory.size;
		user.size = user_count * user.segment_size;
		intel_add_otp_region(die, &factory);
		intel_add_otp_region(die, &user);
	}
	die->otp_offset = base * sizeof(uint16_t);
	return cursor;
}

__nor_xip static void intel_read_features(nor_die_t *die, uint32_t primary_table) {
	uint32_t features = nor_read_query(die, primary_table + INTEL_PRIMARY_FEATURES, 4);
	uint32_t suspend_commands = nor_read_query(die, primary_table + INTEL_PRIMARY_SUSPEND_COMMANDS, 1);
	die->can_suspend_erase = (features & INTEL_FEATURE_SUSPEND_ERASE) != 0;
	die->can_suspend_program = (features & INTEL_FEATURE_SUSPEND_PROGRAM) != 0;
	die->can_program_in_erase_suspend = die->can_suspend_erase &&
		(suspend_commands & INTEL_SUSPEND_COMMAND_PROGRAM) != 0;
	die->can_suspend_nested_program = die->can_suspend_program;
	die->can_lock = (features & INTEL_FEATURE_LOCKING) != 0;
	if (die->command_set == NOR_COMMAND_SET_INTEL_M18) {
		die->program_unit = die->buffer_size;
		die->append_size = INTEL_M18_APPEND_SIZE;
		die->can_check_blank = true;
	}

	uint32_t cursor = primary_table + INTEL_PRIMARY_PROTECTION_FIELDS;
	if ((features & INTEL_FEATURE_OTP) != 0) {
		uint32_t field_count = nor_read_query(die, cursor++, 1);
		if (field_count != 0)
			cursor = intel_read_otp_fields(die, cursor, field_count);
	}
	if ((features & INTEL_FEATURE_SIMULTANEOUS) != 0) {
		cursor++;
		uint32_t synchronous_mode_count = nor_read_query(die, cursor++, 1);
		die->partition_size = intel_read_partition_size(die, cursor + synchronous_mode_count);
	}
	if (die->otp_size != 0)
		die->otp_offset += intel_get_otp_partition(die);
	if ((features & INTEL_FEATURE_EFA) != 0) {
		die->efa_size = INTEL_EFA_SIZE;
		die->efa_block_size = INTEL_EFA_BLOCK_SIZE;
	}
}

__nor_xip static void intel_reset(const nor_die_t *die, uint32_t offset) {
	nor_write_word(die, offset, INTEL_CLEAR_STATUS);
	nor_write_word(die, offset, INTEL_READ_ARRAY);
}

__nor_xip static void intel_space_enter(const nor_die_t *die, nor_space_t space) {
	if (space == NOR_SPACE_EFA) {
		nor_write_word(die, 0, INTEL_READ_EFA);
	} else {
		nor_write_word(die, die->otp_offset, INTEL_READ_ID);
	}
}

__nor_xip static void intel_space_leave(const nor_die_t *die, nor_space_t space) {
	nor_write_word(die, space == NOR_SPACE_EFA ? 0 : die->otp_offset, INTEL_READ_ARRAY);
}

__nor_xip static uint32_t intel_dump_cfi(const nor_die_t *die, uint16_t *words) {
	nor_write_word(die, 0, INTEL_READ_ID);
	for (uint32_t i = 0; i < NOR_CFI_DUMP_WORDS; i++)
		words[i] = nor_read_word(die, i * sizeof(uint16_t));
	nor_write_word(die, 0, INTEL_READ_ARRAY);
	return NOR_CFI_DUMP_WORDS;
}

__nor_xip static void intel_read_id(nor_die_t *die) {
	nor_write_word(die, 0, INTEL_READ_ID);
	die->vid = nor_read_word(die, 0);
	die->pid[0] = nor_read_word(die, sizeof(uint16_t));
	nor_write_word(die, 0, INTEL_READ_ARRAY);
}

__nor_xip static void intel_set_lock(const nor_die_t *die, const nor_block_t *block, bool is_locked) {
	nor_write_word(die, block->offset, block->is_efa ? INTEL_EFA_LOCK_SETUP : INTEL_LOCK_SETUP);
	nor_write_word(die, block->offset, is_locked ? INTEL_LOCK : INTEL_CONFIRM);
	nor_write_word(die, block->offset, INTEL_READ_ARRAY);
}

__nor_xip static bool intel_is_locked(const nor_die_t *die, const nor_block_t *block) {
	nor_write_word(die, block->offset, INTEL_READ_ID);
	uint16_t status = nor_read_word(die, block->offset + INTEL_LOCK_STATUS_OFFSET);
	nor_write_word(die, block->offset, INTEL_READ_ARRAY);
	uint16_t mask = block->is_efa ? INTEL_LOCK_STATUS_EFA_LOCKED : INTEL_LOCK_STATUS_LOCKED;
	return (status & mask) != 0;
}

__nor_xip static void intel_erase_start(const nor_die_t *die, const nor_block_t *block) {
	nor_write_word(die, block->offset, INTEL_CLEAR_STATUS);
	nor_write_word(die, block->offset, block->is_efa ? INTEL_EFA_ERASE_SETUP : INTEL_ERASE_SETUP);
	nor_write_word(die, block->offset, INTEL_CONFIRM);
}

__nor_xip static void intel_blank_check_start(const nor_die_t *die, const nor_block_t *block) {
	nor_write_word(die, block->offset, INTEL_CLEAR_STATUS);
	nor_write_word(die, block->offset, INTEL_BLANK_CHECK_SETUP);
	nor_write_word(die, block->offset, INTEL_CONFIRM);
}

__nor_xip static bool intel_wait_buffer(const nor_die_t *die, uint32_t offset) {
	for (uint32_t i = 0; i < INTEL_BUFFER_READY_READS; i++) {
		if ((nor_read_word(die, offset) & INTEL_STATUS_READY) != 0)
			return true;
	}
	return false;
}

__nor_xip static void intel_program_fill(const nor_die_t *die, nor_program_t *program) {
	uint32_t remaining = program->word_count - program->filled_count;
	uint32_t end = program->filled_count + (remaining < INTEL_FILL_WORDS ? remaining : INTEL_FILL_WORDS);
	for (uint32_t i = program->filled_count; i < end; i++)
		nor_write_word(die, program->offset + i * sizeof(uint16_t), nor_get_program_word(program, i));
	program->filled_count = end;
	if (end == program->word_count)
		nor_write_word(die, program->offset, INTEL_CONFIRM);
}

__nor_xip static uint32_t intel_get_otp_lock_mask(const nor_otp_region_t *region, uint32_t offset) {
	return (uint32_t) 1 << (region->first_lock_bit + (offset - region->offset) / region->segment_size);
}

__nor_xip static bool intel_is_otp_locked(const nor_die_t *die, const nor_otp_region_t *region, uint32_t offset) {
	intel_space_enter(die, NOR_SPACE_OTP);
	uint16_t lock = nor_read_word(die, die->otp_offset + region->lock_offset);
	intel_space_leave(die, NOR_SPACE_OTP);
	return (lock & intel_get_otp_lock_mask(region, offset)) == 0;
}

__nor_xip static uint32_t intel_get_otp_lock_word(
	const nor_die_t *die,
	const nor_otp_region_t *region,
	uint32_t offset,
	uint16_t *value
) {
	*value = ~intel_get_otp_lock_mask(region, offset);
	return die->otp_offset + region->lock_offset;
}

/* A write to another block makes the chip drop the buffer. */
__nor_xip static void intel_program_abort(const nor_die_t *die, const nor_program_t *program) {
	nor_write_word(die, program->offset ^ INTEL_OTHER_BLOCK_DISTANCE, 0xFFFF);
	intel_wait_buffer(die, program->offset);
	intel_reset(die, program->offset);
}

__nor_xip static intel_command_t intel_get_word_command(const nor_die_t *die, nor_space_t space) {
	switch (space) {
		case NOR_SPACE_EFA:
			return INTEL_EFA_PROGRAM;
		case NOR_SPACE_OTP:
		case NOR_SPACE_OTP_LOCK:
			return INTEL_OTP_PROGRAM;
		case NOR_SPACE_ARRAY:
			break;
	}
	return die->command_set == NOR_COMMAND_SET_INTEL_M18 ? INTEL_M18_WORD_PROGRAM : INTEL_WORD_PROGRAM;
}

__nor_xip static nor_status_t intel_program_start(const nor_die_t *die, nor_space_t space, nor_program_t *program) {
	program->filled_count = 0;
	nor_write_word(die, program->offset, INTEL_CLEAR_STATUS);
	if (program->word_count == 1) {
		nor_write_word(die, program->offset, intel_get_word_command(die, space));
		nor_write_word(die, program->offset, program->first_word);
		program->filled_count = 1;
		return NOR_STATUS_DONE;
	}

	bool is_m18 = die->command_set == NOR_COMMAND_SET_INTEL_M18;
	nor_write_word(die, program->offset, INTEL_READ_STATUS);
	nor_write_word(die, program->offset, is_m18 ? INTEL_M18_BUFFERED_PROGRAM : INTEL_BUFFERED_PROGRAM);
	if (!intel_wait_buffer(die, program->offset)) {
		intel_reset(die, program->offset);
		return NOR_STATUS_TIMEOUT;
	}
	nor_write_word(die, program->offset, program->word_count - 1);
	intel_program_fill(die, program);
	return NOR_STATUS_DONE;
}

__nor_xip static nor_status_t intel_decode_status(uint16_t status) {
	if ((status & INTEL_STATUS_BLOCK_LOCKED) != 0)
		return NOR_STATUS_LOCKED;
	if ((status & INTEL_STATUS_VPP_LOW) != 0)
		return NOR_STATUS_VPP_LOW;
	if ((status & INTEL_STATUS_REGION_ERRORS) != 0)
		return NOR_STATUS_REGION_REWRITE;
	switch (status & (INTEL_STATUS_PROGRAM_ERROR | INTEL_STATUS_ERASE_ERROR)) {
		case INTEL_STATUS_PROGRAM_ERROR | INTEL_STATUS_ERASE_ERROR:
			return NOR_STATUS_SEQUENCE_ERROR;
		case INTEL_STATUS_PROGRAM_ERROR:
			return NOR_STATUS_PROGRAM_FAILED;
		case INTEL_STATUS_ERASE_ERROR:
			return NOR_STATUS_ERASE_FAILED;
	}
	return NOR_STATUS_DONE;
}

__nor_xip static nor_status_t intel_get_status(
	const nor_die_t *die,
	const nor_operation_t *operation,
	uint16_t *device_status
) {
	uint16_t status = nor_read_word(die, operation->status_offset);
	*device_status = status;
	if ((status & INTEL_STATUS_READY) == 0)
		return NOR_STATUS_BUSY;

	uint16_t suspended = operation->type == NOR_OPERATION_ERASE ?
		INTEL_STATUS_ERASE_SUSPENDED : INTEL_STATUS_PROGRAM_SUSPENDED;
	if (operation->state == NOR_OPERATION_SUSPENDING && (status & suspended) != 0) {
		nor_write_word(die, operation->status_offset, INTEL_READ_ARRAY);
		return NOR_STATUS_SUSPENDED;
	}
	intel_reset(die, operation->status_offset);
	nor_status_t result = intel_decode_status(status);
	return operation->is_blank_check && result == NOR_STATUS_ERASE_FAILED ? NOR_STATUS_NOT_BLANK : result;
}

__nor_xip static void intel_suspend(const nor_die_t *die, const nor_operation_t *operation) {
	nor_write_word(die, operation->status_offset, INTEL_SUSPEND);
	nor_write_word(die, operation->status_offset, INTEL_READ_STATUS);
}

__nor_xip static void intel_resume(const nor_die_t *die, const nor_operation_t *operation) {
	nor_write_word(die, operation->status_offset, INTEL_CLEAR_STATUS);
	nor_write_word(die, operation->status_offset, INTEL_RESUME);
	nor_write_word(die, operation->status_offset, INTEL_READ_STATUS);
}

__nor_xip_data const nor_driver_t nor_intel_driver = {
	.read_features = intel_read_features,
	.read_id = intel_read_id,
	.dump_cfi = intel_dump_cfi,
	.reset = intel_reset,
	.space_enter = intel_space_enter,
	.space_leave = intel_space_leave,
	.set_lock = intel_set_lock,
	.is_locked = intel_is_locked,
	.is_otp_locked = intel_is_otp_locked,
	.get_otp_lock_word = intel_get_otp_lock_word,
	.program_start = intel_program_start,
	.program_fill = intel_program_fill,
	.program_abort = intel_program_abort,
	.erase_start = intel_erase_start,
	.blank_check_start = intel_blank_check_start,
	.get_status = intel_get_status,
	.suspend = intel_suspend,
	.resume = intel_resume,
};
