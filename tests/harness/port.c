#include "port.h"

#include <cpu.h>
#include <mmu.h>
#include <pmb887x.h>
#include <stopwatch.h>
#include <wdt.h>

#include "timer.h"

#define PORT_STEP_LIMIT_MS 60000
#define PORT_RAM_BASE 0xB0000000
#define PORT_RAM_SIZE 0x1000000
#define PORT_ICACHE_ENABLE (1 << 12)

bool port_is_locked;
bool port_has_lock_error;
uint32_t port_sleeps;
uint32_t port_masked_sleeps;
uint32_t port_masked_locks;
bool port_measures_locks;
uint32_t port_longest_lock_us;
static uint32_t port_lock_start_us;
static bool port_can_sleep_masked;
static bool port_irq_was_disabled;
static port_hook_t port_sleep_hook;
static nor_block_t port_code;

void port_enable_caches(void) {
	mmu_map_identity();
	mmu_map(PORT_RAM_BASE, PORT_RAM_BASE, PORT_RAM_SIZE, MMU_WRITE_BACK);
	mmu_enable();
	uint32_t control;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r" (control));
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r" (control | PORT_ICACHE_ENABLE));
}

__nor_xip void port_keep_alive(void) {
	wdt_set_max_execution_time(PORT_STEP_LIMIT_MS);
	wdt_serve();
}

__nor_xip uint32_t nor_impl_get_time_us(void) {
	return stopwatch_get() / NS_PER_US;
}

__nor_xip void nor_impl_sleep_us(uint32_t us) {
	port_has_lock_error |= port_is_locked;
	port_sleeps++;
	port_hook_t hook = port_sleep_hook;
	if (hook != NULL) {
		port_sleep_hook = NULL;
		hook(us);
		port_sleep_hook = hook;
	}
	port_keep_alive();
	stopwatch_usleep_wd(us);
}

__nor_xip bool nor_impl_is_code(__attribute__((unused)) const nor_die_t *_die, uint32_t offset, uint32_t size) {
	return offset < port_code.offset + port_code.size && port_code.offset < offset + size;
}

__nor_xip void nor_impl_lock(__attribute__((unused)) nor_die_t *_die, bool mask_irq) {
	port_has_lock_error |= port_is_locked;
	port_is_locked = true;
	if (mask_irq) {
		port_irq_was_disabled = cpu_enable_irq(false);
		port_masked_locks++;
	}
	if (port_measures_locks)
		port_lock_start_us = nor_impl_get_time_us();
}

__nor_xip void nor_impl_unlock(__attribute__((unused)) nor_die_t *_die, bool mask_irq) {
	if (port_measures_locks && !mask_irq) {
		uint32_t locked_us = nor_impl_get_time_us() - port_lock_start_us;
		port_longest_lock_us = locked_us > port_longest_lock_us ? locked_us : port_longest_lock_us;
	}
	port_has_lock_error |= !port_is_locked;
	port_is_locked = false;
	if (mask_irq)
		cpu_enable_irq(!port_irq_was_disabled);
}

__nor_xip bool nor_impl_wait_irq(uint32_t us) {
	if (us != 0 && port_can_sleep_masked) {
		timer_sleep_masked(us);
		port_masked_sleeps++;
	}
	return timer_is_pending();
}

void port_enable_masked_sleep(void) {
	timer_init_sleep();
	port_can_sleep_masked = true;
}

void port_set_sleep_hook(port_hook_t hook) {
	port_sleep_hook = hook;
}

void port_set_code(const nor_block_t *code) {
	port_code = *code;
}
