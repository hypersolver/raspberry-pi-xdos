# FVREL8 穩定版（2026-11-26，Raspberry Pi 3B+ ARM32）

`FVREL8.IMG`，SHA256 `8f605775fffbb5461a81e0b288c3569b2c0f9e09477252227353ae22b3e30063`
原始碼：分支 `claude/r16b`，0145–0150（基線 FVREL7 = 0144，commit 7dbf13a）。

## 這版修了什麼

| 項目 | 內容 |
| --- | --- |
| **USB 滑鼠／鍵盤停住（重要）** | 0150：LAN7800 不再用 NAK 回空的 bulk-in，滑鼠鍵盤恢復正常。見 [USB_INPUT_FREEZE_ZH.md](USB_INPUT_FREEZE_ZH.md) |
| 開機加速 | 0145–0147：開機畫面只畫新的一行、不再停 150 ms、INBOX/APPS 一次列目錄、中文字型載入快取加大、關掉 Circle 延遲校正。從 kernel 進入到桌面 2.81 s → 1.19 s |
| 韌體開機設定 | 0148：UART `BOOTCFG GET / key=數字 / UNDO`，可改 boot_delay、uart_2ndstage、initial_turbo、ignore_lcd 等（有範圍檢查，舊檔存 config.pregpu） |
| USB 上電等待 | 0149：`BOOTCFG usbpowerdelay=N` 寫 cmdline.txt（Circle 只接受 200–8000 ms，0 = 移除）。**預設不設**：200 ms 時有鍵盤偵測不到 |
| 開機計時 | 每個開機步驟、網路各階段（net_task_start、eth_link_up、tcpip_init）都有 `[BOOT PERF]` |

## Pi 3B+ 實測（FVREL8）

| 項目 | 結果 |
| --- | --- |
| 開機 | 韌體 3.51 s（Pi 韌體固定，config 調整無效）＋ XDOS 到桌面 1.19 s；滑鼠、鍵盤 4.14 s；網路 7.2–7.5 s（從 kernel 進入起算） |
| 軟體重開 | 連續多次正常 |
| 滑鼠／鍵盤 | 使用者實測：移動、記事本打字、拔插都正常 |
| 有線網路 | 16 MiB 下載 4.4–4.7 MB/s；2.2 MiB 下載存 SD 2.2 MB/s |
| 影片 | 1080p H.264 硬體解碼正常 |
| 中文 | 介面中文字型正常 |

## 已知問題

- 有線閒置 USB 中斷約 8,000 次/秒（修滑鼠鍵盤的代價），待優化。
- 螢幕鍵盤把視窗往上推時，拖曳標題列會讓視窗彈回原位，游標和標題列錯開（待修）。
- 換成 Pi 韌體 2026-11-25 版後，軟體重開曾卡住一次（無 UART/HDMI，拔電恢復），之後連續 10 次正常，原因未明。
- SD 卡 DMA 仍預設關閉（[SD_DMA_ISSUE_ZH.md](SD_DMA_ISSUE_ZH.md)）。
- FVREL7 曾在閒置 1 小時以上時卡住一次，長時間測試延後。
