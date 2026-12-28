#include "nor-driver.h"

#define AMD_OTP_SIZE						0x200
#define AMD_OTP_FACTORY_SIZE				0x100
#define AMD_DEVICE2_S29WS256N				0x2230
#define AMD_OTP_LOCK_CLEAR					(1 << 0)
#define AMD_INDICATOR_FACTORY_LOCKED		(1 << 7)
#define AMD_INDICATOR_CUSTOMER_LOCKED		(1 << 6)
#define AMD_STATUS_BUFFER_ABORT				(1 << 1)
#define AMD_STATUS_TIME_EXCEEDED			(1 << 5)
#define AMD_STATUS_TOGGLE					(1 << 6)
#define AMD_PROTECTION_CLEAR				(1 << 0)
#define AMD_AUTOSELECT_WORDS				16
#define AMD_CFI_DUMP_WORDS					256
#define AMD_ADVANCED_PROTECTION				0x08
#define AMD_ERASE_SUSPEND_PROGRAM			2
/* Address bits from A14 up are free in the command cycles of the S29WS-N, older chips leave more bits free. */
#define AMD_COMMAND_RANGE					0x8000
#define AMD_REGIONS_REVERSED				3
/* The datasheets ask for 4 us, a clock of whole microseconds may lose one. */
#define AMD_STATUS_DELAY_US					5

enum amd_command_t {
	AMD_EXIT_CONFIRM = 0x00,
	AMD_DYB_SET = 0x00,
	AMD_DYB_CLEAR = 0x01,
	AMD_WRITE_BUFFER_LOAD = 0x25,
	AMD_WRITE_BUFFER_CONFIRM = 0x29,
	AMD_SECTOR_ERASE = 0x30,
	AMD_RESUME = 0x30,
	AMD_LOCK_REGISTER_ENTRY = 0x40,
	AMD_UNLOCK2 = 0x55,
	AMD_ERASE_SETUP = 0x80,
	AMD_SECSI_ENTRY = 0x88,
	AMD_AUTOSELECT = 0x90,
	AMD_EXIT = 0x90,
	AMD_WORD_PROGRAM = 0xA0,
	AMD_DYB_MODIFY = 0xA0,
	AMD_LOCK_REGISTER_PROGRAM = 0xA0,
	AMD_UNLOCK1 = 0xAA,
	AMD_SUSPEND = 0xB0,
	AMD_PPB_ENTRY = 0xC0,
	AMD_DYB_ENTRY = 0xE0,
	AMD_RESET = 0xF0,
};

enum amd_autoselect_word_t {
	AMD_AUTOSELECT_MANUFACTURER = 0x00,
	AMD_AUTOSELECT_DEVICE1 = 0x01,
	AMD_AUTOSELECT_INDICATOR = 0x03,
	AMD_AUTOSELECT_DEVICE2 = 0x0E,
	AMD_AUTOSELECT_DEVICE3 = 0x0F,
};

enum amd_primary_table_t {
	AMD_PRIMARY_MINOR_VERSION = 0x04,
	AMD_PRIMARY_ERASE_SUSPEND = 0x06,
	AMD_PRIMARY_PROTECTION_SCHEME = 0x09,
	AMD_PRIMARY_TOP_BOTTOM = 0x0F,
	AMD_PRIMARY_PROGRAM_SUSPEND = 0x10,
	AMD_PRIMARY_BANK_COUNT = 0x17,
	AMD_PRIMARY_BANK_SECTORS = 0x18,
};

enum amd_address_t {
	AMD_ADDRESS_LOCK_REGISTER = 0x00,
	AMD_ADDRESS_LOCK_REGISTER_S29WS256N = 0x77 * sizeof(uint16_t),
	AMD_ADDRESS_UNLOCK2 = 0x2AA * sizeof(uint16_t),
	AMD_ADDRESS_COMMAND = 0x555 * sizeof(uint16_t),
};

typedef enum amd_command_t amd_command_t;

__nor_xip static uint32_t amd_get_command_base(uint32_t offset) {
	return offset & ~(uint32_t) (AMD_COMMAND_RANGE - 1);
}

__nor_xip static void amd_unlock(const nor_die_t *die, uint32_t base) {
	nor_write_word(die, base + AMD_ADDRESS_COMMAND, AMD_UNLOCK1);
	nor_write_word(die, base + AMD_ADDRESS_UNLOCK2, AMD_UNLOCK2);
}

__nor_xip static void amd_write_command(const nor_die_t *die, uint32_t base, amd_command_t command) {
	amd_unlock(die, base);
	nor_write_word(die, base + AMD_ADDRESS_COMMAND, command);
}

__nor_xip static void amd_exit_command_set(const nor_die_t *die, uint32_t offset) {
	nor_write_word(die, offset, AMD_EXIT);
	nor_write_word(die, offset, AMD_EXIT_CONFIRM);
}

/* A die with the small sectors at the top may list them first all the same. */
__nor_xip static void amd_reverse_regions(nor_die_t *die) {
	for (uint32_t i = 0; i < die->region_count / 2; i++) {
		nor_region_t *first = &die->regions[i];
		nor_region_t *second = &die->regions[die->region_count - 1 - i];
		nor_region_t region = *first;
		*first = *second;
		*second = region;
	}
}

__nor_xip static uint32_t amd_read_partition_size(const nor_die_t *die, uint32_t primary_table) {
	uint32_t bank_count = nor_read_query(die, primary_table + AMD_PRIMARY_BANK_COUNT, 1);
	if (bank_count < 2 || die->size % bank_count != 0)
		return die->size;

	uint32_t bank_size = die->size / bank_count;
	uint32_t offset = 0;
	for (uint32_t bank = 0; bank < bank_count; bank++) {
		uint32_t sector_count = nor_read_query(die, primary_table + AMD_PRIMARY_BANK_SECTORS + bank, 1);
		for (uint32_t i = 0; i < sector_count; i++) {
			nor_block_t sector;
			if (!nor_get_block(die, offset, &sector))
				return die->size;
			offset += sector.size;
		}
		if (offset != (bank + 1) * bank_size)
			return die->size;
	}
	return bank_size;
}

__nor_xip static void amd_read_features(nor_die_t *die, uint32_t primary_table) {
	uint32_t erase_suspend = nor_read_query(die, primary_table + AMD_PRIMARY_ERASE_SUSPEND, 1);
	uint32_t protection_scheme = nor_read_query(die, primary_table + AMD_PRIMARY_PROTECTION_SCHEME, 1);
	die->can_suspend_erase = erase_suspend != 0;
	die->can_program_in_erase_suspend = erase_suspend == AMD_ERASE_SUSPEND_PROGRAM;
	/* A program may finish before it suspends, and the status does not tell. AMD_RESUME would then start the erase. */
	die->can_suspend_nested_program = false;
	die->can_lock = protection_scheme == AMD_ADVANCED_PROTECTION;
	die->status_delay_us = AMD_STATUS_DELAY_US;

	uint32_t minor_version = nor_read_query(die, primary_table + AMD_PRIMARY_MINOR_VERSION, 1);
	if (minor_version >= '1' && nor_read_query(die, primary_table + AMD_PRIMARY_TOP_BOTTOM, 1) == AMD_REGIONS_REVERSED)
		amd_reverse_regions(die);
	if (minor_version >= '4') {
		die->can_suspend_program = nor_read_query(die, primary_table + AMD_PRIMARY_PROGRAM_SUSPEND, 1) != 0;
		die->otp_size = AMD_OTP_SIZE;
		die->otp_region_count = 2;
		die->otp_regions[0] = (nor_otp_region_t) {
			.offset = 0,
			.size = AMD_OTP_FACTORY_SIZE,
			.segment_size = AMD_OTP_FACTORY_SIZE,
		};
		die->otp_regions[1] = (nor_otp_region_t) {
			.offset = AMD_OTP_FACTORY_SIZE,
			.size = AMD_OTP_SIZE - AMD_OTP_FACTORY_SIZE,
			.segment_size = AMD_OTP_SIZE - AMD_OTP_FACTORY_SIZE,
			.can_lock = die->can_lock,
		};
		die->partition_size = amd_read_partition_size(die, primary_table);
	}
}

__nor_xip static void amd_reset(const nor_die_t *die, uint32_t offset) {
	nor_write_word(die, offset, AMD_RESET);
}

__nor_xip static void amd_space_enter(const nor_die_t *die, nor_space_t space) {
	amd_write_command(die, 0, space == NOR_SPACE_OTP_LOCK ? AMD_LOCK_REGISTER_ENTRY : AMD_SECSI_ENTRY);
}

__nor_xip static void amd_space_leave(const nor_die_t *die, nor_space_t space) {
	if (space == NOR_SPACE_OTP_LOCK) {
		amd_exit_command_set(die, 0);
	} else {
		amd_write_command(die, 0, AMD_EXIT);
		nor_write_word(die, 0, AMD_EXIT_CONFIRM);
	}
}

__nor_xip static uint32_t amd_dump_cfi(const nor_die_t *die, uint16_t *words) {
	amd_write_command(die, 0, AMD_AUTOSELECT);
	for (uint32_t i = 0; i < AMD_AUTOSELECT_WORDS; i++)
		words[i] = nor_read_word(die, i * sizeof(uint16_t));
	nor_write_word(die, 0, AMD_RESET);

	nor_write_word(die, NOR_QUERY_OFFSET, NOR_READ_QUERY);
	for (uint32_t i = AMD_AUTOSELECT_WORDS; i < AMD_CFI_DUMP_WORDS; i++)
		words[i] = nor_read_word(die, i * sizeof(uint16_t));
	nor_write_word(die, 0, AMD_RESET);
	return AMD_CFI_DUMP_WORDS;
}

__nor_xip static void amd_read_id(nor_die_t *die) {
	amd_write_command(die, 0, AMD_AUTOSELECT);
	die->vid = nor_read_word(die, AMD_AUTOSELECT_MANUFACTURER * sizeof(uint16_t));
	die->pid[0] = nor_read_word(die, AMD_AUTOSELECT_DEVICE1 * sizeof(uint16_t));
	die->pid[1] = nor_read_word(die, AMD_AUTOSELECT_DEVICE2 * sizeof(uint16_t));
	die->pid[2] = nor_read_word(die, AMD_AUTOSELECT_DEVICE3 * sizeof(uint16_t));
	nor_write_word(die, 0, AMD_RESET);
}

__nor_xip static void amd_set_lock(const nor_die_t *die, const nor_block_t *block, bool is_locked) {
	amd_write_command(die, amd_get_command_base(block->offset), AMD_DYB_ENTRY);
	nor_write_word(die, block->offset, AMD_DYB_MODIFY);
	nor_write_word(die, block->offset, is_locked ? AMD_DYB_SET : AMD_DYB_CLEAR);
	amd_exit_command_set(die, block->offset);
}

__nor_xip static bool amd_is_protected(const nor_die_t *die, uint32_t offset, amd_command_t entry) {
	amd_write_command(die, amd_get_command_base(offset), entry);
	uint16_t status = nor_read_word(die, offset);
	amd_exit_command_set(die, offset);
	return (status & AMD_PROTECTION_CLEAR) == 0;
}

__nor_xip static bool amd_is_locked(const nor_die_t *die, const nor_block_t *block) {
	return amd_is_protected(die, block->offset, AMD_DYB_ENTRY) || amd_is_protected(die, block->offset, AMD_PPB_ENTRY);
}

__nor_xip static bool amd_is_otp_locked(
	const nor_die_t *die,
	const nor_otp_region_t *region,
	__attribute__((unused)) uint32_t _offset
) {
	amd_write_command(die, 0, AMD_AUTOSELECT);
	uint16_t indicator = nor_read_word(die, AMD_AUTOSELECT_INDICATOR * sizeof(uint16_t));
	amd_reset(die, 0);
	uint16_t lock = region->offset < AMD_OTP_FACTORY_SIZE ? AMD_INDICATOR_FACTORY_LOCKED : AMD_INDICATOR_CUSTOMER_LOCKED;
	return (indicator & lock) != 0;
}

/* The other bits of the register select the protection mode of the sectors, so they keep their values. */
__nor_xip static uint32_t amd_get_otp_lock_word(
	const nor_die_t *die,
	__attribute__((unused)) const nor_otp_region_t *_region,
	__attribute__((unused)) uint32_t _offset,
	uint16_t *value
) {
	uint32_t address = die->pid[1] == AMD_DEVICE2_S29WS256N ?
		AMD_ADDRESS_LOCK_REGISTER_S29WS256N : AMD_ADDRESS_LOCK_REGISTER;
	amd_space_enter(die, NOR_SPACE_OTP_LOCK);
	*value = nor_read_word(die, address) & ~AMD_OTP_LOCK_CLEAR;
	amd_space_leave(die, NOR_SPACE_OTP_LOCK);
	return address;
}

__nor_xip static void amd_erase_start(const nor_die_t *die, const nor_block_t *block) {
	uint32_t base = amd_get_command_base(block->offset);
	amd_write_command(die, base, AMD_ERASE_SETUP);
	amd_unlock(die, base);
	nor_write_word(die, block->offset, AMD_SECTOR_ERASE);
}

__nor_xip static nor_status_t amd_program_start(const nor_die_t *die, nor_space_t space, nor_program_t *program) {
	if (space != NOR_SPACE_ARRAY)
		amd_space_enter(die, space);
	uint32_t base = amd_get_command_base(program->offset);
	program->filled_count = program->word_count;
	if (space == NOR_SPACE_OTP_LOCK) {
		nor_write_word(die, program->offset, AMD_LOCK_REGISTER_PROGRAM);
		nor_write_word(die, program->offset, program->first_word);
		return NOR_STATUS_DONE;
	}
	if (program->word_count == 1) {
		amd_write_command(die, base, AMD_WORD_PROGRAM);
		nor_write_word(die, program->offset, program->first_word);
		return NOR_STATUS_DONE;
	}

	amd_unlock(die, base);
	nor_write_word(die, program->offset, AMD_WRITE_BUFFER_LOAD);
	nor_write_word(die, program->offset, program->word_count - 1);
	for (uint32_t i = 0; i < program->word_count; i++)
		nor_write_word(die, program->offset + i * sizeof(uint16_t), nor_get_program_word(program, i));
	nor_write_word(die, program->offset, AMD_WRITE_BUFFER_CONFIRM);
	return NOR_STATUS_DONE;
}

__nor_xip static bool amd_is_toggling(const nor_die_t *die, uint32_t offset, uint16_t *status) {
	uint16_t previous = nor_read_word(die, offset);
	*status = nor_read_word(die, offset);
	return ((previous ^ *status) & AMD_STATUS_TOGGLE) != 0;
}

__nor_xip static nor_status_t amd_get_otp_failure(const nor_die_t *die, const nor_operation_t *operation) {
	amd_space_leave(die, operation->space);
	if (operation->space == NOR_SPACE_OTP_LOCK)
		return NOR_STATUS_PROGRAM_FAILED;
	uint32_t offset = operation->result.offset;
	bool is_locked = amd_is_otp_locked(die, nor_find_otp_region(die, offset), offset);
	return is_locked ? NOR_STATUS_LOCKED : NOR_STATUS_PROGRAM_FAILED;
}

__nor_xip static nor_status_t amd_get_failure(const nor_die_t *die, const nor_operation_t *operation) {
	if (operation->space != NOR_SPACE_ARRAY)
		return amd_get_otp_failure(die, operation);
	nor_block_t block = { .offset = operation->status_offset };
	if (die->can_lock && amd_is_locked(die, &block))
		return NOR_STATUS_LOCKED;
	return operation->type == NOR_OPERATION_ERASE ? NOR_STATUS_ERASE_FAILED : NOR_STATUS_PROGRAM_FAILED;
}

__nor_xip static nor_status_t amd_get_status(
	const nor_die_t *die,
	const nor_operation_t *operation,
	uint16_t *device_status
) {
	uint32_t offset = operation->status_offset;
	uint16_t status;
	bool is_toggling = amd_is_toggling(die, offset, &status);
	*device_status = status;
	if (is_toggling) {
		uint16_t errors = operation->type == NOR_OPERATION_PROGRAM ?
			AMD_STATUS_TIME_EXCEEDED | AMD_STATUS_BUFFER_ABORT : AMD_STATUS_TIME_EXCEEDED;
		if ((status & errors) == 0)
			return NOR_STATUS_BUSY;
		if (amd_is_toggling(die, offset, &status)) {
			amd_write_command(die, amd_get_command_base(offset), AMD_RESET);
			amd_reset(die, offset);
			return amd_get_failure(die, operation);
		}
	}
	if (operation->state == NOR_OPERATION_SUSPENDING)
		return NOR_STATUS_SUSPENDED;
	/* The data bits settle one by one at the end of the operation, so one wrong word is not an error yet. */
	if (nor_read_word(die, offset) != operation->expected) {
		if (amd_is_toggling(die, offset, &status))
			return NOR_STATUS_BUSY;
		if (nor_read_word(die, offset) != operation->expected)
			return amd_get_failure(die, operation);
	}
	if (operation->space != NOR_SPACE_ARRAY)
		amd_space_leave(die, operation->space);
	return NOR_STATUS_DONE;
}

__nor_xip static void amd_suspend(const nor_die_t *die, const nor_operation_t *operation) {
	nor_write_word(die, amd_get_command_base(operation->status_offset), AMD_SUSPEND);
}

__nor_xip static void amd_resume(const nor_die_t *die, const nor_operation_t *operation) {
	nor_write_word(die, amd_get_command_base(operation->status_offset), AMD_RESUME);
}

__nor_xip_data const nor_driver_t nor_amd_driver = {
	.is_suspend_ambiguous = true,
	.read_features = amd_read_features,
	.read_id = amd_read_id,
	.dump_cfi = amd_dump_cfi,
	.reset = amd_reset,
	.space_enter = amd_space_enter,
	.space_leave = amd_space_leave,
	.set_lock = amd_set_lock,
	.is_locked = amd_is_locked,
	.is_otp_locked = amd_is_otp_locked,
	.get_otp_lock_word = amd_get_otp_lock_word,
	.program_start = amd_program_start,
	.erase_start = amd_erase_start,
	.get_status = amd_get_status,
	.suspend = amd_suspend,
	.resume = amd_resume,
};
