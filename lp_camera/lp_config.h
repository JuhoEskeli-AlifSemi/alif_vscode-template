/* Test configuration. By default the TCM is retained in STOP and the SERAM is
 * not. */
#ifndef LP_CONFIG_H
#define LP_CONFIG_H

#define LP_MODE_STOP    0
#define LP_MODE_STANDBY 1

/* Lowest SoC state permitted between wakes. */
#ifndef LP_MODE
#define LP_MODE LP_MODE_STOP
#endif

/* 1: also retain SERAM. Check that repeated off requests are still honoured. */
#ifndef LP_RETAIN_SERAM
#define LP_RETAIN_SERAM 0
#endif

/* LPTIMER0 wake rate. 32768 must not be exceeded. */
#ifndef LP_WAKE_HZ
#define LP_WAKE_HZ 10
#endif

/* Capture a frame every Nth wake; 0 disables the camera (power baseline).
 * One capture takes longer than a 100 ms period, because the ARX3A0 driver has
 * about 200 ms of fixed delays in its init and the sensor is re-initialised
 * each time. The missed ticks are counted in the report. */
#ifndef LP_CAPTURE_EVERY
#define LP_CAPTURE_EVERY 20
#endif

/* Print the retained statistics every Nth wake; 0 disables printing. Printing
 * lengthens that wake, so disable it for current measurements. */
#ifndef LP_REPORT_EVERY
#define LP_REPORT_EVERY 100
#endif

/* End the test after this many wakes, print a report and stay awake, so that the
 * board can be programmed again without a reset; 0 runs forever. */
#ifndef LP_STOP_AFTER
#define LP_STOP_AFTER 0
#endif

/* 1: after a wake, use the profiles that are already set and make no SE calls,
 * except in wakes that capture, report or end the test. Needs the SE to keep
 * the off profile: not possible in STOP without SERAM. See README.md. */
#ifndef LP_REUSE_PROFILES
#define LP_REUSE_PROFILES 0
#endif

/* Wakes in which the SE needs longer than this are listed in the report. */
#ifndef LP_SLOW_SE_MS
#define LP_SLOW_SE_MS 100
#endif

/* Time spent awake after a cold start, so that a debugger or SETOOLS can
 * connect before the first power-off. */
#ifndef LP_COLD_START_DELAY_MS
#define LP_COLD_START_DELAY_MS 10000
#endif

/* Oldest SE firmware (1.<minor>) accepted. The memory_blocks bit layout for
 * this device changed in pack 2.1.0 (SE services library for firmware 108). 110
 * is the oldest version accepted here because older ones have not been tried. */
#ifndef LP_MIN_SE_MINOR
#define LP_MIN_SE_MINOR 110
#endif

#endif /* LP_CONFIG_H */
