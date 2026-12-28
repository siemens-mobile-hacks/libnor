#include "timer.h"

#include <cpu.h>
#include <irq.h>
#include <nor.h>
#include <pmb887x.h>
#include <stopwatch.h>

#define TIMER_CALIBRATION_US	10000
#define TIMER_RELOAD_ON_OVERFLOW	6

static void (*timer_handler)(void);
static uint32_t timer_reload;
static uint32_t timer_ticks_per_ms;
static uint32_t timer_sleep_ticks_per_ms;

static void timer_irq_handler(void) {
	GPTU_SRC(GPTU0, 6) |= MOD_SRC_CLRR;
	timer_handler();
}

static uint32_t timer_enable(uint32_t base) {
	GPTU_CLC(base) = 1 << MOD_CLC_RMC_SHIFT;
	GPTU_T012RUN(base) = GPTU_T012RUN_T2ACLRR | GPTU_T012RUN_T2BCLRR;
	GPTU_T2CON(base) = 0;
	GPTU_T2(base) = 0;
	GPTU_T012RUN(base) = GPTU_T012RUN_T2ASETR;
	uint32_t start = GPTU_T2(base);
	stopwatch_usleep(TIMER_CALIBRATION_US);
	uint32_t ticks = GPTU_T2(base) - start;
	GPTU_T012RUN(base) = GPTU_T012RUN_T2ACLRR;
	return ticks / (TIMER_CALIBRATION_US / 1000);
}

void timer_start(uint32_t period_us, void (*handler)(void)) {
	timer_handler = handler;
	timer_ticks_per_ms = timer_enable(GPTU0);
	timer_reload = 0 - period_us / 100 * timer_ticks_per_ms / 10;
	GPTU_T2RCCON(GPTU0) = TIMER_RELOAD_ON_OVERFLOW << GPTU_T2RCCON_T2AMRC0_SHIFT;
	GPTU_T2RC0(GPTU0) = timer_reload;
	GPTU_T2(GPTU0) = timer_reload;
	GPTU_SRSEL(GPTU0) = GPTU_SRSEL_SSR6_OUV_T2B;
	GPTU_SRC(GPTU0, 6) = MOD_SRC_CLRR | MOD_SRC_SRE;
	irq_set_handler(VIC_GPTU0_SRC6_IRQ, timer_irq_handler);
	VIC_CON(VIC_GPTU0_SRC6_IRQ) = 1;
	cpu_enable_irq(true);
	GPTU_T012RUN(GPTU0) = GPTU_T012RUN_T2ASETR;
}

void timer_stop(void) {
	cpu_enable_irq(false);
	GPTU_T012RUN(GPTU0) = GPTU_T012RUN_T2ACLRR;
	GPTU_SRC(GPTU0, 6) = MOD_SRC_CLRR;
	VIC_CON(VIC_GPTU0_SRC6_IRQ) = 0;
	GPTU_CLC(GPTU0) = MOD_CLC_DISR;
}

__nor_xip bool timer_is_pending(void) {
	return (GPTU_SRC(GPTU0, 6) & MOD_SRC_SRR) != 0;
}

uint32_t timer_get_lateness_us(void) {
	return (GPTU_T2(GPTU0) - timer_reload) * 1000 / timer_ticks_per_ms;
}

void timer_init_sleep(void) {
	timer_sleep_ticks_per_ms = timer_enable(GPTU1);
	GPTU_SRSEL(GPTU1) = GPTU_SRSEL_SSR6_OUV_T2B;
	GPTU_SRC(GPTU1, 6) = MOD_SRC_CLRR | MOD_SRC_SRE;
	VIC_CON(VIC_GPTU1_SRC6_IRQ) = 1;
}

/* Interrupts stay masked: the request ends WFI and is cleared before anyone can take it. */
__nor_xip void timer_sleep_masked(uint32_t us) {
	GPTU_T2(GPTU1) = 0 - us * (timer_sleep_ticks_per_ms / 100) / 10;
	GPTU_T012RUN(GPTU1) = GPTU_T012RUN_T2ASETR;
	__asm__ volatile("mcr p15, 0, %0, c7, c0, 4" : : "r" (0) : "memory");
	GPTU_T012RUN(GPTU1) = GPTU_T012RUN_T2ACLRR;
	GPTU_SRC(GPTU1, 6) |= MOD_SRC_CLRR;
}
