# 【重要問題】Wi-Fi SDIO 卡中斷一直成立（假中斷）

> **狀態：🟢 已解決**（2026-11-26 開立，同日解決，commit 0137「wlan: fix SDIO card interrupt storm」，修正檔 `xapnet/patches/wlan_card_irq.py`）
> 根本原因：Arasan 控制器在驅動與網卡傳資料時誤鎖住 CARD 中斷狀態（DAT1 其實是高電位）。修法：和 Linux SDHCI 一樣，只在等待網卡時才開啟 CARD 狀態鎖存。詳見下方「解決方法」。

搜尋關鍵字：Raspberry Pi 3B+、BCM43455、CYW43455、SDIO card interrupt storm、spurious SDIO interrupt、Arasan EMMC、bcm2835 sdhci、CARD_INT、DAT1、Circle addon/wlan、Plan9 ether4330、interrupt instead of polling

## 目標

Wi-Fi 收資料改成由中斷喚醒，不要輪詢。有線網路（USB 上的 LAN7800）已經改成中斷（0131），閒置時 CPU0 忙碌率從 50% 降到 3.9%。

## 環境

| 項目 | 內容 |
| --- | --- |
| 板子 | Raspberry Pi 3B+ |
| Wi-Fi 晶片 | BCM43455，走 SDIO（GPIO 34–39：CLK、CMD、DAT0–3；DAT1 = GPIO 37） |
| 控制器 | Arasan EMMC（bcm2835） |
| 驅動 | Circle `addon/wlan`（Plan9 `ether4330` 移植） |
| 基線 | 分支 `claude/r16b`，commit a1898b5（0135） |

## 現象

- 控制器 INTERRUPT 暫存器的 CARD 位元一直成立，每秒約 12,250 次。這個頻率差不多就是軟體處理一圈的速度，表示狀態一直卡在「有中斷」，不是硬體真的那麼頻繁觸發。
- 每次中斷進來時讀網卡：Fn0 CCCR Intpend（0x05）= 0，SDIO core Intstatus = 0。網卡自己表示沒有要中斷。
- Wi-Fi 資料傳輸正常：16 MiB 下載存 SD 3.40–3.87 MB/s，HTTPS 正常。
- 結果：Wi-Fi 接收程序仍然每秒空轉約 1.2 萬圈，等於變相輪詢。
- 注意：Circle 原版 Wi-Fi 是輪詢，不用卡中斷。卡中斷這條路徑是 XDOS 新加的，沒有前例可參考。

## 初步判斷

傾向**驅動或腳位設定問題，不是硬體損壞**。理由：網卡回報沒有中斷、資料傳輸正常、中斷頻率規律等於軟體迴圈速度。

| 假設 | 說明 | 驗證方式 | 修法方向 |
| --- | --- | --- | --- |
| A. DAT1 沒有上拉 | GPIO 37 沒設上拉，網卡放開 DAT1 時線飄在低電位，控制器一直判定有中斷 | 中斷時讀 STATUS bit 21（DAT1 電位）多半是 0；讀 GPIO 37 上拉設定 | GPIO 35–39 設上拉（CLK 34 不拉） |
| B. 控制器狀態沒清 | Arasan 卡中斷是位準型，寫 1 清不掉，要先遮蔽、處理完再開；Arasan 另有連續寫暫存器過近（約 2 個 SD 時脈內）後者可能遺失的已知問題 | 中斷時 DAT1 是 1 | 修正遮蔽／重新啟用流程，暫存器寫入之間加延遲 |
| C. 其他 | 4-bit 模式中斷期間判定；CCCR 0x16 的 4-bit 多區塊中斷（S4MI/E4MI）設定 | — | — |
| D. 硬體 | A、B、C 都排除後才考慮 | 同一片板子用 Linux 比對中斷次數 | — |

## 診斷工具

- `patches/wlan_irq_diag.py`：只在 `XDOS_WLAN_IRQ_DIAG=1` 編譯時套用。計數 `xdos_ci_set`、`xdos_ci_block`、`xdos_ci_dat1low`（STATUS bit 21）、`xdos_wl_spur_st`，核心印 `[WLANIRQ]` 行。
- `patches/p9_irq_wait.py`：Plan9 `sleep/tsleep/wakeup` 改用 `CSynchronizationEvent`（20 ms 保底）。

## 測試紀錄

| 日期 | 版本 | 結果 |
| --- | --- | --- |
| 2026-11-26 | 0131 | 卡中斷每秒約 12,250 次，Intpend = 0、Intstatus = 0 |
| 2026-11-26 | C177-FVWIQ2（診斷，模式 0 = 原本寫法） | 迴圈 13,490 次/秒；進入時已鎖住 13,490 次/秒、W1C 清除後仍成立 13,490 次/秒；**DAT1 低電位 0 次**（兩個時間點都是高電位）；閒置 CPU0 忙碌率 81.8% |
| 2026-11-26 | C177-FVWIQ2（模式 2 = 清除後等 2 µs 再讀） | 和模式 0 相同（12,991 次/秒），排除「寫入還沒生效就讀」 |
| 2026-11-26 | C177-FVWIQ2（模式 1 = Linux 做法） | 迴圈 1 次/秒，閒置 CPU0 忙碌率 3.3%；16 MiB 下載（只走網路）4.16 MB/s、存 SD 4.01 MB/s |
| 2026-11-26 | C178-FVREL3（正式修正版） | 閒置迴圈 0 次/秒，CPU0 忙碌率 3.0%；下載時迴圈 49–74 次/秒（每圈處理多個封包）。速度見下方 |

## 解決方法

**結論：驅動問題，不是硬體。** 假設 A（DAT1 沒上拉）排除：原始碼已設上拉（Codex 核對），實測 DAT1 每次都是高電位。假設 B 成立。

**根本原因**
- Plan9 驅動在 `emmcenable()` 把狀態啟用暫存器 Irptmask（0x34）全部打開（`~0`），CARD 位元一直允許鎖存。
- 驅動讀網卡（CMD52 讀 Intpend、CMD53 讀寫資料）時，DAT1 會被當資料線使用，Arasan 控制器在這段期間把 CARD 中斷狀態鎖住，即使網卡沒有要中斷、傳完後 DAT1 也是高電位。
- 接收迴圈每圈都會讀網卡，所以每圈都重新鎖住狀態；下一圈一進來就看到「有中斷」，永遠不會睡，變成每秒 1.3 萬圈的變相輪詢。
- 原版 Circle 是輪詢設計，所以這個問題以前看不出來。

**修法**（`xapnet/patches/wlan_card_irq.py`，修改 Circle `addon/wlan/emmc.c`，和 Linux SDHCI 處理 SDIO 卡中斷的方式相同）
1. `emmcenable()`：Irptmask 改成 `~Cardintr`，平常不鎖存 CARD 狀態。
2. `sdiocardintr()`：要等網卡時，先開啟 Irptmask 的 CARD 位元、清除舊狀態，再開 Irpten 等中斷睡覺；醒來或不等待時，馬上把 Irptmask 的 CARD 位元關掉，再去和網卡傳資料。
3. 網卡的卡中斷是位準型，只要網卡真的有待處理事件，重新開啟鎖存時立刻會被看到，不會漏喚醒（實測 6 次連續下載都正常）。

**修正前後**

| 項目 | 修正前 | 修正後 |
| --- | --- | --- |
| Wi-Fi 閒置時接收迴圈 | 約 13,000 次/秒 | 0 次/秒 |
| Wi-Fi 閒置 CPU0 忙碌率 | 81.8% | 3.0% |
| 16 MiB 下載，只走網路 | 4.28 MB/s | 4.36–4.71 MB/s |
| 16 MiB 下載存 SD | 3.40–3.87 MB/s | 3.64–4.01 MB/s |
| 2.2 MiB 下載存 SD | 2.04–2.32 MB/s | 2.37 MB/s |
| 有線（不受影響） | 16 MiB 只走網路 4.28–6.72 MB/s | 4.24 MB/s，存 SD 3.33 MB/s |

**備註**：12 次 Wi-Fi 下載中有 1 次 `fail=connect`（TCP 連線沒建立、伺服器沒收到請求，期間仍有收到封包）。這是修正前就有的偶發問題（有線也發生過），另案追蹤。

**診斷工具保留**：`XDOS_WLAN_IRQ_DIAG=1` 編出的版本可用 UART `WLIRQ 0|1|2` 切換寫法比對，`[WLANIRQ]` 行顯示迴圈次數、鎖存次數與 DAT1 電位。
