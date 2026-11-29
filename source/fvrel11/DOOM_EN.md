# DOOM XAPP (2026-11-28, Raspberry Pi 3B+ ARM32)

Two desktop shortcuts start Doom with a double-click:

| Shortcut | XAPP | Picture |
| --- | --- | --- |
| DOOM | `Z7DOOM.XAPP` | Window: 320×200 doubled to a 640×400 window, works alongside other windows |
| DOOMF | `Z7DOOMF.XAPP` | Full screen: 320×200 scaled by the GPU (DispmanX layer) to 4:3 full screen |

At boot XDOS installs the `DOOM.APP` / `DOOMF.APP` shortcuts from `SD:/XDOS/INBOX` into `SD:/XDOS/APPS` (0172).

## Game data (IWAD)

Searched in order: `SD:/XDOS/DOOM/freedoom1.wad`, `doom1.wad`, `doom.wad`, `freedoom2.wad`, `doom2.wad`, then `SD:/XDOS/INBOX/freedoom1.wad`, `doom1.wad`. If none is found the window shows a hint.
Tested with Freedoom 0.13.0 `freedoom1.wad` (BSD licence). Saves and settings go to `SD:/XDOS/DOOM/.savegame` and `SD:/XDOS/DOOM/tmp`, created on first start.

## Keys

| Key | Action |
| --- | --- |
| Arrow keys | Move, turn |
| Ctrl | Fire |
| Space | Open / use |
| Shift | Run |
| Alt | Hold: arrows strafe |
| `,` `.` | Strafe |
| Esc | Menu (quit: Quit Game) |
| F1–F12, `-` `=` | Doom's function keys, map zoom |

The window version ends when its window is closed; the full-screen version ends via Quit Game. All memory Doom used is returned.

## Sound

- Output follows Settings → System → Sound output (default 3.5 mm jack, or HDMI), XDOS.CFG `AUDIO=JACK|HDMI`.
- Effects: DMX 16-channel mixer, 44.1 kHz stereo through `xdos_pcm_open()`.
- Music: Chocolate Doom 3.1.0 OPL music player (`i_oplmusic.c`, `midifile.c`); chip emulation by DOSBox DBOPL (0180) at 22050 Hz, doubled to 44.1 kHz.
- Mixing runs every 4 ms on a borrowed secondary core (usually CPU3), not in Doom's own task.

### CPU use (Pi 3B+, in play, CPU3)

| Version | OPL emulator | CPU3 |
| --- | --- | --- |
| 0176 | Nuked OPL3 | ~67 % (shown as 100 % before 0177) |
| 0179 | Nuked OPL3 + silent-operator skip, -O2 | ~43 % |
| 0180 | DOSBox DBOPL, whole Doom -O2 | 3–5 % |

The user accepted 0180's sound and smoothness. Build with `XDOS_DOOM_OPL=nuked` to go back to Nuked OPL3 (with the 0179 optimisation).

## UART diagnostics

- `[DOOM] XDOS sound: stream state …, … bytes queued, … underruns, mixer core N`: audio buffer and dropout count.
- `[DOOM] XDOS doom: state … gametic … time … frames …` (0178): game progress every 2 s, to tell a stall from a running game.

## Kernel APIs used

| API | Purpose |
| --- | --- |
| `xdos_v2_key_state(slot, keys[6])` | Raw keyboard state (modifiers + up to 6 HID usages) |
| `xdos_pcm_open(jack)` | Raw 44.1 kHz stereo 16-bit PCM stream |
| `xdos_overlay_open(w, h, aspect_w, aspect_h)` / `xdos_overlay_frame(rgb565, pitch)` / `xdos_overlay_close()` | Full-screen hardware-scaled layer (DispmanX, layers 200/201) |
| `xdos_audio_jack()` | System default sound output (1 = 3.5 mm, 0 = HDMI) |
| `xdos_core_lend_any()`, `xdos_core_sleep_us()` | Run work on a borrowed core; since 0177 its sleep counts as idle |

## Licences

| Component | Licence | Notes |
| --- | --- | --- |
| doomgeneric (e257a09) | GPL-2.0 | Doom engine; `Z7DOOM.XAPP` and `Z7DOOMF.XAPP` are therefore GPL-2.0 as a whole |
| Chocolate Doom 3.1.0 `i_oplmusic.c`, `midifile.c`, `opl_queue.c` | GPL-2.0+ | OPL music player |
| DOSBox DBOPL (from Chocolate Doom 2.2.1 `opl/dbopl.c`) | GPL-2.0+ | OPL chip emulation (default since 0180) |
| Nuked OPL3 (Chocolate Doom 3.1.0 `opl3.c`) | LGPL-2.1+ | Only with `XDOS_DOOM_OPL=nuked` |
| `apps/doom/` XDOS platform layer | GPL-2.0 (with the XAPP) | `xdos_doom.cpp`, `xdos_doom_sound.c`, `doom_libc.c`, `opl/opl_xdos.c` |
| Freedoom 0.13.0 `freedoom1.wad` | BSD-3-Clause | Game data, not shipped inside the XAPP |

Whoever distributes the Doom XAPPs must offer the matching source (`xapnet/apps/doom` in this repository plus the upstream versions `build-filesv2.sh` fetches).

## Change history

0169 port, 0171 sound, 0172 desktop shortcuts, 0173 full screen, 0174 default sound output, 0175 music, 0176 mixer on a secondary core, 0177 lent-core idle accounting, 0178 progress line, 0179 OPL silent-operator skip, 0180 DBOPL + -O2.
