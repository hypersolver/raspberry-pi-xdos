# [Important issue] USB mouse and keyboard stop after a few seconds (wired network on)

> **Status: 🟢 Resolved** (opened and resolved 2026-11-26, commit 0150, file `xapnet/patches/lan7800_burst.py`, stable build FVREL8)
> Root cause: 0131 made the LAN7800 answer an empty bulk-in with NAK (USB_CFG0.BIR, as Linux lan78xx does) while one bulk-in request is always queued. The Pi's DWC OTG host retries that NAK in hardware without end, occupying the bus, so the split interrupt transfers of low-speed mice/keyboards behind the same hub are starved and stop after a few seconds.
> Fix: BIR is off by default (Circle's setting: an empty bulk-in completes with a zero-length packet); `XDOS_LAN_BIR=1` is kept for tests only.

Search keywords: Raspberry Pi 3B+, LAN7800, lan78xx, USB_CFG0 BIR, bulk-in NAK, DWC OTG, dwc2, split transaction starvation, USB mouse keyboard freeze, Circle, interrupt-driven network receive

## Symptoms

- After boot the mouse moves for a few seconds, then mouse and keyboard stop; one key press on the physical keyboard in Notepad also stops both.
- Unplugging and plugging back has no effect (the hub's port-change notifications are starved too).
- The system is not hung: UART answers, CPU is almost idle, USB SOF interrupts continue (~8,700/s).
- UART `[USB]`: no interrupt-endpoint transfer completes.

## Bisection (Pi 3B+, tested by the user on 2026-11-26)

| Image | Content | Result |
| --- | --- | --- |
| C139 FVPG3 | 0124 | OK |
| C163 FVNET14 | 0128–0130 wired speed | OK |
| C164 FVIRQ1 | 0131 interrupt receive (BIR not yet set) | OK |
| C168 FVIRQ5 | full 0131 (with C165 BIR NAK) | **freezes** |
| C173 FVSDD5 | plus SD DMA groundwork, main-loop WFE | **freezes** |
| C211 FVUSB3 | current code without the 0139 USB overrun fix | **freezes** (0139 not involved) |
| C212 FVUSB4 | current code with only BIR off | **OK** |

`usbpowerdelay` (USB hub power-on wait) and the newer Pi firmware were ruled out too: back at the defaults the freeze remained.

## Fix (0150)

- `patches/lan7800_burst.py`: `XDOS_LAN_BIR` defaults to 0; USB_CFG0 keeps Circle's setting (BIR clear).
- `build-filesv2.sh`: `XDOS_LAN_BIR=1` turns BIR on (tests only; reproduces this issue).
- 0131 interrupt receive is kept: one bulk-in request stays queued and its USB completion wakes the network task.

## Cost (measured on FVREL8)

| Item | BIR on (FVREL7, freezes) | BIR off (FVREL8) |
| --- | --- | --- |
| Idle wired USB interrupts | ~120/s | ~8,000/s (one empty completion per microframe) |
| 16 MiB network download (no SD) | 5.5–5.9 MB/s | 4.4–4.7 MB/s |
| Mouse / keyboard | stop after seconds | work |

## Follow-up (not done)

- Reduce the idle 8,000/s: e.g. delay the next bulk-in after an empty completion (a little more latency for the first packet after idle), or use the LAN7800 interrupt endpoint to signal data.
- Trying NAK again needs DWC OTG scheduling of endlessly NAKing bulk transfers handled first (Linux dwc2 has NAK holdoff-style handling).
