#pragma once

#include <stdint.h>

/* Leaves one megabyte of the flash accessible. Any other flash access ends the test with a data abort. */
void guard_enter(uintptr_t address);
void guard_leave(void);
