/* Test configuration. The defaults are STOP, one wake a second, SERAM not
 * retained, and no delay before the off request. */
#ifndef HP_CONFIG_H
#define HP_CONFIG_H

#define HP_MODE_STOP    0
#define HP_MODE_STANDBY 1

/* Lowest SoC state permitted between wakes. */
#ifndef HP_MODE
#define HP_MODE HP_MODE_STOP
#endif

/* 1: also retain SERAM. */
#ifndef HP_RETAIN_SERAM
#define HP_RETAIN_SERAM 0
#endif

/* LPTIMER0 wake rate. */
#ifndef HP_WAKE_HZ
#define HP_WAKE_HZ 1
#endif

/* The test ends after this many timer wakes ... */
#ifndef HP_TIMER_WAKES
#define HP_TIMER_WAKES 60
#endif

/* ... or after this many restarts without a timer interrupt, or this many off
 * requests that returned. The core then stays awake, so the board remains
 * reachable. */
#ifndef HP_MAX_FAULTS
#define HP_MAX_FAULTS 500
#endif

/* Time spent awake before each off request that follows a restart. */
#ifndef HP_OFF_DELAY_MS
#define HP_OFF_DELAY_MS 0
#endif

/* Time spent awake after a cold start, so that a debugger or SETOOLS can
 * connect before the first power-off. */
#ifndef HP_COLD_START_DELAY_MS
#define HP_COLD_START_DELAY_MS 10000
#endif

/* Oldest SE firmware (1.<minor>) accepted. The memory_blocks bit layout for
 * this device changed in pack 2.1.0 (SE services library for firmware 108). 110
 * is the oldest version accepted here because older ones have not been tried. */
#ifndef HP_MIN_SE_MINOR
#define HP_MIN_SE_MINOR 110
#endif

#endif /* HP_CONFIG_H */
