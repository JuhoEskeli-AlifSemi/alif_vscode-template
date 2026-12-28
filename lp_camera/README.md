# lp_camera

Low-power camera test for the DevKit-E8 (RTSS-HE, bare metal, Ensemble pack 2.3.0).
LPTIMER0 wakes the SoC ten times a second. In between, the core is off and the SoC may enter STOP.
Every 20th wake captures one ARX3A0 frame (560x560 RAW8) over MIPI CSI-2.

The image is loaded to the HE TCM, which is the only memory retained in STOP.

## Requirements

- SE firmware 1.110 or later; 1.113 is the version pack 2.3.0 was built for. The program stops with a
  message on older firmware, because the `memory_blocks` bits have a different meaning there.
- An ARX3A0 module on the MIPI camera connector.
- Only this application in the ATOC.

## Build and program

    cbuild alif.csolution.yml -c lp_camera.debug+DevKit-E8-HE

Copy the image and the TCM configuration to the SETOOLS directory, then program from there:

    cp out/lp_camera/DevKit-E8-HE/debug/lp_camera.bin <setools>/build/images/alif-img.bin
    cp .alif/M55_HE_tcm_cfg.json <setools>/alif-img.json
    cd <setools>
    ./app-gen-toc -f alif-img.json
    ./app-write-mram -p

Do not use the "Program with Security Toolkit" task for this project: it uses `M55_HE_cfg.json`,
which runs the image from MRAM.

After a cold start the program stays awake for 10 seconds. Use that window to connect a debugger or
SETOOLS. If the board no longer answers, power-cycle it and connect within the window, or use hard
maintenance mode.

## Output

The console is the same UART as in `hello`. A report is printed every 100 wakes. The counters are
kept in retained DTCM (`lp_log`).

| Field | Meaning |
|---|---|
| restarts | The core was powered off and started again |
| without timer irq | Restarts with no LPTIMER0 interrupt pending |
| unclear resets | Restarted with a reset flagged and no timer interrupt: a reset button, a debugger, or a wake from STOP for another reason. The program then behaves as after a cold start, but keeps the counters |
| off returned | The off request returned: power was not removed |
| missed ticks | Timer ticks that passed while the core was awake |
| tick->main | Timer tick to `main()` |
| tick->SE ready | Timer tick until the SE has accepted both profiles |
| pixel min/mean/max | Check that the frame is not blank |

If the start-up banner repeats and "unclear resets" stays absent or 0, the TCM was probably not retained and the
SE loaded the image again. Programming a new build or a power cycle clears the counters.

`stage` is the capture step that failed (`cam_stage_t` in `camera.h`); 0 means success.

## Test variants

Settings are in `lp_config.h`, except those marked (project), which are in `lp_camera.cproject.yml`.

| Test | Setting | Look at |
|---|---|---|
| Baseline current without camera | `LP_CAPTURE_EVERY 0`, `LP_REPORT_EVERY 0` | JP2 current |
| SERAM retained | `LP_RETAIN_SERAM 1` | off returned |
| SE start-up time | defaults | tick->SE ready |
| STANDBY current | `LP_MODE LP_MODE_STANDBY`, `LP_REPORT_EVERY 0` | JP2 current |
| CSI-2 without the PLL (experimental) | `LP_CAMERA_PLL: 0` (project) | stage, pixel values |

Run the baseline first, then change one setting at a time.

## Limits

- A capture does not fit in a 100 ms period. The pack's ARX3A0 driver has about 200 ms of fixed delays
  in its initialisation, and the sensor is initialised again for every capture.

