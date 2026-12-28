# lp_camera

Low-power camera test for the DevKit-E8 (RTSS-HE, bare metal, Ensemble pack 2.3.0).
LPTIMER0 wakes the SoC ten times a second. In between, the core is off and the SoC may enter STOP.
Every 20th wake captures one ARX3A0 frame (560x560 RAW8) over MIPI CSI-2.

The image is loaded to the HE TCM, which is the only memory retained in STOP.

## Requirements

- SE firmware 1.110 or later; 1.113 is the version pack 2.3.0 was built for. The program stops with a
  message on older firmware, because the `memory_blocks` bits have a different meaning there.
- An ARX3A0 module on the MIPI camera connector. Without one, set `LP_CAPTURE_EVERY 0`; otherwise every
  capture fails at stage 3 (sensor power-up) and the program continues.
- Only this application in the ATOC.

## Build and program

    cbuild alif.csolution.yml -c lp_camera.debug+DevKit-E8-HE

Copy the image and the TCM configuration to the SETOOLS directory, then program from there:

    cp out/lp_camera/DevKit-E8-HE/debug/lp_camera.bin <setools>/build/images/alif-img.bin
    cp .alif/M55_HE_tcm_cfg.json <setools>/alif-img.json
    cd <setools>
    ./app-gen-toc -f alif-img.json
    ./app-write-mram -p -s

`-s` keeps the serial link at 57600 baud. The default fast rate failed on the board used here, see
"Troubleshooting".

Do not use the "Program with Security Toolkit" task for this project: it uses `M55_HE_cfg.json`,
which runs the image from MRAM.

After a cold start the program stays awake for 10 seconds. Use that window to connect a debugger or
SETOOLS. Once the test runs, the SE is asleep most of the time and SETOOLS usually cannot connect. Press
reset or power-cycle the board and connect within the window, or use hard maintenance mode.

## Bench setup

The results below were taken with this setup:

| Connection | Use | Settings |
|---|---|---|
| Debug USB-C port of the DevKit (on-board J-Link) | SE UART for SETOOLS, and SWD | 57600 baud |
| USB serial adapter on UART4, called UARTB in `pins.h` (board TX P12_2, RX P12_1) | Console | 115200 baud, 8N1 |

- SETOOLS for SE firmware 1.113.0. Set the SE UART port in `isp_config_data.cfg` and select the part
  number and revision with `tools-config`. In the Python release of SETOOLS the commands are
  `python app-gen-toc.py`, `python app-write-mram.py` and so on; they need `pyserial` and `cryptography`.
- J-Link software V10.16. It is only needed to reach a board that is already running the test.

To check the SE link without changing anything on the board:

    python maintenance.py -opt getbanner

To program a board that is already running the test:

- STOP without SERAM retained: halt the core with J-Link, which keeps the SE awake, then program. This may
  take a few attempts.

      JLinkExe -device AE822FA0E5597LS0_M55_HE -if SWD -speed 4000 -autoconnect 1
      J-Link> halt
      J-Link> exit

- STANDBY: the core is awake for only about 2 ms per wake, and J-Link never connected in 28 attempts. Press
  the reset button and start programming within 10 seconds. Expect the same for STOP with SERAM retained
  (3 ms per wake, not tried).

### Troubleshooting

All of these were seen on the bench with SETOOLS 1.113.0.

| Symptom | Cause | What to do |
|---|---|---|
| `app-write-mram` prints `[ERROR] No response`, then `COMMAND_NAK` lines, before the download starts | The write failed after the tool had switched the link to 921600 baud. Seen on the only attempt at that rate; the reason is not known | Program with `-s` |
| After such a failure every command prints `Target did not respond` | The SE is still at 921600 baud, the tool is back at 57600 | Confirm with `python maintenance.py -b 921600 -opt getbanner`. Then reset or power-cycle the board |
| `Target did not respond` or `Malformed packet received from target` while the test is running | The SE is asleep, or fell asleep during the exchange | Halt the core with J-Link, or press reset and program within 10 seconds |
| J-Link prints `Could not find core in Coresight setup` | The core is powered off | Try again in STOP without SERAM retained; otherwise press reset |
| The J-Link commands `r0` and `r1` do nothing | The J-Link reset pin did not reset this board | Use the reset button |
| Reading an address with `maintenance` prints `ISP_NOT_SUPPORTED` | The SE refused memory reads on this device | Use J-Link, or print from the program |
| The banner appears but no report follows, and the SE still answers | The core is awake but stuck. This was the timer read bug, now fixed | Halt with J-Link and look at the PC |

Do not leave a debugger attached during measurements: it can keep the core powered. The results below
were taken with no debug session open.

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
| off profile after restart | Whether the off profile read back from the SE was still the one set before the power-off |
| SE slower than 100 ms | Wakes in which the SE needed longer than `LP_SLOW_SE_MS`, with the time split into SE start and profile calls |
| pixel min/mean/max | Check that the frame is not blank |

If the start-up banner repeats and "unclear resets" stays absent or 0, the TCM was probably not retained and the
SE loaded the image again. Programming a new build or a power cycle clears the counters.

`stage` is the capture step that failed (`cam_stage_t` in `camera.h`); 0 means success.

## Test variants

Settings are in `lp_config.h`.

| Test | Setting | Look at |
|---|---|---|
| Baseline current without camera | `LP_CAPTURE_EVERY 0`, `LP_REPORT_EVERY 0` | JP2 current |
| SERAM retained | `LP_RETAIN_SERAM 1` | off returned |
| SE start-up time | defaults | tick->SE ready |
| STANDBY current | `LP_MODE LP_MODE_STANDBY`, `LP_REPORT_EVERY 0` | JP2 current |
| No SE calls after a wake | `LP_RETAIN_SERAM 1`, `LP_REUSE_PROFILES 1` | awake, reset status |
| Test that ends by itself | `LP_STOP_AFTER 300` | The board stays awake afterwards and can be programmed without a reset |

Run the baseline first, then change one setting at a time.

## Results without a camera

DevKit-E8 (AE822FA0E5597LS0, rev A0), SE firmware 1.113.0, pack 2.3.0, debug build, 2026-12-28.
`LP_CAPTURE_EVERY 0`, 300 wakes at 10 Hz per variant. Times are typical values.

| Variant | Restarts | Without timer irq | Off returned | Missed ticks | tick->main | tick->SE ready | Awake per wake |
|---|---|---|---|---|---|---|---|
| STOP | 299 of 299 | 0 | 0 | 0 | 2.8 ms | 59 ms | 57 ms |
| STOP, SERAM retained | 299 of 299 | 0 | 0 | 0 | 3.9 ms | 6.5 ms | 3.0 ms |
| STANDBY | 299 of 299 | 0 | 0 | 7 | 1.1 ms | 2.9 ms | 2.2 ms |

- With SERAM retained, every off request was honoured.
- STOP was repeated with the present code: 299 of 299 again, with 2 missed ticks because the longer report
  no longer fits in a 100 ms period.
- **STANDBY is not reliable in this test.** Two later runs never printed a report: one with 1000 wakes
  between reports, and one with 100 wakes between reports and `LP_REUSE_PROFILES 1`. In both, the SE did not
  answer and J-Link found no core afterwards; the reset button recovered the board after the
  `LP_REUSE_PROFILES` run. The number of wakes completed is not known, nor whether the cause is in the test,
  the pack or the SE firmware.
- In STANDBY, one of the first 100 wakes took 757 ms until the SE was ready, which caused the missed
  ticks. It did not happen again in the next 200 wakes. The cause is not known.
- The off profile is lost in STOP without SERAM (changed after 299 of 299 restarts), so both profiles must be
  set after every wake. With SERAM retained it was still set each time it was read (3 of 3).
- STOP with SERAM retained also works without SE calls after a wake (`LP_REUSE_PROFILES 1`): 299 of 299
  restarts, and the core is awake for 0.55 ms instead of 3.0 ms. **But after the first report the reset
  status changed from `0x1` to `0`**, the value seen in STANDBY, and stayed there. The SoC probably no
  longer reached STOP. When the profiles are set after every wake this does not happen. Setting only the run
  profile again after a report did not help. Check the current before using this.
- After a STOP wake the core runs at 76.8 MHz, after a STANDBY wake at 160 MHz.
- Not measured: current and camera capture. The SoC state was not checked
  independently; the counters only show that the core was powered off.

## Limits

- The PLL is started for every capture. The MIPI D-PHY needs a 100 MHz clock, which neither the HFRC nor
  the HFXO can supply.
- A capture does not fit in a 100 ms period. The pack's ARX3A0 driver has about 200 ms of fixed delays
  in its initialisation, and the sensor is initialised again for every capture.

## Status and next steps

Status on 2026-12-28:

| Item | Status |
|---|---|
| Repeated STOP, STOP with SERAM retained | Work on hardware, 300 wakes each |
| STANDBY | Open: 300 wakes worked once, two later runs locked up |
| STOP with SERAM retained, no SE calls after a wake | Wakes work, but the SoC may stop reaching STOP |
| SE start-up time | Measured, see the results |
| Current consumption | Not measured |
| Camera capture | Not tested: no camera module available |
| RTSS-HP | Repeated STOP and STANDBY work, see [lp_stop_hp](../lp_stop_hp/README.md) |
| Ethos-U55 | Not covered |

Next steps:

1. Measure the current on JP2 for the three variants, with `LP_CAPTURE_EVERY 0` and `LP_REPORT_EVERY 0`.
   This also shows whether the SoC reaches STOP.
2. Connect an ARX3A0 module and run the default configuration. Check `stage`, the pixel values, and the
   init and frame times.
3. Find out why STANDBY locks up, and at which wake. Save the wake number to MRAM before each power-off,
   because the TCM did not survive the reset. The 757 ms SE delay may be related.
4. Continue the RTSS-HP test, see [lp_stop_hp](../lp_stop_hp/README.md#status-and-next-steps).
