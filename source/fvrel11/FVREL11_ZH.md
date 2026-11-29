# FVREL11 穩定版候選（2026-11-29，Raspberry Pi 3B+ ARM32）

`FVREL11.IMG`，SHA256 `590fc674d301df4bb4c16359ec0ca6c8b0a929f5b557ccd7419335c83ffcad68`
原始碼：分支 `claude/r16b`，0164–0195，commit `07b2e32`（前一版 FVREL10 = 0163，未公開發行）。同版所有檔案（核心＋24 個 XAPP／捷徑／語言檔）的 SHA256 見同資料夾 `SHA256SUMS.txt`。
FVREL10 擱置，改由這版接續發行。

## 這版改了什麼

| 項目 | 內容 |
| --- | --- |
| 🟢 閒置卡死修正 | 0170：Circle 排程器喚醒競爭（`WakeTasks` 去喚醒還沒進入等待的工作），修正後長時間監看（11-28 14:19 起，多個版本）未再卡死。0167 當機訊息改為先完整送出 UART 再由看門狗重開（`[PANIC]`）。見 [IDLE_HANG_ZH.md](IDLE_HANG_ZH.md) |
| 🟢 XAPP 網路接收每段被截 | 0190：XAPP 的 TCP 轉送緩衝 1024 bytes，Circle 一次給整個 TCP 段、放不下的丟掉，每段少約 10 bytes。改 2048 後網路電台正常播放，所有 XAPP 的 TCP 連線（瀏覽器等）一起修好 |
| DOOM | 0169–0180：Freedoom／DOOM 移植（doomgeneric），桌面捷徑「DOOM」（視窗）與「DOOMF」（GPU 硬體縮放全螢幕），音效＋OPL 背景音樂在副核心混音（CPU3 約 3–5%）。見 [DOOM_ZH.md](DOOM_ZH.md) |
| 聲音 | 0174：設定 → 系統設定 → Sound output 預設輸出（3.5 mm／HDMI），XDOS.CFG `AUDIO=`。0177：借出的副核心睡眠時間算閒置（原顯示 100%）。0192：MP3 播放中切換輸出一次生效。0193：電台切換輸出不重連、不重新緩衝 |
| App 互不干擾 | 0194：XAPP 只能控制自己發出的聲音（MP3 的 STOP 不再停掉電台）。0195：電台只開一個視窗；系統規範：別的 App 佔用聲音時播放被拒，桌面顯示「Sound is in use by …」。頻譜動畫只在發聲的 App 動（0192） |
| 網路電台 | 0187：改成視窗版（880×560）。0183／0186／0188 診斷記錄 `[RADIO]`、`[STREAM]` |
| 設定 | 0182：中文名稱「設定」，分頁「系統設定／網路設定／顯示設定」（`LANG=ZH-TW` 時）。0184：GUI 模式開機 3 秒後自動開啟「啟動程式」（KIOSK=） |
| 桌面 | C22 右下角 XDOS 字樣上亮下略暗（Codex 補丁）。0185：左下角電源選單改用圖示文字大小 |
| SD 卡預取 | 0165／0191：FatFs 讀取預取 32 KB **預設開啟**（UART `READAHEAD 0` 關閉）；4 KB 小塊讀取也有 17 MB/s |
| 測試指令 | `MP3TEST <檔案>`（0189 核心 MP3 解碼器自測）、`PANICTEST`、`READAHEAD n`、`FETCHPIPE`、`FFEXT`、`SDFRAG`、`FILE READ` |
| 限制 | 核心 .bss 已頂到 3 MB XAPP 區；0184 把開機檢查的 13 KB 靜態陣列改用 heap。之後加核心功能要先騰空間，或做成 XAPP |

## Pi 3B+ 實測（FVREL11，2026-11-29）

| 項目 | 結果 |
| --- | --- |
| 部署 | 映像＋24 個檔案經網路傳送，CRC32 全部相符；PC 端 SHA256 與建置端一致 |
| 軟體重開 | 10 次全部正常，每次 12.4 s（`RESET_LOOP.bat`） |
| SD 卡（`SDBENCH`，預取 32 KB） | 讀：4 KB 塊 17.1、32 KB 17.5、64 KB 17.2 MB/s；寫：32 KB 7.8 MB/s；比對 0 錯 |
| 非連續叢集（`SDFRAG`） | PASS，0 錯 |
| MP3 解碼（`MP3TEST`） | 194 個音框全部有聲音，串流路徑 2 聲道正常 |
| 網路電台 | SomaFM Groove Salad 3.5 mm 播放，0 斷音（UART 開視窗、模擬滑鼠點擊） |
| DOOM | 視窗版啟動、進關卡、遊戲時間正常前進；電台播放中開 DOOM，DOOM 的聲音被系統拒絕、遊戲照常（0195 規範） |
| 使用者實測（同程式碼的 FVSET 系列） | 電台視窗版版面、切換電台、HDMI 輸出 OK；DOOM 兩版聲音與背景音樂 OK |

## 尚未驗證／已知問題

- DOOM 存檔與讀檔尚未實測。
- 0193（電台切換輸出不重新緩衝）、0194／0195（App 互不干擾、單一視窗）只做了 UART 自測，尚待使用者在螢幕上確認。
- DOOM 曾有一次進 NEW GAME 停住，之後未重現；0178 的進度記錄可協助追查。
- MP4 播放器只有畫面、沒有音軌（沒有 AAC 解碼），列為新功能。
- SD 卡 DMA 仍預設關閉，見 [SD_DMA_ISSUE_ZH.md](SD_DMA_ISSUE_ZH.md)。
- 待辦：資源申請表（周邊獨佔規範）、混音器、網路串流影像 XAPP、MP4 聲音。

## 安裝

把 `FVREL11.IMG` 與所有 XAPP、`.APP`、`ZH-TW.TXT` 放到 `SD:/XDOS/INBOX/`，選 `FVREL11.IMG` 開機（`xdos-uart.py boot`）。DOOM 需要另外放 `freedoom1.wad`（Freedoom 0.13.0，BSD 授權）到 `SD:/XDOS/INBOX/` 或 `SD:/XDOS/DOOM/`。

## 測試台工具（2026-11-29 更新）

- `HDMI_LIVE.bat` v4：live.jpg 被其他程式讀取時（PermissionError）不再讓視窗停止。
- `IDLE_WATCH.bat` v5：使用者從選單關機後的安靜不再誤判為卡死、不會用繼電器重開。
