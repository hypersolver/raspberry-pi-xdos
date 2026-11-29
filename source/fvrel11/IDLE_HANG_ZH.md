# Pi 整台卡死（UART 與畫面停住）問題紀錄

狀態：🔴 未解決（2026-11-28 開立）

## 現象

- UART 完全沒有輸出：指令沒回應，平常每 5 秒自動印出的 `[LAN]`／`[USB]`／`[PROF]` 也停了。
- 2026-11-28 10:05 擷取畫面是即時的（`cap/live.jpg` 每秒更新），但滑鼠游標不動，確認是 Pi 卡死，不只是 UART 斷線。卡死時的畫面存在 `cap/hang-1005.jpg`（記事本開著，剛 Load 過 NOTE.TXT）。
- 用繼電器斷電重開後恢復正常。

## 發生紀錄

| 時間 | 版本 | 卡死前在做什麼 | 備註 |
| --- | --- | --- | --- |
| 2026-11-28 約 03:01–03:11 之間 | FVSDT6（0158） | 03:01 下載測試結束後閒置 | 同時 PC 端繼電器 COM4 重新列舉為 COM5；HDMI 畫面當時無法判斷是否即時 |
| 2026-11-28 03:48 之後到 09:04 之間 | FVPIPE1（0160，FETCHPIPE 0） | 03:48 重開 10 次測試結束後一直閒置 | 擷取程式 04:06 已停止，畫面無法佐證 |
| 2026-11-28 約 10:01–10:03 之間 | FVPIPE1（FETCHPIPE 1） | 09:58 下載測試、10:00 FILE READ 正常；使用者之後開記事本打字、Load | 擷取畫面即時，游標不動，確認整台卡死 |

| 2026-11-28 約 12:45–12:48 之間 | FVREL10（穩定版） | 12:37 冷開機後重開 10 次、SDFRAG、SDBENCH、下載 1 次、FILE READ、刪 20 個 16 MiB 檔（12:44），之後閒置 | 擷取畫面即時，相隔 27 秒兩張畫面完全相同（CPU 每秒更新也沒變），使用者確認游標不動 |
09:10 重開後閒置約 50 分鐘沒有卡死，所以閒置不一定會觸發。

## 已排除

- 擷取程式本身卡住：10:05 那次 `live.jpg` 持續更新。
- PC 端 COM 埠：09:04 和 10:03 兩次 COM3／COM5 都沒有變動。

## 調查方式

- FVHANG10（C232）＝ FVREL10 ＋ `XDOS_HANGMON=1`：core 0 主迴圈 3 秒沒動時，core 3 每秒直接寫 mini UART 印出 `[HANG] core0 stuck ms=… where=… task=… in_irq=… last_irq=…`；硬體看門狗約 15 秒後自動重開。
- PC 端 `IDLE_WATCH.bat`（`tools/mc4/idle_watch.py`）：一直開著 COM3，每一行加時間記錄到 `uart-logs/idlewatch-<label>-<time>.log`；30 秒沒輸出就判定卡死，存最後 80 行到 `idlewatch-hang-<time>.txt`，用繼電器重開後繼續監看。停止：建立 `COLLAB/jobs/idlewatch.stop`。

## 調查紀錄

- 2026-11-28 11:06：FVHANG10 在 SD 壓力測試中自己重開，但不是真正的卡死。原因是診斷版餵看門狗的條件寫錯了：剩餘時間 ≤5 秒就不再重設（本意是避免蓋掉 RESET 設的 1 秒）。SDBENCH 讓主迴圈停約 9 秒後，看門狗就不再被餵，約 5 秒後重開。10:55 使用者看到的重開應該也是這個原因。0162 改為剩餘 ≥2 秒才重設，FVHANG11（C233）驗證中。這個問題只影響 `XDOS_HANGMON=1` 的診斷版，穩定版沒有開看門狗。
- SDBENCH、SDFRAG 期間主迴圈本來就會停數秒，這段時間的 `[HANG] where=uart` 屬於正常現象。

- 觀察（2026-11-28 13:00）：確認的卡死都發生在**沒有** HANGMON 的版本（FVSDT6、FVPIPE1、FVREL10）。HANGMON 診斷版 FVHANG10／11／12 累計約 3 小時（含使用者操作、SD 壓力、純閒置、重做 12:37 那套操作）都沒有卡死。兩者只差在：主迴圈每秒餵一次看門狗，以及 core 3 卡死時的回報。0166 新增 `XDOS_HANGMON=2`（只回報、不開看門狗），FVHANGP1（C237）13:01 起監看，用來分辨是看門狗那段程式「剛好避開」了卡死，還是只是運氣。

- **重大發現（2026-11-28 13:15）：卡死其實是 Circle 的 panic。** FVHANGP1 13:09:50 卡死、FVHANG11 12:00:35 卡死（當時被看門狗在 12:00:55 重開，我原本漏看），兩次 UART 最後收到的都是 `ESC[1m00:08`／`ESC[1m00:45`。Circle 的 CLogger 只有 LogPanic 才會在開頭加 `ESC[1m`，後面是開機後的時間（分:秒）。panic 時 CLogger 把整行寫進中斷驅動的 TX 環形緩衝，接著關中斷、`HaltAll()` 停掉所有核心，所以只有 FIFO 裡約 9 個字元送出去，訊息本身送不出來；core 3 也被停住，所以沒有 `[HANG]` 回報。之前以為「診斷版不會卡」是看漏了。
- 0167：註冊 CLogger panic 處理：用輪詢把 TX 緩衝送完（`xdos_serial_panic` 後 `Flush()` 不用中斷、不拿鎖），印 `[PANIC] … restarting in 2 s`，再用看門狗 2 秒後重開，所以之後 panic 會留下完整訊息且自動恢復。UART `PANICTEST` 驗證：完整印出 `00:00:23.83 panictest: …`，2 秒後重開。FVPANIC2（C239）13:24 起監看，等下一次 panic 的完整訊息。

- **抓到完整 panic 訊息（2026-11-28 13:55:26，FVPANIC2，開機 31 分鐘、閒置中）**：`scheduler.cpp(413): assertion failed: pTask->GetState () == TaskStateBlocked || pTask->GetState () == TaskStateBlockedWithTimeout`。原因是 Circle 排程器的競爭條件：`CSynchronizationEvent::WaitWithTimeout()` 逾時後，`GetNextTask()` 把工作改成 Ready，但工作要等下次執行才把自己從事件的等待名單移除；這段期間若事件被 `Set()`（XDOS 在 USB 網卡 bulk-in 完成、SD 完成、Wi-Fi 等中斷裡都會 Set），`WakeTasks()` 遇到 Ready 的工作就 assert，整台停住。0153 之後網路工作頻繁以逾時等待＋中斷喚醒，機率變高。
- **修正 0170**（`patches/sched_wake_race.py`）：`WakeTasks()` 遇到已被逾時喚醒（Ready）的工作就跳過、從名單移除，不再停機；計數器 `xdos_sched_wake_ready` 顯示在 UART `[IRQS] … wakerace=`。驗證中（FVDOOM5 起）。
- **🟢 2026-11-29 結案**：修正後 11-28 14:19 至 11-29 02:00 跨多個版本（FVDOOM、FVSET、FVREL11）持續監看，未再卡死；00:10 一次 30 秒無輸出是使用者從選單關機（IDLE_WATCH v5 已不再誤判）。收錄於 FVREL11。
## 解決方法

（尚未解決。解決後填寫：根本原因、修改的檔案與 commit、驗證方式與結果。）
