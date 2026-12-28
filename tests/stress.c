#include <pmb887x.h>
#include <stopwatch.h>
#include <string.h>

#include "flash.h"
#include "port.h"
#include "test.h"

#define SAMPLE_SIZE				1024
#define ERASES					5
#define PROGRAMS				64
#define MAX_ERASE_PAUSE_US		3000
#define MAX_PROGRAM_SUSPENDS	8
#define LIMIT_MS				60000

static uint8_t data[SAMPLE_SIZE];
static nor_die_t *die;
static nor_block_t target;
static nor_block_t spare;
static nor_block_t scratch;
static uint32_t random_state = 0x2545F491;
static uint32_t programs;
static uint32_t suspends;
static uint32_t errors;

static uint32_t now(void) {
	return nor_impl_get_time_us(NULL);
}

static uint32_t get_random(uint32_t limit) {
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % limit;
}

static void check(bool is_correct) {
	errors += !is_correct;
}

static nor_status_t wait(nor_operation_type_t type) {
	nor_status_t status;
	do {
		test_watchdog_serve();
		status = nor_poll(die, type, now()).status;
	} while (status == NOR_STATUS_BUSY);
	return status;
}

static bool suspend(void) {
	if (nor_suspend_start(die, now()) != NOR_STATUS_DONE)
		return false;
	while (nor_suspend_poll(die, now()) == NOR_STATUS_BUSY)
		;
	suspends++;
	return true;
}

static void check_spare(void) {
	check(memcmp(flash_get_pointer(die, spare.offset), data, die->buffer_size) == 0);
}

static void suspend_program(void) {
	if (nor_get_read_access(die, spare.offset, die->buffer_size, now()) != NOR_ACCESS_NEEDS_SUSPEND || !suspend())
		return;
	check_spare();
	stopwatch_usleep(get_random(die->program_typical_us));
	nor_resume(die, NOR_OPERATION_PROGRAM, now());
}

static void program_next(void) {
	uint32_t offset = scratch.offset + programs * die->buffer_size;
	check(nor_program_start(die, offset, data, die->buffer_size) == NOR_STATUS_DONE);
	for (uint32_t i = get_random(MAX_PROGRAM_SUSPENDS); i > 0; i--) {
		stopwatch_usleep(get_random(die->program_typical_us));
		suspend_program();
	}
	check(wait(NOR_OPERATION_PROGRAM) == NOR_STATUS_DONE);
	check(memcmp(flash_get_pointer(die, offset), data, die->buffer_size) == 0);
	programs++;
}

static void interrupt_erase(void) {
	stopwatch_usleep_wd(get_random(MAX_ERASE_PAUSE_US));
	nor_access_t access = nor_get_read_access(die, spare.offset, die->buffer_size, now());
	if (access != NOR_ACCESS_NEEDS_SUSPEND || !suspend())
		return;
	check_spare();
	bool is_suspended = die->operations[NOR_OPERATION_ERASE].state == NOR_OPERATION_SUSPENDED;
	if (is_suspended && die->can_program_in_erase_suspend && programs < PROGRAMS && get_random(4) == 0)
		program_next();
	check(nor_resume(die, NOR_OPERATION_ERASE, now()) == NOR_STATUS_DONE);
}

static nor_status_t erase_with_requests(void) {
	stopwatch_t start = stopwatch_get();
	nor_status_t status;
	check(nor_erase_start(die, &target) == NOR_STATUS_DONE);
	do {
		interrupt_erase();
		status = nor_poll(die, NOR_OPERATION_ERASE, now()).status;
	} while (status == NOR_STATUS_BUSY && stopwatch_elapsed_ms(start) < LIMIT_MS);
	return status;
}

static void test_programs(const nor_sync_t *sync) {
	test_category("Suspends during programs");
	while (programs < PROGRAMS)
		program_next();
	printf("# %lu suspends\n", suspends);
	test_eq_u32("every request succeeded", 0, errors);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(sync, &scratch).status);
}

static void test_erase(const nor_sync_t *sync) {
	test_category("Suspends during an erase");
	programs = 0;
	suspends = 0;
	errors = 0;
	test_eq_u32("fill the block", NOR_STATUS_DONE,
		nor_sync_program(sync, target.offset, data, die->buffer_size).status);
	test_eq_u32("erase completes", NOR_STATUS_DONE, erase_with_requests());
	printf("# %lu suspends, %lu programs\n", suspends, programs);
	test_check("erased block is blank", flash_is_blank(die, target.offset, target.size));
	test_eq_u32("every request succeeded", 0, errors);
	bool is_written = true;
	for (uint32_t i = 0; i < programs; i++)
		is_written &= memcmp(flash_get_pointer(die, scratch.offset + i * die->buffer_size), data, die->buffer_size) == 0;
	test_check("programs are written", is_written);
	test_eq_u32("clean the programmed block", NOR_STATUS_DONE, nor_sync_erase(sync, &scratch).status);
}

int main(void) {
	test_start("NOR with requests at random times");
	test_check("flash found", flash_mount() != 0);
	die = &flash_dies[0];
	nor_sync_t sync = { .die = die };
	if (!test_check("three blank blocks found", flash_find_blank_blocks(die, 3, &target)))
		return test_finish();
	spare = (nor_block_t) { .offset = target.offset + target.size, .size = target.size };
	scratch = (nor_block_t) { .offset = target.offset + 2 * target.size, .size = target.size };
	nor_sync_set_lock(&sync, &target, false);
	nor_sync_set_lock(&sync, &spare, false);
	nor_sync_set_lock(&sync, &scratch, false);
	flash_fill(data, sizeof(data), 0x35);
	test_eq_u32("prepare the read block", NOR_STATUS_DONE,
		nor_sync_program(&sync, spare.offset, data, die->buffer_size).status);

	test_programs(&sync);
	for (uint32_t i = 0; i < ERASES; i++)
		test_erase(&sync);
	test_eq_u32("clean the read block", NOR_STATUS_DONE, nor_sync_erase(&sync, &spare).status);
	return test_finish();
}
