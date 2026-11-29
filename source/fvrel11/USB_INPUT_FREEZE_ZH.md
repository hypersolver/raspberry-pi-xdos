# 【重要問題】USB 滑鼠、鍵盤用一下就停住（有線網路開著時）

> **狀態：🟢 已解決**（2026-11-26 開立並解決，commit 0150，修正檔 `xapnet/patches/lan7800_burst.py`，穩定版 FVREL8）
> 根本原因：0131 讓 LAN7800 在沒有資料時回 NAK（USB_CFG0.BIR，仿 Linux lan78xx），並且一直掛著一個 bulk-in 請求。Pi 的 DWC OTG 主控制器會在硬體裡無限重試這個 NAK，占住匯流排，同一個 hub 後面低速滑鼠／鍵盤的 split 中斷傳輸排不進去，幾秒後就停住。
> 修法：BIR 預設關閉（Circle 原本的設定：沒資料回零長度封包），`XDOS_LAN_BIR=1` 只留給測試。

搜尋關鍵字：Raspberry Pi 3B+、LAN7800、lan78xx、USB_CFG0 BIR、bulk-in NAK、DWC OTG、dwc2、split transaction starvation、USB mouse keyboard freeze、Circle、interrupt-driven network receive

## 現象

- 開機後滑鼠能動幾秒，之後滑鼠和鍵盤都不動；在記事本按一下實體鍵盤也會讓兩者一起停住。
- 拔掉再插回去也沒反應（hub 的插拔通知同樣送不出來）。
- 系統沒有當機：UART 正常回應，CPU 幾乎閒置，USB SOF 中斷照常（約 8,700 次/秒）。
- UART `[USB]` 統計：中斷端點傳輸沒有任何成功完成。

## 二分法定位（Pi 3B+，2026-11-26 使用者實測）

| 映像 | 內容 | 結果 |
| --- | --- | --- |
| C139 FVPG3 | 0124 | 正常 |
| C163 FVNET14 | 0128–0130 有線網路加速 | 正常 |
| C164 FVIRQ1 | 0131 中斷接收（BIR 還沒開） | 正常 |
| C168 FVIRQ5 | 0131 完整（含 C165 的 BIR NAK） | **停住** |
| C173 FVSDD5 | 再加 SD DMA 架構、主迴圈 WFE | **停住** |
| C211 FVUSB3 | 最新程式碼，拿掉 0139 USB overrun 修正 | **停住**（0139 無關） |
| C212 FVUSB4 | 最新程式碼，只把 BIR 關掉 | **正常** |

`usbpowerdelay`（USB hub 上電等待）和新版 Pi 韌體也排除過：改回預設值仍然停住。

## 解決方法（0150）

- `patches/lan7800_burst.py`：`XDOS_LAN_BIR` 預設 0，USB_CFG0 維持 Circle 原本的設定（BIR 清除）。
- `build-filesv2.sh`：`XDOS_LAN_BIR=1` 才會打開 BIR（只供測試，會重現這個問題）。
- 0131 的中斷接收保留：一個 bulk-in 請求常駐，收到資料由 USB 完成中斷喚醒網路程序。

## 代價（FVREL8 實測）

| 項目 | BIR 開（FVREL7，會停住） | BIR 關（FVREL8） |
| --- | --- | --- |
| 有線閒置 USB 中斷 | 約 120 次/秒 | 約 8,000 次/秒（每個 microframe 一次空完成） |
| 16 MiB 網路下載（不寫 SD） | 5.5–5.9 MB/s | 4.4–4.7 MB/s |
| 滑鼠／鍵盤 | 幾秒後停住 | 正常 |

## 後續（未做）

- 降低閒置的 8,000 次/秒：例如空完成時延後再送下一個 bulk-in（會讓閒置後第一個封包多一點延遲），或改用 LAN7800 的中斷端點通知有資料。
- 要再試 NAK 方式，需要先處理 DWC OTG 對一直 NAK 的 bulk 傳輸的排程（Linux dwc2 有 NAK holdoff 之類的機制）。
