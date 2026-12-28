#pragma once

#include <stdbool.h>
#include <stdint.h>

void timer_start(uint32_t period_us, void (*handler)(void));
void timer_stop(void);
bool timer_is_pending(void);
uint32_t timer_get_lateness_us(void);

void timer_init_sleep(void);
void timer_sleep_masked(uint32_t us);
