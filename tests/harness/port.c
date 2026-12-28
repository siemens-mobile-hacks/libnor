#include "port.h"

#include <cpu.h>
#include <pmb887x.h>
#include <stopwatch.h>

#include "timer.h"

bool port_is_locked;
bool port_has_lock_error;
uint32_t port_sleeps;
uint32_t port_masked_sleeps;
static bool port_can_sleep_masked;
static bool port_irq_was_disabled;
static port_hook_t port_sleep_hook;

__nor_xip uint32_t nor_impl_get_time_us(__attribute__((unused)) void *_context) {
	return stopwatch_get() / NS_PER_US;
}

__nor_xip void nor_impl_sleep_us(__attribute__((unused)) void *_context, uint32_t us) {
	port_has_lock_error |= port_is_locked;
	port_sleeps++;
	port_hook_t hook = port_sleep_hook;
	if (hook != NULL) {
		port_sleep_hook = NULL;
		hook(us);
		port_sleep_hook = hook;
	}
	stopwatch_usleep_wd(us);
}

__nor_xip void nor_impl_lock(__attribute__((unused)) void *_context, bool hides_code) {
	port_has_lock_error |= port_is_locked;
	port_is_locked = true;
	if (hides_code)
		port_irq_was_disabled = cpu_enable_irq(false);
}

__nor_xip void nor_impl_unlock(__attribute__((unused)) void *_context, bool hides_code) {
	port_has_lock_error |= !port_is_locked;
	port_is_locked = false;
	if (hides_code)
		cpu_enable_irq(!port_irq_was_disabled);
}

__nor_xip bool nor_impl_wait_irq(__attribute__((unused)) void *_context, uint32_t us) {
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
