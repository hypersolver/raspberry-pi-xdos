# FVREL8 stable build (2026-11-26, Raspberry Pi 3B+ ARM32)

`FVREL8.IMG`, SHA256 `8f605775fffbb5461a81e0b288c3569b2c0f9e09477252227353ae22b3e30063`
Source: branch `claude/r16b`, 0145–0150 (baseline FVREL7 = 0144, commit 7dbf13a).

## What changed

| Item | Detail |
| --- | --- |
| **USB mouse/keyboard freeze (important)** | 0150: the LAN7800 no longer NAKs empty bulk-ins; mouse and keyboard work again. See [USB_INPUT_FREEZE_EN.md](USB_INPUT_FREEZE_EN.md) |
| Faster boot | 0145–0147: splash draws only the new line, no 150 ms pause, INBOX/APPS listed once, bigger read cache while the Chinese font loads, Circle delay calibration off. Kernel entry to desktop 2.81 s → 1.19 s |
| Firmware boot options | 0148: UART `BOOTCFG GET / key=number / UNDO` for boot_delay, uart_2ndstage, initial_turbo, ignore_lcd, ... (range-checked, old file kept as config.pregpu) |
| USB power-on wait | 0149: `BOOTCFG usbpowerdelay=N` writes cmdline.txt (Circle accepts 200–8000 ms, 0 = remove). **Not set by default**: at 200 ms a keyboard was not detected |
| Boot timing | `[BOOT PERF]` for every boot step and network stage (net_task_start, eth_link_up, tcpip_init) |

## Measured on a Pi 3B+ (FVREL8)

| Item | Result |
| --- | --- |
| Boot | firmware 3.51 s (fixed Pi firmware time; config options do not change it) + XDOS to desktop 1.19 s; mouse and keyboard 4.14 s; network 7.2–7.5 s (from kernel entry) |
| Soft reset | repeated resets OK |
| Mouse / keyboard | tested by the user: moving, typing in Notepad, re-plugging all OK |
| Wired network | 16 MiB download 4.4–4.7 MB/s; 2.2 MiB download to SD 2.2 MB/s |
| Video | 1080p H.264 hardware decode OK |
| Chinese UI | Chinese font OK |

## Known issues

- ~8,000 USB interrupts/s on an idle wired network (cost of the mouse/keyboard fix), to be optimized.
- While the on-screen keyboard has pushed a window up, dragging its title bar snaps the window back and the pointer no longer matches the title bar (to fix).
- With Pi firmware 2026-11-25 one soft reset hung once (no UART/HDMI, power cycle needed); 10 resets afterwards were fine; cause unknown.
- SD card DMA stays off by default ([SD_DMA_ISSUE_EN.md](SD_DMA_ISSUE_EN.md)).
- FVREL7 hung once after more than 1 hour idle; long tests deferred.
