# FVREL9 stable build (2026-11-28, Raspberry Pi 3B+ ARM32)

`FVREL9.IMG`, SHA256 `a672d7b51301dd878a09d19c82cc31dfdaaff017c0d80400e7a3a48e84771bb2`
Source: branch `claude/r16b`, 0152–0154 (previous FVREL8 = 0150). SHA256 of every file of this build (kernel + XAPPs) in `ALL_SHA256SUMS.txt`.

## What changed

| Item | Detail |
| --- | --- |
| On-screen keyboard drag (bug fix) | 0152: a window pushed up by the on-screen keyboard stays where it is when its title bar is dragged; the pointer no longer ends up off the title bar |
| Wired network idle and speed | 0153: empty LAN bulk-ins no longer wake the net task; after 1 empty one the next is started 10 ms later (UART `LANIDLE n`, 0 = no delay). Idle USB interrupts 8,000 → ~230/s, CPU0 ~15% → ~4–6%; 16 MiB download 4.4–4.7 → **8.0–9.0 MB/s** |
| SD high speed | 0154: Circle's SD high speed (CMD6, 25 → 50 MHz, as Linux) that Circle ships commented out; cards without it stay at 25 MHz. Writes ~20% faster |
| SD benchmark | UART `SDBENCH`: 8 MB test file, 4/32/64 KB read/write speed, every byte read back is compared |

## Measured on a Pi 3B+ (FVREL9, 2026-11-28)

| Item | Result |
| --- | --- |
| Soft reset | 10 of 10 OK (`RESET_LOOP.bat`) |
| Cold boot (relay off 5 s) | OK; supply OK; mouse and keyboard found at 7.19 s from power-on |
| Wired download | 16 MiB 8.07 MB/s (twice); 2.2 MiB download to SD 2.24 MB/s |
| SD card (`SDBENCH`) | 50 MHz high speed; 32 KB read 12.7 MB/s, write 4.9 MB/s; 4 KB read 8.8 MB/s, write 3.7 MB/s; 0 compare errors |
| Idle | ~230 USB interrupts/s, CPU0 ~6% |
| Video | 1080p H.264 hardware decode OK |
| Mouse / keyboard | checked by the user on FVLAN2 (same 0153 network code): moving, typing, re-plugging OK |

## Known issues

- SD card DMA stays off by default (`SDDMA ON` enables it). After 0154, DMA gives no read speed gain; the WK08.BIN read freeze is still open, see [SD_DMA_ISSUE_EN.md](SD_DMA_ISSUE_EN.md).
- With Pi firmware 2026-11-25 one soft reset hung once; not reproduced in 50+ resets since.
- Long idle test still to do (FVREL7 hung once after more than 1 hour idle). The relay now recovers the Pi automatically, so it can run unattended.
- Optimization backlog: [OPTIMIZATION_BACKLOG_ZH.md](OPTIMIZATION_BACKLOG_ZH.md).

## Test bench (added by the user on 2026-11-28)

- Pi 5 V through USB relay CH1 (COM4, PL2303, NC wiring: Pi powered while the relay is idle). This module keeps the relay on only while the serial port is open, so `POWER_CYCLE.bat` does "on → wait N s → off" within one port session. With the supply set to 5.1 V there is no under-voltage warning.
- HDMI capture card index 1; `HDMI_LIVE.bat` opens a shared live window, `hdmi_shot.py` asks it for frames automatically.
