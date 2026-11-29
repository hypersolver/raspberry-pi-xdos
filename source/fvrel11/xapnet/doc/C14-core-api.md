# C14：XDOS 核心 API 總覽（給 RPiDuino SDK）

狀態：2026-11-23，Claude。全部在 branch `claude/r16b`，只做過建置驗證（匯出表都有），**尚未上機**。
SDK 端（Arduino 類別、範例、函式庫）由 Codex 負責；下表是對應建議。

## 共同規則

- **在哪個核心呼叫**：所有函式都可以在任何核心呼叫（含 sketch 借用的 CPU1~3），都不會讓 CPU0 的桌面卡住。
- **Circle 驅動只在 CPU0**：網路、USB、SD、LVGL 只能在 CPU0 執行。需要 CPU0 的設定動作（begin/attach）由 API 內部用 `xdos_call_core0()` 轉過去，呼叫端會短暫等待。
- **資料走環形緩衝**：網路、Serial 的資料在呼叫端核心只讀寫無鎖環形緩衝；I2C/SPI 傳輸直接在呼叫端核心輪詢執行（每條匯流排一個 spin lock）。
- **自動清理**：app 的 slot 釋放時，它開的網路 handle、GPIO 中斷腳位、PWM 腳位會自動關閉。
- **綁定方式**：用 R17 的匯入方式（不綁核心 CRC）；名稱都在 `xapnet/abi-exports.txt`，之後的核心都會保留。

## API 與 Arduino 對應

| API（header） | 主要函式 | Arduino 對應 | 限制 |
|---|---|---|---|
| 網路 `xdos_net_api.h`（R21） | `xdos_tcp_open/state/send/available/recv/close`、`xdos_tcp_listen/accept`、`xdos_udp_open/sendto/recvfrom/close`、`xdos_dns_start/poll`、`xdos_net_ready/local_ip` | `EthernetClient`、`EthernetServer`、`EthernetUDP`、`IPAddress`；Wi-Fi 用同一組 | 8 個 handle；TCP 每個 4 KiB 收 + 4 KiB 送；UDP 每方向 4 個封包（≤1472 B） |
| Serial `xdos_serial_api.h`（R22） | `xdos_serial_write/space/available/read/peek/read_bytes` | `Serial`（print/println/write/read/available/peek/readBytes/availableForWrite） | 共用除錯序列埠（mini UART，921600 固定）；輸入以整行送達（不是 `@XDOS` 開頭的行）；4 KiB 收/送 |
| GPIO 中斷 `xdos_gpio_api.h`（R23） | `xdos_gpio_attach/detach`、`xdos_gpio_events/last_us`、`xdos_gpio_wait_event` | `attachInterrupt`/`detachInterrupt`（RISING/FALLING/CHANGE） | GPIO2~27（14/15 除外）；最多 8 腳；ISR 由 SDK 在 sketch 自己的核心呼叫，不在中斷當下；喚醒延遲約 0.5 ms |
| PWM `xdos_pwm_api.h`（R24） | `xdos_pwm_config/attach/write/detach` | `analogWrite`、（`analogWriteFrequency`/`analogWriteResolution`） | 通道 1：GPIO12 或 18；通道 2：GPIO13 或 19；兩通道共用頻率（預設 490 Hz、0~255）；耳機音訊播放時不可用 |
| I2C / SPI `xdos_bus_api.h`（R25） | `xdos_i2c_begin/write/read/write_read`、`xdos_spi_begin/transfer` | `Wire`（beginTransmission/write/endTransmission/requestFrom）、`SPI`（begin/beginTransaction/transfer） | I2C bus 1（GPIO2/3）100k/400k；先寫後讀最多寫 16 B；SPI0（GPIO7~11）CE0/CE1、mode 0~3 |
| 時間與核心 `xdos_corejobs.h`（R16-B） | `xdos_core_time_us`、`xdos_core_sleep_us`、`xdos_call_core0`、借核心相關 | `millis`/`micros`/`delay`/`delayMicroseconds` | 已上機驗證（R16-B、Codex Arduino delay） |

## SDK 實作提示

- **`Wire`**：`beginTransmission` 開始緩衝、`write` 累積、`endTransmission(false)` 留給下一次 `requestFrom` 用 `xdos_i2c_write_read`（repeated start），`endTransmission(true)` 用 `xdos_i2c_write`。回傳值：成功 0；`xdos_i2c_*` 回負值時對應 Arduino 的 2（位址 NACK）或 4（其他錯誤）。
- **`attachInterrupt`**：SDK 在 `loop()` 呼叫之間（或 `delay()` 內部）呼叫 `xdos_gpio_wait_event(0)`，對有新邊緣的腳位執行使用者 ISR。`delay()` 可以改成在等待期間用 `xdos_gpio_wait_event(剩餘時間)`，讓 ISR 及時執行。
- **`Serial.begin(baud)`**：鮑率忽略（主控台固定 921600）。
- **`EthernetClient.connect(host, port)`**：host 是名稱時先 `xdos_dns_start/poll`；connect 本身可在 SDK 內輪詢 `xdos_tcp_state` 直到 1 或錯誤，做成 Arduino 習慣的同步版本（借用核心上等待不影響桌面）。

## 待驗證（上機）

1. R20b mini UART（FVMUART2）先通過，這些 API 的核心都在它之上。
2. R21 網路：`R21_TEST.bat`（Z7NET.XAPP：TCP client/server、UDP、DNS）。
3. R22~R25：需要綜合測試 app；GPIO/PWM 需要一條跳線（例如 GPIO18 PWM 輸出接 GPIO17 中斷輸入，可用 PWM 頻率驗證中斷計數），I2C 掃描需要接一個 I2C 裝置，SPI 用 MOSI↔MISO（GPIO10↔GPIO9）短接做 loopback。
