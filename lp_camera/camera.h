#ifndef CAMERA_H
#define CAMERA_H

#include <stdint.h>

typedef enum {
    CAM_STAGE_NONE = 0,
    CAM_STAGE_PINMUX,
    CAM_STAGE_INITIALIZE,
    CAM_STAGE_POWER,
    CAM_STAGE_CPI_CONFIG,
    CAM_STAGE_SENSOR_CONFIG,
    CAM_STAGE_EVENTS,
    CAM_STAGE_START,
    CAM_STAGE_TIMEOUT,
    CAM_STAGE_DMA_ERROR,
    CAM_STAGE_STOP,
    CAM_STAGE_SHUTDOWN,
} cam_stage_t;

typedef struct {
    cam_stage_t failed_stage; /* CAM_STAGE_NONE on success */
    int32_t     error;        /* Driver return value at the failed stage */
    uint32_t    init_ticks;   /* 32.768 kHz ticks: sensor, D-PHY and CSI setup */
    uint32_t    frame_ticks;  /* 32.768 kHz ticks: capture start to frame end */
    uint8_t     min;          /* Statistics over a sample of the frame's pixels */
    uint8_t     max;
    uint8_t     mean;
} cam_result_t;

/* Captures one frame, then powers the sensor and receiver down again. SRAM0,
 * the MIPI D-PHY and the camera clocks must be on. Returns 0 on success. */
int32_t camera_capture_once(cam_result_t *result);

/* Free-running 32.768 kHz time base that keeps counting in STOP (main.c). */
uint32_t lp_now(void);

#endif /* CAMERA_H */
