#include <pmb887x.h>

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

static const expected_die_t EXPECTED_DIES[] = {
	{
		"L18 top", 0x0089, { 0x880D }, 32 * MIB, 2 * MIB, 64, 1, 0x700, 0,
		2, { { 255, 128 * KIB }, { 4, 32 * KIB } },
	},
	{
		"L18 bottom", 0x0089, { 0x8810 }, 32 * MIB, 2 * MIB, 64, 1, 0x700, 0,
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
	{ "K3", 0x0089, { 0x8803 }, 32 * MIB, 32 * MIB, 64, 1, 0x700, 0, 1, { { 256, 128 * KIB } } },
	{
		"W18 top", 0x0089, { 0x8862 }, 4 * MIB, 512 * KIB, 2, 1, 0x700, 0,
		2, { { 63, 64 * KIB }, { 8, 8 * KIB } },
	},
	{ "ST M18", 0x0020, { 0x8819 }, 64 * MIB, 8 * MIB, 1024, 1024, 0x700, 32 * KIB, 1, { { 256, 256 * KIB } } },
	{ "M18 512 Mbit", 0x0089, { 0x887E }, 64 * MIB, 8 * MIB, 1024, 1024, 0x700, 32 * KIB, 1, { { 256, 256 * KIB } } },
	{ "M18 1 Gbit", 0x0089, { 0x88B0 }, 128 * MIB, 16 * MIB, 1024, 1024, 0x700, 32 * KIB, 1, { { 512, 256 * KIB } } },
	{
		"S29WS256N", 0x0001, { 0x227E, 0x2230, 0x2200 }, 32 * MIB, 2 * MIB, 64, 1, 0x200, 0,
		3, { { 4, 32 * KIB }, { 254, 128 * KIB }, { 4, 32 * KIB } },
	},
};

static const expected_die_t *find_expected(const nor_die_t *die) {
	for (uint32_t i = 0; i < ARRAY_SIZE(EXPECTED_DIES); i++) {
		const expected_die_t *expected = &EXPECTED_DIES[i];
		if (expected->vid == die->vid && expected->pid[0] == die->pid[0])
			return expected;
	}
	return NULL;
}

int main(void) {
	test_start("NOR probe");
	uint32_t count = flash_mount();
	test_check("flash found", count != 0);
	for (uint32_t i = 0; i < count; i++) {
		const nor_die_t *die = &flash_dies[i];
		const expected_die_t *expected = find_expected(die);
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
		test_eq_u32("EFA size", expected->efa_size, die->efa_size);
		test_eq_u32("region count", expected->region_count, die->region_count);
		test_eq_memory("regions", expected->regions, die->regions, sizeof(die->regions[0]) * expected->region_count);
		test_check("the whole die is mapped", flash_is_mapped(die));
		test_check("erase and program can be suspended", die->can_suspend_erase && die->can_suspend_program);
		test_check("program inside a suspended erase", die->can_program_in_erase_suspend);
	}
	return test_finish();
}
