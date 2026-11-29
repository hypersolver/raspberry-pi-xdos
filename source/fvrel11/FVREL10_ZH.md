# FVREL10 穩定版（2026-11-28，Raspberry Pi 3B+ ARM32）

`FVREL10.IMG`，SHA256 `5983ee7567da38e38f138ef40aed6bd9a69f41f463f0d35a3f9b905670510fe1`
原始碼：分支 `claude/r16b`，0156–0163（前一版 FVREL9 = 0155，commit 96d8db8）。同版所有檔案（核心＋XAPP）的 SHA256 見 `ALL_SHA256SUMS.txt`。

## 這版改了什麼

| 項目 | 內容 |
| --- | --- |
| SD 卡讀寫加速 | 0156：FatFs 原本把每次傳輸切在 8 KB 叢集邊界（每個 SD 指令固定約 0.27 ms），改為連續叢集合併成一次請求。0157：每次最多 32 KB（128 KB 時一次寫入在中斷裡占約 10 ms，USB 滑鼠會卡住，使用者確認後改小）。UART `FFEXT 0\|1 [KB]` 可即時調整（4–128 KB） |
| 下載收寫重疊 | 0160／0161：下載改為雙緩衝＋寫入工作，網路接收和寫 SD 同時進行，**預設開啟**（UART `FETCHPIPE 0\|1`）。使用者確認下載期間滑鼠鍵盤不卡 |
| System Status 每秒更新 | 0163：右上角 CPU0–3 由 5 秒改為每 1 秒更新（UART 的 `[PROF]` 仍每 5 秒） |
| 測試指令 | 0158 `SDFRAG`：非連續叢集回歸（交錯寫檔、不對齊與大區塊讀回、沿破碎鏈原地覆寫、刪檔後再寫，逐位元組比對）。0159 `FILE READ <路徑>`：整檔讀取、CRC32、每 1 MB 回報位置 |
| 診斷版看門狗 | 0162：`XDOS_HANGMON=1` 診斷版在主迴圈停 10 秒以上後不再餵看門狗的錯誤已修正（只影響診斷版） |

## Pi 3B+ 實測（FVREL10，2026-11-28）

| 項目 | 結果 |
| --- | --- |
| 軟體重開 | 10 次全部正常（`RESET_LOOP.bat`） |
| 冷開機（繼電器斷電 5 s） | 正常 |
| SD 卡（`SDBENCH`） | 64 KB 讀 17.4 MB/s、寫 7.7 MB/s（FVREL9：32 KB 讀 12.7、寫 4.9）；比對 0 錯 |
| 非連續叢集（`SDFRAG`） | PASS，0 錯（同程式碼在上限 8／32／128 KB 都 PASS） |
| 有線下載 16 MiB 存 SD | 5.1 MB/s，`FILE READ` CRC32 08C1C93F 與 PC 原檔相同（同場其他輪 4.8–6.8 MB/s，主要受卡片寫入速度影響）；只收不寫 8.0 MB/s |
| 滑鼠／鍵盤 | 使用者確認 SD 測試期間（0157）與下載期間（FETCHPIPE 1）都不卡 |
| 長時間監看 | 同程式碼的診斷版 FVHANG11／12：SD 壓力 15 輪＋純閒置 29 分鐘，無卡死、無重開 |

## 已知問題

- **Pi 整台卡死（🔴 未解決）**：2026-11-28 確認一次（10:05，FVPIPE1），另有兩次長時間閒置後 UART 無回應。之後約 2 小時監看沒有重現。使用者決定先發行這版，再發生時處理。見 [IDLE_HANG_ZH.md](IDLE_HANG_ZH.md)。需要抓卡死位置時，用 `XDOS_HANGMON=1` 建置的診斷版加 `IDLE_WATCH.bat`。
- SD 卡 DMA 仍預設關閉。WK08.BIN 原始檔已被覆蓋，讀取卡死無法重現，見 [SD_DMA_ISSUE_ZH.md](SD_DMA_ISSUE_ZH.md)。
- 待辦優化見 [OPTIMIZATION_BACKLOG_ZH.md](OPTIMIZATION_BACKLOG_ZH.md)；Doom 移植（參考 BMDS）排在卡死問題之後。

## 測試台工具（2026-11-28 更新）

- 繼電器：USB 重新列舉後可能變成 COM5，埠號寫在 `COLLAB/jobs/relay_port.txt`。
- `HDMI_LIVE.bat`：自動偵測擷取裝置，斷線會自己重找，狀態寫在 `cap/hdmi_live_status.txt`；`HDMI_LIVE.bat 2` 可手動指定。
- `IDLE_WATCH.bat`（`tools/mc4/idle_watch.py`）：長時間記錄 UART，30 秒無輸出判定卡死並用繼電器重開，COM3 斷線會自動重連；可經 `COLLAB/jobs/idlewatch_cmd.txt` 送指令。
