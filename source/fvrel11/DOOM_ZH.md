# DOOM XAPP（2026-11-28，Raspberry Pi 3B+ ARM32）

桌面上有兩個 DOOM 捷徑，點兩下即可執行：

| 捷徑 | XAPP | 畫面 |
| --- | --- | --- |
| DOOM | `Z7DOOM.XAPP` | 視窗版：320×200 放大 2 倍成 640×400 視窗，可和其他視窗並用 |
| DOOMF | `Z7DOOMF.XAPP` | 全螢幕版：320×200 由 GPU 硬體縮放（DispmanX 圖層）到 4:3 全螢幕 |

開機時 XDOS 會把 `SD:/XDOS/INBOX` 裡的 `DOOM.APP`／`DOOMF.APP` 捷徑裝到 `SD:/XDOS/APPS`（0172）。

## 遊戲資料（IWAD）

依序尋找：`SD:/XDOS/DOOM/freedoom1.wad`、`doom1.wad`、`doom.wad`、`freedoom2.wad`、`doom2.wad`，再找 `SD:/XDOS/INBOX/freedoom1.wad`、`doom1.wad`。都找不到時視窗會顯示提示。
目前使用 Freedoom 0.13.0 `freedoom1.wad`（BSD 授權）。存檔與設定放在 `SD:/XDOS/DOOM/.savegame`、`SD:/XDOS/DOOM/tmp`，第一次執行時自動建立。

## 按鍵

| 按鍵 | 功能 |
| --- | --- |
| 方向鍵 | 移動、轉向 |
| Ctrl | 開火 |
| 空白鍵 | 開門／使用 |
| Shift | 跑步 |
| Alt | 按住時方向鍵改為側移 |
| `,` `.` | 側移 |
| Esc | 選單（結束遊戲：選單 Quit Game） |
| F1–F12、`-` `=` | Doom 原有功能鍵、縮放地圖 |

視窗版關閉視窗即結束；全螢幕版從選單 Quit Game 結束。結束後 Doom 用過的記憶體全部歸還。

## 聲音

- 輸出依「設定 → 系統 → Sound output」（預設 3.5 mm 耳機孔，可改 HDMI），XDOS.CFG `AUDIO=JACK|HDMI`。
- 音效：DMX 16 聲道混音，44.1 kHz 立體聲，經 `xdos_pcm_open()` 送出。
- 背景音樂：Chocolate Doom 3.1.0 的 OPL 音樂播放（`i_oplmusic.c`、`midifile.c`），晶片模擬用 DOSBox DBOPL（0180），22050 Hz 產生再加倍到 44.1 kHz。
- 混音在借來的副核心（通常 CPU3）上每 4 ms 執行一次，不占 Doom 主程式。

### CPU 使用率（Pi 3B+，遊戲進行中，CPU3）

| 版本 | 音樂模擬 | CPU3 |
| --- | --- | --- |
| 0176 | Nuked OPL3 | 約 67%（0177 前顯示誤為 100%） |
| 0179 | Nuked OPL3＋跳過靜音運算子、-O2 | 約 43% |
| 0180 | DOSBox DBOPL，整個 Doom -O2 | 3–5% |

使用者確認 0180 的音色與流暢度都可以。建置時 `XDOS_DOOM_OPL=nuked` 可改回 Nuked OPL3（含 0179 優化）。

## UART 診斷

- `[DOOM] XDOS sound: stream state …, … bytes queued, … underruns, mixer core N`：音訊緩衝與斷音次數。
- `[DOOM] XDOS doom: state … gametic … time … frames …`（0178）：每 2 秒一行遊戲進度，用來判斷是否停住。

## 相關核心 API

| API | 說明 |
| --- | --- |
| `xdos_v2_key_state(slot, keys[6])` | 原始鍵盤狀態（修飾鍵＋最多 6 個 HID 鍵碼） |
| `xdos_pcm_open(jack)` | 原始 44.1 kHz 立體聲 16-bit PCM 串流 |
| `xdos_overlay_open(w, h, aspect_w, aspect_h)`／`xdos_overlay_frame(rgb565, pitch)`／`xdos_overlay_close()` | 全螢幕硬體縮放圖層（DispmanX，圖層 200/201） |
| `xdos_audio_jack()` | 系統預設聲音輸出（1 = 3.5 mm，0 = HDMI） |
| `xdos_core_lend_any()`、`xdos_core_sleep_us()` | 借副核心執行工作；0177 起睡眠時間計入閒置 |

## 授權

| 元件 | 授權 | 說明 |
| --- | --- | --- |
| doomgeneric（e257a09） | GPL-2.0 | Doom 引擎；因此 `Z7DOOM.XAPP`、`Z7DOOMF.XAPP` 整體為 GPL-2.0 |
| Chocolate Doom 3.1.0 `i_oplmusic.c`、`midifile.c`、`opl_queue.c` | GPL-2.0+ | OPL 音樂播放 |
| DOSBox DBOPL（取自 Chocolate Doom 2.2.1 `opl/dbopl.c`） | GPL-2.0+ | OPL 晶片模擬（0180 起預設） |
| Nuked OPL3（Chocolate Doom 3.1.0 `opl3.c`） | LGPL-2.1+ | 僅 `XDOS_DOOM_OPL=nuked` 建置時使用 |
| `apps/doom/` XDOS 平台層 | GPL-2.0（隨 XAPP） | `xdos_doom.cpp`、`xdos_doom_sound.c`、`doom_libc.c`、`opl/opl_xdos.c` |
| Freedoom 0.13.0 `freedoom1.wad` | BSD-3-Clause | 遊戲資料，不隨 XAPP 散布 |

散布 DOOM XAPP 時須同時提供對應原始碼（本儲存庫 `xapnet/apps/doom` 與建置腳本 `build-filesv2.sh` 下載的上游版本）。

## 修改紀錄

0169 移植、0171 音效、0172 桌面捷徑、0173 全螢幕版、0174 預設聲音輸出、0175 背景音樂、0176 混音移到副核心、0177 借出核心閒置計算、0178 進度診斷行、0179 OPL 靜音運算子跳過、0180 DBOPL＋-O2。
