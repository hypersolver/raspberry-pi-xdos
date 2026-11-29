#pragma once

#include "xdos_serial_api.h"
extern "C" int xdos_lv_showcase(const char *path, char *report, unsigned size);   // C15-7/8
#ifndef XDOS_TESTCMDS
#define XDOS_TESTCMDS 0
#endif
extern "C" int xdos_lv_flash(unsigned seconds, char *report, unsigned size);   // 0108 tearing test (XDOS_TESTCMDS=1)
extern "C" { extern volatile int xdos_sd_dma, xdos_sd_yield; extern volatile unsigned xdos_sd_dma_n, xdos_sd_pio_n, xdos_sd_dma_bounce; extern volatile int xdos_ci_mode, xdos_net_spin, xdos_wlan_evwait; extern volatile unsigned xdos_usb_fo_fix, xdos_lan_idle_n, xdos_sd_hs, xdos_sd_clock; extern volatile unsigned xdos_sd_rd_n, xdos_sd_rd_ens_us, xdos_sd_rd_cmd_us, xdos_sd_wr_n, xdos_sd_wr_ens_us, xdos_sd_wr_cmd_us; extern volatile unsigned xdos_fetch_pipe; extern volatile unsigned xdos_ra_kb, xdos_ra_hits, xdos_ra_fills, xdos_ra_bypass, xdos_ra_drops; extern volatile unsigned xdos_ff_max_sect, xdos_ff_noextend, xdos_ff_reads, xdos_ff_read_sect, xdos_ff_writes, xdos_ff_write_sect; }   // 0132 sdhost_dma.py
extern "C" unsigned xdos_net_describe(char *out, unsigned size);                  // NET
extern "C" int xdos_uart_mouse(int x, int y, int action);                         // MOUSE
extern "C" int xdos_uart_wheel(int x, int y, int notches);                        // MOUSE x y WHEEL n
extern "C" int xdos_desktop_launch(const char *name);
extern "C" void xdos_mp3_selftest(const char *path, char *out, unsigned size);   // 0189 MP3TEST                             // LAUNCH
#include "xdos_lang_api.h"
extern "C" void xdos_desktop_repaint(void);                                       // LANG
#include <circle/serial.h>
extern "C" void xdos_mark_clean_shutdown();   // 0081 (kernel.cpp)
// 0089: VideoCore fault injection counters (vchiq_shim.c, XDOS_VCFAULT=1 builds only).
extern "C" volatile int xdos_vchiq_fault_mode __attribute__((weak));
extern "C" volatile int xdos_vchiq_fault_after __attribute__((weak));
extern "C" volatile unsigned xdos_vchiq_fault_hits __attribute__((weak)), xdos_vchiq_retry_exhausted __attribute__((weak)),
    xdos_vchiq_wait_timeouts __attribute__((weak)), xdos_vchiq_fault_ms __attribute__((weak));
#include <circle/bcmwatchdog.h>
#include <circle/bcmpropertytags.h>
#include <circle/timer.h>
#include <circle/string.h>
#include <fatfs/ff.h>
#include <circle/sched/synchronizationevent.h>
#include <string.h>
#include <strings.h>
#include "uart_net_fetch.h"
#include "xdos_file_delete.h"

// Physical debug UART only. Incoming files are confined to the SD card inbox.
struct XdosCommandReply {
    void *context;
    void (*send)(void *,const char *);
    void Write(const char *message) const { send(context,message); }
};
void XdosPrintBenchmarkReport(XdosCommandReply reply);
void ReportMusicAudio(XdosCommandReply reply);

extern "C" volatile unsigned xdos_net_fetch_active;

class XdosUartService {
public:
    // 0069 Settings app: rotation (cmdline.txt xdos_rotate=) through the same code as ROTATE.
    static bool ApplyRotation(unsigned degrees)
    {
        char text[8];
        unsigned n = 0;
        if (degrees >= 100) text[n++] = char('0' + degrees / 100);
        if (degrees >= 10) text[n++] = char('0' + degrees / 10 % 10);
        text[n++] = char('0' + degrees % 10);
        text[n] = 0;
        return SetRotation(text);
    }
    // Returns false only for unregistered legacy desktop commands.
    bool RunTerminalCommand(const char *line, XdosCommandReply reply)
    {
        const auto *entry = FindCommand(line);
        if (!entry) return false;
        if (entry->command == Command::File) RunFileCommand(line + 5, reply);
        else if (entry->terminal) RunQuery(entry->command,reply,true);
        else reply.Write("This command is available over the debug UART only.\r\n");
        return true;
    }

    static bool SelectStagedImage(const char *input)
    {
        char args[22];
        if (!input) return false;
        const auto len = strlen(input);
        if (len >= sizeof args) return false;
        memcpy(args,input,len+1);
        return SelectBoot(args);
    }

    static bool RestorePreviousBoot() { return RestoreConfig(); }
    // R20: the mini UART baud rate follows the VPU core clock, which the firmware moves
    // between 250 and 400 MHz unless config.txt pins it. Make sure config.txt ends with
    //   [all] / core_freq=400 / core_freq_min=400
    // (earlier core_freq/core_freq_min lines are dropped). Does not touch the BOOT backup.
    // Returns true when config.txt was changed (restart needed).
    static bool EnsureCoreClockLock()
    {
        static char input[4096], output[4200];
        UINT size = 0, used = 0;
        if (!ReadConfig(Config, input, sizeof input, size)) return false;
        static constexpr char tail[] = "\n[all]\ncore_freq=400\ncore_freq_min=400\n";
        if (size >= sizeof tail - 1 && !strcmp(input + size - (sizeof tail - 1), tail)) return false;
        // Windows editors leave CRLF: drop the CR so the tail check below matches, and
        // never stack a second "[all]" (each BOOT rewrote the file and one more was added).
        {
            UINT out = 0;
            for (UINT i = 0; i < size; ++i) if (input[i] != '\r') input[out++] = input[i];
            input[out] = 0;
            size = out;
        }
        if (size >= sizeof tail - 1 && !strcmp(input + size - (sizeof tail - 1), tail)) return false;
        bool lastAll = false, lastBlank = true;
        for (const char *line = input; *line;) {
            const char *next = strchr(line, '\n');
            next = next ? next + 1 : input + size;
            const char *key = line;
            while (*key == ' ' || *key == '\t') ++key;
            const bool clock = !strncmp(key, "core_freq=", 10) || !strncmp(key, "core_freq_min=", 14);
            const bool blank = *key == '\n' || key == next;
            const bool all = !strncmp(key, "[all]", 5);
            if (!clock && !(blank && lastBlank) && !(all && lastAll)) {
                memcpy(output + used, line, next - line);
                used += next - line;
                if (!blank) lastAll = all;
                lastBlank = blank;
            }
            line = next;
        }
        while (used && (output[used - 1] == '\n' || output[used - 1] == '\r')) --used;
        // A trailing "[all]" is the one the tail adds again.
        while (used >= 5 && !strncmp(output + used - 5, "[all]", 5) && (used == 5 || output[used - 6] == '\n')) {
            used -= 5;
            while (used && output[used - 1] == '\n') --used;
        }
        memcpy(output + used, tail, sizeof tail - 1);
        used += sizeof tail - 1;
        FIL file;
        if (f_open(&file, ConfigTemp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        UINT written = 0;
        const bool saved = f_write(&file, output, used, &written) == FR_OK &&
                           written == used && f_sync(&file) == FR_OK;
        if (f_close(&file) != FR_OK || !saved) return false;
        f_unlink("SD:/config.pre20");
        if (f_rename(Config, "SD:/config.pre20") != FR_OK) return false;
        if (f_rename(ConfigTemp, Config) == FR_OK) return true;
        f_rename("SD:/config.pre20", Config);
        return false;
    }
    const char *PlayPath() const { return playPath_; }
    bool TransferActive() const { return active_; }
    // XDOS_CORE_JOBS: V2 app test commands, executed by the kernel main loop.
    bool TakeXapp2Open(char *name, unsigned size)
    {
        if (!xapp2Name_[0]) return false;
        strncpy(name, xapp2Name_, size - 1);
        name[size - 1] = 0;
        xapp2Name_[0] = 0;
        return true;
    }
    int TakeXapp2Close() { const int s = xapp2Close_; xapp2Close_ = -1; return s; }
    bool TakeXapp2Status() { const bool s = xapp2Status_; xapp2Status_ = false; return s; }
    // R19: "MODE" (query, arg "?") or "MODE DESKTOP|KIOSK|IOT" for the kernel main loop.
    bool TakeModeRequest(char *arg, unsigned size)
    {
        if (!modeArg_[0]) return false;
        strncpy(arg, modeArg_, size - 1);
        arg[size - 1] = 0;
        modeArg_[0] = 0;
        return true;
    }
    static void Send(CSerialDevice &serial, const char *text) { Reply(serial, text); }
    unsigned CommandCount() const { return commands_; }   // valid @XDOS commands received
    bool PowerTransferActive() const { return active_ || fetchState_==FetchState::Working; }
    void SetNetwork(CNetSubSystem *net) { net_ = net; }

    enum class Shortcut { None, Notepad, Calculator, Paint, Files, Browser, Widgets, Benchmark, Close, Terminal, Player, Play, Music };

    Shortcut TakeOpenRequest()
    {
        const auto requested = shortcut_;
        shortcut_ = Shortcut::None;
        return requested;
    }

    void CompleteOpen(CSerialDevice &serial, bool succeeded)
    {
        Reply(serial,succeeded ? "@XDOS OPENED @XDOS OK\r\n" : "@XDOS ERROR\r\n");
    }

    void CompleteClose(CSerialDevice &serial, bool succeeded)
    {
        Reply(serial,succeeded ? "@XDOS CLOSED @XDOS OK\r\n" : "@XDOS ERROR\r\n");
    }

    struct LvglStats {
        unsigned windowMs, averageUs, maximumUs, calls, labels, cpuPercent;
        unsigned dmaFlushes, cpuFlushes, wfiUs;
    };

    void SetLvglStats(const LvglStats &stats) { lvglStats_ = stats; }

    static void RestartSystem()
    {
        xdos_mark_clean_shutdown();   // 0081: orderly restart, not a power loss
        static CBcmWatchdog watchdog;
        watchdog.Start(1);
    }

    void Poll(CSerialDevice &serial, bool mounted)
    {
        if (resetting_) return;
        if (active_ && !fetchActive_ && CTimer::GetClockTicks() - lastActivity_ > 15000000U)
            Abort();
        char input[256];
        const int count = serial.Read(input, sizeof input);
        if (count < 0) {
            used_ = 0;
            discard_ = true;
            if (!fetchActive_) Abort();
            return;
        }
        for (int i = 0; i < count; ++i) {
            const char ch = input[i];
            if (ch == '\r') continue;
            if (ch == '\n') {
                if (!discard_) {
                    line_[used_] = 0;
                    Dispatch(serial, mounted);
                    if (resetting_) return;
                }
                used_ = 0;
                discard_ = false;
            } else if (used_ + 1 < sizeof line_) {
                line_[used_++] = ch;
            } else {
                discard_ = true;
            }
        }
    }

private:
    static constexpr const char *Temp = "SD:/XDOS/INBOX/.upload.tmp";
    static constexpr const char *Config = "SD:/config.txt";
    static constexpr const char *ConfigBackup = "SD:/xdosboot.bak";
    static constexpr const char *ConfigTemp = "SD:/xdosboot.tmp";
    FIL file_{};
#ifndef XDOS_PEND_KB
#define XDOS_PEND_KB 32
#endif
    // 0074 write buffer; 0128: on the heap (was .bss: frees 32 KiB below the 0x300000 kernel
    // limit). 256 KiB was tested and did not write faster (SD ~4.9 MB/s), so keep 32 KiB.
    // 寫入緩衝改放 heap（核心省 32 KiB）；256 KiB 實測沒有更快，維持 32 KiB。
    static constexpr unsigned PendSize = XDOS_PEND_KB * 1024U;
    unsigned pending_ = 0;
    bool active_ = false;
    bool present_ = false;                   // Begin(): identical file already in INBOX (R17)
    bool discard_ = false;
    bool resetting_ = false;
    unsigned used_ = 0, remaining_ = 0, expected_ = 0, crc_ = 0, lastActivity_ = 0;
    char line_[280]{};
    char path_[72]{};
    LvglStats lvglStats_{};
    Shortcut shortcut_ = Shortcut::None;
    char xapp2Name_[40] = {};
    int xapp2Close_ = -1;
    bool xapp2Status_ = false;
    char modeArg_[12] = {};
    unsigned commands_ = 0;
    char playPath_[192]{};
    enum class FetchState { Idle, Working, Done, Failed };
    FetchState fetchState_ = FetchState::Idle;
    bool fetchActive_ = false;
    CNetSubSystem *net_ = nullptr;

    class FetchTask : public CTask {
    public:
        FetchTask(XdosUartService &service,const CIPAddress &host,unsigned port)
        : service_(service),host_(host),port_(port) {}
        void Run() override { service_.RunFetch(host_,port_); }
    private:
        XdosUartService &service_;
        CIPAddress host_;
        unsigned port_;
    };

    bool StartFetch(char *args)
    {
        if (active_ || !net_ || !net_->IsRunning()) return false;
        u8 bytes[4];
        unsigned port;
        if (!XdosNetFetch::ParseEndpoint(args,bytes,port) || !Begin(args))
            return false;
        if (present_) {                       // identical file already in the inbox
            fetchState_ = FetchState::Done;
            return true;
        }
        fetchState_ = FetchState::Working;
        fetchActive_ = true;
        if (new FetchTask(*this,CIPAddress(bytes),port)) return true;
        Abort();
        fetchActive_ = false;
        fetchState_ = FetchState::Failed;
        return false;
    }

    void RunFetch(const CIPAddress &host,unsigned port)
    {
        const char *name = path_+sizeof("SD:/XDOS/INBOX/")-1;
        xdos_net_fetch_active=1;
        const unsigned t0=CTimer::GetClockTicks();
        sdUs_=0;
        if (xdos_fetch_pipe && !nulTarget_) StartWriter();   // 0160
        const bool received = XdosNetFetch::Download(net_,host,port,name,remaining_,
            [this](const u8 *bytes,unsigned count) { return Append(bytes,count); });
        xdos_net_fetch_active=0;
        const bool saved = received && Commit();
        fetchUs_=CTimer::GetClockTicks()-t0;   // 0128: total and SD write time for FETCH DONE
        if (!saved) Abort();
        fetchActive_ = false;
        fetchState_ = saved ? FetchState::Done : FetchState::Failed;
    }

    void ReportFetch(CSerialDevice &serial)
    {
        switch (fetchState_) {
        case FetchState::Idle: Reply(serial,"@XDOS FETCH IDLE @XDOS OK\r\n"); break;
        case FetchState::Working: Reply(serial,"@XDOS FETCH WORKING @XDOS OK\r\n"); break;
        case FetchState::Done: {
            CString done;   // 0128: fetch=total ms, sd=time inside f_write
            // Timing on its own line first; the DONE line stays exactly as tools expect it.
            done.Format("@XDOS FETCH STATS fetch=%ums sd=%ums\r\n@XDOS FETCH DONE @XDOS OK\r\n",fetchUs_/1000,sdUs_/1000);
            Reply(serial,static_cast<const char *>(done));
            break;
        }
        case FetchState::Failed: {
            CString failed;   // 0131: reason line first; the FAILED line is unchanged
            failed.Format("@XDOS FETCH STATS fail=%s fetch=%ums\r\n@XDOS FETCH FAILED @XDOS OK\r\n",
                          *XdosNetFetch::LastFailure() ? XdosNetFetch::LastFailure() : "commit",fetchUs_/1000);
            Reply(serial,static_cast<const char *>(failed));
            break;
        }
        }
    }

    static Shortcut LookupShortcut(const char *name)
    {
        static const struct { const char *name; Shortcut shortcut; } shortcuts[] = {
            {"NOTEPAD",Shortcut::Notepad}, {"CALCULATOR",Shortcut::Calculator},
            {"PAINT",Shortcut::Paint}, {"FILES",Shortcut::Files},
            {"BROWSER",Shortcut::Browser},
            {"PLAYER",Shortcut::Player}, {"MUSIC",Shortcut::Music}, {"TERMINAL",Shortcut::Terminal}, {"WIDGETS",Shortcut::Widgets}, {"BENCHMARK",Shortcut::Benchmark}
        };
        for (const auto &entry : shortcuts)
            if (!strcmp(name,entry.name)) return entry.shortcut;
        return Shortcut::None;
    }

    static void Reply(CSerialDevice &serial, const char *text)
    {
        // CSerialDevice::Write drops the tail when the TX ring is full (long
        // FILE LIST / HELP bursts on the 8-byte-FIFO mini UART). Wait for the
        // TX interrupt to drain it instead; give up after ~200 ms without progress.
        size_t left = strlen(text);
        unsigned idle = 0;
        while (left > 0) {
            int done = serial.Write(text, left);
            if (done > 0) {
                text += done;
                left -= (size_t)done;
                idle = 0;
            } else {
                if (++idle > 2000) break;
                CTimer::SimpleusDelay(100);
            }
        }
    }

    static void ReportPower(XdosCommandReply reply)
    {
        CBcmPropertyTags tags;
        TPropertyTagSimple power{};
        if (!tags.GetTag(PROPTAG_GET_THROTTLED, &power, sizeof power, sizeof power.nValue)) {
            reply.Write("@XDOS ERROR\r\n");
            return;
        }
        char status[] = "@XDOS POWER 00000000 @XDOS OK\r\n";
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < 8; ++i)
            status[12 + i] = hex[(power.nValue >> (28 - i*4)) & 15];
        reply.Write(status);
    }

    static int Digit(char ch)
    {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        return -1;
    }

    static bool Hex32(const char *text, unsigned &value)
    {
        value = 0;
        for (unsigned i = 0; i < 8; ++i) {
            int digit = Digit(text[i]);
            if (digit < 0) return false;
            value = (value << 4) | unsigned(digit);
        }
        return true;
    }

    void Abort()
    {
        if (!active_) return;
        StopWriter();   // 0160: never close the file under the writer task
        pending_ = 0;
        if (nulTarget_) { active_ = false; return; }
        f_close(&file_);
        f_unlink(Temp);
        active_ = false;
    }

    bool Begin(char *args)
    {
        char *space = strchr(args, ' ');
        if (!space || space == args || space - args > 32 || *args == '.') return false;
        for (char *p = args; p != space; ++p) {
            const char ch = *p;
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-'))
                return false;
        }
        const char *numbers = space + 1;
        if (strlen(numbers) != 17 || numbers[8] != ' ' ||
            !Hex32(numbers, remaining_) || !Hex32(numbers + 9, expected_) ||
            !remaining_ || remaining_ > 64U * 1024 * 1024) return false;   // 0168: 64 MiB (Freedoom WADs are ~27 MB)
        *space = 0;
        nulTarget_ = !strcmp(args, "NUL.BIN");   // 0128: network-only speed test, nothing written
        if (nulTarget_) {
            strcpy(path_, "SD:/XDOS/INBOX/NUL.BIN");
            crc_ = ~0U;
            pending_ = 0;
            present_ = false;
            active_ = true;
            return true;
        }
        strcpy(path_, "SD:/XDOS/INBOX/");
        strcat(path_, args);
        FRESULT result = f_mkdir("SD:/XDOS");
        if (result != FR_OK && result != FR_EXIST) return false;
        result = f_mkdir("SD:/XDOS/INBOX");
        if (result != FR_OK && result != FR_EXIST) return false;
        FILINFO info;
        present_ = false;
        const FRESULT exists = f_stat(path_, &info);
        if (exists == FR_OK) {
            // Never overwrite; but the same bytes are already there: succeed without writing,
            // so a repeated deploy does not need a new file name (R17).
            present_ = SameFile(path_, remaining_, expected_);
            return present_;
        }
        if (exists != FR_NO_FILE) return false;
        if (f_open(&file_, Temp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        crc_ = ~0U;
        pending_ = 0;
        active_ = true;
        return true;
    }

    // True when `path` holds exactly `size` bytes with CRC32 `crc`.
    static bool SameFile(const char *path, unsigned size, unsigned crc)
    {
        FIL file;
        if (f_open(&file, path, FA_READ) != FR_OK) return false;
        bool same = f_size(&file) == size;
        unsigned value = ~0U;
        unsigned char buffer[512];
        while (same) {
            UINT got = 0;
            if (f_read(&file, buffer, sizeof buffer, &got) != FR_OK) { same = false; break; }
            if (!got) break;
            value = UpdateCrc(value, buffer, got);
        }
        f_close(&file);
        return same && ~value == crc;
    }

    bool Data(const char *hex)
    {
        const unsigned length = strlen(hex);
        if (!length || (length & 1) || length > 256 || length / 2 > remaining_) return false;
        unsigned char data[128];
        for (unsigned i = 0; i < length / 2; ++i) {
            const int high = Digit(hex[2*i]), low = Digit(hex[2*i+1]);
            if (high < 0 || low < 0) return false;
            data[i] = (high << 4) | low;
        }
        return Append(data,length/2);
    }

    // 0074 (user "有線網路傳輸優化"): FETCH hands over one TCP segment (~1460 bytes) at a
    // time; writing each straight to the card made FatFs issue many single-sector writes
    // and capped downloads at ~350 KiB/s on both Ethernet and Wi-Fi. Collect 32 KB and
    // write it in one go (multi-block, sector aligned). Flushed in Commit().
    // 收集 32 KB 再一次寫入 SD（多區塊寫入），不再每個 TCP 封包寫一次。
    // 0160: two buffers; with FETCHPIPE 1 a writer task writes one while the fetch task
    // fills the other, so card busy time overlaps network receive.
    // 0160：雙緩衝；FETCHPIPE 1 時由寫入工作寫一塊，下載工作同時收下一塊。
    unsigned pendIndex_ = 0;
    unsigned char *PendBuffer()
    {
        static unsigned char *buffer[2];   // heap blocks are cache-line aligned
        if (!buffer[pendIndex_]) buffer[pendIndex_] = new unsigned char[PendSize];
        return buffer[pendIndex_];
    }

    class SdWriterTask : public CTask {
    public:
        explicit SdWriterTask(XdosUartService &service) : service_(service) {}
        void Run() override { service_.RunSdWriter(); }
    private:
        XdosUartService &service_;
    };
    CSynchronizationEvent writeReq_;
    volatile bool writeBusy_ = false, writeStop_ = false, writeFailed_ = false, writerRunning_ = false;
    const unsigned char *writeBuf_ = nullptr;
    unsigned writeLen_ = 0;

    void RunSdWriter()
    {
        while (true) {
            writeReq_.Wait();
            writeReq_.Clear();
            if (writeBusy_) {
                UINT written = 0;
                const unsigned t0 = CTimer::GetClockTicks();
                if (!(f_write(&file_, writeBuf_, writeLen_, &written) == FR_OK && written == writeLen_)) writeFailed_ = true;
                sdUs_ += CTimer::GetClockTicks() - t0;
                writeBusy_ = false;
            }
            if (writeStop_) break;
        }
        writerRunning_ = false;
    }
    void WaitWriter() { while (writeBusy_) CScheduler::Get()->Yield(); }
    void StopWriter()
    {
        if (!writerRunning_) return;
        WaitWriter();
        writeStop_ = true;
        writeReq_.Set();
        while (writerRunning_) CScheduler::Get()->Yield();
    }
    bool StartWriter()
    {
        writeBusy_ = writeStop_ = writeFailed_ = false;
        writerRunning_ = true;
        if (new SdWriterTask(*this)) return true;
        writerRunning_ = false;
        return false;
    }

    bool FlushPending()
    {
        if (nulTarget_) { pending_ = 0; return true; }
        if (!pending_) return true;
        if (writerRunning_) {   // 0160 FETCHPIPE 1
            WaitWriter();
            if (writeFailed_) return false;
            writeBuf_ = PendBuffer(); writeLen_ = pending_;
            writeBusy_ = true;
            writeReq_.Set();
            pendIndex_ ^= 1;
            pending_ = 0;
            return PendBuffer() != nullptr;
        }
        UINT written = 0;
        const unsigned t0=CTimer::GetClockTicks();
        const bool ok = f_write(&file_,PendBuffer(),pending_,&written)==FR_OK && written==pending_;
        sdUs_ += CTimer::GetClockTicks()-t0;
        pending_ = 0;
        return ok;
    }

    unsigned sdUs_ = 0, fetchUs_ = 0;   // 0128 FETCH timing
    bool nulTarget_ = false;               // 0128 FETCH ... NUL.BIN: receive + CRC only
    bool Append(const unsigned char *data,unsigned length)
    {
        if (length>remaining_) return false;
        crc_ = UpdateCrc(crc_,data,length);
        remaining_ -= length;
        while (length) {
            if (!PendBuffer()) return false;
            unsigned part = PendSize - pending_;
            if (part > length) part = length;
            memcpy(PendBuffer()+pending_,data,part);
            pending_ += part;
            data += part;
            length -= part;
            if (pending_ == PendSize && !FlushPending()) return false;
        }
        return true;
    }

    bool Commit()
    {
        if (remaining_ || ~crc_ != expected_ || !FlushPending()) { StopWriter(); return false; }
        StopWriter();   // 0160: last block written before close
        if (writeFailed_) return false;
        if (nulTarget_) { active_ = false; return true; }
        const FRESULT result = f_close(&file_);
        active_ = false;
        if (result == FR_OK && f_rename(Temp, path_) == FR_OK) return true;
        f_unlink(Temp);
        return false;
    }

    // CRC32 with a 256-entry table (0074; was 8 steps per byte). / 查表 CRC32。
    static unsigned UpdateCrc(unsigned crc, const unsigned char *data, unsigned length)
    {
        static unsigned table[256];
        static bool ready;
        if (!ready) {
            for (unsigned n = 0; n < 256; ++n) {
                unsigned c = n;
                for (unsigned bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) ? 0xEDB88320U : 0U);
                table[n] = c;
            }
            ready = true;
        }
        for (unsigned i = 0; i < length; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return crc;
    }

    static bool ReadConfig(const char *path, char *data, UINT capacity, UINT &size)
    {
        FIL config;
        if (f_open(&config, path, FA_READ) != FR_OK) return false;
        const auto length = f_size(&config);
        const bool read = length && length < capacity &&
                          f_read(&config, data, length, &size) == FR_OK && size == length;
        if (f_close(&config) != FR_OK || !read) return false;
        data[size] = 0;
        return strlen(data) == size;
    }

    static bool ReplaceConfig(const char *data, UINT size)
    {
        FIL file;
        if (f_open(&file, ConfigTemp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        UINT written = 0;
        const bool saved = f_write(&file, data, size, &written) == FR_OK &&
                           written == size && f_sync(&file) == FR_OK;
        if (f_close(&file) != FR_OK || !saved) return false;
        const auto removed = f_unlink(ConfigBackup);
        if (removed != FR_OK && removed != FR_NO_FILE) return false;
        if (f_rename(Config, ConfigBackup) != FR_OK) return false;
        if (f_rename(ConfigTemp, Config) == FR_OK) return true;
        f_rename(ConfigBackup, Config);
        return false;
    }

    // gpu_mem=<mb> in SD:/config.txt (720p/1080p H.264 needs more than 64 MB with a
    // 1080p desktop). Old file kept as SD:/config.pregpu. Restart to apply.
    static bool SetGpuMem(const char *value)
    {
        unsigned mb = 0;
        for (const char *p = value; *p >= '0' && *p <= '9'; ++p) mb = mb * 10 + unsigned(*p - '0');
        if (mb < 64 || mb > 256 || mb % 16) return false;
        return SetConfigValue("gpu_mem=", mb);
    }

    // 0067/0068 (user 2026-11-24 "KIOSK 直立模式 螢幕轉90度或270度"): the rotation is
    // done by the GPU when XDOS presents a frame (lvgl_vc4.c), set at boot from
    // cmdline.txt "xdos_rotate=N". The firmware rotation (display_hdmi_rotate) is switched
    // off and a fixed framebuffer size is kept landscape, since the HVS transposer made
    // every frame 60-80 ms slower. Restart to apply.
    static bool SetRotation(const char *value)
    {
        unsigned degrees = 0;
        for (const char *p = value; *p >= '0' && *p <= '9'; ++p) degrees = degrees * 10 + unsigned(*p - '0');
        if (degrees % 90 || degrees > 270) return false;
        static char text[4096];
        UINT size = 0;
        if (!ReadConfig(Config, text, sizeof text, size)) return false;
        unsigned w = ConfigNumber(text, "framebuffer_width="), h = ConfigNumber(text, "framebuffer_height=");
        if (w && h && w < h) { const unsigned t = w; w = h; h = t; }
        const char *const keys[] = {"display_hdmi_rotate=", "framebuffer_width=", "framebuffer_height="};
        const unsigned values[] = {0, w, h};
        if (ConfigNumber(text, "display_hdmi_rotate=") || (w && h && ConfigNumber(text, "framebuffer_width=") != w))
            if (!SetConfigValues(keys, values, w && h ? 3 : 1)) return false;
        return SetCmdlineRotate(degrees);
    }

    // cmdline.txt is one line of options; replace / add / drop "xdos_rotate=".
    static bool SetCmdlineRotate(unsigned degrees)
    {
        return SetCmdlineToken("xdos_rotate=", degrees, degrees == 0);
    }

    // 0149: replace / add / drop one "key=number" token in cmdline.txt (old file kept as
    // SD:/cmdline.pre). Used by ROTATE (xdos_rotate=) and BOOTCFG (usbpowerdelay=).
    static bool SetCmdlineToken(const char *key, unsigned value, bool drop)
    {
        static char line[1024], out[1100];
        const unsigned keyLength = unsigned(strlen(key));
        UINT size = 0;
        if (!ReadConfig("SD:/cmdline.txt", line, sizeof line, size)) { line[0] = 0; size = 0; }
        line[size] = 0;
        unsigned used = 0;
        for (const char *p = line; *p;) {
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
            const char *e = p;
            while (*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n') ++e;
            if (e > p && strncmp(p, key, keyLength) && used + unsigned(e - p) + 2 < sizeof out) {
                if (used) out[used++] = ' ';
                memcpy(out + used, p, e - p);
                used += unsigned(e - p);
            }
            p = e;
        }
        if (!drop && used + keyLength + 12 < sizeof out) {
            char digits[12]; unsigned n = 0, v = value;
            do { digits[n++] = char('0' + v % 10); v /= 10; } while (v);
            if (used) out[used++] = ' ';
            memcpy(out + used, key, keyLength); used += keyLength;
            while (n) out[used++] = digits[--n];
        }
        out[used++] = '\n';
        FIL file;
        if (f_open(&file, "SD:/cmdline.tmp", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        UINT written = 0;
        const bool saved = f_write(&file, out, used, &written) == FR_OK && written == used && f_sync(&file) == FR_OK;
        if (f_close(&file) != FR_OK || !saved) return false;
        f_unlink("SD:/cmdline.pre");
        FILINFO info;
        if (f_stat("SD:/cmdline.txt", &info) == FR_OK && f_rename("SD:/cmdline.txt", "SD:/cmdline.pre") != FR_OK) return false;
        if (f_rename("SD:/cmdline.tmp", "SD:/cmdline.txt") == FR_OK) return true;
        f_rename("SD:/cmdline.pre", "SD:/cmdline.txt");
        return false;
    }

    // Replace (or add under [all]) "key=number" lines in config.txt; the old file is
    // kept as SD:/config.pregpu.
    static bool SetConfigValue(const char *key, unsigned number)
    {
        const char *const keys[] = {key};
        const unsigned values[] = {number};
        return SetConfigValues(keys, values, 1);
    }

    static unsigned ConfigNumber(const char *text, const char *key)   // 0 = missing
    {
        const unsigned keyLength = unsigned(strlen(key));
        for (const char *line = text; *line;) {
            while (*line == ' ' || *line == '\t') ++line;
            if (!strncmp(line, key, keyLength)) {
                unsigned v = 0;
                for (const char *p = line + keyLength; *p >= '0' && *p <= '9'; ++p) v = v * 10 + unsigned(*p - '0');
                return v;
            }
            const char *next = strchr(line, '\n');
            if (!next) break;
            line = next + 1;
        }
        return 0;
    }

    static bool SetConfigValues(const char *const keys[], const unsigned values[], unsigned count)
    {
        static char input[4096], output[4400];
        UINT size = 0, used = 0;
        if (!ReadConfig(Config, input, sizeof input, size)) return false;
        char settings[4][48];
        unsigned lengths[4], keyLengths[4];
        bool replaced[4] = {};
        if (count > 4) return false;
        for (unsigned k = 0; k < count; ++k) {
            keyLengths[k] = unsigned(strlen(keys[k]));
            if (keyLengths[k] > 32) return false;
            memcpy(settings[k], keys[k], keyLengths[k]);
            char digits[10]; unsigned n = 0, v = values[k];
            do { digits[n++] = char('0' + v % 10); v /= 10; } while (v);
            unsigned at = keyLengths[k];
            while (n) settings[k][at++] = digits[--n];
            settings[k][at++] = '\n'; settings[k][at] = 0;
            lengths[k] = at;
        }
        for (const char *line = input; *line;) {
            const char *next = strchr(line, '\n');
            next = next ? next + 1 : input + size;
            const char *lineKey = line;
            while (*lineKey == ' ' || *lineKey == '\t') ++lineKey;
            bool matched = false;
            for (unsigned k = 0; k < count && !matched; ++k) {
                if (strncmp(lineKey, keys[k], keyLengths[k])) continue;
                matched = true;
                if (!replaced[k] && used + lengths[k] < sizeof output) {
                    memcpy(output + used, settings[k], lengths[k]); used += lengths[k];
                }
                replaced[k] = true;
            }
            if (!matched && used + unsigned(next - line) < sizeof output) {
                memcpy(output + used, line, next - line);
                used += next - line;
            }
            line = next;
        }
        bool header = false;
        for (unsigned k = 0; k < count; ++k) {
            if (replaced[k]) continue;
            if (!header) { memcpy(output + used, "\n[all]\n", 7); used += 7; header = true; }
            memcpy(output + used, settings[k], lengths[k]); used += lengths[k];
        }
        FIL file;
        if (f_open(&file, ConfigTemp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        UINT written = 0;
        const bool saved = f_write(&file, output, used, &written) == FR_OK && written == used && f_sync(&file) == FR_OK;
        if (f_close(&file) != FR_OK || !saved) return false;
        f_unlink("SD:/config.pregpu");
        if (f_rename(Config, "SD:/config.pregpu") != FR_OK) return false;
        if (f_rename(ConfigTemp, Config) == FR_OK) return true;
        f_rename("SD:/config.pregpu", Config);
        return false;
    }

    // 0148 (user 2026-11-26 開機加速，不用拔卡測韌體設定): a few firmware boot options in
    // SD:/config.txt can be read and set over UART. Only the keys below, numbers only, each
    // in range; SetConfigValues keeps the previous file as SD:/config.pregpu and UNDO swaps
    // it back. HDMI, memory and kernel lines are never touched here. Restart to apply.
    // 只允許少數韌體開機設定；改之前的版本存成 config.pregpu，UNDO 換回。
    static bool SetBootOption(const char *arg)
    {
        static const struct { const char *key; unsigned max; } allowed[] = {
            {"boot_delay=", 5}, {"boot_delay_ms=", 5000}, {"bootcode_delay=", 5},
            {"uart_2ndstage=", 1}, {"initial_turbo=", 60}, {"disable_splash=", 1},
            {"avoid_warnings=", 2}, {"ignore_lcd=", 1}, {"disable_touchscreen=", 1},
            {"force_eeprom_read=", 1}, {"disable_fw_kms_setup=", 1},
        };
        const char *eq = strchr(arg, '=');
        if (!eq || !eq[1]) return false;
        unsigned value = 0, digits = 0;
        for (const char *p = eq + 1; *p; ++p, ++digits) {
            if (*p < '0' || *p > '9' || digits >= 5) return false;
            value = value * 10 + unsigned(*p - '0');
        }
        // 0149: Circle USB hub power-on wait (default 510 ms per hub) lives in cmdline.txt.
        if (unsigned(eq - arg) == 13 && !strncmp(arg, "usbpowerdelay=", 14))
            return (value == 0 || (value >= 20 && value <= 1000)) && SetCmdlineToken("usbpowerdelay=", value, value == 0);   // 0 = remove (Circle default)
        for (const auto &a : allowed) {
            const unsigned keyLength = unsigned(strlen(a.key));
            if (unsigned(eq - arg + 1) == keyLength && !strncmp(arg, a.key, keyLength))
                return value <= a.max && SetConfigValue(a.key, value);
        }
        return false;
    }

    static bool UndoBootOption()   // swap config.txt and config.pregpu (UNDO twice = redo)
    {
        FILINFO info;
        if (f_stat("SD:/config.pregpu", &info) != FR_OK) return false;
        f_unlink(ConfigTemp);
        if (f_rename("SD:/config.pregpu", ConfigTemp) != FR_OK) return false;
        if (f_rename(Config, "SD:/config.pregpu") != FR_OK) { f_rename(ConfigTemp, "SD:/config.pregpu"); return false; }
        if (f_rename(ConfigTemp, Config) == FR_OK) return true;
        f_rename("SD:/config.pregpu", Config); f_rename(ConfigTemp, "SD:/config.pregpu");
        return false;
    }

    // 0154 (O1 SD speed): write an 8 MB file in INBOX, read it back, delete it; MB/s for
    // 4 KB and 64 KB blocks. Runs on core 0 while UART waits (about 2-6 s).
    static void SdBenchRun(CSerialDevice &serial, unsigned block)
    {
        static const char path[] = "SD:/XDOS/INBOX/SDBENCH.TMP";
        u8 *buffer = new u8[65536];   // heap: a static buffer pushes .bss into the XAPP RAM
        if (!buffer) { Reply(serial, "SDBENCH: no memory\r\n"); return; }
        const unsigned total = 8u << 20;
        for (unsigned i = 0; i < 65536; ++i) buffer[i] = u8(i * 7 + 3);
        FIL file; UINT done = 0; unsigned bytes = 0;
        f_unlink(path);
        xdos_sd_rd_n = xdos_sd_rd_ens_us = xdos_sd_rd_cmd_us = 0;   // 0156 per-phase timing
        xdos_sd_wr_n = xdos_sd_wr_ens_us = xdos_sd_wr_cmd_us = 0;
        xdos_ff_reads = xdos_ff_read_sect = xdos_ff_writes = xdos_ff_write_sect = 0;
        unsigned t0 = CTimer::GetClockTicks();
        if (f_open(&file, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { delete [] buffer; Reply(serial, "SDBENCH: cannot create test file\r\n"); return; }
        while (bytes < total && f_write(&file, buffer, block, &done) == FR_OK && done == block) bytes += block;
        f_sync(&file); f_close(&file);
        const unsigned writeUs = CTimer::GetClockTicks() - t0;
        const unsigned written = bytes;
        bytes = 0;
        t0 = CTimer::GetClockTicks();
        unsigned bad = 0;
        if (f_open(&file, path, FA_READ) == FR_OK) {
            while (bytes < written && f_read(&file, buffer, block, &done) == FR_OK && done) {
                bytes += done;
                for (unsigned i = 0; i < done; ++i) if (buffer[i] != u8(i * 7 + 3)) ++bad;   // every chunk holds the same pattern
            }
            f_close(&file);
        }
        const unsigned readUs = CTimer::GetClockTicks() - t0;
        f_unlink(path);
        delete [] buffer;
        auto kbps = [](unsigned b, unsigned us) { return us ? unsigned((unsigned long long)b * 1000000ULL / us / 1024) : 0; };
        CString text;
        text.Format("SDBENCH block=%u KB: write %u bytes %u ms = %u KiB/s; read %u bytes %u ms = %u KiB/s (incl. compare); bad bytes %u\r\n",
                    block / 1024, written, writeUs / 1000, kbps(written, writeUs), bytes, readUs / 1000, kbps(bytes, readUs), bad);
        Reply(serial, static_cast<const char *>(text));
        auto avg = [](unsigned us, unsigned n) { return n ? us / n : 0; };
        text.Format("  driver: write %u requests, status %u us + transfer %u us each; read %u requests, status %u us + transfer %u us each; file data: write %u x %u KB, read %u x %u KB (FFEXT %u max %u KB, read-ahead %u KB)\r\n",
                    xdos_sd_wr_n, avg(xdos_sd_wr_ens_us, xdos_sd_wr_n), avg(xdos_sd_wr_cmd_us, xdos_sd_wr_n),
                    xdos_sd_rd_n, avg(xdos_sd_rd_ens_us, xdos_sd_rd_n), avg(xdos_sd_rd_cmd_us, xdos_sd_rd_n),
                    xdos_ff_writes, avg(xdos_ff_write_sect, xdos_ff_writes) / 2, xdos_ff_reads, avg(xdos_ff_read_sect, xdos_ff_reads) / 2,
                    xdos_ff_noextend ? 0u : 1u, xdos_ff_max_sect / 2, xdos_ra_kb);
        Reply(serial, static_cast<const char *>(text));
    }

    // 0157: regression for FatFs multi-cluster transfers over NON-contiguous cluster chains.
    // A and B are written alternately (A gets runs of 1..23 clusters, B one cluster), so A's
    // chain has runs of every length on both sides of the request cap. Then B is deleted and
    // C is written into the one-cluster holes. Every byte holds a value derived from its file
    // offset, so a misplaced, repeated or missing cluster shows up as bad bytes.
    static u8 FragByte(unsigned seed, unsigned off) { unsigned x = off * 2654435761u + seed; return u8(x >> 13 ^ x >> 24 ^ off >> 9); }
    static unsigned FragCheck(CSerialDevice &serial, const char *path, unsigned seed, unsigned expect, unsigned block, u8 *buffer)
    {
        FIL file; UINT done = 0; unsigned off = 0, bad = 0;
        xdos_ff_reads = xdos_ff_read_sect = 0; xdos_sd_rd_n = 0;
        const unsigned t0 = CTimer::GetClockTicks();
        if (f_open(&file, path, FA_READ) != FR_OK) { Reply(serial, "SDFRAG: cannot open for read\r\n"); return ~0u; }
        while (off < expect + 1 && f_read(&file, buffer, block, &done) == FR_OK && done) {
            for (unsigned i = 0; i < done; ++i) if (buffer[i] != FragByte(seed, off + i)) ++bad;
            off += done;
        }
        f_close(&file);
        const unsigned us = CTimer::GetClockTicks() - t0;
        CString text;
        text.Format("SDFRAG read %s block %u: %u bytes (expect %u) in %u ms, %u SD requests, %u FatFs reads; bad bytes %u\r\n",
                    path + 15, block, off, expect, us / 1000, xdos_sd_rd_n, xdos_ff_reads, bad);
        Reply(serial, static_cast<const char *>(text));
        return off == expect ? bad : bad + 1;
    }
    static void SdFragRun(CSerialDevice &serial, unsigned clusterBytes)
    {
        static const char pa[] = "SD:/XDOS/INBOX/SDFRAG_A.TMP", pb[] = "SD:/XDOS/INBOX/SDFRAG_B.TMP", pc[] = "SD:/XDOS/INBOX/SDFRAG_C.TMP";
        if (!clusterBytes || clusterBytes > 65536) { Reply(serial, "SDFRAG: bad cluster size\r\n"); return; }
        u8 *buffer = new u8[65536 * 3];
        if (!buffer) { Reply(serial, "SDFRAG: no memory\r\n"); return; }
        f_unlink(pa); f_unlink(pb); f_unlink(pc);
        FIL fa, fb; UINT done = 0; unsigned offA = 0, offB = 0, runs = 0, fail = 0;
        if (f_open(&fa, pa, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_open(&fb, pb, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
            delete [] buffer; Reply(serial, "SDFRAG: cannot create test files\r\n"); return;
        }
        // A: run of k clusters (k = 1..23) written with one f_write, then one cluster of B, f_sync both so
        // FatFs allocates in that order. 23 clusters = 184 KB with 8 KB clusters, above the 128 KB maximum cap.
        while (offA < (4u << 20) && !fail) {
            const unsigned k = runs % 23 + 1, n = k * clusterBytes;
            for (unsigned done2 = 0; done2 < n && !fail; ) {
                const unsigned part = n - done2 > 65536 * 3 ? 65536 * 3 : n - done2;
                for (unsigned i = 0; i < part; ++i) buffer[i] = FragByte(1, offA + done2 + i);
                if (f_write(&fa, buffer, part, &done) != FR_OK || done != part) fail = 1;
                done2 += part;
            }
            offA += n; f_sync(&fa);
            for (unsigned i = 0; i < clusterBytes; ++i) buffer[i] = FragByte(2, offB + i);
            if (f_write(&fb, buffer, clusterBytes, &done) != FR_OK || done != clusterBytes) fail = 2;
            offB += clusterBytes; f_sync(&fb);
            ++runs;
        }
        f_close(&fa); f_close(&fb);
        CString text;
        text.Format("SDFRAG wrote A %u bytes in %u runs of 1..23 clusters, B %u bytes (one cluster between runs)%s\r\n",
                    offA, runs, offB, fail ? " WRITE FAILED" : "");
        Reply(serial, static_cast<const char *>(text));
        unsigned bad = 0;
        bad += FragCheck(serial, pa, 1, offA, 65536, buffer);
        bad += FragCheck(serial, pa, 1, offA, 50000, buffer);   // unaligned block size: partial sectors at both ends
        bad += FragCheck(serial, pa, 1, offA, 196608, buffer);  // one f_read larger than the request cap
        bad += FragCheck(serial, pb, 2, offB, 65536, buffer);
        // Overwrite A in place (no truncate) with 192 KB writes: f_write follows A's existing,
        // fragmented chain, so multi-cluster write requests must stop at every run end.
        if (f_open(&fa, pa, FA_WRITE) == FR_OK) {
            xdos_ff_writes = xdos_ff_write_sect = 0; xdos_sd_wr_n = 0;
            unsigned off = 0;
            while (off < offA) {
                const unsigned part = offA - off > 65536 * 3 ? 65536 * 3 : offA - off;
                for (unsigned i = 0; i < part; ++i) buffer[i] = FragByte(4, off + i);
                if (f_write(&fa, buffer, part, &done) != FR_OK || done != part) { fail = 5; break; }
                off += part;
            }
            f_close(&fa);
            text.Format("SDFRAG overwrote A in place, %u bytes, %u SD write requests, %u FatFs writes\r\n", off, xdos_sd_wr_n, xdos_ff_writes);
            Reply(serial, static_cast<const char *>(text));
            bad += FragCheck(serial, pa, 4, offA, 65536, buffer);
            bad += FragCheck(serial, pa, 4, offA, 50000, buffer);
        } else fail = 6;
        // C goes into the one-cluster holes left by B: every write request is cut at a cluster boundary.
        f_unlink(pb);
        unsigned offC = 0;
        FIL fc;
        if (f_open(&fc, pc, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
            xdos_ff_writes = xdos_ff_write_sect = 0;
            while (offC < offB + 2 * 65536) {   // a little more than the holes: the tail lands in free space after A
                for (unsigned i = 0; i < 65536; ++i) buffer[i] = FragByte(3, offC + i);
                if (f_write(&fc, buffer, 65536, &done) != FR_OK || done != 65536) { fail = 3; break; }
                offC += 65536;
            }
            f_close(&fc);
            text.Format("SDFRAG wrote C %u bytes into B's holes, %u FatFs writes\r\n", offC, xdos_ff_writes);
            Reply(serial, static_cast<const char *>(text));
            bad += FragCheck(serial, pc, 3, offC, 65536, buffer);
        } else fail = 4;
        bad += FragCheck(serial, pa, 4, offA, 65536, buffer);   // A must be unchanged after C was written
        f_unlink(pa); f_unlink(pc);
        delete [] buffer;
        text.Format("SDFRAG result: %s (FFEXT %u max %u KB)\r\n", bad || fail ? "FAIL" : "PASS", xdos_ff_noextend ? 0u : 1u, xdos_ff_max_sect / 2);
        Reply(serial, static_cast<const char *>(text));
    }

    static bool SelectHdmiTestMode(const char *mode)
    {
        const char *settings;
        if (!strcmp(mode,"720P")) {
            settings="\n[all]\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=4\n"
                     "disable_overscan=1\nframebuffer_width=1280\nframebuffer_height=720\n";
        } else if (!strcmp(mode,"1080P")) {
            settings="\n[all]\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=16\n"
                     "disable_overscan=1\nframebuffer_width=1920\nframebuffer_height=1080\n";
        } else {
            return false;
        }
        static char input[4096], output[4096];
        UINT size=0, used=0;
        if (!ReadConfig(Config,input,sizeof input,size)) return false;
        for (const char *line=input; *line;) {
            const char *next=strchr(line,'\n');
            next=next ? next+1 : input+size;
            const char *key=line;
            while (*key==' ' || *key=='\t') ++key;
            static const char *replaced[]={
                "hdmi_safe", "hdmi_group", "hdmi_mode", "hdmi_force_hotplug",
                "disable_overscan", "framebuffer_width", "framebuffer_height"
            };
            bool omit=false;
            for (auto name : replaced) {
                const auto n=strlen(name);
                if (!strncmp(key,name,n) && (key[n]=='=' || key[n]==':' || key[n]==' '))
                    omit=true;
            }
            if (!omit) {
                memcpy(output+used,line,next-line);
                used+=next-line;
            }
            line=next;
        }
        const auto length=strlen(settings);
        if (used+length>=sizeof output) return false;
        memcpy(output+used,settings,length);
        return ReplaceConfig(output,used+length);
    }

    static bool SetKernel(const char *name)
    {
        static char input[4096], output[4120];
        UINT size = 0, used = 0;
        if (!ReadConfig(Config, input, sizeof input, size)) return false;
        bool all = true, replaced = false;
        for (const char *line = input; *line;) {
            const char *next = strchr(line, '\n');
            next = next ? next + 1 : input + size;
            const char *end = next;
            while (end > line && strchr("\r\n \t", end[-1])) --end;
            const char *key = line;
            while (key < end && (*key == ' ' || *key == '\t')) ++key;
            const auto length = end - key;
            if (length && *key == '[') all = length == 5 && !memcmp(key, "[all]", 5);
            constexpr char legacy[] = "include xdboot.txt";
            if (length == sizeof legacy - 1 && !memcmp(key, legacy, sizeof legacy - 1)) {
                line = next;
                continue;
            }
            if (length >= 7 && !memcmp(key, "kernel=", 7)) {
                if (!all || replaced) return false;
                const auto prefix = key - line + 7;
                memcpy(output + used, line, prefix);
                used += prefix;
                const auto nameLength = strlen(name);
                memcpy(output + used, name, nameLength);
                used += nameLength;
                memcpy(output + used, end, next - end);
                used += next - end;
                replaced = true;
            } else {
                memcpy(output + used, line, next - line);
                used += next - line;
            }
            line = next;
        }
        return replaced && ReplaceConfig(output, used);
    }

    static bool RestoreConfig()
    {
        static char backup[4096];
        UINT size = 0;
        return ReadConfig(ConfigBackup, backup, sizeof backup, size) &&
               ReplaceConfig(backup, size);
    }

    static bool CheckImage(const char *path, unsigned expected)
    {
        FIL image;
        if (f_open(&image, path, FA_READ) != FR_OK) return false;
        bool ok = f_size(&image) > 0 && f_size(&image) <= 16U * 1024 * 1024;
        unsigned crc = ~0U;
        unsigned char chunk[1024];
        while (ok) {
            UINT count = 0;
            ok = f_read(&image, chunk, sizeof chunk, &count) == FR_OK;
            if (!ok || !count) break;
            crc = UpdateCrc(crc, chunk, count);
        }
        return f_close(&image) == FR_OK && ok && ~crc == expected;
    }

    static bool SelectBoot(char *args)
    {
        char *space = strchr(args, ' ');
        if (!space || space - args < 5 || space - args > 12 ||
            strlen(space + 1) != 8) return false;
        unsigned expected;
        if (!Hex32(space + 1, expected)) return false;
        *space = 0;
        if (strcmp(space - 4, ".IMG")) return false;
        for (const char *p = args; p != space - 4; ++p) {
            if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) return false;
        }
        char inbox[40] = "SD:/XDOS/INBOX/";
        char root[20] = "SD:/";
        strcat(inbox, args);
        strcat(root, args);
        FILINFO info;
        const FRESULT existing = f_stat(root, &info);
        if (existing == FR_NO_FILE) {
            if (!CheckImage(inbox, expected) || f_rename(inbox, root) != FR_OK) return false;
        } else if (existing != FR_OK || !CheckImage(root, expected)) {
            return false;
        }
        return SetKernel(args);
    }

    enum class Command { Unknown, Help, Ping, Power, Lvgl, BenchResult, Audio, Open, Play, Close, Fetch, FetchStatus, Reset, Cancel, Boot, BootClear, Put, Data, End, HdmiMode, Xapp2, Xapp2Close, Xapp2Status, File, Mode, LvShow, Net, Mouse, Launch, Lang, GpuMem, Rotate, VcFault, Flash, FbMaxH, SdDma, WlIrq, NetSpin, UsbFo, BootCfg, LanIdle, SdBench, FfExt, SdFrag, FetchPipe, ReadAhead, PanicTest, Mp3Test };
    struct CommandEntry { Command command; const char *name; bool arguments; bool terminal; };
    static constexpr CommandEntry commandTable_[] = {
        {Command::Help, "HELP", false, true},
        {Command::Ping, "PING", false, true},
        {Command::Power, "POWER", false, true},
        {Command::Lvgl, "LVGL", false, true},
        {Command::BenchResult, "BENCH-RESULT", false, true},
        {Command::Audio, "AUDIO", false, true},
        {Command::Open, "OPEN", true, false},
        {Command::Play, "PLAY", true, false},
        {Command::Close, "CLOSE", false, false},
        {Command::Fetch, "FETCH", true, false},
        {Command::File, "FILE", true, true},
        {Command::FetchStatus, "FETCH-STATUS", false, false},
        {Command::Reset, "RESET", false, false},
        {Command::Cancel, "CANCEL", false, false},
        {Command::Boot, "BOOT", true, false},
        {Command::BootClear, "BOOT-CLEAR", false, false},
        {Command::Put, "PUT", true, false},
        {Command::Data, "DATA", true, false},
        {Command::End, "END", false, false},
        {Command::HdmiMode, "HDMI-MODE", true, false},
        {Command::Xapp2Status, "XAPP2-STATUS", false, false},
        {Command::Xapp2Close, "XAPP2-CLOSE", true, false},
        {Command::Xapp2, "XAPP2", true, false},
        {Command::Mode, "MODE", false, false},
        {Command::Mode, "MODE", true, false},
        {Command::LvShow, "LVSHOW", true, false},   // C15-7/8 test: SD image + TC font
        {Command::Net, "NET", false, true},          // Pi address (LAN may change)
        {Command::Mouse, "MOUSE", true, false},      // test pointer: MOUSE x y CLICK|DOWN|UP|MOVE|WHEEL n
        {Command::Launch, "LAUNCH", true, false},    // open a desktop app by its name
        {Command::Lang, "LANG", false, false},       // current language
        {Command::Lang, "LANG", true, false},        // LANG ZH-TW: switch now (not saved)
        {Command::GpuMem, "GPUMEM", true, false},    // GPUMEM 128: gpu_mem in config.txt (restart to apply)
        {Command::Rotate, "ROTATE", true, false},    // ROTATE 0|90|180|270: display_hdmi_rotate (restart)
        {Command::VcFault, "VCFAULT", false, false}, // 0089 test build: VideoCore fault counters
        {Command::VcFault, "VCFAULT", true, false},  // VCFAULT m n: 1 shim retry, 2 next wait, 3 slot, 4 data quota, 5 service quota
#if XDOS_TESTCMDS
        {Command::Flash, "FLASH", true, false},      // 0108 FLASH n: full-screen black/white for n s (tearing test)
#endif
        {Command::FbMaxH, "FBMAXH", true, false},    // 0110 FBMAXH n: max_framebuffer_height in config.txt (restart)
        {Command::SdDma, "SDDMA", false, false},     // 0132 SDDMA: SD DMA state and counters
        {Command::SdDma, "SDDMA", true, false},      // 0132 SDDMA ON|OFF: SD card data by DMA until reset
        {Command::NetSpin, "NETSPIN", true, false},  // 0138 NETSPIN a b: Wi-Fi main-loop yield loop a, net-task event wait b (A/B test)
        {Command::UsbFo, "USBFO", true, false},
        {Command::LanIdle, "LANIDLE", true, false},
        {Command::SdBench, "SDBENCH", false, false},
        {Command::SdFrag, "SDFRAG", false, false},
        {Command::FetchPipe, "FETCHPIPE", true, false},
        {Command::ReadAhead, "READAHEAD", true, false},
        {Command::Mp3Test, "MP3TEST", true, false},   // 0189 MP3TEST <file>: run the kernel MP3 decoder over a file, print counts
        {Command::PanicTest, "PANICTEST", false, false},   // 0167: force a CLogger panic (checks that the message gets out and the Pi restarts)   // 0165 READAHEAD <KB>: read-ahead size (0 = off, max 64)   // 0160 FETCHPIPE 0|1: overlap network receive and SD writes in FETCH   // 0157: non-contiguous cluster regression
        {Command::FfExt, "FFEXT", true, false},  // 0156 FFEXT 0|1: FatFs transfers across contiguous clusters (A/B)  // 0154 O1: SD write/read speed, 8 MB test file in INBOX (4 KB and 64 KB blocks)  // 0153 LANIDLE n: after n empty LAN bulk-ins, start the next one 10 ms later (0 = off)
        {Command::BootCfg, "BOOTCFG", true, false},  // 0148 BOOTCFG GET | key=value | UNDO: firmware boot options in config.txt (restart)      // 0139 USBFO 0|1: re-poll periodic IN frame overruns after the interval (A/B)
        {Command::WlIrq, "WLIRQ", true, false},      // 0137 WLIRQ n: Wi-Fi card interrupt mode 0/1/2 (diagnosis build)
    };

    static const CommandEntry *FindCommand(const char *line)
    {
        for (const auto &entry : commandTable_) {
            const auto length = strlen(entry.name);
            if (!strncmp(line,entry.name,length) &&
                line[length] == (entry.arguments ? ' ' : '\0')) return &entry;
        }
        return nullptr;
    }

    void PrintHelp(XdosCommandReply reply, bool terminal)
    {
        for (const auto &entry : commandTable_) {
            if (terminal && !entry.terminal) continue;
            reply.Write(entry.name);
            reply.Write(entry.arguments ? " <args>\r\n" : "\r\n");
        }
        reply.Write("@XDOS OK\r\n");
    }

    void RunFileCommand(const char *args, XdosCommandReply reply)
    {
        if (!strncmp(args, "LIST ", 5)) {   // R20: "FILE LIST SD:/XDOS/INBOX" -> one "FILE <size> <name>" per entry
            DIR dir;
            if (f_opendir(&dir, args + 5) != FR_OK) {
                reply.Write("FILE LIST: cannot open directory\r\n@XDOS ERROR\r\n");
                return;
            }
            FILINFO info;
            unsigned count = 0;
            while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
                CString line;
                line.Format("FILE %u %s%s\r\n", (unsigned)info.fsize, info.fname,
                            (info.fattrib & AM_DIR) ? "/" : "");
                reply.Write((const char *)line);
                ++count;
            }
            f_closedir(&dir);
            CString done;
            done.Format("FILE LIST: %u entries\r\n@XDOS OK\r\n", count);
            reply.Write((const char *)done);
            return;
        }
        if (!strncmp(args, "READ ", 5)) {   // 0159: "FILE READ SD:/XDOS/INBOX/WK08.BIN": read all, CRC32, progress every 1 MB (WK08 freeze hunt)
            FIL file;
            if (f_open(&file, args + 5, FA_READ) != FR_OK) { reply.Write("FILE READ: cannot open\r\n@XDOS ERROR\r\n"); return; }
            u8 *buffer = new u8[65536];
            if (!buffer) { f_close(&file); reply.Write("FILE READ: no memory\r\n@XDOS ERROR\r\n"); return; }
            const unsigned size = unsigned(f_size(&file)), t0 = CTimer::GetClockTicks();
            unsigned off = 0, crc = ~0u, next = 0; UINT got = 0; FRESULT fr = FR_OK;
            xdos_sd_rd_n = 0;
            while (off < size) {
                if (off >= next) {   // print before the read, so a freeze shows the last offset reached
                    CString line;
                    line.Format("FILE READ at %u (cluster %u) %u ms\r\n", off, unsigned(file.clust), (CTimer::GetClockTicks() - t0) / 1000);
                    reply.Write((const char *)line);
                    next += 1u << 20;
                }
                if ((fr = f_read(&file, buffer, 65536, &got)) != FR_OK || !got) break;
                crc = UpdateCrc(crc, buffer, got);
                off += got;
            }
            f_close(&file);
            delete [] buffer;
            CString done;
            done.Format("FILE READ: %u of %u bytes, CRC32 %08X, %u ms, %u SD requests, FatFs result %u\r\n%s",
                        off, size, ~crc, (CTimer::GetClockTicks() - t0) / 1000, xdos_sd_rd_n, unsigned(fr),
                        off == size ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
            reply.Write((const char *)done);
            return;
        }
        if (!strncmp(args, "CAT ", 4)) {   // "FILE CAT SD:/config.txt": print a small text file (<= 4 KiB)
            FIL file;
            if (f_open(&file, args + 4, FA_READ) != FR_OK) {
                reply.Write("FILE CAT: cannot open\r\n@XDOS ERROR\r\n");
                return;
            }
            char text[4097];
            UINT got = 0;
            f_read(&file, text, sizeof text - 1, &got);
            f_close(&file);
            text[got] = 0;
            for (char *line = text; line && *line;) {
                char *next = strchr(line, '\n');
                if (next) *next++ = 0;
                CString out;
                out.Format("CAT %s\r\n", line);
                reply.Write((const char *)out);
                line = next;
            }
            reply.Write("@XDOS OK\r\n");
            return;
        }
        if (!strncmp(args, "MOVE ", 5)) {   // "FILE MOVE SD:/XDOS/INBOX/X.APP SD:/XDOS/APPS/X.APP" (replaces)
            char src[128], dst[128];
            const char *space = strchr(args + 5, ' ');
            const unsigned n = space ? unsigned(space - (args + 5)) : 0;
            if (!n || n >= sizeof src || strlen(space + 1) >= sizeof dst ||
                strncmp(args + 5, "SD:/XDOS/", 9) || strncmp(space + 1, "SD:/XDOS/", 9) || PowerTransferActive()) {
                reply.Write("Usage: FILE MOVE <SD:/XDOS/src> <SD:/XDOS/dst>\r\n@XDOS ERROR\r\n");
                return;
            }
            memcpy(src, args + 5, n); src[n] = 0;
            strcpy(dst, space + 1);
            // 0121: keep dst when src is missing (was unlinked first, losing XDOS.CFG).
            FILINFO srcInfo{};
            FRESULT result = f_stat(src, &srcInfo);
            if (result == FR_OK) {
                f_unlink(dst);   // replace an older copy
                result = f_rename(src, dst);
            }
            CString message;
            message.Format("FILE MOVE: %s\r\n%s", result == FR_OK ? "moved" : "FatFs error",
                           result == FR_OK ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
            reply.Write(static_cast<const char *>(message));
            return;
        }
        if (strncmp(args, "DELETE ", 7)) {
            reply.Write("Usage: FILE DELETE <SD:/XDOS/path or USB:/path> | FILE MOVE <src> <dst> | FILE LIST <dir> | FILE READ <path>\r\n@XDOS ERROR\r\n");
            return;
        }
        if (PowerTransferActive()) {
            reply.Write("FILE DELETE: transfer busy\r\n@XDOS ERROR\r\n");
            return;
        }
        const FRESULT result = XdosDeleteFile(args + 7);
        if (result == FR_OK) reply.Write("FILE DELETE: deleted\r\n@XDOS OK\r\n");
        else {
            CString message;
            message.Format("FILE DELETE: FatFs error %u\r\n@XDOS ERROR\r\n", unsigned(result));
            reply.Write(static_cast<const char *>(message));
        }
    }

    bool RunQuery(Command command, XdosCommandReply reply, bool terminal)
    {
        if (command==Command::Audio) { ReportMusicAudio(reply); return true; }
        if (command==Command::Help) {
            PrintHelp(reply,terminal);
            return true;
        }
        if (command==Command::Ping) {
            reply.Write("@XDOS READY 1\r\n");
            return true;
        }
        if (command==Command::Power) {
            ReportPower(reply);
            return true;
        }
        if (command==Command::BenchResult) {
            XdosPrintBenchmarkReport(reply);
            return true;
        }
        if (command==Command::Net) {
            char info[120];
            xdos_net_describe(info, sizeof info);
            CString line;
            line.Format("@XDOS NET %s @XDOS OK\r\n", info);
            reply.Write((const char *)line);
            return true;
        }
        if (command==Command::Lvgl) {
            if (!lvglStats_.windowMs) {
                reply.Write("@XDOS LVGL unavailable @XDOS OK\r\n");
                return true;
            }
            CString status;
            status.Format("@XDOS LVGL window_ms=%u avg_us=%u max_us=%u calls=%u labels=%u "
                          "cpu_pct=%u dma_flushes=%u cpu_flushes=%u wfi_us=%u @XDOS OK\r\n",
                          lvglStats_.windowMs,lvglStats_.averageUs,lvglStats_.maximumUs,
                          lvglStats_.calls,lvglStats_.labels,lvglStats_.cpuPercent,
                          lvglStats_.dmaFlushes,lvglStats_.cpuFlushes,lvglStats_.wfiUs);
            reply.Write((const char *)status);
            return true;
        }
        return false;
    }

    void Dispatch(CSerialDevice &serial, bool mounted)
    {
        if (strncmp(line_, "@XDOS ", 6)) {
            xdos_serial_feed_line(line_);   // R22: plain console lines go to Serial readers
            return;
        }
        char *cmd = line_ + 6;
        const auto *entry = FindCommand(cmd);
        if (entry) ++commands_;
        const auto command = entry ? entry->command : Command::Unknown;
        const XdosCommandReply reply{&serial, [](void *port,const char *message) {
            Reply(*static_cast<CSerialDevice *>(port),message);
        }};
        if (RunQuery(command,reply,false)) return;
        if (command == Command::File) {
            if (mounted) RunFileCommand(cmd + 5, reply);
            else reply.Write("FILE DELETE: SD unavailable\r\n@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::FfExt) {   // 0156
            const char *arg = cmd + 6;
            while (*arg == ' ') ++arg;
            if (*arg == '0' || *arg == '1') xdos_ff_noextend = *arg == '0';
            if (*arg) ++arg;
            while (*arg == ' ') ++arg;
            unsigned kb = 0;   // 0157: optional max request size in KB (4..128)
            while (*arg >= '0' && *arg <= '9') kb = kb * 10 + unsigned(*arg++ - '0');
            if (kb >= 4 && kb <= 128) xdos_ff_max_sect = kb * 2;
            CString text;
            text.Format("@XDOS FFEXT %u max %u KB @XDOS OK\r\n", xdos_ff_noextend ? 0u : 1u, xdos_ff_max_sect / 2);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::Mp3Test) {   // 0189
            if (!mounted || active_) { Reply(serial, "@XDOS MP3TEST: SD busy @XDOS ERROR\r\n"); return; }
            static char text[600];
            xdos_mp3_selftest(cmd + 8, text, sizeof text);
            Reply(serial, text);
            Reply(serial, "\r\n@XDOS OK\r\n");
            return;
        }
        if (command==Command::PanicTest) {   // 0167
            Reply(serial, "@XDOS PANICTEST: forcing a panic now @XDOS OK\r\n");
            CLogger::Get()->Write("panictest", LogPanic, "PANICTEST from UART (0167 test, not a fault)");
            return;
        }
        if (command==Command::ReadAhead) {   // 0165
            const char *arg = cmd + 10;
            while (*arg == ' ') ++arg;
            if (*arg >= '0' && *arg <= '9') {
                unsigned kb = 0;
                while (*arg >= '0' && *arg <= '9') kb = kb * 10 + unsigned(*arg++ - '0');
                if (kb <= 64) xdos_ra_kb = kb;
            }
            CString text;
            text.Format("@XDOS READAHEAD %u KB hits=%u fills=%u bypass=%u drops=%u @XDOS OK\r\n",
                        xdos_ra_kb, xdos_ra_hits, xdos_ra_fills, xdos_ra_bypass, xdos_ra_drops);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::FetchPipe) {   // 0160
            const char *arg = cmd + 10;
            while (*arg == ' ') ++arg;
            if (*arg == '0' || *arg == '1') { if (!fetchActive_) xdos_fetch_pipe = *arg == '1'; }
            CString text;
            text.Format("@XDOS FETCHPIPE %u @XDOS OK\r\n", xdos_fetch_pipe);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::SdFrag) {   // 0157
            if (!mounted || active_) { Reply(serial, "@XDOS SDFRAG: SD busy or unavailable @XDOS ERROR\r\n"); return; }
            FATFS *fs = nullptr; DWORD freeClusters = 0;
            const unsigned clusterBytes = f_getfree("SD:", &freeClusters, &fs) == FR_OK && fs ? unsigned(fs->csize) * 512 : 0;
            SdFragRun(serial, clusterBytes);
            Reply(serial, "@XDOS OK\r\n");
            return;
        }
        if (command==Command::SdBench) {   // 0154
            if (!mounted || active_) { Reply(serial, "@XDOS SDBENCH: SD busy or unavailable @XDOS ERROR\r\n"); return; }
            {
                static const char *const hs[] = { "not tried", "card has no high speed", "switch failed", "50 MHz high speed" };
                CString text;
                FATFS *fs = nullptr; DWORD freeClusters = 0;
                const unsigned clusterBytes = f_getfree("SD:", &freeClusters, &fs) == FR_OK && fs ? unsigned(fs->csize) * 512 : 0;
                text.Format("SDBENCH FAT cluster %u bytes (one FatFs disk read never crosses a cluster)\r\n", clusterBytes);
                Reply(serial, static_cast<const char *>(text));
                volatile u32 *sdhost = reinterpret_cast<volatile u32 *>(0x3F202000);   // BCM2837 SDHOST
                text.Format("SDBENCH sd clock %u Hz, high speed: %s; SDCDIV=0x%x SDHCFG=0x%x\r\n", xdos_sd_clock, hs[xdos_sd_hs < 4 ? xdos_sd_hs : 0],
                            sdhost[0x0c / 4], sdhost[0x38 / 4]);
                Reply(serial, static_cast<const char *>(text));
            }
            SdBenchRun(serial, 4096);
            SdBenchRun(serial, 32768);   // largest request the DMA lite channel takes in one go
            SdBenchRun(serial, 65536);
            Reply(serial, "@XDOS OK\r\n");
            return;
        }
        if (command==Command::LanIdle) {   // 0153
            const char *arg = cmd + 8;
            while (*arg == ' ') ++arg;
            unsigned value = 0, digits = 0;
            for (const char *c = arg; *c >= '0' && *c <= '9' && digits < 6; ++c, ++digits) value = value * 10 + unsigned(*c - '0');
            if (digits) xdos_lan_idle_n = value;
            CString text;
            text.Format("@XDOS LANIDLE %u @XDOS OK\r\n", xdos_lan_idle_n);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::UsbFo) {
            const char *arg = cmd + 6;
            while (*arg == ' ') ++arg;
            if (*arg == '0' || *arg == '1') xdos_usb_fo_fix = unsigned(*arg - '0');
            CString text;
            text.Format("@XDOS USBFO %u @XDOS OK\r\n", xdos_usb_fo_fix);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::NetSpin) {
            const char *arg = cmd + 8;
            while (*arg == ' ') ++arg;
            if (*arg == '0' || *arg == '1') { xdos_net_spin = *arg - '0'; ++arg; }
            while (*arg == ' ') ++arg;
            if (*arg == '0' || *arg == '1') xdos_wlan_evwait = *arg - '0';
            CString text;
            text.Format("@XDOS NETSPIN spin=%d evwait=%d @XDOS OK\r\n", xdos_net_spin, xdos_wlan_evwait);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::WlIrq) {
            // 0137: Wi-Fi SDIO card interrupt handling mode (only used by the XDOS_WLAN_IRQ_DIAG build).
            const char *arg = cmd + 5;
            while (*arg == ' ') ++arg;
            if (*arg >= '0' && *arg <= '2') xdos_ci_mode = *arg - '0';
            CString text;
            text.Format("@XDOS WLIRQ %d @XDOS OK\r\n", xdos_ci_mode);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::SdDma) {
            // 0132: switch SD card DMA (multi-block transfers) on or off until the next reset.
            const char *arg = cmd + 5;
            while (*arg == ' ') ++arg;
            if (!strncmp(arg, "ON", 2)) xdos_sd_dma = 1;
            else if (!strncmp(arg, "OFF", 3)) xdos_sd_dma = 0;
            else if (!strncmp(arg, "YIELD", 5)) xdos_sd_yield = 1;     // 0133: wait for SD by Yield()
            else if (!strncmp(arg, "NOYIELD", 7)) xdos_sd_yield = 0;
            CString text;
            text.Format("@XDOS SDDMA %s%s dma=%u pio=%u bounce=%u @XDOS OK\r\n", xdos_sd_dma ? "ON" : "OFF", xdos_sd_yield ? " YIELD" : "",
                        xdos_sd_dma_n, xdos_sd_pio_n, xdos_sd_dma_bounce);
            Reply(serial, static_cast<const char *>(text));
            return;
        }
        if (command==Command::FbMaxH) {
            // 0110: three framebuffer pages need a virtual height of 3 screens; the Pi 3
            // firmware limits it to max_framebuffer_height (2560 rows here by default).
            unsigned rows = 0;
            for (const char *p = cmd + 7; *p >= '0' && *p <= '9' && rows < 100000; ++p) rows = rows * 10 + unsigned(*p - '0');
            const bool ok = mounted && !active_ && rows >= 1080 && rows <= 6480 && SetConfigValue("max_framebuffer_height=", rows);
            Reply(serial, ok ? "@XDOS FBMAXH saved in config.txt; restart to apply @XDOS OK\r\n"
                             : "@XDOS FBMAXH: use 1080..6480 @XDOS ERROR\r\n");
            return;
        }
        if (command==Command::BootCfg) {   // 0148
            const char *arg = cmd + 8;
            while (*arg == ' ') ++arg;
            if (!mounted || active_) { Reply(serial, "@XDOS BOOTCFG: SD busy or unavailable @XDOS ERROR\r\n"); return; }
            if (!strcmp(arg, "GET")) {
                static char text[4096];
                UINT size = 0;
                if (!ReadConfig(Config, text, sizeof text, size)) { Reply(serial, "@XDOS BOOTCFG: cannot read config.txt @XDOS ERROR\r\n"); return; }
                for (char *line = text; *line;) {
                    char *next = strchr(line, '\n');
                    if (next) *next++ = 0;
                    char *cr = strchr(line, '\r');
                    if (cr) *cr = 0;
                    CString out;
                    out.Format("BOOTCFG | %s\r\n", line);
                    Reply(serial, static_cast<const char *>(out));
                    if (!next) break;
                    line = next;
                }
                UINT lineSize = 0;   // 0149: cmdline.txt too (usbpowerdelay=, xdos_rotate=)
                if (ReadConfig("SD:/cmdline.txt", text, sizeof text, lineSize)) {
                    for (char *c = text; *c; ++c) if (*c == '\r' || *c == '\n') { *c = 0; break; }
                    CString out;
                    out.Format("BOOTCFG cmdline.txt | %s\r\n", text);
                    Reply(serial, static_cast<const char *>(out));
                }
                Reply(serial, "@XDOS OK\r\n");
                return;
            }
            if (!strcmp(arg, "UNDO")) {
                Reply(serial, UndoBootOption() ? "@XDOS BOOTCFG config.txt <-> config.pregpu swapped; restart to apply @XDOS OK\r\n"
                                               : "@XDOS BOOTCFG UNDO: no config.pregpu @XDOS ERROR\r\n");
                return;
            }
            Reply(serial, SetBootOption(arg) ? "@XDOS BOOTCFG saved (config.pregpu = old config.txt); restart to apply @XDOS OK\r\n"
                                             : "@XDOS BOOTCFG: GET, UNDO or one of boot_delay boot_delay_ms bootcode_delay uart_2ndstage initial_turbo disable_splash avoid_warnings ignore_lcd disable_touchscreen force_eeprom_read disable_fw_kms_setup usbpowerdelay =number @XDOS ERROR\r\n");
            return;
        }
        if (command==Command::GpuMem) {
            const bool ok=mounted && !active_ && SetGpuMem(cmd+7);
            Reply(serial,ok ? "@XDOS GPUMEM saved (config.pregpu = old config.txt); restart to apply @XDOS OK\r\n"
                            : "@XDOS GPUMEM: use 64..256 in steps of 16 @XDOS ERROR\r\n");
            return;
        }
        if (command==Command::VcFault) {   // 0089: only in XDOS_VCFAULT=1 builds (weak symbols)
            if (!&xdos_vchiq_fault_mode) { Reply(serial,"@XDOS VCFAULT: not a fault-injection build @XDOS ERROR\r\n"); return; }
            if (cmd[7]==' ') {
                const char *p=cmd+8; int mode=0, after=0;
                while (*p>='0' && *p<='9') mode=mode*10+(*p++-'0');
                while (*p==' ') ++p;
                while (*p>='0' && *p<='9') after=after*10+(*p++-'0');
                xdos_vchiq_fault_after=after; xdos_vchiq_fault_mode=mode;
            }
            CString line;
            line.Format("@XDOS VCFAULT mode=%d after=%d hits=%u retry_exhausted=%u wait_timeouts=%u last_ms=%u @XDOS OK\r\n",
                        xdos_vchiq_fault_mode,xdos_vchiq_fault_after,xdos_vchiq_fault_hits,
                        xdos_vchiq_retry_exhausted,xdos_vchiq_wait_timeouts,xdos_vchiq_fault_ms);
            Reply(serial,(const char *)line);
            return;
        }
        if (command==Command::Rotate) {
            const bool ok=mounted && !active_ && SetRotation(cmd+7);
            Reply(serial,ok ? "@XDOS ROTATE saved in cmdline.txt (old: cmdline.pre); restart to apply @XDOS OK\r\n"
                            : "@XDOS ROTATE: use 0, 90, 180 or 270 @XDOS ERROR\r\n");
            return;
        }
        if (command==Command::HdmiMode) {
            const bool ok=mounted && !active_ && SelectHdmiTestMode(cmd+10);
            Reply(serial,ok ? "@XDOS HDMI-MODE @XDOS OK\r\n" : "@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Xapp2 || command==Command::Xapp2Close ||
            command==Command::Xapp2Status) {
            const char *arg = command==Command::Xapp2 ? cmd + 6 :
                              command==Command::Xapp2Close ? cmd + 12 : "";
            bool queued = !active_;
            if (queued && command==Command::Xapp2) {
                queued = mounted && arg[0] && strlen(arg) < sizeof xapp2Name_ &&
                         !strchr(arg, '/') && !strchr(arg, ':') && !xapp2Name_[0];
                if (queued) strcpy(xapp2Name_, arg);
            } else if (queued && command==Command::Xapp2Close) {
                queued = arg[0] >= '0' && arg[0] <= '3' && !arg[1];
                if (queued) xapp2Close_ = arg[0] - '0';
            } else if (queued) {
                xapp2Status_ = true;
            }
            if (!queued) Reply(serial, "@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Mouse) {
            int x=0, y=0, n=0; const char *p=cmd+6;
            while (*p==' ') ++p;
            while (*p>='0' && *p<='9') x=x*10+(*p++-'0'), ++n;
            while (*p==' ') ++p;
            while (*p>='0' && *p<='9') y=y*10+(*p++-'0'), ++n;
            while (*p==' ') ++p;
            if (!strncasecmp(p,"WHEEL",5)) {
                p+=5; while (*p==' ') ++p;
                const bool neg=*p=='-'; if (*p=='-'||*p=='+') ++p;
                int w=0, m=0; while (*p>='0' && *p<='9') w=w*10+(*p++-'0'), ++m;
                Reply(serial, n>=2 && m && xdos_uart_wheel(x,y,neg?-w:w) ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
                return;
            }
            const int action=!strcasecmp(p,"DOWN")?1:!strcasecmp(p,"UP")?2:!strcasecmp(p,"CLICK")?3:0;
            Reply(serial, n>=2 && xdos_uart_mouse(x,y,action) ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Launch) {
            Reply(serial, xdos_desktop_launch(cmd+7) ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Lang) {
            int keys=0;
            if (cmd[4]==' ') { keys=xdos_lang_load(cmd+5); xdos_desktop_repaint(); }
            CString line;
            line.Format("@XDOS LANG %s font=%s%s%s\r\n", xdos_lang_code(), xdos_lang_font() ? "sd" : "builtin",
                        keys<0 ? " file=missing" : "", keys<0 ? " @XDOS ERROR" : " @XDOS OK");
            Reply(serial, (const char *)line);
            return;
        }
#if XDOS_TESTCMDS
        if (command==Command::Flash) {
            char report[96];
            unsigned seconds = 0;
            for (const char *p = cmd + 6; *p >= '0' && *p <= '9' && seconds < 1000; ++p) seconds = seconds * 10 + (*p - '0');
            const int ok = xdos_lv_flash(seconds, report, sizeof report);
            Reply(serial, report);
            Reply(serial, ok ? "\r\n@XDOS OK\r\n" : "\r\n@XDOS ERROR\r\n");
            return;
        }
#endif
        if (command==Command::LvShow) {
            // C15-7/8: show an SD image and a Traditional Chinese label in an LVGL
            // overlay for 8 s (exercises the draw-unit file path and the TC font).
            char report[160];
            const int ok = xdos_lv_showcase(cmd + 7, report, sizeof report);
            Reply(serial, report);
            Reply(serial, ok ? "\r\n@XDOS OK\r\n" : "\r\n@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Mode) {
            const char *arg = cmd[4] ? cmd + 5 : "?";
            if (active_ || modeArg_[0] || strlen(arg) >= sizeof modeArg_) Reply(serial, "@XDOS ERROR\r\n");
            else strcpy(modeArg_, arg);
            return;
        }
        if (command==Command::Close) {
            if (!active_ && shortcut_ == Shortcut::None) shortcut_ = Shortcut::Close;
            else CompleteClose(serial,false);
            return;
        }
        if (command==Command::Play) {
            const char *path=cmd+5;
            if (mounted && !active_ && shortcut_==Shortcut::None && *path &&
                strlen(path)<sizeof playPath_) {
                strcpy(playPath_,path);
                shortcut_=Shortcut::Play;
            } else Reply(serial,"@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Open) {
            const auto requested = LookupShortcut(cmd+5);
            if (mounted && !active_ && shortcut_ == Shortcut::None && requested != Shortcut::None)
                shortcut_ = requested;
            else
                CompleteOpen(serial,false);
            return;
        }
        if (command==Command::FetchStatus) {
            ReportFetch(serial);
            return;
        }
        if (command==Command::Fetch) {
            Reply(serial,mounted && StartFetch(cmd+6) ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
            return;
        }
        if (fetchActive_) {
            Reply(serial,"@XDOS ERROR\r\n");
            return;
        }
        if (command==Command::Reset && !active_) {
            Reply(serial, "@XDOS RESETTING\r\n");
            resetting_ = true;
            RestartSystem();
            return;
        }
        lastActivity_ = CTimer::GetClockTicks();
        bool ok = false;
        if (mounted) {
            if (command==Command::Cancel) {
                Abort();
                ok = true;
            } else if (!active_ && command==Command::Boot) {
                ok = SelectBoot(cmd + 5);
            } else if (!active_ && command==Command::BootClear) {
                ok = RestoreConfig();
            } else if (!active_ && command==Command::Put) {
                ok = Begin(cmd + 4);
                if (ok && present_) {             // identical file already there: no DATA needed
                    Reply(serial, "@XDOS PRESENT @XDOS OK\r\n");
                    return;
                }
            } else if (active_ && command==Command::Data) {
                ok = Data(cmd + 5);
            } else if (active_ && command==Command::End) {
                ok = Commit();
            }
        }
        if (!ok) Abort();
        Reply(serial, ok ? "@XDOS OK\r\n" : "@XDOS ERROR\r\n");
    }
};
