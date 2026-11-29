# Whole-Pi freeze (UART and screen stop) issue record

Status: 🔴 Open (opened 2026-11-28)

## Symptoms

- No UART output at all: commands get no answer, and the `[LAN]`/`[USB]`/`[PROF]` lines printed every 5 s stop too.
- At 10:05 on 2026-11-28 the capture was live (`cap/live.jpg` updated every second) but the mouse pointer did not move, so the whole Pi froze, not only the UART. Screen at the freeze: `cap/hang-1005.jpg` (Notepad open, NOTE.TXT just loaded).
- A power cycle through the relay brings it back.

## Occurrences

| Time | Build | Before the freeze | Notes |
| --- | --- | --- | --- |
| 2026-11-28, between about 03:01 and 03:11 | FVSDT6 (0158) | idle after the 03:01 download test | at the same time the PC relay re-enumerated from COM4 to COM5; screen state unknown |
| 2026-11-28, between 03:48 and 09:04 | FVPIPE1 (0160, FETCHPIPE 0) | idle after the 03:48 10-reset test | the capture program had stopped at 04:06, so no screen evidence |
| 2026-11-28, between about 10:01 and 10:03 | FVPIPE1 (FETCHPIPE 1) | 09:58 downloads and 10:00 FILE READ fine; then the user opened Notepad, typed, pressed Load | capture live, pointer frozen: confirmed whole-Pi freeze |

| 2026-11-28, between about 12:45 and 12:48 | FVREL10 (stable) | after the 12:37 cold boot: 10 resets, SDFRAG, SDBENCH, one download, FILE READ, 20 files of 16 MiB deleted (12:44), then idle | capture live; two frames 27 s apart identical (CPU updates every second and did not change); the user confirmed the pointer was frozen |
After the 09:10 restart it stayed idle about 50 minutes without freezing, so idling alone does not always trigger it.

## Ruled out

- The capture program freezing: at 10:05 `live.jpg` kept updating.
- PC COM ports: COM3/COM5 unchanged at 09:04 and 10:03.

## How it is being investigated

- FVHANG10 (C232) = FVREL10 + `XDOS_HANGMON=1`: when the core 0 main loop has not moved for 3 s, core 3 writes `[HANG] core0 stuck ms=… where=… task=… in_irq=… last_irq=…` straight to the mini UART once a second; the hardware watchdog restarts the Pi about 15 s later.
- PC `IDLE_WATCH.bat` (`tools/mc4/idle_watch.py`): keeps COM3 open and logs every line with a timestamp to `uart-logs/idlewatch-<label>-<time>.log`; 30 s of silence = freeze: the last 80 lines go to `idlewatch-hang-<time>.txt`, the relay power cycles the Pi and watching goes on. Stop: create `COLLAB/jobs/idlewatch.stop`.

## Investigation log

- 2026-11-28 11:06: FVHANG10 restarted itself during the SD stress run, but this was not the real freeze. The diagnostic build fed the watchdog only while more than 5 s were left (meant to keep the 1 s arm of RESET); after SDBENCH stalled the main loop for about 9 s the watchdog was never fed again and reset the Pi about 5 s later. The restart the user saw at 10:55 was most likely the same. 0162 feeds while 2 s or more are left; FVHANG11 (C233) is being checked. Only `XDOS_HANGMON=1` diagnostic builds are affected; stable builds do not run the watchdog.
- SDBENCH and SDFRAG stall the main loop for a few seconds by design, so `[HANG] where=uart` lines during them are expected.

- Observation (2026-11-28 13:00): every confirmed freeze happened on a build **without** HANGMON (FVSDT6, FVPIPE1, FVREL10). The HANGMON diagnostic builds FVHANG10/11/12 ran about 3 hours in total (user use, SD stress, pure idle, and a replay of the 12:37 sequence) without a freeze. The only differences: the main loop feeds the watchdog once a second, and core 3 reports a stuck core 0. 0166 adds `XDOS_HANGMON=2` (report only, no watchdog); FVHANGP1 (C237) is being watched from 13:01 to tell whether the watchdog code happens to avoid the freeze or it was luck.

- **Key finding (2026-11-28 13:15): the freeze is a Circle panic.** FVHANGP1 froze at 13:09:50 and FVHANG11 at 12:00:35 (the watchdog restarted that one at 12:00:55; I had missed it). Both times the last UART bytes were `ESC[1m00:08` / `ESC[1m00:45`. Circle's CLogger prefixes `ESC[1m` only for LogPanic, followed by the uptime (min:sec). On a panic CLogger writes the whole line into the interrupt-driven TX ring buffer, then halts every core with interrupts off (`HaltAll()`), so only the ~9 characters already in the FIFO go out and the message itself is lost; core 3 is halted too, hence no `[HANG]` report. The earlier impression that diagnostic builds never freeze was wrong.
- 0167: a CLogger panic handler drains the TX buffer by polling (`Flush()` without interrupts or the lock once `xdos_serial_panic` is set), prints `[PANIC] … restarting in 2 s`, and lets the watchdog restart the Pi 2 s later, so the next panic leaves its full message and recovers by itself. UART `PANICTEST` check: `00:00:23.83 panictest: …` printed in full, restart 2 s later. FVPANIC2 (C239) is watched from 13:24 for the next panic message.

- **Full panic message caught (2026-11-28 13:55:26, FVPANIC2, 31 minutes after boot, idle)**: `scheduler.cpp(413): assertion failed: pTask->GetState () == TaskStateBlocked || pTask->GetState () == TaskStateBlockedWithTimeout`. A Circle scheduler race: after `CSynchronizationEvent::WaitWithTimeout()` times out, `GetNextTask()` makes the task Ready but the task only removes itself from the event's wait list when it runs again; if the event is `Set()` in that window (XDOS sets events from the LAN7800 bulk-in, SD done and Wi-Fi interrupts), `WakeTasks()` meets a Ready task and asserts, stopping the Pi. Since 0153 the net task waits with timeouts and is woken from interrupts very often, which made the window much more likely.
- **Fix 0170** (`patches/sched_wake_race.py`): `WakeTasks()` skips a task already woken by its timeout (Ready) and unlinks it instead of stopping; counter `xdos_sched_wake_ready` shown as UART `[IRQS] … wakerace=`. Being verified (from FVDOOM5).
- **🟢 Closed 2026-11-29**: watched from 11-28 14:19 to 11-29 02:00 over several builds (FVDOOM, FVSET, FVREL11) with no hang; one 30 s silence at 00:10 was the user's Shutdown from the menu (IDLE_WATCH v5 no longer mistakes it). In FVREL11.
## Resolution

(Open. When resolved: root cause, files and commit, how it was verified and the result.)
