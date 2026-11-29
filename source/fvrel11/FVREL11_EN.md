# FVREL11 stable candidate (2026-11-29, Raspberry Pi 3B+ ARM32)

`FVREL11.IMG`, SHA256 `590fc674d301df4bb4c16359ec0ca6c8b0a929f5b557ccd7419335c83ffcad68`
Source: branch `claude/r16b`, 0164–0195, commit `07b2e32` (previous: FVREL10 = 0163, not published). SHA256 of every file of this build (kernel + 24 XAPPs / shortcuts / language file) in `SHA256SUMS.txt` next to it.
FVREL10 stays on hold; this build replaces it.

## What changed

| Item | Details |
| --- | --- |
| 🟢 Idle hang fixed | 0170: Circle scheduler wake race (`WakeTasks` woke a task not yet waiting); no hang since in long watching (from 11-28 14:19, several builds). 0167: panic text is flushed to UART before the watchdog restarts (`[PANIC]`). See [IDLE_HANG_EN.md](IDLE_HANG_EN.md) |
| 🟢 XAPP TCP receive cut every segment | 0190: the XAPP TCP pump buffer was 1024 bytes; Circle hands over one whole segment and drops what does not fit, ~10 bytes per segment. With 2048 the internet radio plays; every XAPP TCP connection (browser, ...) is fixed too |
| DOOM | 0169–0180: Freedoom / DOOM port (doomgeneric), desktop shortcuts "DOOM" (window) and "DOOMF" (GPU-scaled full screen), effects + OPL music mixed on a secondary core (CPU3 ~3–5 %). See [DOOM_EN.md](DOOM_EN.md) |
| Sound | 0174: Settings → System → Sound output default (3.5 mm / HDMI), XDOS.CFG `AUDIO=`. 0177: a lent core's sleep counts as idle (was shown as 100 %). 0192: switching output while an MP3 plays works in one press. 0193: the radio switches output without reconnecting or re-buffering |
| Apps stay separate | 0194: an XAPP controls only its own sound (MP3 STOP no longer stops the radio). 0195: one radio window; system rule: a play request while another app has the sound is refused and the desktop says "Sound is in use by ...". The spectrum moves only in the app that plays (0192) |
| Internet radio | 0187: windowed (880×560). 0183 / 0186 / 0188 diagnostics `[RADIO]`, `[STREAM]` |
| Settings | 0182: Chinese name 設定, tabs 系統設定 / 網路設定 / 顯示設定 (with `LANG=ZH-TW`). 0184: in GUI mode the startup app (KIOSK=) opens 3 s after boot |
| Desktop | C22 XDOS watermark brighter at the top (Codex patch). 0185: the power menu uses the icon label size |
| SD read-ahead | 0165 / 0191: FatFs read-ahead 32 KB **on by default** (UART `READAHEAD 0` turns it off); 4 KB reads also reach 17 MB/s |
| Test commands | `MP3TEST <file>` (0189 kernel MP3 decoder self-test), `PANICTEST`, `READAHEAD n`, `FETCHPIPE`, `FFEXT`, `SDFRAG`, `FILE READ` |
| Limit | The kernel .bss has reached the 3 MB XAPP area; 0184 moved a 13 KB boot-check array to the heap. New kernel features need room first, or go into an XAPP |

## Pi 3B+ results (FVREL11, 2026-11-29)

| Item | Result |
| --- | --- |
| Deployment | Image + 24 files over the network, all CRC32 match; PC SHA256 equals the build |
| Soft resets | 10 of 10 OK, 12.4 s each (`RESET_LOOP.bat`) |
| SD card (`SDBENCH`, read-ahead 32 KB) | Read: 4 KB blocks 17.1, 32 KB 17.5, 64 KB 17.2 MB/s; write 32 KB 7.8 MB/s; 0 compare errors |
| Fragmented clusters (`SDFRAG`) | PASS, 0 errors |
| MP3 decode (`MP3TEST`) | All 194 frames give samples; stream path stereo OK |
| Internet radio | SomaFM Groove Salad on 3.5 mm, 0 underruns (window opened and button clicked over UART) |
| DOOM | Window version starts, enters a level, game time advances; with the radio playing, DOOM's sound is refused by the system and the game runs on (0195 rule) |
| User tests (same code, FVSET builds) | Radio window layout, station change, HDMI output OK; DOOM sound and music OK in both versions |

## Not yet verified / known issues

- DOOM save and load not tested yet.
- 0193 (radio output switch keeps the buffer) and 0194 / 0195 (apps separate, single window) were only self-tested over UART; the user still has to confirm on screen.
- DOOM once stopped at NEW GAME and has not happened again; the 0178 progress line helps if it does.
- The MP4 player has picture but no sound track (no AAC decoder): planned feature.
- SD DMA is still off by default, see [SD_DMA_ISSUE_EN.md](SD_DMA_ISSUE_EN.md).
- Planned: resource claim table (exclusive peripherals), audio mixer, network video XAPP, MP4 sound.

## Install

Put `FVREL11.IMG` and every XAPP, `.APP` and `ZH-TW.TXT` into `SD:/XDOS/INBOX/` and boot `FVREL11.IMG` (`xdos-uart.py boot`). DOOM also needs `freedoom1.wad` (Freedoom 0.13.0, BSD licence) in `SD:/XDOS/INBOX/` or `SD:/XDOS/DOOM/`.

## Bench tools (2026-11-29)

- `HDMI_LIVE.bat` v4: a locked live.jpg (PermissionError) no longer stops the viewer.
- `IDLE_WATCH.bat` v5: silence after the user's Shutdown is not taken for a hang and does not power cycle.
