# FVREL10 stable build (2026-11-28, Raspberry Pi 3B+ ARM32)

`FVREL10.IMG`, SHA256 `5983ee7567da38e38f138ef40aed6bd9a69f41f463f0d35a3f9b905670510fe1`
Source: branch `claude/r16b`, 0156–0163 (previous stable FVREL9 = 0155; commit 96d8db8). SHA256 of every file of this build (kernel and XAPPs): `ALL_SHA256SUMS.txt`.

## What changed

| Item | Change |
| --- | --- |
| Faster SD reads and writes | 0156: FatFs cut every transfer at the 8 KB cluster boundary (about 0.27 ms fixed cost per SD command); contiguous clusters now go out as one request. 0157: at most 32 KB per request (with 128 KB one write held the interrupt for about 10 ms and the USB mouse stalled; reduced after the user checked). UART `FFEXT 0\|1 [KB]` changes it at run time (4–128 KB) |
| Download receive and write overlap | 0160/0161: downloads use two buffers and a writer task, so network receive and SD writes run together, **on by default** (UART `FETCHPIPE 0\|1`). The user checked mouse and keyboard during downloads |
| System Status every second | 0163: CPU0–3 in the top-right panel update every second instead of every 5 s (UART `[PROF]` stays at 5 s) |
| Test commands | 0158 `SDFRAG`: non-contiguous cluster regression (interleaved writes, unaligned and large reads, in-place overwrite along a fragmented chain, write after delete, byte compare). 0159 `FILE READ <path>`: whole-file read, CRC32, position every 1 MB |
| Diagnostic watchdog | 0162: `XDOS_HANGMON=1` builds stopped feeding the watchdog after a main-loop stall of 10 s or more; fixed (diagnostic builds only) |

## Pi 3B+ results (FVREL10, 2026-11-28)

| Item | Result |
| --- | --- |
| Soft reset | 10 of 10 fine (`RESET_LOOP.bat`) |
| Cold boot (relay, 5 s off) | fine |
| SD card (`SDBENCH`) | 64 KB read 17.4 MB/s, write 7.7 MB/s (FVREL9: 32 KB read 12.7, write 4.9); byte compare 0 errors |
| Non-contiguous clusters (`SDFRAG`) | PASS, 0 errors (the same code passes with caps 8 / 32 / 128 KB) |
| Wired download, 16 MiB to SD | 5.1 MB/s, `FILE READ` CRC32 08C1C93F equals the PC file (other runs the same day 4.8–6.8 MB/s, set mostly by the card's write speed); receive only 8.0 MB/s |
| Mouse / keyboard | user checked: no stall during SD tests (0157) or downloads (FETCHPIPE 1) |
| Long watch | diagnostic builds of the same code FVHANG11/12: 15 SD stress rounds and 29 minutes idle, no freeze, no restart |

## Known issues

- **Whole-Pi freeze (🔴 open)**: confirmed once on 2026-11-28 (10:05, FVPIPE1); twice more the UART went silent after long idle. About 2 hours of watching since then did not reproduce it. The user chose to release this build and handle it when it happens again. See [IDLE_HANG_EN.md](IDLE_HANG_EN.md). To catch where it stops, use an `XDOS_HANGMON=1` diagnostic build with `IDLE_WATCH.bat`.
- SD card DMA stays off by default. The original WK08.BIN was overwritten, so its read freeze cannot be reproduced; see [SD_DMA_ISSUE_EN.md](SD_DMA_ISSUE_EN.md).
- Optimization backlog: [OPTIMIZATION_BACKLOG_ZH.md](OPTIMIZATION_BACKLOG_ZH.md); a Doom port (after BMDS) is queued behind the freeze issue.

## Test bench tools (updated 2026-11-28)

- Relay: after USB re-enumeration it may become COM5; the port is set in `COLLAB/jobs/relay_port.txt`.
- `HDMI_LIVE.bat`: finds the capture device automatically and searches again if it drops; status in `cap/hdmi_live_status.txt`; `HDMI_LIVE.bat 2` forces a device.
- `IDLE_WATCH.bat` (`tools/mc4/idle_watch.py`): long UART log; 30 s without output = freeze, power cycle through the relay; reconnects if COM3 drops; commands through `COLLAB/jobs/idlewatch_cmd.txt`.
