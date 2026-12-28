#pragma once

#include <nor-sync.h>

typedef void (*port_hook_t)(uint32_t sleep_us);

extern bool port_is_locked;
extern bool port_has_lock_error;
extern uint32_t port_sleeps;
extern uint32_t port_masked_sleeps;
extern uint32_t port_masked_locks;
extern bool port_measures_locks;
extern uint32_t port_longest_lock_us;

/* Runs the test from cached RAM, as a system does. Without it the CPU is slower than the flash. */
void port_enable_caches(void);
/* Serves the watchdog and gives the current step a minute. The next printed line sets the short limit again. */
void port_keep_alive(void);
void port_set_sleep_hook(port_hook_t hook);
void port_enable_masked_sleep(void);
void port_set_code(const nor_block_t *code);
