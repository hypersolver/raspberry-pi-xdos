# 【重要問題】SD 卡 DMA 寫入偶爾寫壞檔案，高負載下整台當機

> **狀態：🔴 未解決**（2026-11-26 開立）。暫時處置：0142 起 SD DMA 預設關閉（`SDDMA=OFF`），改回 PIO；SD 讓出（`SDYIELD=ON`）保留。
> 解決後請把狀態改為 **🟢 已解決**，填寫下方「解決方法」，並更新 [研發紀錄](DEVELOPMENT_ZH.md) 頂端的問題表。

搜尋關鍵字：Raspberry Pi 3B+、BCM2837、SDHOST、bcm2835 sdhost DMA、DREQ 13、DMA lite channel、SD card write corruption、system freeze、bus hang、Circle CDMAChannel SetupIOWrite、TI_SRC_WIDTH

## 背景

0132 把 SD 卡多區塊傳輸改成 DMA（Circle SDHOST 驅動原本是 CPU 在中斷裡逐字搬），0135 改用 DMA lite 通道並設為預設開啟。

## 現象

1. **檔案內容寫壞**：2026-11-26 三次上傳 2.2 MB 核心映像（FVCPU5、FVHANG1、FVHANG2），網路收到的資料 CRC 正確，但寫到 SD 後重讀 CRC 不符，BOOT 被拒。
   - 同一個檔案以 `SDDMA OFF`（PIO）重讀，CRC 仍不符：檔案在 SD 上確實是壞的（不是讀取錯）。
   - 以 PIO 重新寫入同一個檔案（FVHANG3）就正確。
   - 之後多次用 DMA 寫 2.2 MB／16 MiB 測試檔（含冷開機後）各 5～9 個都正確：偶發，不容易重現。
2. **整台當機**：有線高速下載（約 4 MB/s）同時寫 SD 時，22 次寫入中卡死 2 次。當機偵測（0141）顯示連 core 3 也停止，看門狗約 15～30 秒後重開，看起來是整條匯流排卡住，不是單一程式卡住。
   - 同樣條件改用 PIO：連續 14 次寫入都正常。
   - 純網路下載（不寫 SD）連續 15 次以上都正常。

| 寫入方式 | 16 MiB 有線下載存 SD | 結果 |
| --- | --- | --- |
| DMA（0135 預設） | 3.4–4.5 MB/s | 22 次中當機 2 次，另有 3 次檔案寫壞 |
| PIO（0142 預設） | 3.5–3.9 MB/s | 14 次全部正常 |

速度差不多：SD 讓出（`SDYIELD`）讓 CPU 在等 SD 時去做別的事，DMA 省下的 CPU 對下載速度影響不大。

## 懷疑方向（尚未驗證）

> 0143 的 32-bit 寬度修正已加入原始碼（`xapnet/patches/sd_dma_narrow.py`），寫入壓力測試明顯改善，但 WK08 讀取卡死還沒解釋，所以 SD DMA 仍預設關閉。

1. **寫入寬度**：Circle 的 `CDMAChannel::SetupIOWrite()` 用 `TI_SRC_WIDTH`（從記憶體一次讀 128 bit）再寫進 SDHOST 32-bit FIFO。Linux `bcm2835` sdhost 驅動的 DMA 設定是 4 byte 寬。若一次 DREQ 後連寫 4 個字，FIFO 只剩 1 格空間時會溢位。→ 寫入時清掉控制區塊的 `TI_SRC_WIDTH` 再測。
2. **DMA lite 通道**：lite 通道頻寬較低，和 USB（DWC OTG 自有 DMA）、Wi-Fi（Plan9 驅動的一般 DMA 通道）同時大量搬資料時的匯流排競爭。
3. **DREQ 與 SDHOST 狀態**：DMA 在寫 SDCMD 後立即啟動，寫入的資料階段若 FIFO 門檻（`FIFO_WRITE_THRESHOLD` 4）與 DMA 節奏不合，可能造成溢位或卡住。

## 驗證方法

- 用 UART `SDDMA ON` 開 DMA，連續寫 16 MiB 測試檔（`NET_SPEED_BIG.bat` 不同檔名）20 次以上。
- 每個檔案用同名再抓一次驗證：內容相同會秒回 `FETCH DONE`（get->done 0.00 s），不同會被拒。
- 用當機偵測版（`XDOS_HANGMON=1`）跑，卡死時看門狗會自動重開，不必手動斷電。
- 注意：同名驗證是在 UART 指令裡同步讀整個檔案（16 MiB 約 7.5 s），期間 `net_speed.py` 的狀態查詢會被回 `@XDOS ERROR`，工具會誤判為失敗；以最後的 `FETCH DONE` 為準。

## 測試紀錄

| 日期 | 版本 | 結果 |
| --- | --- | --- |
| 2026-11-26 | FVCPU2／FVREL4（DMA） | 3 次映像檔上傳寫壞 |
| 2026-11-26 | FVHANG4（DMA） | 有線下載存 SD：第 2 次、第 14 次整台卡死 |
| 2026-11-26 | FVHANG4（PIO） | 有線下載存 SD 14 次全部正常 |
| 2026-11-26 13:40 | FVSDW1（0143：DMA 寫入改 32-bit 來源寬度，`sd_dma_narrow.py`） | DMA 有線下載存 SD **29 次全部正常**（寬版 22 次卡死 2 次），DMA 計數 38,912 確認有用 DMA |
| 2026-11-26 13:45 | FVSDW1 驗證讀回 | 同名重抓驗證：WK01、WK15、WK22 內容正確；**驗證 WK08 時整台卡死，DMA 讀與 PIO 讀各一次，都是 WK08**（看門狗自動重開）。WK08 寫入時就特別慢（7.45 s，其他約 4 s）。疑似這個檔案在卡上的資料或 FAT 鏈有問題，讀到特定區塊時 SDHOST 卡住整條匯流排。WK08.BIN 保留在 `SD:/XDOS/INBOX` 當重現樣本，請勿刪除 |
| 2026-11-28 01:47 | FVSDD6（0154 SD 50 MHz ＋ SDBENCH 32 KB，`SDDMA ON`） | `SDBENCH`（8 MB，逐位元組比對 0 錯）：32 KB 區塊（確定走 DMA lite）讀 11.95 MB/s、寫 5.29 MB/s；同版 PIO 讀 12.56 MB/s、寫 4.86 MB/s。64 KB 請求超過 lite 通道上限（65,024 bytes）會退回 PIO。**DMA 沒有讀取速度優勢**，讀取瓶頸不在 PIO（可能是卡本身或每次指令的固定開銷）。結論：穩定版 FVREL9 維持 PIO |
| 2026-11-28 02:47 | FVSDT3B（0156 FatFs 跨連續叢集，一次最多 128 KB）→ FVSDT4（0157 上限改 32 KB） | 讀寫瓶頸是 FatFs 把每次傳輸切在 8 KB 叢集邊界（每個 SD 指令固定約 0.27 ms），不是 PIO 本身。0156 讓連續叢集合併成一次請求：64 KB 讀 11.9 → 18.6 MB/s。**但 128 KB 請求的 PIO 在 sdhost 中斷裡跑，一次寫入占住約 9.8 ms，USB 低速分割傳輸被餓死，SDBENCH 期間滑鼠卡住**（FFEXT 0 對照不卡，使用者確認）。0157 上限改 32 KB（每次寫約 2.8 ms）：64 KB 讀 18.8 MB/s、寫 8.6 MB/s，SDBENCH 期間滑鼠正常（使用者確認）。可用 `FFEXT 1 <KB>` 即時調整上限（4–128） |
| 2026-11-28 03:05 | FVSDT6（0158 新增 `SDFRAG` 非連續叢集回歸） | `SDFRAG`：A、B 兩檔交錯寫入（A 每段 1–23 個叢集、B 一個叢集），A 的叢集鏈有各種長度的連續段，跨過請求上限的兩邊。以 64 KB、50,000（不對齊）、192 KB 區塊讀回；以 192 KB 區塊原地覆寫 A（走既有的破碎鏈）再讀回；刪 B 後寫 C；最後再驗 A。每個位元組依檔案位移計算，錯位、重複或遺漏都會被抓到。上限 8 / 32 / 128 KB 三種設定全部 **PASS，0 錯**。網路下載 16 MiB 存 SD：4.0–5.5 MB/s（同場 FFEXT 0 為 3.9 MB/s，本次各輪差異大，與 0156 時的 6.8–7.4 MB/s 不同，原因待查）；同名重抓比對一致 |
| 2026-11-28 03:40 | FVSDT7（0159 新增 `FILE READ <path>`：整檔讀取、CRC32、每 1 MB 印位置與叢集） | `SD:/XDOS/INBOX/WK08.BIN` 目前是 16 MiB，CRC32 08C1C93F 與 PC 端 `NETTEST\BIG16.BIN` 相同，代表 11-26 卡死時的原始 WK08（2.2 MB）已被之後的同名下載覆蓋，原本的現場已不存在。PIO 連讀 3 次、`SDDMA ON` 讀 2 次（dma 計數 1024，確定走 DMA，每次 32 KB）全部正確、無卡死，約 15 MB/s。WK08 卡死目前無法重現；若再發生，用 `FILE READ` 可看到最後到達的位移與叢集 |

## 解決方法

（尚未解決。解決後填寫：根本原因、修改的檔案與 commit、壓力測試次數與結果、速度。）
