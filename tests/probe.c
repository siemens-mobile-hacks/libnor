#include <pmb887x.h>
#include <string.h>

#include "flash.h"
#include "test.h"

#define KIB 1024
#define MIB (1024 * KIB)

typedef struct expected_die_t expected_die_t;

struct expected_die_t {
	const char *name;
	uint16_t vid;
	uint16_t pid[3];
	uint32_t size;
	uint32_t partition_size;
	uint32_t buffer_size;
	uint32_t program_unit;
	uint32_t otp_size;
	uint32_t efa_size;
	uint32_t region_count;
	nor_region_t regions[3];
};

/* nor_probe() reads this RAM like a die, its commands go to words 0, 0x2AA and 0x555. */
static volatile uint16_t cfi_image[0x600] __attribute__((aligned(4)));

static const expected_die_t EXPECTED_DIES[] = {
	{
		"L18 top", 0x0089, { 0x880D }, 32 * MIB, 2 * MIB, 64, 1, 0x114, 0,
		2, { { 255, 128 * KIB }, { 4, 32 * KIB } },
	},
	{
		"L18 bottom", 0x0089, { 0x8810 }, 32 * MIB, 2 * MIB, 64, 1, 0x114, 0,
		2, { { 4, 32 * KIB }, { 255, 128 * KIB } },
	},
	{
		"LV18 data top", 0x0089, { 0x8819 }, 32 * MIB, 32 * MIB, 64, 1, 0, 0,
		2, { { 255, 128 * KIB }, { 4, 32 * KIB } },
	},
	{
		"LV18 data bottom", 0x0089, { 0x881C }, 32 * MIB, 32 * MIB, 64, 1, 0, 0,
		2, { { 4, 32 * KIB }, { 255, 128 * KIB } },
	},
	{ "K3", 0x0089, { 0x8803 }, 32 * MIB, 32 * MIB, 64, 1, 0x114, 0, 1, { { 256, 128 * KIB } } },
	{
		"W18 top", 0x0089, { 0x8862 }, 4 * MIB, 512 * KIB, 2, 1, 0x12, 0,
		2, { { 63, 64 * KIB }, { 8, 8 * KIB } },
	},
	{ "ST M18", 0x0020, { 0x8819 }, 64 * MIB, 8 * MIB, 1024, 1024, 0x114, 32 * KIB, 1, { { 256, 256 * KIB } } },
	{ "M18 512 Mbit", 0x0089, { 0x887E }, 64 * MIB, 8 * MIB, 1024, 1024, 0x114, 32 * KIB, 1, { { 256, 256 * KIB } } },
	{ "M18 1 Gbit", 0x0089, { 0x88B0 }, 128 * MIB, 16 * MIB, 1024, 1024, 0x114, 32 * KIB, 1, { { 512, 256 * KIB } } },
	{
		"S29WS256N", 0x0001, { 0x227E, 0x2230, 0x2200 }, 32 * MIB, 2 * MIB, 64, 1, 0x200, 0,
		3, { { 4, 32 * KIB }, { 254, 128 * KIB }, { 4, 32 * KIB } },
	},
};

/* The same chips with a primary table that declares fewer features. */
static const expected_die_t EXPECTED_BASIC_DIES[] = {
	{
		"L18 without partitions, suspend, locks and OTP", 0x0089, { 0x880D }, 32 * MIB, 32 * MIB, 64, 1, 0, 0,
		2, { { 255, 128 * KIB }, { 4, 32 * KIB } },
	},
	{
		"S29WS256N with a table of version 1.3", 0x0001, { 0x227E, 0x2230, 0x2200 }, 32 * MIB, 32 * MIB, 64, 1, 0, 0,
		3, { { 4, 32 * KIB }, { 254, 128 * KIB }, { 4, 32 * KIB } },
	},
};

static uint8_t read_query_byte(const nor_die_t *die, uint32_t word) {
	volatile uint16_t *flash = (volatile uint16_t *) die->base;
	flash[0x555] = 0x98;
	uint8_t value = flash[word];
	flash[0] = 0xF0;
	flash[0] = 0xFF;
	return value;
}

static bool is_basic(const nor_die_t *die) {
	uint32_t primary_table = read_query_byte(die, 0x15) | (read_query_byte(die, 0x16) << 8);
	if (die->command_set == NOR_COMMAND_SET_AMD)
		return read_query_byte(die, primary_table + 4) == '3';
	return (read_query_byte(die, primary_table + 5) & (1 << 5)) == 0;
}

static const expected_die_t *find_expected(const nor_die_t *die, const expected_die_t *dies, uint32_t count) {
	for (uint32_t i = 0; i < count; i++) {
		const expected_die_t *expected = &dies[i];
		if (expected->vid == die->vid && expected->pid[0] == die->pid[0])
			return expected;
	}
	return NULL;
}

static void set_cfi(uint32_t word, const uint8_t *bytes, uint32_t count) {
	for (uint32_t i = 0; i < count; i++)
		cfi_image[word + i] = bytes[i];
}

/* A 64 Mbit die with two banks that lists its small sectors first, whichever end they are at. */
static void test_boot_sectors(
	const char *name,
	uint8_t top_bottom,
	const uint8_t bank_sectors[2],
	const nor_region_t expected[2]
) {
	static const uint8_t QUERY[] = { 'Q', 'R', 'Y', 0x02, 0x00, 0x40, 0x00 };
	static const uint8_t TIMES[] = { 6, 9, 10, 0, 4, 4, 3, 0 };
	static const uint8_t GEOMETRY[] = { 23, 0, 0, 5, 0, 2, 7, 0, 0x20, 0x00, 126, 0, 0x00, 0x01 };
	static const uint8_t PRIMARY[] = { 'P', 'R', 'I', '1', '4', 0, 2, 0, 0, 4 };
	static nor_die_t die;

	test_category(name);
	memset((void *) cfi_image, 0, sizeof(cfi_image));
	set_cfi(0x10, QUERY, sizeof(QUERY));
	set_cfi(0x1F, TIMES, sizeof(TIMES));
	set_cfi(0x27, GEOMETRY, sizeof(GEOMETRY));
	set_cfi(0x40, PRIMARY, sizeof(PRIMARY));
	cfi_image[0x4F] = top_bottom;
	cfi_image[0x57] = 2;
	set_cfi(0x58, bank_sectors, 2);
	test_check("die is accepted", nor_probe(&die, cfi_image));
	test_eq_u32("region count", 2, die.region_count);
	test_eq_memory("regions", expected, die.regions, 2 * sizeof(expected[0]));
	test_eq_u32("partition size", 4 * MIB, die.partition_size);
	nor_block_t block = { .offset = 0, .size = expected[0].block_size };
	test_eq_u32("other lock schemes are unsupported", NOR_STATUS_UNSUPPORTED, nor_set_lock(&die, &block, true));
	test_eq_u32("unlock has nothing to do", NOR_STATUS_DONE, nor_set_lock(&die, &block, false));

	test_eq_u32("OTP program starts", NOR_STATUS_DONE, nor_otp_program_start(&die, 0x110, "\x34\x12", 2));
	test_eq_u32("status is not read at once", NOR_STATUS_BUSY, nor_poll(&die, NOR_OPERATION_PROGRAM, 0).status);
	test_eq_u32("OTP program ends", NOR_STATUS_DONE, nor_poll(&die, NOR_OPERATION_PROGRAM, die.status_delay_us).status);
	test_eq_u32("OTP word", 0x1234, cfi_image[0x110 / 2]);
	test_eq_u32("OTP exit command", 0x90, cfi_image[0x555]);
	test_eq_u32("OTP exit confirm", 0x00, cfi_image[0]);
	test_eq_u32("OTP without a lock register", NOR_STATUS_UNSUPPORTED, nor_otp_lock_start(&die, 0x110));
}

/* The persistent protection mode is already selected in the lock register at word 0x77. */
static void test_amd_otp_lock(void) {
	nor_die_t die;

	test_category("AMD OTP lock");
	cfi_image[0x0E] = 0x2230;
	cfi_image[0x49] = 8;
	cfi_image[0x77] = 0xFFFD;
	test_check("die is accepted", nor_probe(&die, cfi_image));
	test_eq_u32("open factory segment is refused", NOR_STATUS_UNSUPPORTED, nor_otp_lock_start(&die, 0));
	test_eq_u32("lock starts", NOR_STATUS_DONE, nor_otp_lock_start(&die, 0x110));
	test_eq_u32("lock register entry", 0x40, cfi_image[0x555]);
	test_eq_u32("only the lock bit changes", 0xFFFC, cfi_image[0x77]);
	test_eq_u32("status is not read at once", NOR_STATUS_BUSY, nor_poll(&die, NOR_OPERATION_PROGRAM, 0).status);
	test_eq_u32("lock ends", NOR_STATUS_DONE, nor_poll(&die, NOR_OPERATION_PROGRAM, die.status_delay_us).status);
	test_eq_u32("exit without unlock cycles", 0x40, cfi_image[0x555]);
	test_eq_u32("exit confirm", 0x00, cfi_image[0]);
}

int main(void) {
	test_start("NOR probe");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		const nor_die_t *die = &flash_dies[i];
		bool is_die_basic = is_basic(die);
		const expected_die_t *expected = is_die_basic ?
			find_expected(die, EXPECTED_BASIC_DIES, ARRAY_SIZE(EXPECTED_BASIC_DIES)) :
			find_expected(die, EXPECTED_DIES, ARRAY_SIZE(EXPECTED_DIES));
		printf("# die %lu: %04X:%04X:%04X:%04X\n", i, die->vid, die->pid[0], die->pid[1], die->pid[2]);
		if (!test_check("die is known", expected != NULL))
			continue;
		test_category(expected->name);
		test_eq_memory("device ID", expected->pid, die->pid, sizeof(die->pid));
		test_eq_u32("size", expected->size, die->size);
		test_eq_u32("partition size", expected->partition_size, die->partition_size);
		test_eq_u32("buffer size", expected->buffer_size, die->buffer_size);
		test_eq_u32("program unit", expected->program_unit, die->program_unit);
		test_eq_u32("OTP size", expected->otp_size, die->otp_size);
		test_eq_u32("append size", expected->program_unit > 1 ? 16 : 0, die->append_size);
		test_eq_u32("locks", !is_die_basic, die->can_lock);
		test_eq_u32("EFA size", expected->efa_size, die->efa_size);
		test_eq_u32("region count", expected->region_count, die->region_count);
		test_eq_memory("regions", expected->regions, die->regions, sizeof(die->regions[0]) * expected->region_count);
		test_check("the whole die is mapped", flash_is_mapped(die));
		test_eq_u32("erase suspend", !is_die_basic || die->command_set == NOR_COMMAND_SET_AMD, die->can_suspend_erase);
		test_eq_u32("program suspend", !is_die_basic, die->can_suspend_program);
		test_eq_u32("program inside a suspended erase", !is_die_basic, die->can_program_in_erase_suspend);
	}
	static const nor_region_t TOP[] = { { 127, 64 * KIB }, { 8, 8 * KIB } };
	static const nor_region_t BOTTOM[] = { { 8, 8 * KIB }, { 127, 64 * KIB } };
	test_boot_sectors("AMD with small sectors at the top", 3, (const uint8_t[]) { 64, 71 }, TOP);
	test_boot_sectors("AMD with small sectors at the bottom", 2, (const uint8_t[]) { 71, 64 }, BOTTOM);
	test_amd_otp_lock();
	return test_finish();
}
