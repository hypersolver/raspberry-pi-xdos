# XDOS 研發與驗證紀錄

## ⚠ 重要問題追蹤

| 問題 | 狀態 | 詳細 |
| --- | --- | --- |
| 網路電台一直 Buffering、不能播放（XAPP 的 TCP 收資料每段尾端被截掉） | 🟢 已解決（2026-11-28，commit 0190 `ec9f797` `kernel/xdos_net.cpp`）：Circle 的 `CSocket::Receive` 一次交出整個 TCP 段，放不下的部分直接丟掉；XAPP 網路轉送緩衝只有 1024 bytes，約 1034 bytes 的段每段少 10 bytes，MP3 永遠對不上音框。緩衝改 2048 bytes 後電台正常播放。影響所有 XAPP 的 TCP 連線（電台、瀏覽器等） | 診斷：UART `MP3TEST`（0189）與 `[STREAM]` 音框位置記錄（0190） |
| USB 滑鼠、鍵盤用一下就停住（有線網路開著時），重插也沒反應 | 🟢 已解決（2026-11-26，commit 0150 `lan7800_burst.py`，穩定版 FVREL8）：0131 讓 LAN7800 沒資料時回 NAK（BIR），一直掛著的 bulk-in 被 DWC OTG 無限重試，擠掉 hub 後面低速滑鼠／鍵盤的 split 傳輸；BIR 預設關閉。代價：閒置 USB 中斷 120 → 約 8,000 次/秒，16 MiB 下載 5.5–5.9 → 4.4–4.7 MB/s | [問題紀錄、二分法定位與解決方法](USB_INPUT_FREEZE_ZH.md) |
| Wi-Fi SDIO 卡中斷一直成立（假中斷），Wi-Fi 無法改成純中斷接收 | 🟢 已解決（2026-11-26，commit 0137「wlan: fix SDIO card interrupt storm」 `wlan_card_irq.py`）：Arasan 在傳資料時誤鎖 CARD 狀態，改成只在等待時開啟鎖存；Wi-Fi 閒置 CPU0 81.8% → 3.0% | [問題紀錄、分析與解決方法](WIFI_SDIO_IRQ_ZH.md) |
| SD 卡 DMA 寫入偶爾寫壞檔案，有線高速下載寫 SD 時整台卡死 | 🔴 未解決（2026-11-26 開立）；0142 起 SD DMA 預設關閉。2026-11-28 新發現：0154 開了 SD 高速模式（50 MHz）後，32 KB 走 DMA 讀 11.95 MB/s、PIO 12.56 MB/s，**DMA 沒有速度優勢**，所以穩定版維持 PIO；WK08.BIN 讀取卡死仍待查 | [問題紀錄與驗證方法](SD_DMA_ISSUE_ZH.md) |
| 有線閒置時 USB 每秒約 3,800 次中斷（hub 與網卡狀態端點每個 microframe 以 FrameOverrun 失敗、立刻重送） | 🟢 已解決（2026-11-26，commit 0139 `usb_periodic_overrun.py`）：比照 NAK 依端點間隔重試；中斷 3,800 → 120 次/秒 | [CPU 優化紀錄](CPU_OPT_2026-11-26_ZH.md) |
| 偶發下載失敗 `FETCH fail=connect`，開機後第一次下載最常發生 | 🟢 已解決（2026-11-26，commit 0144 `net_port_random.py`）：Circle 每次開機本地 port 都從 60000 開始，重開後會撞到 PC 端仍在 TIME_WAIT 的同一組連線而被拒；改成開機時用硬體亂數決定第一個 port。重開後立刻下載：修正前第 2 次重開兩次都失敗，修正後 5 次重開 10/10 成功 | 本表 |
| Pi 整台卡死：UART 無輸出、滑鼠不動（閒置或使用中都發生過） | 🟢 已解決（2026-11-29，commit 0170 `39b0802` `patches/sched_wake_race.py`）：Circle 排程器 `WakeTasks` 喚醒競爭。修正後 11-28 14:19 至 11-29 02:00 跨多個版本持續監看未再卡死（00:10 一次無輸出是使用者從選單關機，非卡死）。FVREL11 收錄 | [問題紀錄與調查方式](IDLE_HANG_ZH.md) |

> **最新穩定版：FVREL10（2026-11-28）**，見 [FVREL10_ZH.md](FVREL10_ZH.md)；前一版 [FVREL9_ZH.md](FVREL9_ZH.md)。待辦優化：[OPTIMIZATION_BACKLOG_ZH.md](OPTIMIZATION_BACKLOG_ZH.md)。

> 問題解決後，狀態改為 🟢 已解決並註明解決的 commit，詳細原因與修法寫在對應的問題紀錄，方便其他參考的人找到解決方法。

## 已公開的實機基準

| 階段 | 結果 |
| --- | --- |
| 128 列 LVGL 緩衝 | Pi 3B+ 的 1080p 捲動測試完成，透過 EGL VSync 呈現。保留既有回退映像 |
| PXBOOT | 深藍／青綠的 Pixel BBS 開機畫面與桌面共用程式化圖樣。進度依同步啟動階段更新，高解析度放大桌面標題與捷徑字體 |
| PXLAYOUT | 2026-11-21 在 Pi 3B+ 驗證 720p、1080p。每種解析度的九個圖示與九個名稱均可用滑鼠開啟對應 XAPP |

[PXLAYOUT Release](https://github.com/hypersolver/raspberry-pi-xdos/releases/tag/v0.6.2-rc3-xapp6-pxlayout) · [安裝、部署、實測與操作](PXLAYOUT_ZH.md) · [原始碼與建置](PXLAYOUT_SOURCE.md)

MultiCore 為獨立效能預發行版。套件內 Pi 3B+ 的 1080p60 UART 紀錄顯示，官方 Benchmark 平均 17 → 46 FPS，捲動場景 10 → 44 FPS。[功能、安裝與原始數據](MULTICORE_ZH.md)

## 本機實驗映像

以下 IMG 是 Pi 3B+ 的開發測試紀錄。公開下載仍使用 PXLAYOUT。

| 功能 | 實測與目前限制 |
| --- | --- |
| 720p H.264 風景片 | 30 FPS、359 幀全部呈現。一次讀入每個 MP4 樣本並提前上傳紋理後，幀間隔 P95 約 85 ms，最長約 165.8 ms。EGL 換頁呼叫 P95 約 2 ms。解碼層以全 I 幀用的送入順序 FIFO 標記 B 幀影片，造成 166 次輸出時間戳未遞增。排程修正待實測 |
| 1080p H.264 | I420 緩衝對齊 1920×1088，顯示裁為 1920×1080。兩次實機播放都收到 VideoCore 資源錯誤，沒有顯示第一幀 |
| Music XAPP | 原始 44.1 kHz MP3 在 HDMI 與 3.5 mm 都已播至結尾。支援 44.1 kHz、16-bit PCM WAV。ARM 軟體解碼 MP3，音訊由 VideoCore 或直接 PWM 輸出。錄音需外接輸入裝置，目前尚未實作 |
| 3.5 mm 雙聲道排查 | 同一副耳機在 Windows 左右正常。Pi 的 HDMI 可播兩段獨立聲道。Pi 類比仍有單耳問題。AUDIOCHK 透過 UART 讀到 PWM_CTL=0x0000a1a1、PWM_STA=0x00000600、DMAC=0x80000707，GPIO40／41 都是 ALT0。DMA 資料的兩個交錯位置各有 87,360 個獨立有聲影格。數位端已分別送出兩路，插孔端的實際類比波形、接觸狀況和故障原因仍未量測 |

### Music 實驗版操作

將 MP3 或 WAV 放入 SD 根目錄、XDOS/INBOX 或 XDOS/MUSIC。桌面開啟 Music，選檔後按 HDMI 或 3.5 MM，按 STOP 停止。UART 可用 OPEN MUSIC 開啟，AUDIOCHK 另可輸入 AUDIO 讀取 PWM 暫存器與 FIFO 取樣摘要。公開 PXLAYOUT 的 UART 指令見[指令指南](UART_ZH.md)。

## FILECLR

Pi 3B+ 已驗證開機、UART 開啟 Files 和 HDMI 配色。詳見[變更、安裝與實測](FILECLR_ZH.md)。

## FILESV2

Pi 3B+ 已驗證外部 Files V2 與 Notepad 並行。詳見[變更、操作及實測](FILESV2_ZH.md)。

## FVMEDIA

[變更、操作與 Pi 3B+ 實測紀錄](FVMEDIA_ZH.md)。

## FVMNET2

[自適應有線網路變更、操作與 Pi 3B+ 實測](FVMNET2_ZH.md)。
