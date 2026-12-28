#include "guard.h"

#include <pmb887x.h>

#define GUARD_FIRST_SECTION		0xA00
#define GUARD_END_SECTION		0xB00
#define GUARD_RAM_SECTION		0xB00
#define GUARD_RAM_END_SECTION	0xB10
#define GUARD_SECTION_COUNT		4096
#define GUARD_SECTION_SHIFT		20
#define GUARD_SECTION_FLAGS		0xC12
#define GUARD_SECTION_CACHED	(1 << 3)
#define GUARD_DOMAIN_CLIENT		1
#define GUARD_MMU_ENABLE		(1 << 0)

static uint32_t guard_table[GUARD_SECTION_COUNT] __attribute__((aligned(16384)));

static void guard_set_mmu(bool is_enabled) {
	uint32_t control;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r" (control));
	control = is_enabled ? control | GUARD_MMU_ENABLE : control & ~GUARD_MMU_ENABLE;
	__asm__ volatile(
		"mcr p15, 0, %0, c7, c10, 4\n"
		"mcr p15, 0, %0, c8, c7, 0\n"
		"mcr p15, 0, %1, c2, c0, 0\n"
		"mcr p15, 0, %2, c3, c0, 0\n"
		"mcr p15, 0, %3, c1, c0, 0\n"
		"nop\n"
		"nop\n"
		: : "r" (0), "r" (guard_table), "r" (GUARD_DOMAIN_CLIENT), "r" (control) : "memory");
}

void guard_enter(uintptr_t address) {
	uint32_t open_section = address >> GUARD_SECTION_SHIFT;
	for (uint32_t section = 0; section < GUARD_SECTION_COUNT; section++) {
		bool is_closed = section >= GUARD_FIRST_SECTION && section < GUARD_END_SECTION && section != open_section;
		bool is_ram = section >= GUARD_RAM_SECTION && section < GUARD_RAM_END_SECTION;
		uint32_t flags = GUARD_SECTION_FLAGS | (is_ram ? GUARD_SECTION_CACHED : 0);
		guard_table[section] = is_closed ? 0 : (section << GUARD_SECTION_SHIFT) | flags;
	}
	guard_set_mmu(true);
}

void guard_leave(void) {
	guard_set_mmu(false);
}
