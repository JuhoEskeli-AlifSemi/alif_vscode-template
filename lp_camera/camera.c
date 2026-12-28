/* Single-frame ARX3A0 capture over MIPI CSI-2, after the pack's
 * demo_mipi_camera_capture.c. */
#include <string.h>

#include "RTE_Components.h"
#include CMSIS_device_header

#include "Driver_CPI.h"
#include "app_mem_regions.h"
#include "board_config.h"
#include "camera.h"
#include "pinconf.h"

#define FRAME_WIDTH  RTE_ARX3A0_CAMERA_SENSOR_FRAME_WIDTH
#define FRAME_HEIGHT RTE_ARX3A0_CAMERA_SENSOR_FRAME_HEIGHT
#define FRAME_BYTES  (FRAME_WIDTH * FRAME_HEIGHT) /* RAW8 */

#define FRAME_TIMEOUT_TICKS (32768U / 2U)

#if !RTE_CPI_AXI_PORT || RTE_CPI_ISP_PORT
#error "Route the CPI to memory: RTE_CPI_AXI_PORT = 1, RTE_CPI_ISP_PORT = 0"
#endif

/* The buffer is addressed directly instead of using .bss.camera_frame_buf: the
 * startup code clears that section before main(), when SRAM0 may still be
 * unpowered after a STOP wake. */
static uint8_t *const frame = (uint8_t *) APP_SRAM0_BASE;

extern ARM_DRIVER_CPI  Driver_CPI;
static ARM_DRIVER_CPI *cam = &Driver_CPI;

static volatile uint32_t cam_events;

#define CAM_ERROR_EVENTS                                                                           \
    (ARM_CPI_EVENT_ERR_CAMERA_INPUT_FIFO_OVERRUN | ARM_CPI_EVENT_ERR_CAMERA_OUTPUT_FIFO_OVERRUN |  \
     ARM_CPI_EVENT_ERR_HARDWARE)

static void camera_callback(uint32_t event)
{
    cam_events |= event;
}

static int32_t camera_pins(void)
{
    const uint32_t i2c_pad = PADCTRL_READ_ENABLE | PADCTRL_DRIVER_DISABLED_PULL_UP;
    int32_t        ret;

    ret = pinconf_set(PORT_(BOARD_CAMERA_I2C_SDA_GPIO_PORT),
                      BOARD_CAMERA_I2C_SDA_GPIO_PIN,
                      BOARD_CAMERA_I2C_SDA_ALTERNATE_FUNCTION,
                      i2c_pad);
    if (ret == 0) {
        ret = pinconf_set(PORT_(BOARD_CAMERA_I2C_SCL_GPIO_PORT),
                          BOARD_CAMERA_I2C_SCL_GPIO_PIN,
                          BOARD_CAMERA_I2C_SCL_ALTERNATE_FUNCTION,
                          i2c_pad);
    }
    if (ret == 0) {
        ret = pinconf_set(PORT_(BOARD_CAM_XVCLK_A_GPIO_PORT),
                          BOARD_CAM_XVCLK_A_GPIO_PIN,
                          PINMUX_ALTERNATE_FUNCTION_6,
                          0);
    }
    if (ret == 0) {
        ret = pinconf_set(PORT_(BOARD_CAMERA_I2C_MUX_GPIO_PORT),
                          BOARD_CAMERA_I2C_MUX_GPIO_PIN,
                          BOARD_CAMERA_I2C_MUX_ALTERNATE_FUNCTION,
                          0);
    }
    return ret;
}

static void frame_statistics(cam_result_t *r)
{
    uint32_t sum = 0, n = 0;

    r->min = 0xFF;
    r->max = 0;
    for (uint32_t i = 0; i < FRAME_BYTES; i += 61U) {
        uint8_t v = frame[i];
        if (v < r->min) {
            r->min = v;
        }
        if (v > r->max) {
            r->max = v;
        }
        sum += v;
        n++;
    }
    r->mean = (uint8_t) (sum / n);
}

#define TRY(stage, call)                                                                           \
    do {                                                                                           \
        int32_t ret_ = (call);                                                                     \
        if (ret_ != ARM_DRIVER_OK) {                                                               \
            r->failed_stage = (stage);                                                             \
            r->error        = ret_;                                                                \
            goto shutdown;                                                                         \
        }                                                                                          \
    } while (0)

int32_t camera_capture_once(cam_result_t *r)
{
    uint32_t start = lp_now();
    int32_t  ret;

    memset(r, 0, sizeof(*r));

    TRY(CAM_STAGE_PINMUX, camera_pins());
    TRY(CAM_STAGE_INITIALIZE, cam->Initialize(camera_callback));
    TRY(CAM_STAGE_POWER, cam->PowerControl(ARM_POWER_FULL));
    TRY(CAM_STAGE_CPI_CONFIG, cam->Control(CPI_CONFIGURE, 0));
    TRY(CAM_STAGE_SENSOR_CONFIG, cam->Control(CPI_CAMERA_SENSOR_CONFIGURE, 0));
    TRY(CAM_STAGE_EVENTS,
        cam->Control(CPI_EVENTS_CONFIGURE,
                     ARM_CPI_EVENT_CAMERA_CAPTURE_STOPPED | CAM_ERROR_EVENTS));
    r->init_ticks = lp_now() - start;

    /* The camera writes SRAM0 behind the cache. */
    SCB_InvalidateDCache_by_Addr(frame, FRAME_BYTES);

    cam_events = 0;
    start      = lp_now();
    TRY(CAM_STAGE_START, cam->CaptureFrame(frame));

    while (!(cam_events & (ARM_CPI_EVENT_CAMERA_CAPTURE_STOPPED | CAM_ERROR_EVENTS))) {
        if ((lp_now() - start) > FRAME_TIMEOUT_TICKS) {
            r->failed_stage = CAM_STAGE_TIMEOUT;
            break;
        }
    }
    r->frame_ticks = lp_now() - start;

    if (cam_events & CAM_ERROR_EVENTS) {
        r->failed_stage = CAM_STAGE_DMA_ERROR;
        r->error        = (int32_t) cam_events;
    }

    ret = cam->Stop();
    if (ret != ARM_DRIVER_OK && r->failed_stage == CAM_STAGE_NONE) {
        r->failed_stage = CAM_STAGE_STOP;
        r->error        = ret;
    }

    if (r->failed_stage == CAM_STAGE_NONE) {
        SCB_InvalidateDCache_by_Addr(frame, FRAME_BYTES);
        frame_statistics(r);
    }

shutdown:
    /* If PowerControl(FULL) failed part-way the driver considers itself off and
     * these calls do little; the off profile then removes the power. */
    ret = cam->PowerControl(ARM_POWER_OFF);
    if (ret == ARM_DRIVER_OK) {
        ret = cam->Uninitialize();
    }
    if (ret != ARM_DRIVER_OK && r->failed_stage == CAM_STAGE_NONE) {
        r->failed_stage = CAM_STAGE_SHUTDOWN;
        r->error        = ret;
    }
    return r->failed_stage == CAM_STAGE_NONE ? 0 : -1;
}
