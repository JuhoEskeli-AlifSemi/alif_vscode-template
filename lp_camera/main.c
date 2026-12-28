/* Periodic camera capture with the SoC in STOP or STANDBY between wakes.
 * RTSS-HE, running from retained TCM. See README.md and lp_config.h. */
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "RTE_Components.h"
#include CMSIS_device_header

#include "Driver_USART.h"

#include "camera.h"
#include "clock_runtime.h"
#include "lp_config.h"
#include "lptimer.h"
#include "pm.h"
#include "retarget_config.h"
#include "retarget_init.h"
#include "retarget_stdout.h"
#include "se_services_port.h"
#include "sys_ctrl_lptimer.h"
#include "sys_utils.h"

#if !defined(RTSS_HE)
#error "This test relies on HE TCM retention"
#endif

#define TICK_HZ     32768U
#define WAKE_PERIOD (TICK_HZ / LP_WAKE_HZ)
#define WAKE_CH     0U /* periodic wake source */
#define TIME_CH     1U /* free-running time base */

/* Do not request power-off when the next tick is closer than this. */
#define TICK_GUARD (TICK_HZ / 1000U)

#define TCM_BLOCKS (SRAM4_1_MASK | SRAM4_2_MASK | SRAM5_1_MASK | SRAM5_2_MASK)

/* Marks the retained log as valid, and as written by this build. */
static const char build_id[] = __DATE__ " " __TIME__;

#define CONSOLE_USART_(n) Driver_USART##n
#define CONSOLE_USART(n)  CONSOLE_USART_(n)
extern ARM_DRIVER_USART CONSOLE_USART(PRINTF_UART_CONSOLE);

typedef struct {
    uint32_t last;
    uint32_t max;
} span_t;

#define SLOW_WAKES 8U

typedef struct {
    uint32_t wake;
    uint32_t init_ticks;     /* until the SE answered the first request */
    uint32_t profile_ticks;  /* reading and setting the profiles */
} slow_wake_t;

/* Kept in retained DTCM. The .noinit section is not cleared by startup. */
typedef struct {
    char         build[sizeof(build_id)];
    uint32_t     wakes;            /* passes through the wake loop */
    uint32_t     reboots;          /* the core was powered off and restarted */
    uint32_t     no_wake_irq;      /* restarted without LPTIMER0 pending */
    uint32_t     unclear_resets;   /* no wake interrupt, but a reset is flagged */
    uint32_t     off_returned;     /* power-off request returned */
    uint32_t     missed_ticks;     /* timer ticks that passed while awake */
    uint32_t     last_reset;       /* reset status at the last restart */
    uint32_t     off_time;         /* time base at the last off request */
    span_t       off_span;         /* off request to main(), or to its return */
    span_t       to_main;          /* timer tick to main() */
    span_t       to_se_ready;      /* timer tick to profiles accepted by the SE */
    span_t       awake;            /* main() to off request */
    uint32_t     profile_kept;     /* off profile still set after a restart */
    uint32_t     profile_lost;     /* off profile changed after a restart */
    uint32_t     slow_wakes;       /* entries used in slow[], may exceed it */
    slow_wake_t  slow[SLOW_WAKES];
    uint32_t     captures;
    uint32_t     capture_failures;
    cam_result_t capture;          /* last capture */
    char         se_revision[81];
} lp_log_t;

static lp_log_t lp_log __attribute__((section(".noinit.lp_log")));

static run_profile_t idle_profile;

static void span_add(span_t *s, uint32_t ticks)
{
    s->last = ticks;
    if (ticks > s->max) {
        s->max = ticks;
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

uint32_t lp_now(void)
{
    return 0U - timer_read(TIME_CH); /* the counter counts down */
}

static uint32_t since_tick(void)
{
    return (WAKE_PERIOD - 1U) - timer_read(WAKE_CH);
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
    (void) CONSOLE_USART(PRINTF_UART_CONSOLE).PowerControl(ARM_POWER_OFF);
    if (stdout_init() != 0) {
        while (1) {
            __NOP();
        }
    }
}

/* Stay awake on a setup error so that the board remains reachable. */
static void __attribute__((noreturn)) fatal(const char *what, uint32_t code)
{
    uint32_t err;

    /* Best effort: the clocks may have been changed or switched off. */
    (void) SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_HFOSC, true, &err);
    (void) system_update_clock_values();
    console_open();
    printf("\r\nFATAL: %s (0x%" PRIx32 "). Staying awake.\r\n", what, code);
    while (1) {
        __NOP();
    }
}

static void report(void)
{
    const lp_log_t *l = &lp_log;

    printf("\r\n[%" PRIu32 " wakes] restarts %" PRIu32 ", without timer irq %" PRIu32
           ", unclear resets %" PRIu32 ", off returned %" PRIu32 ", missed ticks %" PRIu32 ", reset status 0x%" PRIx32 "\r\n",
           l->wakes, l->reboots, l->no_wake_irq, l->unclear_resets,
           l->off_returned, l->missed_ticks, l->last_reset);
    printf("  us last/max: tick->main %" PRIu32 "/%" PRIu32 ", tick->SE ready %" PRIu32 "/%" PRIu32
           ", awake %" PRIu32 "/%" PRIu32 ", off %" PRIu32 "/%" PRIu32 "\r\n",
           to_us(l->to_main.last), to_us(l->to_main.max),
           to_us(l->to_se_ready.last), to_us(l->to_se_ready.max),
           to_us(l->awake.last), to_us(l->awake.max),
           to_us(l->off_span.last), to_us(l->off_span.max));
    printf("  off profile after restart: kept %" PRIu32 ", changed %" PRIu32
           "; SE slower than %u ms: %" PRIu32 " wakes\r\n",
           l->profile_kept, l->profile_lost, (unsigned) LP_SLOW_SE_MS, l->slow_wakes);
    for (uint32_t i = 0; i < l->slow_wakes && i < SLOW_WAKES; i++) {
        printf("    wake %" PRIu32 ": SE start %" PRIu32 " us, profiles %" PRIu32 " us\r\n",
               l->slow[i].wake, to_us(l->slow[i].init_ticks), to_us(l->slow[i].profile_ticks));
    }
    printf("  core %" PRIu32 " Hz; captures %" PRIu32 " ok, %" PRIu32 " failed", SystemCoreClock,
           l->captures, l->capture_failures);
    if (l->captures + l->capture_failures) {
        printf("; last: stage %d error %" PRId32 ", init %" PRIu32 " us, frame %" PRIu32
               " us, pixel min/mean/max %u/%u/%u",
               (int) l->capture.failed_stage, l->capture.error, to_us(l->capture.init_ticks),
               to_us(l->capture.frame_ticks), l->capture.min, l->capture.mean, l->capture.max);
    }
    printf("\r\n");
}

/* -------------------------------------------------------------- SE setup -- */

static void se_check(const char *what, uint32_t ret, uint32_t service_error)
{
    if (ret != SERVICES_REQ_SUCCESS || service_error != 0U) {
        fatal(what, ret ? ret : service_error);
    }
}

static void hfosc_enable(bool enable)
{
    uint32_t err = 0;
    uint32_t ret = SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_HFOSC, enable, &err);
    se_check("HFOSC clock", ret, err);
}

static void clocks_refresh(void)
{
    if (system_update_clock_values() != 0) {
        fatal("clock query", 0);
    }
}

static void run_profile_set(run_profile_t *p)
{
    uint32_t err = 0;
    uint32_t ret = SERVICES_set_run_cfg(se_services_s_handle, p, &err);
    se_check("set_run_cfg", ret, err);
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
    off_profile_t offp = {0};
    off_profile_t before;
    uint32_t      err  = 0;
    uint32_t      ret;

    memset(&idle_profile, 0, sizeof(idle_profile));
    ret = SERVICES_get_run_cfg(se_services_s_handle, &idle_profile, &err);
    se_check("get_run_cfg", ret, err);

    idle_profile.power_domains   = PD_SYST_MASK | PD_SSE700_AON_MASK;
    idle_profile.memory_blocks   = TCM_BLOCKS | MRAM_MASK;
    idle_profile.ip_clock_gating = 0;
    idle_profile.phy_pwr_gating  = 0;
    run_profile_set(&idle_profile);

    ret = SERVICES_get_off_cfg(se_services_s_handle, &offp, &err);
    se_check("get_off_cfg", ret, err);
    before = offp;

    offp.power_domains = (LP_MODE == LP_MODE_STANDBY) ? PD_SSE700_AON_MASK : PD_VBAT_AON_MASK;
    offp.aon_clk_src   = CLK_SRC_LFXO;
    offp.stby_clk_src  = CLK_SRC_HFXO;
    offp.memory_blocks = TCM_BLOCKS;
#if LP_RETAIN_SERAM
    offp.memory_blocks |= SERAM_MASK;
#endif
    offp.ip_clock_gating = 0;
    offp.phy_pwr_gating  = 0;
    offp.ewic_cfg        = EWIC_VBAT_TIMER;
    offp.wakeup_events   = WE_LPTIMER0;
    offp.vtor_address    = SCB->VTOR;
    if (after_restart) {
        if (memcmp(&before, &offp, sizeof(offp)) == 0) {
            lp_log.profile_kept++;
        } else {
            lp_log.profile_lost++;
        }
    }

    ret = SERVICES_set_off_cfg(se_services_s_handle, &offp, &err);
    se_check("set_off_cfg", ret, err);
}

/* --------------------------------------------------------------- capture -- */

static void capture(void)
{
    run_profile_t p   = idle_profile;
    uint32_t      err = 0;
    uint32_t      ret;

    p.memory_blocks   |= SRAM0_MASK;
    p.ip_clock_gating |= CAMERA_MASK | MIPI_CSI_MASK;
    p.phy_pwr_gating  |= LDO_PHY_MASK | MIPI_PLL_DPHY_MASK | MIPI_TX_DPHY_MASK | MIPI_RX_DPHY_MASK;
    /* The system comes out of STOP on the HFRC with the PLL off. The MIPI D-PHY
     * needs the 100 MHz clock, so the PLL has to run during a capture. */
    p.run_clk_src  = CLK_SRC_PLL;
    p.cpu_clk_freq = CLOCK_FREQUENCY_160MHZ;
    run_profile_set(&p);

    ret = SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_CLK_100M, true, &err);
    se_check("100 MHz clock on", ret, err);
    hfosc_enable(true);
    clocks_refresh(); /* driver delays and clock dividers depend on these */

    if (camera_capture_once(&lp_log.capture) == 0) {
        lp_log.captures++;
    } else {
        lp_log.capture_failures++;
    }

    hfosc_enable(false);
    ret = SERVICES_clocks_enable_clock(se_services_s_handle, CLKEN_CLK_100M, false, &err);
    se_check("100 MHz clock off", ret, err);
    run_profile_set(&idle_profile);
    clocks_refresh();
}

/* ----------------------------------------------------------------- start -- */

static void cold_start(uint32_t reset_status, bool keep_log)
{
    uint32_t err = 0;
    uint32_t ret;
    int      minor;

    for (uint32_t ms = 0; ms < LP_COLD_START_DELAY_MS; ms++) {
        sys_busy_loop_us(1000);
    }

    if (keep_log) {
        lp_log.unclear_resets++;
    } else {
        memset(&lp_log, 0, sizeof(lp_log));
    }
    lp_log.last_reset = reset_status;

    se_services_port_init();
    hfosc_enable(true);
    clocks_refresh();
    console_open();

    ret = SERVICES_get_se_revision(se_services_s_handle, (uint8_t *) lp_log.se_revision, &err);
    se_check("get_se_revision", ret, err);
    printf("\r\nlp_camera: %s, %u Hz, capture every %u wakes, SERAM %sretained\r\nSE: %s\r\n",
           LP_MODE == LP_MODE_STANDBY ? "STANDBY" : "STOP", (unsigned) LP_WAKE_HZ,
           (unsigned) LP_CAPTURE_EVERY, LP_RETAIN_SERAM ? "" : "not ", lp_log.se_revision);

    /* With older firmware the memory masks would select other memories. */
    minor = se_minor_version(lp_log.se_revision);
    if (minor < LP_MIN_SE_MINOR) {
        fatal("SE firmware too old or not recognised", (uint32_t) minor);
    }
    if (keep_log) {
        report();
    }
    sys_busy_loop_us(10000);
    hfosc_enable(false);

    timer_start(TIME_CH, 0xFFFFFFFFU);
    timer_start(WAKE_CH, WAKE_PERIOD - 1U);
    memcpy(lp_log.build, build_id, sizeof(build_id));
}

static void power_off(uint32_t awake_since)
{
    uint32_t ticks;

    /* Ticks that arrive while awake are dropped; sleep until the next one. */
    while (timer_read(WAKE_CH) < TICK_GUARD) {
    }

    ticks = lp_now() - awake_since;
    span_add(&lp_log.awake, ticks);
    lp_log.missed_ticks += ticks / WAKE_PERIOD;

    __disable_irq();
    wake_irq_clear();
    NVIC_EnableIRQ(LPTIMER0_IRQ_IRQn);
    lp_log.off_time = lp_now();

    pm_core_enter_deep_sleep_request_subsys_off();

    /* Only reached if the core was not powered off. The interrupt is disabled
     * again because the LPTIMER driver's handler has no callback here. */
    NVIC_DisableIRQ(LPTIMER0_IRQ_IRQn);
    lp_log.off_returned++;
    __enable_irq();
}

/* True in every Nth wake; never if N is 0. */
static bool due(uint32_t every)
{
    return every != 0U && (lp_log.wakes % every) == 0U;
}

static void slow_wake_check(uint32_t init_ticks, uint32_t profile_ticks)
{
    if (init_ticks + profile_ticks <= (LP_SLOW_SE_MS * TICK_HZ) / 1000U) {
        return;
    }
    if (lp_log.slow_wakes < SLOW_WAKES) {
        slow_wake_t *s   = &lp_log.slow[lp_log.slow_wakes];
        s->wake          = lp_log.wakes;
        s->init_ticks    = init_ticks;
        s->profile_ticks = profile_ticks;
    }
    lp_log.slow_wakes++;
}

int main(void)
{
    uint32_t reset_status = pm_get_subsystem_reset_status();
    bool     timer_wake   = NVIC_GetPendingIRQ(LPTIMER0_IRQ_IRQn) != 0U;
    bool     log_valid    = memcmp(lp_log.build, build_id, sizeof(build_id)) == 0;
    bool     restarted    = log_valid && (reset_status == 0U || timer_wake);
    bool     first        = !restarted;

    if (restarted) {
        lp_log.reboots++;
        lp_log.last_reset = reset_status;
        if (!timer_wake) {
            lp_log.no_wake_irq++;
        }
    } else {
        /* A valid log here means a reset button, a debugger, or a wake from
         * STOP without an interrupt. Keep the log, but stay reachable. */
        cold_start(reset_status, log_valid);
    }

    while (1) {
        uint32_t awake_since = lp_now();
        uint32_t se_started;
        bool     report_due, capture_due, stop_due;

        if (!first) {
            span_add(&lp_log.off_span, awake_since - lp_log.off_time);
            span_add(&lp_log.to_main, since_tick());
        }
        lp_log.wakes++;

        capture_due = due(LP_CAPTURE_EVERY);
        report_due  = due(LP_REPORT_EVERY);
        stop_due    = due(LP_STOP_AFTER);

        if (first || !LP_REUSE_PROFILES || capture_due || report_due || stop_due) {
            if (restarted) {
                se_services_port_init(); /* waits until the SE answers */
            }
            se_started = lp_now();
            profiles_apply(restarted);
            if (!first) {
                uint32_t ready = lp_now();
                /* since_tick() wraps if this takes longer than a period */
                span_add(&lp_log.to_se_ready, lp_log.to_main.last + (ready - awake_since));
                slow_wake_check(se_started - awake_since, ready - se_started);
            }
        }
        restarted = false;
        first     = false;

        if (capture_due) {
            capture();
        }
        if (report_due || stop_due) {
            hfosc_enable(true);
            clocks_refresh();
            console_open();
            report();
            if (stop_due) {
                printf("END. Staying awake.\r\n");
                memset(lp_log.build, 0, sizeof(lp_log.build)); /* a reset starts a new test */
                while (1) {
                    __NOP();
                }
            }
            sys_busy_loop_us(10000); /* let the UART drain */
            hfosc_enable(false);
        }
        power_off(awake_since);
    }
}
