/* Repeated power-off of the RTSS-HP, running from MRAM, with LPTIMER0 as the
 * only wake source. Counts how often the core is restarted without a timer
 * interrupt. See README.md and hp_config.h. */
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "RTE_Components.h"
#include CMSIS_device_header

#include "Driver_USART.h"

#include "app_mem_regions.h"
#include "clock_runtime.h"
#include "hp_config.h"
#include "lptimer.h"
#include "pm.h"
#include "retarget_config.h"
#include "retarget_init.h"
#include "retarget_stdout.h"
#include "se_services_port.h"
#include "sys_ctrl_lptimer.h"
#include "sys_utils.h"

#if !defined(RTSS_HP)
#error "This test is for the RTSS-HP"
#endif

#define TICK_HZ     32768U
#define WAKE_PERIOD (TICK_HZ / HP_WAKE_HZ)
#define WAKE_CH     0U /* periodic wake source */
#define TIME_CH     1U /* free-running time base */

/* Do not request power-off when the next tick is closer than this. */
#define TICK_GUARD (TICK_HZ / 1000U)

#define HISTORY 8U

static const char build_id[] = __DATE__ " " __TIME__;

#define CONSOLE_USART_(n) Driver_USART##n
#define CONSOLE_USART(n)  CONSOLE_USART_(n)
extern ARM_DRIVER_USART CONSOLE_USART(PRINTF_UART_CONSOLE);

typedef struct {
    uint32_t min;
    uint32_t max;
} span_t;

typedef struct {
    uint32_t reset_status;
    uint32_t pending[2];  /* NVIC pending bits 0-63 at main() */
    uint32_t off_ticks;   /* off request to main() */
} restart_t;

typedef struct {
    char      build[24];
    uint32_t  running;       /* the test has started and not finished */
    uint32_t  timer_wakes;   /* restarted with LPTIMER0 pending */
    uint32_t  no_wake_irq;   /* restarted without LPTIMER0 pending */
    uint32_t  off_returned;  /* power-off request returned */
    uint32_t  off_time;      /* time base at the last off request */
    span_t    off_timer;     /* off request to main(), timer wakes */
    span_t    off_no_irq;    /* off request to main(), other restarts */
    span_t    to_main;       /* timer tick to main() */
    span_t    to_se_ready;   /* main() to profiles accepted by the SE */
    span_t    awake;         /* main() to off request */
    uint32_t  profile_kept;  /* off profile still set after a restart */
    uint32_t  profile_lost;  /* off profile changed after a restart */
    uint32_t  restarts;      /* entries used in history[], may exceed it */
    restart_t history[HISTORY];
    char      se_revision[84];
} hp_log_t;

/* HP TCM is not retained. The log is therefore kept in the MRAM user region,
 * which stays on in the off profile anyway, so that no other memory has to be
 * retained and no other subsystem is accessed. */
#define LOG_ADDRESS APP_MRAM_USER_BASE
#define LOG_DWORDS  (((sizeof(hp_log_t) + 15U) / 16U) * 2U)

static union {
    hp_log_t l;
    uint64_t raw[LOG_DWORDS];
} log_ram __attribute__((aligned(16)));

#define hp_log (log_ram.l)

/* The region is mapped as Device memory: aligned accesses only. */
static void log_load(void)
{
    const volatile uint64_t *mram = (const volatile uint64_t *) LOG_ADDRESS;

    for (uint32_t i = 0; i < LOG_DWORDS; i++) {
        log_ram.raw[i] = mram[i];
    }
}

static bool log_store(void)
{
    volatile uint64_t *mram = (volatile uint64_t *) LOG_ADDRESS;
    bool               same = true;

    /* MRAM is written in units of 128 bits */
    for (uint32_t i = 0; i < LOG_DWORDS; i += 2U) {
        mram[i]      = log_ram.raw[i];
        mram[i + 1U] = log_ram.raw[i + 1U];
    }
    __DSB();
    for (uint32_t i = 0; i < LOG_DWORDS; i++) {
        same = same && (mram[i] == log_ram.raw[i]);
    }
    return same;
}

static void span_add(span_t *s, uint32_t ticks)
{
    if (ticks > s->max) {
        s->max = ticks;
    }
    if (s->min == 0U || ticks < s->min) {
        s->min = ticks;
    }
}

static uint32_t to_us(uint32_t ticks)
{
    return (uint32_t) (((uint64_t) ticks * 1000000U) / TICK_HZ);
}

/* ---------------------------------------------------------------- timers -- */

/* One read takes about six 32 kHz ticks, because it waits for the timer's own
 * clock. Two reads in a row therefore never match, so do not compare them. */
static uint32_t timer_read(uint8_t channel)
{
    return lptimer_get_count(LPTIMER, channel);
}

static uint32_t time_now(void)
{
    return 0U - timer_read(TIME_CH); /* the counter counts down */
}

static void timer_start(uint8_t channel, uint32_t load)
{
    lptimer_disable_counter(LPTIMER, channel);
    select_lptimer_clk(LPTIMER_CLK_SOURCE_32K, channel);
    lptimer_set_mode_userdefined(LPTIMER, channel);
    lptimer_mask_interrupt(LPTIMER, channel);
    lptimer_load_count(LPTIMER, channel, &load);
    lptimer_clear_interrupt(LPTIMER, channel);
    if (channel == WAKE_CH) {
        lptimer_unmask_interrupt(LPTIMER, channel);
    }
    lptimer_enable_counter(LPTIMER, channel);
}

static void wake_irq_clear(void)
{
    lptimer_clear_interrupt(LPTIMER, WAKE_CH);
    __DSB();
    NVIC_ClearPendingIRQ(LPTIMER0_IRQ_IRQn);
}

/* ---------------------------------------------------------------- output -- */

/* (Re)opens the console with the present clocks. The driver ignores a second
 * power-up, so it is powered off first to get a new baud rate divisor. */
static void console_open(void)
{
    uint32_t err;

    /* Best effort: the clocks may have been changed or switched off. */
    (void) SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_HFOSC, true, &err);
    (void) system_update_clock_values();
    (void) CONSOLE_USART(PRINTF_UART_CONSOLE).PowerControl(ARM_POWER_OFF);
    if (stdout_init() != 0) {
        while (1) {
            __NOP();
        }
    }
}

static void console_close(void)
{
    uint32_t err;

    sys_busy_loop_us(10000); /* let the UART drain */
    (void) CONSOLE_USART(PRINTF_UART_CONSOLE).PowerControl(ARM_POWER_OFF);
    (void) SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_HFOSC, false, &err);
}

/* Stay awake on a setup error so that the board remains reachable. */
static void __attribute__((noreturn)) fatal(const char *what, uint32_t code)
{
    console_open();
    printf("\r\nFATAL: %s (0x%" PRIx32 "). Staying awake.\r\n", what, code);
    while (1) {
        __NOP();
    }
}

static void print_span(const char *name, const span_t *s)
{
    printf("  %-34s %8" PRIu32 " / %8" PRIu32 " us\r\n", name, to_us(s->min), to_us(s->max));
}

static void report(void)
{
    const hp_log_t *l     = &hp_log;
    uint32_t        shown = l->restarts < HISTORY ? l->restarts : HISTORY;

    printf("  timer wakes %" PRIu32 ", restarts without timer irq %" PRIu32
           ", off requests returned %" PRIu32 "\r\n",
           l->timer_wakes, l->no_wake_irq, l->off_returned);
    printf("  off profile after restart: kept %" PRIu32 ", changed %" PRIu32 "\r\n",
           l->profile_kept, l->profile_lost);
    printf("  min / max:\r\n");
    print_span("off request to main, timer", &l->off_timer);
    print_span("off request to main, no timer irq", &l->off_no_irq);
    print_span("timer tick to main", &l->to_main);
    print_span("main to SE ready", &l->to_se_ready);
    print_span("main to off request", &l->awake);
    printf("  first restarts (reset status, pending irqs 63-32 31-0, us since off request):\r\n");
    for (uint32_t i = 0; i < shown; i++) {
        const restart_t *r = &l->history[i];
        printf("   %" PRIu32 ": 0x%" PRIx32 "  %08" PRIx32 " %08" PRIx32 "  %" PRIu32 "\r\n", i + 1U,
               r->reset_status, r->pending[1], r->pending[0], to_us(r->off_ticks));
    }
}

/* -------------------------------------------------------------- SE setup -- */

static void se_check(const char *what, uint32_t ret, uint32_t service_error)
{
    if (ret != SERVICES_REQ_SUCCESS || service_error != 0U) {
        fatal(what, ret ? ret : service_error);
    }
}

/* Reads "v1.113.0" out of the SE banner; returns the minor number, or -1. */
static int se_minor_version(const char *banner)
{
    unsigned int major, minor;

    for (const char *p = strchr(banner, 'v'); p != NULL; p = strchr(p + 1, 'v')) {
        if (sscanf(p, "v%u.%u", &major, &minor) == 2) {
            return major == 1U ? (int) minor : -1;
        }
    }
    return -1;
}

static void profiles_apply(bool after_restart)
{
    off_profile_t before;
    run_profile_t runp = {0};
    off_profile_t offp = {0};
    uint32_t      err  = 0;
    uint32_t      ret;

    ret = SERVICES_get_run_cfg(se_services_s_handle, &runp, &err);
    se_check("get_run_cfg", ret, err);

    runp.power_domains   = PD_SYST_MASK | PD_SSE700_AON_MASK;
    runp.memory_blocks   = SRAM2_MASK | SRAM3_MASK | MRAM_MASK;
    runp.ip_clock_gating = 0;
    runp.phy_pwr_gating  = 0;
    ret = SERVICES_set_run_cfg(se_services_s_handle, &runp, &err);
    se_check("set_run_cfg", ret, err);

    ret = SERVICES_get_off_cfg(se_services_s_handle, &offp, &err);
    se_check("get_off_cfg", ret, err);
    before = offp;

    offp.power_domains = (HP_MODE == HP_MODE_STANDBY) ? PD_SSE700_AON_MASK : PD_VBAT_AON_MASK;
    offp.aon_clk_src   = CLK_SRC_LFXO;
    offp.stby_clk_src  = CLK_SRC_HFXO;
    /* The program runs from MRAM: never leave MRAM_MASK out. */
    offp.memory_blocks = MRAM_MASK;
#if HP_RETAIN_SERAM
    offp.memory_blocks |= SERAM_MASK;
#endif
    offp.ip_clock_gating = 0;
    offp.phy_pwr_gating  = 0;
    offp.ewic_cfg        = EWIC_VBAT_TIMER;
    offp.wakeup_events   = WE_LPTIMER0;
    offp.vtor_address    = SCB->VTOR;
    if (after_restart) {
        if (memcmp(&before, &offp, sizeof(offp)) == 0) {
            hp_log.profile_kept++;
        } else {
            hp_log.profile_lost++;
        }
    }
    ret = SERVICES_set_off_cfg(se_services_s_handle, &offp, &err);
    se_check("set_off_cfg", ret, err);
}

/* ----------------------------------------------------------------- start -- */

static void delay_ms(uint32_t ms)
{
    while (ms-- > 0U) {
        sys_busy_loop_us(1000);
    }
}

static void cold_start(uint32_t reset_status, bool interrupted)
{
    uint32_t err = 0;
    uint32_t ret;
    int      minor;

    delay_ms(HP_COLD_START_DELAY_MS);

    se_services_port_init();
    console_open();
    printf("\r\nlp_stop_hp: %s, %u Hz, SERAM %sretained, %u ms before off\r\n",
           HP_MODE == HP_MODE_STANDBY ? "STANDBY" : "STOP", (unsigned) HP_WAKE_HZ,
           HP_RETAIN_SERAM ? "" : "not ", (unsigned) HP_OFF_DELAY_MS);
    printf("reset status 0x%" PRIx32 ", VTOR 0x%" PRIx32 "\r\n", reset_status, (uint32_t) SCB->VTOR);
    if (interrupted) {
        /* A reset, or a wake from STOP that shows neither an interrupt nor a
         * clear reset status. */
        printf("The previous run did not finish:\r\n");
        report();
    }

    memset(&log_ram, 0, sizeof(log_ram));
    ret = SERVICES_get_se_revision(se_services_s_handle, (uint8_t *) hp_log.se_revision, &err);
    se_check("get_se_revision", ret, err);
    printf("SE: %s\r\n", hp_log.se_revision);

    /* With older firmware the memory masks would select other memories. */
    minor = se_minor_version(hp_log.se_revision);
    if (minor < HP_MIN_SE_MINOR) {
        fatal("SE firmware too old or not recognised", (uint32_t) minor);
    }
    printf("Running until %u timer wakes or %u faults; no output until then.\r\n",
           (unsigned) HP_TIMER_WAKES, (unsigned) HP_MAX_FAULTS);
    console_close();

    strncpy(hp_log.build, build_id, sizeof(hp_log.build) - 1U);
    hp_log.running = 1U;
    timer_start(TIME_CH, 0xFFFFFFFFU);
    timer_start(WAKE_CH, WAKE_PERIOD - 1U);
}

static void __attribute__((noreturn)) finish(void)
{
    hp_log.running = 0U;
    (void) log_store();
    console_open();
    printf("\r\nTest finished:\r\n");
    report();
    printf("END. Staying awake.\r\n");
    while (1) {
        __NOP();
    }
}

static void restarted(uint32_t reset_status, bool timer_wake, uint32_t now)
{
    uint32_t off_ticks = now - hp_log.off_time;

    if (hp_log.restarts < HISTORY) {
        restart_t *r    = &hp_log.history[hp_log.restarts];
        r->reset_status = reset_status;
        r->pending[0]   = NVIC->ISPR[0];
        r->pending[1]   = NVIC->ISPR[1];
        r->off_ticks    = off_ticks;
    }
    hp_log.restarts++;

    if (timer_wake) {
        hp_log.timer_wakes++;
        span_add(&hp_log.off_timer, off_ticks);
        span_add(&hp_log.to_main, (WAKE_PERIOD - 1U) - timer_read(WAKE_CH));
    } else {
        hp_log.no_wake_irq++;
        span_add(&hp_log.off_no_irq, off_ticks);
    }
}

int main(void)
{
    uint32_t reset_status = pm_get_subsystem_reset_status();
    bool     timer_wake   = NVIC_GetPendingIRQ(LPTIMER0_IRQ_IRQn) != 0U;
    bool     running;

    log_load();
    running = strncmp(hp_log.build, build_id, sizeof(hp_log.build)) == 0 && hp_log.running == 1U;

    if (running && (reset_status == 0U || timer_wake)) {
        uint32_t now = time_now();
        restarted(reset_status, timer_wake, now);
        if (hp_log.timer_wakes >= HP_TIMER_WAKES || hp_log.no_wake_irq >= HP_MAX_FAULTS) {
            se_services_port_init();
            /* Needed before the console is used: after a STANDBY wake the core
             * stops at the first UART access if the run profile is not set. */
            profiles_apply(true);
            finish();
        }
        se_services_port_init(); /* waits until the SE answers */
        profiles_apply(true);
        span_add(&hp_log.to_se_ready, time_now() - now);
        delay_ms(HP_OFF_DELAY_MS);
        span_add(&hp_log.awake, time_now() - now);
    } else {
        cold_start(reset_status, running);
        profiles_apply(false);
    }

    while (1) {
        /* A tick that arrives while awake is dropped; sleep until the next. */
        while (timer_read(WAKE_CH) < TICK_GUARD) {
        }
        hp_log.off_time = time_now();
        if (!log_store()) {
            fatal("MRAM log write", LOG_ADDRESS);
        }

        __disable_irq();
        wake_irq_clear();
        NVIC_EnableIRQ(LPTIMER0_IRQ_IRQn);

        pm_core_enter_deep_sleep_request_subsys_off();

        /* Only reached if the core was not powered off. The interrupt is
         * disabled again because the driver's handler has no callback here. */
        NVIC_DisableIRQ(LPTIMER0_IRQ_IRQn);
        __enable_irq();
        hp_log.off_returned++;
        if (hp_log.off_returned >= HP_MAX_FAULTS / 10U) {
            finish();
        }
    }
}
