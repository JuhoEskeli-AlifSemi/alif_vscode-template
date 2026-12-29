# lp_stop_hp

Repeated power-off test for the RTSS-HP on the DevKit-E8 (bare metal, Ensemble pack 2.3.0).
LPTIMER0 is the only wake source. The test checks that the core stays off until the timer wakes it, and
counts every restart that the timer did not cause. No camera, SRAM0/1, NPU or second core is used.

The program runs from MRAM at `0x80200000`. The HP TCM cannot be retained while the core is off
(see the pack's `demo_pm.c`), so variables are initialised again at every wake and the test keeps its counters
in MRAM. The core starts from reset after every power-off, with or without retained memory.

## Profiles

| Profile | Setting |
|---|---|
| Run | `PD_SYST_MASK \| PD_SSE700_AON_MASK`; memory SRAM2, SRAM3 (HP TCM) and MRAM |
| Off, STOP | `PD_VBAT_AON_MASK`; memory MRAM only |
| Off, STANDBY | `PD_SSE700_AON_MASK`; memory MRAM only |
| Off, both | `EWIC_VBAT_TIMER`, `WE_LPTIMER0`, `CLK_SRC_LFXO`, standby clock `CLK_SRC_HFXO` |

Do not remove `MRAM_MASK` from the off profile: the program runs from MRAM.

The counters are kept in the first 320 bytes of the MRAM user region (`0x80400000`). MRAM stays on in the
off profile anyway, so the test needs no other retained memory. **Anything stored at that address is
overwritten.**

## Build and program

    cbuild alif.csolution.yml -c lp_stop_hp.debug+DevKit-E8-HP
    cp out/lp_stop_hp/DevKit-E8-HP/debug/lp_stop_hp.bin <setools>/build/images/alif-img.bin
    cp .alif/M55_HP_cfg.json <setools>/alif-img.json
    cd <setools>
    ./app-gen-toc -f alif-img.json
    ./app-write-mram -p -s

SE firmware 1.110 or later is required. The console is UART4 at 115200 baud. Bench setup and
troubleshooting are described in [lp_camera](../lp_camera/README.md#bench-setup); for J-Link, use the device
`AE822FA0E5597LS0_M55_HP`.

## Running the test

1. After a cold start the program stays awake for 10 seconds, then prints its settings.
2. It prints nothing while the test runs, so that the console cannot affect the result.
3. After 60 timer wakes, 500 restarts without a timer interrupt, or 50 returned off requests, it prints the
   report and stays awake. The board can then be programmed again without a reset.

If no report appears, press reset. If the counters show an unfinished run, they are printed after the 10
second wait. Connecting J-Link restarted the core on this board, so do not connect it during a run.

Settings are in `hp_config.h`: `HP_MODE`, `HP_RETAIN_SERAM`, `HP_WAKE_HZ`, `HP_TIMER_WAKES`,
`HP_MAX_FAULTS` and `HP_OFF_DELAY_MS`.

## Results

DevKit-E8 (AE822FA0E5597LS0, rev A0), SE firmware 1.113.0, pack 2.3.0, debug build, 2026-12-28.

| Variant | Timer wakes | Restarts without timer irq | Off returned | Timer tick to `main()` |
|---|---|---|---|---|
| STOP, 1 Hz | 60 of 60 | 0 | 0 | 67 ms |
| STOP, 10 Hz | 600 of 600 | 0 | 0 | 67 ms |
| STOP, 1 Hz, 300 ms awake before each off request | 30 of 30 | 0 | 0 | 67 ms |
| STOP, 1 Hz, spurious-wakeup handler enabled | 30 of 30 | 0 | 0 | 67 ms |
| STOP, 1 Hz, SERAM retained | 30 of 30 | 0 | 0 | 15 ms |
| STANDBY, 1 Hz | 30 of 30 | 0 | 0 | 156-167 ms |
| STANDBY, 1 Hz, SERAM retained | 30 of 30 | 0 | 0 | 159-168 ms |
| STANDBY, 1 Hz, `stby_clk_src` HFRC | 30 of 30 | 0 | 0 | 158-169 ms |
| STANDBY, 1 Hz, `PD_SYST_MASK` added to the off profile (IDLE in the pack's demo) | 30 of 30 | 0 | 0 | 2.1 ms |

- Repeated power-off works on the RTSS-HP when nothing else is running: up to 600 wakes in STOP, 30 in
  STANDBY.
- Retaining SERAM shortens the wake from STOP from 67 ms to 15 ms.
- After `main()` starts, the SE accepts the profiles within 2.6 ms in STOP, 1.3 ms in STOP with SERAM
  retained, and 2.1 ms in STANDBY.
- The reset status at a timer wake is `0x10` in STOP and `0` in STANDBY.
- The slow wake from STANDBY comes from powering up the system domain: it drops to 2.1 ms if that domain
  stays on. Which step takes the time is not known. Retaining SERAM or changing the standby clock does not
  help. The HFRC and `PD_SYST_MASK` variants are edits in `profiles_apply()`, not settings.
- The off profile is lost in STOP without SERAM (changed after 660 of 660 restarts), so it must be set after
  every wake. It was kept in all three STANDBY variants where it was checked (90 of 90 restarts).
- STANDBY ran for only 30 wakes at a time. On the RTSS-HE, longer STANDBY runs locked up, see
  [lp_camera](../lp_camera/README.md#results-without-a-camera).
- Not measured: current. The counters show that the core was powered off, not which state the SoC reached.

## Findings

- **Set the run profile after every wake, before using a peripheral.** After a STANDBY wake without it, the
  core kept running for 1.3 s and stopped when the program started to use the UART. With the run profile
  set first, the same code worked.
- **`PM_HANDLE_SPURIOUS_WAKEUP` in `RTE_Device.h` has no effect**, because `pm.c` does not include that
  file. The default build contains only the empty handler. To enable the real one, define the macro for the
  project, see `lp_stop_hp.cproject.yml`. The results above show that it was not needed here.
- **The `memory_blocks` bits for the E8 changed in pack 2.1.0.** The change came with the SE services library
  for firmware 1.108, so pack 2.0.4 and older most likely give the wrong bits on 1.108 and 1.109 too; only
  1.113.0 was tested here. For example, `MRAM_MASK` moved from bit 18 to bit 15, and bit 18
  now selects the first SERAM block. The bit numbers in the comments of that header were corrected only in
  pack 2.2.0. The pack and the SE firmware must match.
- **With the bits of pack 2.0.4 on SE firmware 1.113.0, the board became unreachable.** Off memory was bit 18,
  run memory bits 5, 6 and 18, so MRAM was not kept on. The program requested power-off once and never
  reached a second request: the counters in MRAM, read right after the reset, still showed 0 wakes. They
  are saved just before each request, so a wake that hung earlier would not show. The SE did not answer and
  J-Link found no core until the reset button was pressed.

## Status and next steps

1. Run STANDBY for longer, because of the lock-ups on the RTSS-HE.
2. Measure the current on JP2, including STANDBY with `PD_SYST_MASK` kept on.
