# [IMPORTANT ISSUE] SD card DMA writes occasionally corrupt files; the Pi freezes under load

> **Status: 🔴 OPEN** (opened 2026-11-26). Workaround: since 0142 SD DMA is off by default (`SDDMA=OFF`, PIO); `SDYIELD=ON` stays.
> When fixed, change the status to **🟢 RESOLVED**, fill in "Resolution", and update the issue table at the top of the [development log](DEVELOPMENT_EN.md).

Keywords: Raspberry Pi 3B+, BCM2837, SDHOST, bcm2835 sdhost DMA, DREQ 13, DMA lite channel, SD card write corruption, system freeze, bus hang, Circle CDMAChannel SetupIOWrite, TI_SRC_WIDTH

## Background

0132 moved SD multi-block transfers to DMA (Circle's SDHOST driver copied every word with the CPU in the interrupt handler); 0135 switched to a DMA lite channel and enabled it by default.

## Symptoms

1. **Corrupted files**: on 2026-11-26 three uploads of a 2.2 MB kernel image (FVCPU5, FVHANG1, FVHANG2) arrived with a correct network CRC, but re-reading the file from SD gave a different CRC and BOOT refused it.
   - Re-reading with `SDDMA OFF` (PIO) still mismatched: the file on the card really was bad.
   - Writing the same image again with PIO (FVHANG3) was correct.
   - Later 5–9 DMA writes each of 2.2 MB / 16 MiB test files (also after a cold boot) were all correct: intermittent and hard to reproduce.
2. **Whole-system freeze**: wired download at ~4 MB/s while writing to SD froze the Pi 2 times in 22 writes. The hang monitor (0141) showed core 3 stopped too; the watchdog rebooted 15–30 s later. This looks like a bus hang, not one stuck task.
   - Same test with PIO: 14 writes in a row, all fine.
   - Network-only downloads (no SD writes): 15+ in a row, all fine.

| Write path | 16 MiB wired download to SD | Result |
| --- | --- | --- |
| DMA (0135 default) | 3.4–4.5 MB/s | 2 freezes in 22 writes, plus 3 corrupted files |
| PIO (0142 default) | 3.5–3.9 MB/s | 14 of 14 fine |

Speed is about the same: with `SDYIELD` the CPU does other work while it waits for the card, so the CPU time DMA saves matters little for download speed.

## Suspects (not verified)

> The 0143 32-bit width change is in the source (`xapnet/patches/sd_dma_narrow.py`) and the write stress test improved clearly, but the WK08 read freeze is unexplained, so SD DMA stays off by default.

1. **Write width**: Circle's `CDMAChannel::SetupIOWrite()` sets `TI_SRC_WIDTH` (128-bit reads from memory) into the 32-bit SDHOST FIFO. Linux's `bcm2835` sdhost driver configures 4-byte width. If one DREQ lets four words through while the FIFO has room for one, it overflows. → Clear `TI_SRC_WIDTH` in the control block for writes and retest.
2. **DMA lite channel**: lower bandwidth, competing on the bus with USB (DWC OTG's own DMA) and Wi-Fi (Plan9 driver on a normal channel).
3. **DREQ vs SDHOST state**: DMA starts right after SDCMD is written; a mismatch between the FIFO threshold (`FIFO_WRITE_THRESHOLD` 4) and DMA pacing could overflow or stall.

## How to verify

- `SDDMA ON` over UART, then write 16 MiB test files (`NET_SPEED_BIG.bat`, new names) 20+ times.
- FETCH each file again under the same name: identical content returns `FETCH DONE` at once (get->done 0.00 s), different content is refused.
- Use a hang-monitor build (`XDOS_HANGMON=1`): on a freeze the watchdog reboots the Pi, no power cycle needed.
- Note: same-name verification reads the whole file synchronously inside the UART command (16 MiB ~7.5 s); `net_speed.py` status polls get `@XDOS ERROR` meanwhile and the tool reports a failure. The final `FETCH DONE` is what counts.

## Test log

| Date | Build | Result |
| --- | --- | --- |
| 2026-11-26 | FVCPU2 / FVREL4 (DMA) | 3 corrupted image uploads |
| 2026-11-26 | FVHANG4 (DMA) | wired download to SD: froze on the 2nd and 14th write |
| 2026-11-26 | FVHANG4 (PIO) | wired download to SD: 14 of 14 fine |
| 2026-11-26 13:40 | FVSDW1 (0143: 32-bit source width for DMA writes, `sd_dma_narrow.py`) | DMA wired download to SD: **29 of 29 fine** (wide version: 2 freezes in 22); DMA counter 38,912 confirms DMA was used |
| 2026-11-26 13:45 | FVSDW1 read-back verification | Same-name re-fetch: WK01, WK15, WK22 correct; **verifying WK08 froze the whole Pi, once with DMA reads and once with PIO reads, both on WK08** (watchdog rebooted). WK08 was already slow to write (7.45 s vs ~4 s). The file's data or FAT chain may be bad and reading a certain block may stall SDHOST and the bus. WK08.BIN is kept in `SD:/XDOS/INBOX` as a reproducer: do not delete |
| 2026-11-28 01:47 | FVSDD6 (0154 SD 50 MHz + SDBENCH 32 KB, `SDDMA ON`) | `SDBENCH` (8 MB, byte compare 0 errors): 32 KB blocks (DMA lite for sure) read 11.95 MB/s, write 5.29 MB/s; same build with PIO read 12.56 MB/s, write 4.86 MB/s. 64 KB requests exceed the lite channel limit (65,024 bytes) and fall back to PIO. **DMA brings no read speed gain**; the read limit is not PIO (likely the card itself or the fixed per-command cost). Decision: stable FVREL9 stays on PIO |
| 2026-11-28 02:47 | FVSDT3B (0156 FatFs across contiguous clusters, up to 128 KB) -> FVSDT4 (0157 cap 32 KB) | The bottleneck is FatFs cutting every transfer at the 8 KB cluster boundary (about 0.27 ms fixed cost per SD command), not PIO itself. 0156 merges contiguous clusters into one request: 64 KB read 11.9 -> 18.6 MB/s. **But a 128 KB PIO request runs inside the sdhost IRQ handler; one write blocks for about 9.8 ms, starving USB low-speed split transfers, so the mouse froze during SDBENCH** (FFEXT 0 control did not, confirmed by the user). 0157 caps requests at 32 KB (about 2.8 ms per write): 64 KB read 18.8 MB/s, write 8.6 MB/s, mouse fine during SDBENCH (confirmed by the user). `FFEXT 1 <KB>` changes the cap at run time (4-128) |
| 2026-11-28 03:05 | FVSDT6 (0158 adds `SDFRAG` non-contiguous cluster regression) | `SDFRAG`: files A and B written interleaved (A in runs of 1-23 clusters, B one cluster), so A's chain has contiguous runs of every length on both sides of the request cap. Read back with 64 KB, 50,000 (unaligned) and 192 KB blocks; A overwritten in place with 192 KB writes (following the existing fragmented chain) and read back; B deleted, C written; A checked again. Every byte is derived from its file offset, so misplaced, repeated or missing clusters are caught. Caps 8 / 32 / 128 KB: all **PASS, 0 bad bytes**. Network download 16 MiB to SD: 4.0-5.5 MB/s (FFEXT 0 in the same session 3.9 MB/s; runs vary a lot and differ from the 6.8-7.4 MB/s seen with 0156, cause open); same-name re-fetch compares identical |
| 2026-11-28 03:40 | FVSDT7 (0159 adds `FILE READ <path>`: whole-file read, CRC32, offset and cluster every 1 MB) | `SD:/XDOS/INBOX/WK08.BIN` is now 16 MiB with CRC32 08C1C93F, the same as `NETTEST\BIG16.BIN` on the PC, so the original 2.2 MB WK08 from the 11-26 freeze was overwritten by a later same-name download and that evidence is gone. 3 PIO reads and 2 reads with `SDDMA ON` (dma count 1024, so DMA really ran, 32 KB each) were all correct with no freeze, about 15 MB/s. The WK08 freeze cannot be reproduced now; if it happens again, `FILE READ` shows the last offset and cluster reached |

## Resolution

(Not resolved yet. When fixed, record: root cause, files and commit, stress-test count and result, speed.)
