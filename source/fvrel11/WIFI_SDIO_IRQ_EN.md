# [IMPORTANT ISSUE] Wi-Fi SDIO card interrupt stays asserted (spurious interrupt)

> **Status: 🟢 RESOLVED** (opened and fixed 2026-11-26, commit 0137 "wlan: fix SDIO card interrupt storm", fix in `xapnet/patches/wlan_card_irq.py`)
> Root cause: the Arasan host latches the CARD interrupt status while the driver talks to the card (DAT1 is actually high). Fix: like Linux SDHCI, enable CARD status latching only while waiting for the card. See "Resolution".

Keywords: Raspberry Pi 3B+, BCM43455, CYW43455, SDIO card interrupt storm, spurious SDIO interrupt, Arasan EMMC, bcm2835 sdhci, CARD_INT, DAT1, Circle addon/wlan, Plan9 ether4330, interrupt instead of polling

## Goal

Wake the Wi-Fi receive path by interrupt instead of polling. Wired Ethernet (LAN7800 on USB) already uses interrupts (0131); idle CPU0 busy time dropped from 50% to 3.9%.

## Environment

| Item | Value |
| --- | --- |
| Board | Raspberry Pi 3B+ |
| Wi-Fi chip | BCM43455 on SDIO (GPIO 34–39: CLK, CMD, DAT0–3; DAT1 = GPIO 37) |
| Host controller | Arasan EMMC (bcm2835) |
| Driver | Circle `addon/wlan` (Plan9 `ether4330` port) |
| Baseline | branch `claude/r16b`, commit a1898b5 (0135) |

## Symptoms

- The CARD bit in the controller INTERRUPT register is always set, about 12,250 times per second. That rate matches the software service loop, so the status is stuck rather than the hardware firing that often.
- On every interrupt the card reports nothing pending: Fn0 CCCR Intpend (0x05) = 0 and SDIO core Intstatus = 0.
- Wi-Fi data works: 16 MiB downloaded to SD at 3.40–3.87 MB/s, HTTPS works.
- Result: the Wi-Fi receive task still spins about 12k times per second, which is polling in disguise.
- Note: stock Circle Wi-Fi polls and never uses the card interrupt. This path is new in XDOS.

## Initial assessment

Most likely a **driver or pin-configuration problem, not faulty hardware**: the card reports no interrupt, data transfer is fine, and the rate equals the software loop rate.

| Hypothesis | Description | How to check | Fix direction |
| --- | --- | --- | --- |
| A. No pull-up on DAT1 | GPIO 37 has no pull-up, so DAT1 floats low when the card releases it | STATUS bit 21 (DAT1 level) mostly 0 during interrupts; read GPIO 37 pull setting | Pull-ups on GPIO 35–39 (none on CLK 34) |
| B. Controller status not cleared | Arasan card interrupt is level-triggered; write-1-to-clear has no effect, it must be masked, serviced, then re-enabled. Arasan also may drop a register write that follows another within ~2 SD clock cycles | DAT1 reads 1 during interrupts | Fix mask/re-enable sequence, add delay between register writes |
| C. Other | 4-bit mode interrupt-period handling; CCCR 0x16 4-bit multi-block interrupt (S4MI/E4MI) | — | — |
| D. Hardware | Only after A–C are ruled out | Compare interrupt counts on the same board under Linux | — |

## Diagnostic tools

- `patches/wlan_irq_diag.py`: applied only with `XDOS_WLAN_IRQ_DIAG=1`. Counts `xdos_ci_set`, `xdos_ci_block`, `xdos_ci_dat1low` (STATUS bit 21), `xdos_wl_spur_st`; the kernel prints a `[WLANIRQ]` line.
- `patches/p9_irq_wait.py`: Plan9 `sleep/tsleep/wakeup` use `CSynchronizationEvent` (20 ms safety timeout).

## Test log

| Date | Build | Result |
| --- | --- | --- |
| 2026-11-26 | 0131 | Card interrupt ~12,250/s, Intpend = 0, Intstatus = 0 |
| 2026-11-26 | C177-FVWIQ2 (diagnostic, mode 0 = original) | Loop 13,490/s; latched on entry 13,490/s, still set after W1C 13,490/s; **DAT1 low 0 times** (high at both sample points); idle CPU0 busy 81.8% |
| 2026-11-26 | C177-FVWIQ2 (mode 2 = 2 µs settle after W1C) | Same as mode 0 (12,991/s); rules out reading before the write takes effect |
| 2026-11-26 | C177-FVWIQ2 (mode 1 = Linux style) | Loop 1/s, idle CPU0 busy 3.3%; 16 MiB download network-only 4.16 MB/s, to SD 4.01 MB/s |
| 2026-11-26 | C178-FVREL3 (production fix) | Idle loop 0/s, CPU0 busy 3.0%; 49–74 loops/s while downloading (several frames per loop). Speeds below |

## Resolution

**Conclusion: a driver problem, not hardware.** Hypothesis A (no DAT1 pull-up) is ruled out: the source already enables the pull-up (checked by Codex) and DAT1 measured high every time. Hypothesis B is confirmed.

**Root cause**
- The Plan9 driver's `emmcenable()` sets the status-enable register Irptmask (0x34) to `~0`, so the CARD bit may always latch.
- When the driver talks to the card (CMD52 reading Intpend, CMD53 data), DAT1 carries data and the Arasan host latches the CARD interrupt status during that time, even though the card has nothing pending and DAT1 is high afterwards.
- The receive loop talks to the card on every pass, so every pass re-latches the status. The next pass sees an interrupt and never sleeps: about 13,000 passes per second, i.e. polling in disguise.
- Stock Circle polls, so the problem never showed there.

**Fix** (`xapnet/patches/wlan_card_irq.py`, changes Circle `addon/wlan/emmc.c`; same approach as Linux SDHCI for SDIO card interrupts)
1. `emmcenable()`: Irptmask = `~Cardintr`, so CARD status does not latch by default.
2. `sdiocardintr()`: before waiting, enable the CARD bit in Irptmask, clear stale status, enable Irpten and sleep. After waking (or when not waiting), disable the CARD bit in Irptmask before talking to the card.
3. The card interrupt is level-triggered: if the card really has something pending it is seen as soon as latching is re-enabled, so no wakeup is lost (6 consecutive downloads all succeeded).

**Before and after**

| Item | Before | After |
| --- | --- | --- |
| Wi-Fi receive loop, idle | ~13,000/s | 0/s |
| Wi-Fi idle CPU0 busy | 81.8% | 3.0% |
| 16 MiB download, network only | 4.28 MB/s | 4.36–4.71 MB/s |
| 16 MiB download to SD | 3.40–3.87 MB/s | 3.64–4.01 MB/s |
| 2.2 MiB download to SD | 2.04–2.32 MB/s | 2.37 MB/s |
| Wired (unaffected) | 16 MiB network only 4.28–6.72 MB/s | 4.24 MB/s, to SD 3.33 MB/s |

**Note**: 1 of 12 Wi-Fi downloads failed with `fail=connect` (TCP connection not established, the server never saw the request, frames were still received). This intermittent issue predates the fix (also seen on wired) and is tracked separately.

**Diagnostics kept**: a build with `XDOS_WLAN_IRQ_DIAG=1` accepts UART `WLIRQ 0|1|2` to switch between the variants; the `[WLANIRQ]` line shows loop rate, latch counts and DAT1 level.
