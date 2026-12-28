#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * A system that executes from the die it modifies puts libnor and its nor_impl_*() functions into RAM.
 * Its NOR_CONFIG_FILE defines __nor_xip for functions and __nor_xip_data for constants, each with its own section.
 */
#ifdef NOR_CONFIG_FILE
#include NOR_CONFIG_FILE
#ifndef __nor_xip
#error NOR_CONFIG_FILE does not define __nor_xip
#endif
#ifndef __nor_xip_data
#error NOR_CONFIG_FILE does not define __nor_xip_data
#endif
#else
#define __nor_xip
#define __nor_xip_data
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NOR_MAX_REGIONS			8
#define NOR_MAX_PARTITIONS		32
#define NOR_CFI_DUMP_WORDS		384
#define NOR_EFA_PROGRAM_SIZE	2
#define NOR_OTP_PROGRAM_SIZE	2
#define NOR_MAX_OTP_REGIONS		4

enum nor_status_t {
	NOR_STATUS_DONE,
	NOR_STATUS_BUSY,
	NOR_STATUS_SUSPENDED,
	NOR_STATUS_INVALID,
	NOR_STATUS_LOCKED,
	NOR_STATUS_VPP_LOW,
	NOR_STATUS_PROGRAM_FAILED,
	NOR_STATUS_ERASE_FAILED,
	NOR_STATUS_SEQUENCE_ERROR,
	NOR_STATUS_REGION_REWRITE,
	NOR_STATUS_TIMEOUT,
	NOR_STATUS_NOT_BLANK,
	NOR_STATUS_MISMATCH,
	NOR_STATUS_UNSUPPORTED,
};

enum nor_access_t {
	NOR_ACCESS_READY,
	NOR_ACCESS_NEEDS_SUSPEND,
	NOR_ACCESS_WAIT,
};

enum nor_command_set_t {
	NOR_COMMAND_SET_INTEL_EXTENDED = 0x0001,
	NOR_COMMAND_SET_AMD = 0x0002,
	NOR_COMMAND_SET_INTEL = 0x0003,
	NOR_COMMAND_SET_INTEL_M18 = 0x0200,
};

enum nor_space_t {
	NOR_SPACE_ARRAY,
	NOR_SPACE_EFA,
	NOR_SPACE_OTP,
	NOR_SPACE_OTP_LOCK,
};

enum nor_operation_type_t {
	NOR_OPERATION_PROGRAM,
	NOR_OPERATION_ERASE,
	NOR_OPERATION_COUNT,
};

enum nor_operation_state_t {
	NOR_OPERATION_IDLE,
	NOR_OPERATION_FILLING,
	NOR_OPERATION_RUNNING,
	NOR_OPERATION_SUSPENDING,
	NOR_OPERATION_SUSPENDED,
	NOR_OPERATION_FINISHED,
};

typedef enum nor_status_t nor_status_t;
typedef enum nor_access_t nor_access_t;
typedef enum nor_command_set_t nor_command_set_t;
typedef enum nor_space_t nor_space_t;
typedef enum nor_operation_type_t nor_operation_type_t;
typedef enum nor_operation_state_t nor_operation_state_t;
typedef struct nor_driver_t nor_driver_t;
typedef struct nor_region_t nor_region_t;
typedef struct nor_otp_region_t nor_otp_region_t;
typedef struct nor_block_t nor_block_t;
typedef struct nor_result_t nor_result_t;
typedef struct nor_program_t nor_program_t;
typedef struct nor_operation_t nor_operation_t;
typedef struct nor_die_t nor_die_t;

struct nor_region_t {
	uint32_t block_count;
	uint32_t block_size;
};

/* Equal segments of the OTP, each with its own lock. Without can_lock libnor refuses to lock them. */
struct nor_otp_region_t {
	uint32_t offset;
	uint32_t size;
	uint32_t segment_size;
	bool can_lock;
	uint32_t lock_offset;
	uint32_t first_lock_bit;
};

/* A block of the main array or, with is_efa, of the EFA. Offsets of both start at zero. */
struct nor_block_t {
	uint32_t offset;
	uint32_t size;
	bool is_efa;
};

struct nor_result_t {
	nor_status_t status;
	uint16_t device_status;
	uint32_t offset;
};

struct nor_program_t {
	uint32_t offset;
	uint32_t word_count;
	uint32_t filled_count;
	uint16_t first_word;
	uint16_t last_word;
	const uint8_t *data;
};

struct nor_operation_t {
	nor_operation_type_t type;
	nor_operation_state_t state;
	nor_space_t space;
	nor_block_t block;
	nor_program_t program;
	uint32_t status_offset;
	uint16_t expected;
	uint32_t typical_us;
	bool is_timed;
	bool is_blank_check;
	bool is_stuck;
	bool is_suspended_by_request;
	uint32_t run_start_us;
	uint32_t active_us;
	nor_result_t result;
};

struct nor_die_t {
	volatile uint8_t *base;
	void *context;
	const nor_driver_t *driver;

	nor_command_set_t command_set;
	uint16_t vid;
	uint16_t pid[3];

	uint32_t size;
	uint32_t region_count;
	nor_region_t regions[NOR_MAX_REGIONS];
	uint32_t partition_size;
	uint32_t partition_shift;
	uint32_t program_unit;
	uint32_t append_size;
	uint32_t buffer_size;
	uint32_t efa_size;
	uint32_t efa_block_size;
	uint32_t otp_offset;
	uint32_t otp_size;
	uint32_t otp_region_count;
	nor_otp_region_t otp_regions[NOR_MAX_OTP_REGIONS];

	bool can_lock;
	bool can_check_blank;
	bool can_suspend_erase;
	bool can_suspend_program;
	bool can_program_in_erase_suspend;
	bool can_suspend_nested_program;

	uint32_t status_delay_us;
	uint32_t word_program_typical_us;
	uint32_t program_typical_us;
	uint32_t program_timeout_us;
	uint32_t erase_typical_us;
	uint32_t erase_timeout_us;

	nor_operation_t operations[NOR_OPERATION_COUNT];
	uint16_t partition_readers[NOR_MAX_PARTITIONS];
};

/*
 * The core never waits and never locks: calls for one die must not overlap.
 * now_us is a free-running 32-bit microsecond clock read before the call. Offsets are bytes from the start of the die.
 *
 * base is an uncached mapping of the whole die, contiguous and at least 4-byte aligned. A system that also reads the die
 * through a cache invalidates the range itself after a program or an erase.
 *
 * nor_probe() clears the whole structure. context belongs to the system, which sets it after nor_probe().
 */
bool nor_probe(nor_die_t *die, volatile void *base);
void nor_reset(nor_die_t *die);
uint32_t nor_dump_cfi(const nor_die_t *die, uint16_t words[NOR_CFI_DUMP_WORDS]);

bool nor_get_block(const nor_die_t *die, uint32_t offset, nor_block_t *block);
uint32_t nor_get_program_size(const nor_die_t *die, uint32_t offset, uint32_t size);
nor_access_t nor_get_access(const nor_die_t *die, nor_operation_type_t type, uint32_t offset, uint32_t size);
nor_access_t nor_get_read_access(const nor_die_t *die, uint32_t offset, uint32_t size);

/*
 * NOR_STATUS_UNSUPPORTED means that libnor does not know the lock commands of the die. An unlock then does nothing and
 * returns NOR_STATUS_DONE.
 */
nor_status_t nor_set_lock(nor_die_t *die, const nor_block_t *block, bool is_locked);
nor_status_t nor_get_lock(const nor_die_t *die, const nor_block_t *block, bool *is_locked);

/*
 * Locking, programming, erasing and polling access only addresses inside the target block.
 *
 * One program operation covers at most nor_get_program_size() bytes. data is not used after the call and must not lie
 * in the partition that is programmed.
 *
 * With program_unit above 1 the data decides how a unit is used until the erase. Data only in even parts of append_size
 * bytes, with odd parts blank or 0xFF, may start anywhere and leaves the unit open for more of the same. Other data must
 * start at the start of the unit, and no program of this unit may follow.
 */
nor_status_t nor_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);
nor_status_t nor_erase_start(nor_die_t *die, const nor_block_t *block);

/*
 * The die checks that a block of the main array is completely erased, a block after an interrupted erase can read as
 * blank and still fail. It runs like an erase: nor_poll() returns NOR_STATUS_DONE or NOR_STATUS_NOT_BLANK.
 * It cannot be suspended and keeps the whole die busy. NOR_STATUS_UNSUPPORTED means that the die has no such command.
 */
nor_status_t nor_blank_check_start(nor_die_t *die, const nor_block_t *block);

/* The EFA is a small separate array of some dies, efa_size is 0 without it. A program covers one 16-bit word. */
bool nor_efa_get_block(const nor_die_t *die, uint32_t offset, nor_block_t *block);
nor_status_t nor_efa_read(const nor_die_t *die, uint32_t offset, void *data, uint32_t size);
nor_status_t nor_efa_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);

/*
 * The OTP cannot be erased. A program covers one 16-bit word, only clears bits, cannot be suspended and keeps the whole
 * partition at otp_offset busy. Words outside otp_regions lock the OTP, a program refuses them.
 */
nor_status_t nor_otp_read(const nor_die_t *die, uint32_t offset, void *data, uint32_t size);
nor_status_t nor_otp_program_start(nor_die_t *die, uint32_t offset, const void *data, uint32_t size);

/*
 * Locks the segment that contains offset forever, nothing can undo it. It runs like a program of the OTP, nor_poll()
 * returns its result. NOR_STATUS_LOCKED means that the segment is already locked. NOR_STATUS_UNSUPPORTED means that the
 * segment belongs to the factory or that libnor does not know its lock commands.
 * The S29WS-N datasheet allows only one program of the register with this lock, which also selects the protection mode
 * of the sectors: select the mode before the lock.
 */
nor_status_t nor_otp_lock_start(nor_die_t *die, uint32_t offset);
nor_status_t nor_otp_get_lock(const nor_die_t *die, uint32_t offset, bool *is_locked);

/*
 * Returns the result once; until then a finished operation keeps its slot.
 * NOR_STATUS_TIMEOUT means that the die is still busy after the time limit. Its partition does not return data, and
 * other calls return NOR_STATUS_TIMEOUT too. Poll again until the late result comes, or reset the hardware and call
 * nor_reset().
 */
nor_result_t nor_poll(nor_die_t *die, nor_operation_type_t type, uint32_t now_us);

/*
 * nor_suspend_start() suspends at once, unless the operation has just finished. libnor sets no minimum time between a
 * resume and the next suspend: an erase that is suspended all the time may never finish.
 * NOR_STATUS_DONE from nor_suspend_poll() means that nothing runs: the operation is suspended or has finished.
 * NOR_STATUS_TIMEOUT means that the die did not react in time, see nor_poll().
 * nor_resume() does nothing for a finished operation. An erase waits until the program inside it is done.
 */
nor_status_t nor_suspend_start(nor_die_t *die, uint32_t now_us);
nor_status_t nor_suspend_poll(nor_die_t *die, uint32_t now_us);
nor_status_t nor_resume(nor_die_t *die, nor_operation_type_t type);

#ifdef __cplusplus
}
#endif
