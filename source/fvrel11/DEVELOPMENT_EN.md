# XDOS development and validation

## ⚠ Important issue tracker

| Issue | Status | Details |
| --- | --- | --- |
| Internet radio stuck at Buffering, never plays (XAPP TCP receive cut the tail of every segment) | 🟢 Resolved (2026-11-28, commit 0190 `ec9f797` `kernel/xdos_net.cpp`): Circle's `CSocket::Receive` hands over one whole TCP segment and drops what does not fit; the XAPP network pump buffer was 1024 bytes, so ~1034-byte segments lost 10 bytes each and the MP3 never synced. With 2048 bytes the radio plays. Affected every XAPP TCP connection (radio, browser, ...) | Diagnosis: UART `MP3TEST` (0189) and the `[STREAM]` frame-header log (0190) |
| USB mouse and keyboard stop after a few seconds with the wired network on; re-plugging does not help | 🟢 Resolved (2026-11-26, commit 0150 `lan7800_burst.py`, stable build FVREL8): 0131 made the LAN7800 NAK empty bulk-ins (BIR); the always-queued bulk-in is retried by the DWC OTG host without end and starves the split transfers of low-speed mice/keyboards behind the hub; BIR is now off by default. Cost: idle USB interrupts 120 → ~8,000/s, 16 MiB download 5.5–5.9 → 4.4–4.7 MB/s | [Issue record, bisection and fix](USB_INPUT_FREEZE_EN.md) |
| Wi-Fi SDIO card interrupt stays asserted (spurious interrupt); Wi-Fi receive could not be purely interrupt-driven | 🟢 Resolved (2026-11-26, commit 0137 "wlan: fix SDIO card interrupt storm" `wlan_card_irq.py`): the Arasan host latched CARD status during transfers; latching is now enabled only while waiting. Wi-Fi idle CPU0 81.8% → 3.0% | [Issue record, analysis and resolution](WIFI_SDIO_IRQ_EN.md) |
| SD card DMA writes occasionally corrupt files; the Pi freezes during fast wired downloads to SD | 🔴 Open (2026-11-26); since 0142 SD DMA is off by default. New on 2026-11-28: with SD high speed (50 MHz, 0154) a 32 KB DMA read gives 11.95 MB/s vs PIO 12.56 MB/s, so **DMA brings no speed gain** and stable builds stay on PIO; the WK08.BIN read freeze is still open | [Issue record and how to verify](SD_DMA_ISSUE_EN.md) |
| Idle wired network: ~3,800 USB interrupts/s (hub and LAN status endpoints failed with FrameOverrun every microframe and were re-submitted at once) | 🟢 Resolved (2026-11-26, commit 0139 `usb_periodic_overrun.py`): re-poll after the endpoint interval, as for NAK; 3,800 → 120 interrupts/s | [CPU optimization record](CPU_OPT_2026-11-26_EN.md) |
| Intermittent download failure `FETCH fail=connect`, mostly the first download after boot | 🟢 Resolved (2026-11-26, commit 0144 `net_port_random.py`): Circle started every boot at local port 60000, so right after a reboot it reused a connection the PC still held in TIME_WAIT and the SYN was refused; the first port is now hardware-random. Download right after reboot: before, both failed after the 2nd reboot; after, 10 of 10 over 5 reboots | this table |
| Whole Pi freezes: no UART output, mouse pointer frozen (seen idle and in use) | 🟢 Resolved (2026-11-29, commit 0170 `39b0802` `patches/sched_wake_race.py`): Circle scheduler `WakeTasks` wake race. Watched from 11-28 14:19 to 11-29 02:00 over several builds with no hang (one silent period at 00:10 was the user's Shutdown from the menu). In FVREL11 | [Issue record and how it is investigated](IDLE_HANG_EN.md) |

> **Latest stable build: FVREL10 (2026-11-28)**, see [FVREL10_EN.md](FVREL10_EN.md); previous [FVREL9_EN.md](FVREL9_EN.md). Optimization backlog: [OPTIMIZATION_BACKLOG_ZH.md](OPTIMIZATION_BACKLOG_ZH.md).

> When an issue is fixed, mark it 🟢 Resolved with the fixing commit, and write the root cause and fix in its issue record so others can find the solution.

PXLAYOUT is the public prerelease. Raspberry Pi 3B+ testing passed at 720p and 1080p, including icon and label clicks for all nine desktop shortcuts. PXBOOT and the 128-row LVGL build were retained as rollback baselines. See the [release guide](PXLAYOUT_EN.md).

## Experimental media builds

| Work | Test result and remaining issue |
| --- | --- |
| 720p H.264 playback | All 359 frames of the 30 FPS test clip were presented. P95 frame interval was about 85 ms and the maximum was about 166 ms. The EGL swap call had a P95 of about 2 ms. The inherited all-intra timestamp FIFO assigned timestamps in input order to B-frame output, producing 166 non-increasing presentation timestamps. A scheduling fix remains to be validated. |
| 1080p H.264 playback | The I420 buffer was aligned to 1920×1088 and the visible image cropped to 1920×1080. VideoCore reported a resource error in both trials before the first frame was displayed. |
| Music XAPP | A 44.1 kHz MP3 played to completion over HDMI and the 3.5 mm jack. The prototype also supports 16-bit PCM WAV at 44.1 kHz. It decodes MP3 on ARM. Recording has not been implemented and requires an external input device. |
| 3.5 mm stereo investigation | Separate left and right signals were audible over HDMI. UART showed both PWM channels enabled and distinct signals in both DMA FIFO positions. The physical cause of the single-ear analogue output was not established. |

Experimental images and commands are distinct from the public PXLAYOUT release. OPEN MUSIC and the AUDIO probe are available only on the corresponding development images.

## Core image and optimization candidates

The released kernel is 1,491,628 bytes. Its .text is 1,240,776 bytes and its .rodata is 249,288 bytes. The 157,108-byte .bss and the 1 MiB XAPP address-space reservation are allocated in RAM. The XAPP execution slot within that reservation is 320 KiB. Debug sections are available in the ELF for diagnosis and excluded from the IMG.

1. Remove unused MP4 muxing functions from the playback build and check that demuxing still works.
2. Audit LVGL pixel formats and font imports. The six linked Montserrat font sizes account for about 108 KiB, and external demos use linked resources.
3. Check whether OpenVG can be removed from the shared EGL/GLES2 client while keeping hardware VSync and VSyncOpt fallback.
4. Profile runtime RAM separately. A 1920×1080 RGB565 canvas takes about 3.96 MiB, and two 128-row partial refresh buffers take about 0.94 MiB.

The sizes describe the current build. Savings require a rebuilt image and regression testing with its matching XAPPs.

## FILECLR

Pi 3B+ boot, Files launch over UART, and the HDMI color fix were verified. See [changes, installation and test results](FILECLR_EN.md).

## FILESV2

External Files V2 and Notepad ran concurrently on Pi 3B+. See [changes, operation and test records](FILESV2_EN.md).

## FVMEDIA

[Changes, operation and Pi 3B+ test record](FVMEDIA_EN.md).

## FVMNET2

[Adaptive Ethernet changes, operation and Pi 3B+ measurements](FVMNET2_EN.md).
