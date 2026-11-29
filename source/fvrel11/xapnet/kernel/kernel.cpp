#include <circle/multicore.h>
#include "xapp_loader.h"
#include "kernel.h"
#include "xdos_net_config.h"
// Build identity (set by build-filesv2.sh): kernel label and the paired XAPP name prefix.
#ifndef XDOS_BUILD_TAG
#define XDOS_BUILD_TAG "FVMNET2"
#endif
#ifndef XDOS_APP_PREFIX
#define XDOS_APP_PREFIX "N9"
#endif
#include "uart_service.h"
#include "benchmark_report.inc"

static XdosUartService &TerminalUart()
{
    static XdosUartService uart;
    return uart;
}
#include "xdos_text_keys.h"
#include "xapp_keypad.h"
#include <circle/actled.h>
#include <strings.h>
#include "xdos_arduino/Arduino.h"
#include "xdos_arduino/xdos_arduino_runtime.h"
#include "app_shortcut.h"
#include "xapp_v2_runtime.h"
#include "xdos_mode.h"
#include "xdos_lang_api.h"
#include "xdos_corejobs.h"
#include "xdos_note_v2.h"
#include "xdos_files_v2.h"
#include "xdos_terminal_v2.h"
#include "xdos_media_v2.h"
#include "xdos_browser_v2.h"
#include "xdos_file_delete.h"
#include "xdos_bootcheck.h"
#include "xapp_loader_v2.h"
#include <circle/bcmrandom.h>
#include "xapp_loader.h"
#include "storage.h"
#include "p0_metrics.h"
#include "lvgl_vc4.h"
#include <circle/bcmpropertytags.h>
#include <circle/memory.h>
#include <vc4/vchiq/vchiqdevice.h>
extern "C" void xdos_mark_clean_shutdown();   // 0081
extern "C" { volatile unsigned xdos_net_fetch_active; }
extern "C" volatile unsigned xdos_net_us,xdos_net_n,xdos_net_frames,xdos_net_sleep_ms;
extern "C" void xdos_core_set_lend_limit(unsigned limit);   // R16-B lending policy (circle-lvgl/xdos_lv_os.cpp)
extern "C" volatile int xdos_cpu_awake;
extern "C" void xdos_lv_fs_init(void);   // C15-7 (circle-lvgl/xdos_lv_os.cpp)
extern "C" { unsigned xdos_vc_mem_mb; }   // GPU memory split (gpu_mem), MB; video player checks it
extern "C" volatile unsigned xdos_lvgl_due_us;
extern "C" volatile int xdos_background_busy;   // xdos_wifi.cpp (0051)
extern "C" volatile unsigned xdos_wfi_microseconds;
extern "C" volatile unsigned xdos_prof_irq_us, xdos_prof_irq_n, xdos_prof_fiq_us, xdos_prof_fiq_n, xdos_prof_idle_int_us;
// XDOS Tune: sleep in WFE until LVGL is due. The generic-timer event stream
// wakes WFE every ~0.43 ms, interrupts wake it too, so the deadline is met
// without the 10 ms tick of MsSleep. Time spent here counts as idle (CPU%).
extern "C" { volatile unsigned xdos_lan_urbs, xdos_lan_rx_frames, xdos_lan_rx_us, xdos_lan_tx_us, xdos_lan_tx_frames, xdos_tcp_gap, xdos_tcp_dup, xdos_tcp_dup_near; extern volatile unsigned xdos_lan_rx_drops, xdos_lan_empty, xdos_lan_deferred, xdos_lan_idle_n; }   // 0128 (lan7800_burst.py), 0153
extern "C" volatile unsigned xdos_net_sleep_ms;   // circle-net/nettask.cpp: 1 = fast polling (0074)
static void XdosEnableEventStream()   // generic-timer event stream: wakes WFE every ~0.2 ms
{
    static bool eventStream = false;
    if (!eventStream) {
        unsigned ctl;
        asm volatile("mrc p15, 0, %0, c14, c1, 0" : "=r"(ctl));
        ctl = (ctl & ~0xF8U) | (12U << 4) | (1U << 2);   // EVNTI=12, EVNTEN
        asm volatile("mcr p15, 0, %0, c14, c1, 0" :: "r"(ctl));
        asm volatile("isb");
        eventStream = true;
    }
}
static void XdosIdleUntilLvglDue()
{
    XdosEnableEventStream();
    const unsigned start = CTimer::GetClockTicks();
    int remaining = (int)(xdos_lvgl_due_us - start);
    if (remaining > 20000) remaining = 20000;
    if (remaining <= 300) return;
    const unsigned until = start + (unsigned)remaining - 200U;
    const unsigned i0 = xdos_prof_irq_us + xdos_prof_fiq_us;
    while ((int)(until - CTimer::GetClockTicks()) > 0) asm volatile("wfe");
    xdos_wfi_microseconds += CTimer::GetClockTicks() - start;
    xdos_prof_idle_int_us += xdos_prof_irq_us + xdos_prof_fiq_us - i0;
}
extern "C" unsigned xdos_vc4_clock_us() { return CTimer::GetClockTicks(); }
extern "C" void xdos_present_frame();
extern "C" void xdos_arduino_set_act_led(int on)
{
    if (on) CActLED::Get()->On();
    else CActLED::Get()->Off();
}
#include <circle/xdos_test_debug.h>
extern "C" { extern volatile unsigned xdos_wfi_entries; extern volatile unsigned xdos_wfi_microseconds; }
#include <circle/bcmframebuffer.h>
#include <circle/net/ipaddress.h>
#include <circle/net/netconfig.h>
#include <circle/netdevice.h>
#include <circle/startup.h>
#include <circle/bcmwatchdog.h>
#include <circle/string.h>
#include <assert.h>
#include <string.h>
#include <strings.h>
#include "player_host.inc"
#include "music_host.inc"
#ifndef XDOS_LVGL_PERF
#define XDOS_LVGL_PERF 0
#endif


// One-shot Circle cooperative task: postpone Ethernet PHY probing, Wi-Fi
// firmware loading, WPA2 and DHCP until the first desktop frame is visible.
// This task never draws the boot splash and does not block boot completion.
bool xdosBootIconsDrawn = false;
class CNetworkInitTask : public CTask
{
public:
    explicit CNetworkInitTask(CKernel *owner) : CTask(64*1024), owner_(owner) {}
    void Run(void) override
    {
        owner_->InitializeNetworkAfterDesktop();
    }
private:
    CKernel *owner_;
};

class CArduinoSketchTask : public CTask
{
public:
    CArduinoSketchTask() : CTask(32*1024) {}
    void Run(void) override
    {
        setup();
        for (;;) {
            loop();
            xdos_arduino_mark_loop();
            // A user sketch cannot be made fully preemptible with Circle's
            // cooperative scheduler; give other tasks at least one timeslice.
            CScheduler::Get()->MsSleep(1);
        }
    }
};

extern "C" void xdos_miniuart_info(unsigned *clockRate, unsigned *baudrate);   // circle-lib/serial.cpp
extern "C" unsigned xdos_miniuart_recheck(void);
class CNetSubSystem;
class CInterruptSystem;
void xdos_gpio_init(CInterruptSystem *interrupts);   // xdos_gpio.cpp (R23)
extern "C" void xdos_net_attach(CNetSubSystem *subsystem);   // xdos_net.cpp

// R19 work mode state (main loop, core 0).
namespace {
XdosModeConfig modeCfg;
XdosMode workMode = XdosMode::Desktop;
bool autorunPending, kioskToggleRequest;
bool desktopStartupPending;       // 0184: GUI mode opens the startup app (KIOSK=) once after boot
unsigned desktopStartupAtUs;
int kioskSlot = -1;
unsigned kioskRetryAtUs, kioskOpenFails, kioskRestarts;
constexpr unsigned XdosKeyKioskToggle = 290;   // Ctrl+Alt+Esc

void ModeLog(CSerialDevice *serial, const char *text)
{
    if (serial) serial->Write(text, strlen(text));
}
}

CKernel *CKernel::instance_=0;


// 0167: CLogger panic handler. Circle prints the panic line into the interrupt-driven TX
// ring buffer and then halts every core with interrupts off, so only "ESC[1m00:08" of the
// line ever left the Pi (2026-11-28 12:00 / 13:09 freezes). Drain the buffer by polling, say
// that the Pi restarts, and let the hardware watchdog restart it 2 s later.
// 0167：panic 時用輪詢把訊息送完，再由看門狗 2 秒後重開（原本整台停住、訊息送不出去）。
extern "C" volatile int xdos_serial_panic;
static CXdosSerial *s_panicSerial;
static void XdosPanicHandler()
{
    xdos_serial_panic=1;
    if (!s_panicSerial) return;
    static const char note[]="\r\n[PANIC] XDOS: the message above stopped the system; restarting in 2 s\r\n";
    s_panicSerial->PanicFlush();   // the panic line itself, still in the ring buffer
    volatile unsigned *io=(volatile unsigned *)(ARM_IO_BASE+0x215040);
    volatile unsigned *lsr=(volatile unsigned *)(ARM_IO_BASE+0x215054);
    for (const char *p=note; *p; ++p) {
        unsigned guard=0;
        while (!(*lsr & 0x20) && ++guard<1000000) {}
        *io=(unsigned char)*p;
    }
    CBcmWatchdog wd;
    wd.Start(2);
}

CKernel::CKernel()
: screen_(0, 0), serial_(&interrupt_), timer_(&interrupt_), logger_(options_.GetLogLevel()<LogWarning ? options_.GetLogLevel() : LogWarning,&timer_),
  usb_(&interrupt_,&timer_,TRUE),
  emmc_(&interrupt_,&timer_,&actLED_),
#if XDOS_HAS_WIFI
  wlan_("SD:/firmware/"),
#endif
  net_(0),
#if XDOS_HAS_WIFI
  wpa_(0),
#endif
#if XDOS_USE_LVGL
  lvgl_(&screen_),
#endif
  storageTask_(0), storageMounted_(false),
  keyboard_(0), mouse_(0), keyHead_(0), keyTail_(0), mouseHead_(0), mouseTail_(0),
  debugSerialReady_(FALSE), networkInit_(FALSE), cursorVisible_(FALSE),
  lvglMousePresent_(FALSE),
  networkMode_(NetworkNone),
  back_(0),front_(0),pitch_(0),depth_(0),screenWidth_(0),screenHeight_(0),
  cursorX_(512),cursorY_(384),prevCursorX_(512),prevCursorY_(384),cursorMoved_(FALSE)
{
    instance_=this;
    actLED_.Blink(5);
}
CKernel::~CKernel() { instance_=0; }

void CKernel::Debug(const char *message)
{
    // Do not write with CScreenDevice::Write() during splash: it would corrupt
    // the pixels managed by CBootSplash. The same log is mirrored to UART.
    if(debugSerialReady_ && message) serial_.Write(message,strlen(message));
}

void CKernel::Boot(unsigned stage,const char *component,const char *detail,CBootSplash::TStatus status)
{
    boot_.Report(stage,component,detail,status);
    LogBootTiming(component);   // 0145: time of every boot step (boot speed work)
    if ((status==CBootSplash::WARNING || status==CBootSplash::ERROR) &&
        boot_.GetLineCount()) {
        Debug(boot_.GetLine(boot_.GetLineCount()-1));
        Debug("\r\n");
    }
}

void CKernel::LogBootTiming(const char *stage)
{
#if 1
    CString line;
    line.Format("[BOOT PERF] %s=%u us\r\n",stage,
                (unsigned)(CTimer::GetClockTicks()-bootStartUs_));
    Debug((const char *)line);
#else
    (void)stage;
#endif
}

extern "C" { unsigned xdos_display_rotation; }   // 0068: 0 / 90 / 180 / 270 (lvgl.cpp, xdos_lvgl)

// 0069 Settings app (core 0, from LVGL callbacks). Rotation takes effect after a restart.
extern "C" int xdos_set_rotation(unsigned degrees)
{
    return XdosUartService::ApplyRotation(degrees) ? 0 : -1;
}

static unsigned AppendCfgLine(char *out, unsigned used, const char *key, const char *value)
{
    const unsigned k = strlen(key), v = strlen(value);
    memcpy(out + used, key, k); used += k;
    out[used++] = '=';
    memcpy(out + used, value, v); used += v;
    out[used++] = '\n';
    return used;
}

// 0125: 32 random bits from the BCM2837 hardware generator (entropy for TLS in XAPPs).
// 0129 TLS core service (xdos_tls_service.cpp)
void XdosTlsServiceSetHost(const XdosHostApiV1 *api);
void XdosTlsServicePoll();

extern "C" unsigned xdos_random32(void)
{
    CBcmRandomNumberGenerator rng;
    return rng.GetNumber();
}

// 0127: SSH removed at the user's request. These names stay exported (R17: the ABI list
// only grows) but do nothing. / 使用者取消 SSH；依 R17 保留匯出名稱，僅為空殼。
extern "C" int xdos_task_start(void (*)(void *), void *, unsigned, const char *) { return -1; }
extern "C" int xdos_shell_run(const char *, void (*)(void *, const char *), void *) { return -1; }
extern "C" const char *xdos_shell_cwd(void) { return "/"; }
extern "C" int xdos_ssh_password_ok(const char *) { return 0; }

// 0120: can this XAPP load on this kernel? (Settings lists only these as startup apps.)
// 0 = yes. / 這個 XAPP 能否在本核心載入（Settings 只列出可用的）。
extern "C" int xdos_xapp_check(const char *path)
{
    const char *why = "";
    // V1 files pass CheckFile (fixed slot) but the V1 loader is gone: V2 only.
    return path && XappLoaderV2::AbiOfFile(path) == 2 &&
           XappLoaderV2::CheckFile(path, &why) == XappLoaderV2::OK ? 0 : -1;
}

// 0174 (user 2026-11-28): default sound output for apps (XDOS.CFG AUDIO=JACK|HDMI, set in
// Settings > System; default the 3.5 mm jack). 1 = 3.5 mm jack, 0 = HDMI.
// 預設聲音輸出（XDOS.CFG AUDIO=，在設定 > 系統選）；內定 3.5 mm。
extern "C" int xdos_audio_jack(void)
{
    FIL file;
    if (f_open(&file, "SD:/XDOS/XDOS.CFG", FA_READ) != FR_OK) return 1;
    static char text[2048];
    UINT got = 0;
    f_read(&file, text, sizeof text - 1, &got);
    f_close(&file);
    text[got] = 0;
    for (const char *line = text; *line;) {
        const char *k = line;
        while (*k == ' ' || *k == '\t') ++k;
        if (!strncasecmp(k, "AUDIO", 5)) {
            const char *v = k + 5;
            while (*v == ' ' || *v == '\t') ++v;
            if (*v == '=') {
                ++v;
                while (*v == ' ' || *v == '\t') ++v;
                return strncasecmp(v, "HDMI", 4) ? 1 : 0;
            }
        }
        const char *next = strchr(line, '\n');
        if (!next) break;
        line = next + 1;
    }
    return 1;
}

// Set KEY=VALUE in SD:/XDOS/XDOS.CFG (replace the line or append it); keeps the other
// lines and comments. Returns 0 on success.
extern "C" int xdos_cfg_set(const char *key, const char *value)
{
    if (!key || !value || !*key || strlen(key) > 24 || strlen(value) > 60) return -1;
    static char in[2048], out[2200];
    UINT got = 0;
    FIL file;
    in[0] = 0;
    if (f_open(&file, "SD:/XDOS/XDOS.CFG", FA_READ) == FR_OK) {
        f_read(&file, in, sizeof in - 1, &got);
        f_close(&file);
        in[got] = 0;
    }
    const unsigned keyLength = strlen(key);
    unsigned used = 0;
    bool replaced = false;
    for (const char *line = in; *line;) {
        const char *next = strchr(line, '\n');
        next = next ? next + 1 : line + strlen(line);
        const char *k = line;
        while (*k == ' ' || *k == '\t') ++k;
        const char *eq = k;
        while (*eq && *eq != '=' && *eq != '\n' && *eq != ' ' && *eq != '\t') ++eq;
        if (unsigned(eq - k) == keyLength && !strncasecmp(k, key, keyLength)) {
            if (!replaced) used = AppendCfgLine(out, used, key, value);
            replaced = true;
        } else if (used + unsigned(next - line) < sizeof out) {
            memcpy(out + used, line, next - line);
            used += unsigned(next - line);
        }
        line = next;
    }
    if (!replaced) {
        if (used && out[used - 1] != '\n') out[used++] = '\n';
        used = AppendCfgLine(out, used, key, value);
    }
    if (f_open(&file, "SD:/XDOS/XDOS.TMP", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    UINT put = 0;
    const bool ok = f_write(&file, out, used, &put) == FR_OK && put == used;
    if (f_close(&file) != FR_OK || !ok) return -1;
    f_unlink("SD:/XDOS/XDOS.BAK");
    f_rename("SD:/XDOS/XDOS.CFG", "SD:/XDOS/XDOS.BAK");
    return f_rename("SD:/XDOS/XDOS.TMP", "SD:/XDOS/XDOS.CFG") == FR_OK ? 0 : -1;
}

boolean CKernel::Initialize()
{
    bootStartUs_=CTimer::GetClockTicks();
    // Initialize IRQ before the interrupt-backed UART receive buffer.
    const boolean irqReady = interrupt_.Initialize();
    debugSerialReady_=irqReady && serial_.Initialize(921600);
    if (debugSerialReady_) {   // 0145: firmware time = system timer at kernel entry
        CString line;
        line.Format("[BOOT PERF] kernel_entry_since_reset=%u us\r\n",bootStartUs_);
        Debug((const char *)line);
    }
    const auto usable = [](const CBcmFrameBuffer *fb) {
        return fb && fb->GetBuffer() && fb->GetDepth()==16 &&
               fb->GetWidth()>=640 && fb->GetWidth()<=4096 &&
               fb->GetHeight()>=480 && fb->GetHeight()<=2048 &&
               fb->GetPitch()>=fb->GetWidth()*2 && fb->GetPitch()<=16384 &&
               fb->GetSize()/fb->GetPitch()>=fb->GetHeight();
    };
#ifndef XDOS_FB_PAGES
#define XDOS_FB_PAGES 2
#endif
#if XDOS_FB_PAGES == 3
    // 0110/0112: three framebuffer pages for the LVGL direct flip (Circle falls back to two
    // if the firmware refuses; lvgl_direct then stays on two pages).
    CBcmFrameBuffer::SetDoubleBufferedPages(3);
#endif
    bool fallback = !screen_.Initialize() || !usable(screen_.GetFrameBuffer());
    if (fallback && (!screen_.Resize(1024,768) || !usable(screen_.GetFrameBuffer()))) {
        Debug("[BOOT ERROR] HDMI SCREEN INIT FAILED\r\n");
        return FALSE;
    }
    CBcmFrameBuffer *fb=screen_.GetFrameBuffer();
    CString resolution;
    resolution.Format("[DISPLAY] %ux%u RGB565 (%s)\r\n",fb->GetWidth(),fb->GetHeight(),
                      fallback ? "fallback request 1024x768" : "firmware auto");
    Debug(resolution);
    {   // R20: the debug console is the mini UART on GPIO14/15 (PL011 left for Bluetooth).
        unsigned clock=0,baud=0;
        xdos_miniuart_info(&clock,&baud);
        CString uartLine;
        uartLine.Format("[UART] mini UART GPIO14/15, core clock %u Hz, %u baud (921600 requested)\r\n",clock,baud);
        Debug(uartLine);
    }
    // 0082: the splash turns with the desktop (cmdline.txt xdos_rotate, UART ROTATE).
    if(!boot_.Begin(fb,options_.GetAppOptionDecimal("xdos_rotate",0))) {
        Debug("[BOOT ERROR] HDMI FRAMEBUFFER UNAVAILABLE\r\n");
        return FALSE;
    }
    Boot(1,"DISPLAY","HDMI Framebuffer ready");
    Boot(2,"UART",debugSerialReady_?"921600 8N1 enabled":"unavailable, using HDMI logs",
         debugSerialReady_?CBootSplash::OK:CBootSplash::WARNING);

    CDevice *logDevice=debugSerialReady_ ? (CDevice*)&serial_ : (CDevice*)&screen_;
    if(!logger_.Initialize(logDevice)) {
        Boot(3,"LOGGER","initialization failed",CBootSplash::ERROR);
        return FALSE;
    }
    Boot(3,"LOGGER","diagnostic messages active");
    if(debugSerialReady_) {   // 0167: a panic must reach the UART, then restart instead of halting
        s_panicSerial=&serial_;
        logger_.RegisterPanicHandler(XdosPanicHandler);
    }
    if(!irqReady) {
        Boot(4,"IRQ","initialization failed",CBootSplash::ERROR);
        return FALSE;
    }
    Boot(4,"IRQ","ARM interrupts initialized");
    xdos_gpio_init(&interrupt_);   // R23: GPIO interrupts for apps / sketches
    if(!timer_.Initialize()) {
        Boot(5,"TIMER","initialization failed",CBootSplash::ERROR);
        return FALSE;
    }
    Boot(5,"TIMER","system clock online");
    // USB, network, Wi-Fi, DHCP, browser and the desktop start after the splash (user
    // 2026-11-24: items that start after the splash are not boot steps; not listed).
    // 開機畫面後才啟動的項目不列在開機畫面。

    if(!fb||!fb->GetBuffer()||!fb->GetPitch()) {
        Boot(6,"FRAMEBUFFER","invalid framebuffer",CBootSplash::ERROR);
        return FALSE;
    }
    if(fb->GetDepth()!=16 && fb->GetDepth()!=32) {
        Boot(6,"FRAMEBUFFER","unsupported color depth",CBootSplash::ERROR);
        return FALSE;
    }
    front_=(u8*)(unsigned long)fb->GetBuffer();
    pitch_=fb->GetPitch();
    depth_=fb->GetDepth();
    screenWidth_=fb->GetWidth();
    screenHeight_=fb->GetHeight();
    if(screenHeight_>2048 || pitch_>16384 || screenWidth_>4096) {
        Boot(6,"FRAMEBUFFER","dimensions exceed supported range",CBootSplash::ERROR);
        return FALSE;
    }
    const unsigned total=pitch_*screenHeight_;
#if XDOS_USE_LVGL
    {   // 0068: GPU screen rotation from cmdline.txt "xdos_rotate=90|180|270" (UART ROTATE).
        // LVGL and the desktop work in the rotated (logical) size; lvgl_vc4.c turns the
        // frame when presenting it. Needs the VC4 path (see Run()).
        const unsigned r=options_.GetAppOptionDecimal("xdos_rotate",0);
        xdos_display_rotation=(r==90 || r==180 || r==270) ? r : 0;
        if (xdos_display_rotation==90 || xdos_display_rotation==270) {
            const unsigned t=screenWidth_; screenWidth_=screenHeight_; screenHeight_=t;
        }
        if (xdos_display_rotation) {
            CString line;
            line.Format("[DISPLAY] rotated %u degrees: logical %ux%u\r\n",xdos_display_rotation,screenWidth_,screenHeight_);
            Debug(line);
        }
    }
#endif
#if !XDOS_USE_LVGL
    back_=new u8[total];
    if(!back_) {
        Boot(6,"MEMORY","allocating Back Buffer failed",CBootSplash::ERROR);
        return FALSE;
    }
    memset(back_,0,total);
    Boot(6,"VIDEO RAM","Back Buffer allocated; partial redraw enabled");
#else
    Boot(6,"VIDEO RAM","LVGL partial buffers; no full-screen XDOS back buffer");
#endif


    LogBootTiming("syscheck_start");
    SystemCheck();   // 0081: 07 SYSTEM CHECK
    LogBootTiming("syscheck_end");
    desktop_.Resize(screenWidth_,screenHeight_);
// V0.5.3: Do not initialize or probe Ethernet/WLAN/DHCP in the boot path.
// Input devices are discovered later by Run(), as before.
desktop_.SetNetwork(false,"NET: STARTS IN DESKTOP");

    desktop_.Print("\n--- BOOT LOG ---\n");
    for(unsigned i=0;i<boot_.GetLineCount();++i) {
        desktop_.Print(boot_.GetLine(i));
        desktop_.Print("\n");
    }
    desktop_.Print("--- END BOOT LOG ---\n");

    // LVGL owns screen input and draw buffers when selected; never register
    // the legacy mouse event callback against the same CMouseDevice.
#if XDOS_USE_LVGL
    if (depth_ != 16) {
        Debug("[LVGL] requires 16-bit framebuffer; rebuild with DEPTH=16\r\n");
        return FALSE;
    }
    if (!lvgl_.Initialize()) {
        Debug("[LVGL] initialization failed\r\n");
        return FALSE;
    }
    LogBootTiming("lvgl_init_end");
    xdos_lv_fs_init();   // C15-7: LVGL "S:" drive = SD card (images, fonts)
    {   // GPU memory (gpu_mem in config.txt): 720p/1080p H.264 does not fit in 64 MB.
        CBcmPropertyTags tags;
        TPropertyTagMemory vc;
        if (tags.GetTag(PROPTAG_GET_VC_MEMORY, &vc, sizeof vc)) xdos_vc_mem_mb = vc.nSize >> 20;
        CString line;
        line.Format("[VIDEO] GPU memory %u MB\r\n", xdos_vc_mem_mb);
        Debug((const char *)line);
    }
    boot_.Finish(bootWarnings_ ? "BOOT READY WITH WARNINGS - see SD:/XDOS/LOG/BOOTCHK.TXT"
                               : "BOOT READY - opening XD OS desktop");
    if (bootWarnings_) scheduler_.MsSleep(3000);   // 0081: time to read warnings; 0146: no 150 ms pause when all OK (the splash stays until the desktop draws)
#else
    boot_.Finish(bootWarnings_ ? "BOOT READY WITH WARNINGS - see SD:/XDOS/LOG/BOOTCHK.TXT"
                               : "BOOT READY - opening XD OS desktop");
    if (bootWarnings_) scheduler_.MsSleep(3000);   // 0081: time to read warnings; 0146: no 150 ms pause when all OK (the splash stays until the desktop draws)
    desktop_.Render(back_,pitch_,depth_);
    memcpy(front_,back_,total);
    desktop_.ClearDamage();
#endif
    return TRUE;
}


// ---------------------------------------------------------------------------------------
// 0081 boot system check (user 2026-11-25 「開機階段先進行確認」): fast checks shown as
// step 07 on the splash; warnings never stop the boot. Results: splash, UART, and
// SD:/XDOS/LOG/BOOTCHK.TXT. / 開機系統檢查：供電／溫度、SD 卡、上次是否正常關機、XAPP 相容性。
// ---------------------------------------------------------------------------------------
static const char RunningFlag[]="SD:/XDOS/RUNNING.FLG";
// 0088: FatFs adapter for the testable probe in xdos_bootcheck.h.
static_assert(FR_OK==XdosFrOk && FR_NO_FILE==XdosFrNoFile && FR_EXIST==XdosFrExist,"FatFs codes");
struct FatFsProbe {
    FIL file;
    int OpenNew(const char *name) { return f_open(&file,name,FA_WRITE|FA_CREATE_NEW); }
    int Write(const void *p,unsigned n,unsigned &w) { UINT x=0; const int r=f_write(&file,p,n,&x); w=x; return r; }
    int Close() { return f_close(&file); }
    int OpenRead(const char *name) { return f_open(&file,name,FA_READ); }
    int Read(void *p,unsigned n,unsigned &g) { UINT x=0; const int r=f_read(&file,p,n,&x); g=x; return r; }
    int Unlink(const char *name) { return f_unlink(name); }
};   // present while XDOS runs
static bool g_fsReady=false;

extern "C" void xdos_mark_clean_shutdown()
{
    if (!g_fsReady) return;
    const FRESULT fr=f_unlink(RunningFlag);       // 0084 (Codex review): report failures
    if (fr!=FR_OK && fr!=FR_NO_FILE)
        CLogger::Get()->Write("BOOTCHK",LogWarning,"RUNNING.FLG not removed (FatFs %d): next boot reports an unclean shutdown",int(fr));
}

void CKernel::SystemCheck()
{
    char log[2048]; log[0]=0;
    unsigned warnings=0;
    auto line=[&](const char *component,const char *detail,CBootSplash::TStatus status) {
        if (status!=CBootSplash::OK) ++warnings;
        Boot(7,component,detail,status);
        CString text;
        text.Format("[BOOTCHK] %s %s - %s\r\n",status==CBootSplash::OK ? "OK  " : "WARN",component,detail);
        if (strlen(log)+text.GetLength()<sizeof log) strcat(log,(const char *)text);
    };
    const unsigned startUs=CTimer::GetClockTicks();

    // 1. Power and temperature (firmware flags). Under-voltage on a Pi 3B shows up later
    //    as USB disconnects and SD errors. / 供電不足會造成 USB 斷線、SD 錯誤。
    {
        CBcmPropertyTags tags;
        TPropertyTagSimple throttled{};
        throttled.nValue=0;
        TPropertyTemperature temp{};
        temp.nTemperatureId=TEMPERATURE_ID;
        const bool haveFlags=tags.GetTag(PROPTAG_GET_THROTTLED,&throttled,sizeof throttled,4);
        const bool haveTemp=tags.GetTag(PROPTAG_GET_TEMPERATURE,&temp,sizeof temp,4);
        const unsigned flags=haveFlags ? throttled.nValue : 0;
        const unsigned celsius=haveTemp ? temp.nValue/1000 : 0;
        CString detail;
        if (flags & 0x10001u) {
            detail.Format("UNDER-VOLTAGE detected (0x%05X) - use a 5V 2.5A supply, %u C",flags,celsius);
            line("POWER",detail,CBootSplash::WARNING);
        } else if (flags & 0xE000Eu) {
            detail.Format("CPU throttled / capped (0x%05X), %u C",flags,celsius);
            line("POWER",detail,CBootSplash::WARNING);
        } else if (celsius>=80) {
            detail.Format("supply OK, CPU %u C - too hot, check cooling",celsius);
            line("POWER",detail,CBootSplash::WARNING);
        } else {
            if (haveFlags) detail.Format("supply OK, CPU %u C",celsius);
            else detail.Format("flags unavailable, CPU %u C",celsius);
            line("POWER",detail,CBootSplash::OK);
        }
    }

    // 2. SD card: mount now (InitializeDesktopStorage reuses it), folders, write test.
    earlyMountTried_=true;
    earlyHostOk_=emmc_.Initialize();
    earlyMountResult_=earlyHostOk_ ? int(f_mount(&filesystem_,"SD:",1)) : -1;
    g_fsReady=earlyHostOk_ && earlyMountResult_==FR_OK;
    if (!earlyHostOk_) line("SD CARD","SD host failed - no apps, settings or logs",CBootSplash::WARNING);
    else if (!g_fsReady) {
        CString detail; detail.Format("FAT mount failed (%d) - card damaged or not FAT32",earlyMountResult_);
        line("SD CARD",detail,CBootSplash::WARNING);
    } else {
        unsigned created=0;
        static const char *const dirs[]={"SD:/XDOS","SD:/XDOS/APPS","SD:/XDOS/INBOX","SD:/XDOS/LOG"};
        for (const char *dir : dirs) {
            FILINFO info{};
            if (f_stat(dir,&info)!=FR_OK && f_mkdir(dir)==FR_OK) ++created;
        }
        // Write, read back and delete 512 bytes: finds read-only / failing cards. The logic
        // (never overwrite or delete a file we did not create) is in xdos_bootcheck.h.
        static u8 pattern[512], back[512];
        static FatFsProbe probeFs;
        const XdosProbeResult probe=XdosRunWriteProbe(probeFs,startUs,pattern,back);
        const bool writeOk=probe.result==XdosProbe::Ok;
        DWORD freeClusters=0; FATFS *fs=nullptr;
        const bool haveFree=f_getfree("SD:",&freeClusters,&fs)==FR_OK && fs;
        const unsigned freeMb=haveFree ? unsigned((unsigned long long)freeClusters*fs->csize*512/1048576) : 0;
        CString detail;
        if (!writeOk) {
            detail.Format("%s",XdosProbeText(probe.result));
            line("SD CARD",detail,CBootSplash::WARNING);
        } else if (haveFree && freeMb<64) {
            detail.Format("only %u MB free - deploys and settings may fail",freeMb);
            line("SD CARD",detail,CBootSplash::WARNING);
        } else {
            detail.Format("FAT32 ready, write test OK, %u MB free%s",freeMb,created ? ", folders created" : "");
            line("SD CARD",detail,CBootSplash::OK);
        }
    }

    // 3. Last shutdown: RUNNING.FLG is removed by every orderly restart / shutdown.
    if (g_fsReady) {
        // 0084 (Codex review): only FR_NO_FILE means a clean shutdown; any other error is
        // "unknown", and failing to create the flag is reported too.
        FILINFO info{};
        const FRESULT st=f_stat(RunningFlag,&info);
        const XdosShutdown last=XdosClassifyRunningFlag(int(st));   // 0088: xdos_bootcheck.h
        if (last==XdosShutdown::Unclean)
            line("SHUTDOWN","previous session ended without shutdown (power loss or crash)",CBootSplash::WARNING);
        else if (last==XdosShutdown::Clean)
            // A fresh card has no flag either, so say what is known (Codex review, 0085).
            line("SHUTDOWN","no unclean shutdown detected",CBootSplash::OK);
        else {
            CString detail; detail.Format("unknown - flag unreadable (FatFs %d)",int(st));
            line("SHUTDOWN",detail,CBootSplash::WARNING);
        }
        FIL file;
        const FRESULT op=f_open(&file,RunningFlag,FA_WRITE|FA_CREATE_ALWAYS);
        const FRESULT cl=op==FR_OK ? f_close(&file) : op;
        if (cl!=FR_OK) {
            CString detail; detail.Format("cannot create RUNNING.FLG (FatFs %d) - next boot cannot detect power loss",int(cl));
            line("SHUTDOWN",detail,CBootSplash::WARNING);
        }
    }

    // 4. Desktop XAPPs: header and kernel imports, without loading. Incompatible ones
    //    are greyed on the desktop. / 不相容的 XAPP 在桌面變灰、不能開啟。
    if (g_fsReady) {
        // 0184: heap instead of a 13 KB static (kernel .bss must stay below the 3 MB XAPP area).
        auto *apps=new XdosDesktopApp[XdosDesktopAppLimit];
        const unsigned count=apps ? XdosReadDesktopApps(
            *reinterpret_cast<XdosDesktopApp (*)[XdosDesktopAppLimit]>(apps)) : 0;
        unsigned bad=0;
        for (unsigned i=0;i<count;++i) {
            if (!apps[i].incompatible) continue;
            ++bad;
            CString detail; detail.Format("%s: %s",apps[i].name,apps[i].why);
            line("APPS",detail,CBootSplash::WARNING);
        }
        if (!bad) {
            // Preflight only (header + imports); the loader still validates the image at launch.
            CString detail; detail.Format("%u desktop XAPPs pass preflight (header + imports)",count);
            line("APPS",detail,CBootSplash::OK);
        }
        delete[] apps;
    }

    bootWarnings_=warnings;
    CString summary;
    if (warnings) summary.Format("%u warning(s) in %u ms",warnings,(CTimer::GetClockTicks()-startUs)/1000);
    else summary.Format("all checks passed in %u ms",(CTimer::GetClockTicks()-startUs)/1000);
    Boot(7,"SYSTEM CHECK",summary,warnings ? CBootSplash::WARNING : CBootSplash::OK);
    {
        CString text; text.Format("[BOOTCHK] %s\r\n",(const char *)summary);
        if (strlen(log)+text.GetLength()<sizeof log) strcat(log,(const char *)text);
    }
    Debug(log);
    if (g_fsReady) {
        FIL file; UINT n=0;
        if (f_open(&file,"SD:/XDOS/LOG/BOOTCHK.TXT",FA_WRITE|FA_CREATE_ALWAYS)==FR_OK) {
            f_write(&file,log,strlen(log),&n);
            f_close(&file);
        }
    }
}

// 0146 boot speed: each f_rename/f_stat of a missing staged file walks the directory on
// the SD card (about 40 of them per boot). INBOX and APPS are listed once and missing
// names are skipped. A directory with more names than fit falls back to FatFs.
// 開機加速：INBOX／APPS 先列一次目錄，不存在的檔案就不再逐一查 SD 卡。
namespace {
struct XdosDirCache {
    static const unsigned Max=160;
    char names[Max][13];
    unsigned count=0;
    bool valid=false;
    void Load(const char *dir) {
        count=0; valid=false;
        DIR d; FILINFO fi;
        if (f_opendir(&d,dir)!=FR_OK) return;
        bool overflow=false;
        while (f_readdir(&d,&fi)==FR_OK && fi.fname[0]) {
            if (count>=Max) { overflow=true; break; }
            strncpy(names[count],fi.fname,12); names[count][12]=0; ++count;
        }
        f_closedir(&d);
        valid=!overflow;
    }
    bool Has(const char *name) const {
        if (!valid) return true;               // unknown: let FatFs decide
        for (unsigned k=0;k<count;++k) if (!strcasecmp(names[k],name)) return true;
        return false;
    }
};
XdosDirCache xdosInboxCache, xdosAppsCache;
// "SD:/XDOS/INBOX/X" or "SD:/XDOS/APPS/X": false only when the listing shows X is absent.
bool XdosMayExist(const char *path)
{
    static const char inbox[]="SD:/XDOS/INBOX/", apps[]="SD:/XDOS/APPS/";
    if (!strncmp(path,inbox,sizeof inbox-1)) return xdosInboxCache.Has(path+sizeof inbox-1);
    if (!strncmp(path,apps,sizeof apps-1)) return xdosAppsCache.Has(path+sizeof apps-1);
    return true;
}
FRESULT XdosStagedRename(const char *from,const char *to)
{
    return XdosMayExist(from) ? f_rename(from,to) : FR_NO_FILE;
}
FRESULT XdosStagedStat(const char *path,FILINFO *info)
{
    return XdosMayExist(path) ? f_stat(path,info) : FR_NO_FILE;
}
}

void CKernel::InitializeDesktopStorage()
{
    if(!storageMounted_) {
        LogBootTiming("icons_sd_start");
        if(earlyMountTried_ ? earlyHostOk_ : bool(emmc_.Initialize())) {
            LogBootTiming("icons_sd_ready");
            const FRESULT fr=earlyMountTried_ ? FRESULT(earlyMountResult_) : f_mount(&filesystem_,"SD:",1);
            earlyMountTried_=false;
            LogBootTiming("icons_mount_end");
            storageMounted_=(fr==FR_OK);
            desktop_.SetStorage(storageMounted_,storageMounted_?"FAT32: READY":"FAT32: MOUNT FAILED");
            if (storageMounted_) { xdosInboxCache.Load("SD:/XDOS/INBOX"); xdosAppsCache.Load("SD:/XDOS/APPS");   // 0146
    static const char *const appNames[] = {
        "BROWSER", "CALC", "FILES", "LVGLBENCH", "LVGLDEMO", "MUSIC",
        "NOTE", "PAINT", "PLAYER", "TERMINAL"
    };
    unsigned installed = 0;
    for (unsigned i=0; i<sizeof appNames/sizeof *appNames; ++i) {
        char staged[]="SD:/XDOS/INBOX/MNAPP0.APP";
        staged[sizeof staged-6]=char('0'+i);
        char destination[48]="SD:/XDOS/APPS/";
        strcat(destination,appNames[i]);
        strcat(destination,".APP");
        if (XdosStagedRename(staged,destination)==FR_OK) ++installed;
    }
    if (XdosStagedRename("SD:/XDOS/INBOX/MNTERM.XAPP","SD:/XDOS/APPS/TERMINAL.XAPP")==FR_OK)
        Debug("[MCMEDIA] Installed Terminal executable\r\n");
    if (installed) Debug("[MCMEDIA] Installed staged APP manifests\r\n");
    {   // 0172: desktop shortcuts sent to the INBOX (DOOM.APP, IPCSL.APP) are installed in
        // SD:/XDOS/APPS, replacing an older copy; the desktop scans that folder for icons.
        static const char *const shortcuts[] = {"DOOM.APP", "DOOMF.APP", "IPCSL.APP"};
        for (const char *name : shortcuts) {
            CString from, to;
            from.Format("SD:/XDOS/INBOX/%s", name);
            to.Format("SD:/XDOS/APPS/%s", name);
            FILINFO staged{};
            if (XdosStagedStat((const char *)from, &staged)!=FR_OK) continue;
            f_unlink((const char *)to);
            if (XdosStagedRename((const char *)from, (const char *)to)==FR_OK) {
                CString line;
                line.Format("[APPS] Installed desktop shortcut %s\r\n", name);
                Debug((const char *)line);
            }
        }
    }
    LogBootTiming("icons_scan_start");
    static const char *const m4Files[] = {"QNCORE.XAPP","QNCORE.APP","QNNOTE.XAPP","QNNOTE.APP"};
    for (const char *m4 : m4Files) {   // XDOS MC4: replace on update
        CString from, to;
        from.Format("SD:/XDOS/INBOX/%s", m4);
        to.Format("SD:/XDOS/APPS/%s", m4);
        FILINFO staged{};
        if (XdosStagedStat((const char *)from, &staged)!=FR_OK) continue;
        f_unlink((const char *)to);
        if (XdosStagedRename((const char *)from, (const char *)to)==FR_OK) {
            CString line;
            line.Format("[MC4] Installed %s\r\n", m4);
            Debug((const char *)line);
        }
    }
    // Manifests of other MC4 builds point at modules bound to another kernel.
    XdosStagedRename("SD:/XDOS/APPS/M4CORE.APP","SD:/XDOS/APPS/M4CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M4NOTE.APP","SD:/XDOS/APPS/M4NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M5CORE.APP","SD:/XDOS/APPS/M5CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M5NOTE.APP","SD:/XDOS/APPS/M5NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M6CORE.APP","SD:/XDOS/APPS/M6CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M6NOTE.APP","SD:/XDOS/APPS/M6NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M7CORE.APP","SD:/XDOS/APPS/M7CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M7NOTE.APP","SD:/XDOS/APPS/M7NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M8CORE.APP","SD:/XDOS/APPS/M8CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M8NOTE.APP","SD:/XDOS/APPS/M8NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M9CORE.APP","SD:/XDOS/APPS/M9CORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/M9NOTE.APP","SD:/XDOS/APPS/M9NOTE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/MACORE.APP","SD:/XDOS/APPS/MACORE.OFF");
    XdosStagedRename("SD:/XDOS/APPS/MANOTE.APP","SD:/XDOS/APPS/MANOTE.OFF");
#if XDOS_HAS_WIFI
    {   // 0039 Wi-Fi: BCM43455 firmware and WPA2 settings staged in INBOX (8.3 names
        // for FETCH) are installed where Circle's WLAN driver reads them; replace on update.
        static const char *const wifiFiles[][2] = {
            {"SD:/XDOS/INBOX/WIFIFW.BIN", "SD:/firmware/brcmfmac43455-sdio.bin"},
            {"SD:/XDOS/INBOX/WIFIFW.TXT", "SD:/firmware/brcmfmac43455-sdio.txt"},
            {"SD:/XDOS/INBOX/WIFIFW.CLM", "SD:/firmware/brcmfmac43455-sdio.clm_blob"},
            {"SD:/XDOS/INBOX/WIFI.CNF",   "SD:/wpa_supplicant.conf"},
        };
        f_mkdir("SD:/firmware");
        for (const auto &w : wifiFiles) {
            FILINFO staged{};
            if (XdosStagedStat(w[0], &staged)!=FR_OK) continue;
            f_unlink(w[1]);
            CString line;
            line.Format("[WIFI] %s %s\r\n", XdosStagedRename(w[0], w[1])==FR_OK ? "Installed" : "Install failed:", w[1]);
            Debug((const char *)line);
        }
    }
#endif
    XdosStagedRename("SD:/XDOS/INBOX/LEDBLINK.APP","SD:/XDOS/APPS/LEDBLINK.APP");
    {   // 0040: desktop shortcuts staged in INBOX (replace on update)
        static const char *const shortcuts[][2] = {
            {"SD:/XDOS/INBOX/WIFI.APP", "SD:/XDOS/APPS/WIFI.APP"},
            {"SD:/XDOS/INBOX/SETTINGS.APP", "SD:/XDOS/APPS/SETTINGS.APP"},
            {"SD:/XDOS/INBOX/RADIO.APP", "SD:/XDOS/APPS/RADIO.APP"},
            {"SD:/XDOS/INBOX/IPCSL.APP", "SD:/XDOS/APPS/IPCSL.APP"},   // 0122 XdosIPC example
        };
        // 0069: Settings replaces the Wi-Fi app on the desktop (its Network tab).
        FILINFO settingsApp{};
        if (XdosStagedStat("SD:/XDOS/INBOX/SETTINGS.APP", &settingsApp)==FR_OK ||
            XdosStagedStat("SD:/XDOS/APPS/SETTINGS.APP", &settingsApp)==FR_OK) {
            f_unlink("SD:/XDOS/APPS/WIFI.OFF");
            XdosStagedRename("SD:/XDOS/APPS/WIFI.APP", "SD:/XDOS/APPS/WIFI.OFF");
        }
        for (const auto &sc : shortcuts) {
            FILINFO staged{};
            if (XdosStagedStat(sc[0], &staged)!=FR_OK) continue;
            f_unlink(sc[1]);
            XdosStagedRename(sc[0], sc[1]);
        }
    }
    XdosStagedRename("SD:/XDOS/INBOX/ARDLVGL.APP","SD:/XDOS/APPS/ARDLVGL.APP");
    {   // 0125: trusted root certificates for HTTPS (PEM bundle) staged in INBOX.
        FILINFO staged{};
        if (XdosStagedStat("SD:/XDOS/INBOX/CA.PEM", &staged)==FR_OK) {
            f_mkdir("SD:/XDOS/CERTS");
            f_unlink("SD:/XDOS/CERTS/CA.PEM");
            XdosStagedRename("SD:/XDOS/INBOX/CA.PEM", "SD:/XDOS/CERTS/CA.PEM");
        }
    }
    LogBootTiming("staging_end");
    desktop_.ScanDesktopApps();
    LogBootTiming("icons_scan_end");
    Debug("[MCMEDIA] Desktop catalog scanned\r\n"); LogBootTiming("fat32_ready"); }
            else Debug("[STORAGE ERROR] FAT32 mount failed\r\n");
            // Storage worker already started after desktop; SD and USB
            // commands share its serialized request queue.
        } else {
            desktop_.SetStorage(false,"FAT32: SD HOST FAILED");
            Debug("[STORAGE ERROR] SD host initialization failed\r\n");
        }
    }
}

#if XDOS_HAS_WIFI
void xdos_wifi_attach(CBcm4343Device *dev, bool ready, bool onWifi, bool watchCable, void (*status)(const char *));   // xdos_wifi.cpp
void xdos_wifi_log_firmware();
static Desktop *wifiStatusDesktop;
static void WifiStatus(const char *text) { if (wifiStatusDesktop) wifiStatusDesktop->SetNetwork(false, text); }
#endif
extern "C" unsigned xdos_wl_rx, xdos_wl_tx, xdos_wl_waits, xdos_wl_wait_us, xdos_wl_polls,
                    xdos_sd_io, xdos_sd_io_us,   // 0073 (patches/wlan_stats.py)
                    xdos_wl_txcalls, xdos_wl_txbusy, xdos_wl_txwin, xdos_wl_txfc, xdos_wl_seq, xdos_wl_win, xdos_wl_fc;
#pragma weak xdos_wl_txcalls
#pragma weak xdos_wl_txbusy
#pragma weak xdos_wl_txwin
#pragma weak xdos_wl_txfc
#pragma weak xdos_wl_seq
#pragma weak xdos_wl_win
#pragma weak xdos_wl_fc
#pragma weak xdos_wl_rx
#pragma weak xdos_wl_tx
#pragma weak xdos_wl_waits
#pragma weak xdos_wl_wait_us
#pragma weak xdos_wl_polls
#pragma weak xdos_sd_io
#pragma weak xdos_sd_io_us
extern "C" unsigned xdos_ci_set, xdos_ci_block, xdos_wl_spur_st, xdos_ci_dat1low;   // 0131 (patches/wlan_irq_diag.py)
extern "C" unsigned xdos_ci_pre, xdos_ci_pre_dat1low, xdos_ci_calls;   // 0137
#pragma weak xdos_ci_pre
#pragma weak xdos_ci_pre_dat1low
#pragma weak xdos_ci_calls
extern "C" { volatile int xdos_ci_mode = 1; }   // 0137 WLIRQ n: Wi-Fi card interrupt handling mode (diagnosis build; 1 = fixed)
extern "C" { volatile int xdos_net_spin = 1; volatile int xdos_wlan_evwait = 0; }   // 0138 NETSPIN a b: A/B knobs (main loop yield loop on Wi-Fi; net task event wait on Wi-Fi, default off: no gain measured, 2.5-3.2 vs 3.2-3.4 MB/s)
extern "C" { volatile unsigned xdos_hb_main; const char *volatile xdos_hb_where; }   // 0141 hang monitor
extern "C" volatile unsigned xdos_sched_wake_ready;   // 0170: an event Set() met a timed-out waiter (was the panic)
extern "C" unsigned xdos_secondary_idle_total(unsigned core);   // 0140 circle-lvgl/xdos_lv_os.cpp
extern "C" volatile unsigned xdos_irq_count[IRQ_LINES], xdos_irq_local_mc;   // 0139 patches/irq_count.py
extern "C" volatile unsigned xdos_usb_fo_fix, xdos_usb_fo_n, xdos_usb_done[4][2], xdos_usb_lastfail, xdos_usb_lastst;   // 0139 patches/usb_periodic_overrun.py
#pragma weak xdos_ci_dat1low
#pragma weak xdos_ci_set
#pragma weak xdos_ci_block
#pragma weak xdos_wl_spur_st
static volatile int xdosNetMode;   // 0040: 0 none, 1 Ethernet, 2 Wi-Fi (Wi-Fi Settings app)
extern "C" int xdos_net_mode(void) { return xdosNetMode; }

// 0072 (user 2026-11-24 "重設WIFI save reconnect 不應該重開機 應該重連WIFI就好"):
// "Save & reconnect" in the Settings app, without a restart. Return value for the app:
//  0 reconnecting: XDOS runs on Wi-Fi; wpa_supplicant re-reads its file, DHCP starts over
//  1 saved only: XDOS runs on the Ethernet cable (Ethernet first); Wi-Fi is not in use
//  2 starting: XDOS had no network; it now starts on Wi-Fi
//  3 restart needed: the network was set up on Ethernet that has no link; Circle's stack
//    stays on one device for its lifetime, so moving to Wi-Fi needs a restart
// -1 failed
// 不重開機重連：0 重連中、1 目前用有線（只存檔）、2 開始用 Wi-Fi、3 需重開、-1 失敗。
#if XDOS_HAS_WIFI
extern "C" int xdos_wpa_reload(void);   // main_circle.cpp (patches/wpa_reload.py)
extern "C" volatile int xdos_dhcp_restart;   // circle-net/dhcpclient.cpp
bool xdos_wifi_take_for_network();      // xdos_wifi.cpp
#endif

class CWifiLateTask : public CTask
{
public:
    explicit CWifiLateTask(CKernel *owner) : CTask(64*1024), owner_(owner) {}
    void Run(void) override { owner_->StartWifiLate(); }
private:
    CKernel *owner_;
};

int CKernel::ReconnectWifi()
{
#if !XDOS_HAS_WIFI
    return -1;
#else
    CKernel *k = instance_;
    if (!k || !k->storageMounted_) return -1;
    if (k->net_ && k->networkMode_==NetworkWiFi && k->wpa_) {
        if (xdos_wpa_reload()) return -1;
        xdos_dhcp_restart = 1;
        k->desktop_.SetNetwork(false,"WIFI: RECONNECTING");
        k->Debug("[NET] Wi-Fi settings reloaded; reconnecting\r\n");
        return 0;
    }
    if (k->net_) {
        CNetDevice *wired=CNetDevice::GetNetDevice(NetDeviceTypeEthernet);
        return wired && wired->IsLinkUp() ? 1 : 3;
    }
    if (k->wifiLateStarted_) return 2;
    k->wifiLateStarted_ = true;
    new CWifiLateTask(k);
    return 2;
#endif
}

extern "C" int xdos_wifi_reconnect(void) { return CKernel::ReconnectWifi(); }

void CKernel::StartWifiLate()
{
#if XDOS_HAS_WIFI
    Debug("[NET] Starting the network on Wi-Fi (Settings app, no restart)\r\n");
    desktop_.SetNetwork(false,"WIFI: LOADING FW...");
    if(!xdos_wifi_take_for_network()) {
        desktop_.SetNetwork(false,"WIFI: CHIP FAILED");
        Debug("[NET] WLAN firmware init failed\r\n");
        wifiLateStarted_=false;
        return;
    }
    networkMode_=NetworkWiFi;
    XdosStaticNetwork config{};
    const bool useStatic = ReadXdosNetworkConfig(config) == NetConfigStatic;
    net_=new CNetSubSystem(useStatic ? config.ip : nullptr,
             useStatic ? config.mask : nullptr, useStatic ? config.gateway : nullptr,
             useStatic ? config.dns : nullptr, "xdos-arm32", NetDeviceTypeWLAN);
    if(!net_ || !net_->Initialize(FALSE)) {
        desktop_.SetNetwork(false,"NET: INIT FAILED");
        Debug("[NET] TCP/IP init failed\r\n");
        return;
    }
    desktop_.SetNetwork(false,"WIFI: WPA2/DHCP");
    wpa_=new CWPASupplicant("SD:/wpa_supplicant.conf");
    if(!wpa_ || !wpa_->Initialize()) {
        desktop_.SetNetwork(false,"WIFI: WPA2 FAILED");
        Debug("[NET] WPA supplicant init failed\r\n");
        return;
    }
    xdosNetMode = 2;
    networkInit_=TRUE;
    xdos_net_attach(net_);
#endif
}

void CKernel::InitializeNetworkAfterDesktop()
{
    // Runs as a separate Circle scheduler task, after desktop first paint.
    // Selection is still one-time: Ethernet link if present, else Wi-Fi.
    // FAT32 is needed by Notepad, XAPP and benchmark even with Ethernet link.
    LogBootTiming("net_task_start");   // 0149: network boot timing
    scheduler_.MsSleep(350); // keep PHY probing deferred after drawing the shortcuts
    desktop_.SetNetwork(false,"ETH: DETECTING...");

    CNetDevice *wired=0;
    bool wiredLink=false;
#if XDOS_HAS_WIFI
    // 0039b: Wi-Fi is used only when SD:/wpa_supplicant.conf exists (else this is the wired
    // kernel as before). With a config, give the LAN7800 up to ~6 s to report a link
    // first; on the Pi 3B+ the wired link often takes longer than the old 1.8 s probe.
    FILINFO wifiConf{};
    const bool wifiConfigured = storageMounted_ && f_stat("SD:/wpa_supplicant.conf", &wifiConf)==FR_OK;
    const unsigned probes = wifiConfigured ? 40 : 12;
#else
    const unsigned probes = 12;
#endif
    // 0069: ETHERNET=OFF in XDOS.CFG (Settings app): never use the cable.
    const bool ethernetOn=modeCfg.ethernet;
    if(!ethernetOn) Debug("[NET] ETHERNET=OFF in XDOS.CFG: cable not used\r\n");
    for(unsigned probe=0;ethernetOn && probe<probes;probe++) {
        usb_.UpdatePlugAndPlay();
        wired=CNetDevice::GetNetDevice(NetDeviceTypeEthernet);
        if(wired) {
            wired->UpdatePHY();
            if(wired->IsLinkUp()) {wiredLink=true;break;}
        }
        scheduler_.MsSleep(150);
    }
    LogBootTiming(wiredLink ? "eth_link_up" : "eth_probe_end");

#if XDOS_HAS_WIFI
    bool wifiReady=false;
#endif
    if(wiredLink) {
        networkMode_=NetworkEthernet;
        desktop_.SetNetwork(false,"ETH: LINK UP / DHCP");
#if XDOS_HAS_WIFI
    } else if(!wifiConfigured && !ethernetOn) {
        desktop_.SetNetwork(false,"NET: OFF (ETHERNET=OFF, NO WI-FI)");
        Debug("[NET] Ethernet off and no Wi-Fi settings: no network\r\n");
        if (storageMounted_) {   // 0072: Settings can still scan / start Wi-Fi
            wifiStatusDesktop = &desktop_;
            xdos_wifi_attach(&wlan_, wifiReady, false, false, WifiStatus);
        }
        return;
    } else if(!wifiConfigured) {
        networkMode_=NetworkEthernet;
        desktop_.SetNetwork(false,"ETH: WAIT LINK");
        Debug("[NET] No SD:/wpa_supplicant.conf; Wi-Fi off, using Ethernet\r\n");
    } else {
        Debug("[NET] No Ethernet link; trying Wi-Fi\r\n");
        desktop_.SetNetwork(false,"WIFI: LOADING FW...");
        if(!storageMounted_) {
            Debug("[NET] SD/FAT32 not mounted; WLAN firmware unavailable\r\n");
        } else if(!wlan_.Initialize()) {
            Debug("[NET] WLAN firmware init failed\r\n");
        } else {
            wifiReady=true;
            Debug("[NET] WLAN firmware loaded\r\n");
            xdos_wifi_log_firmware();
        }
        networkMode_=wifiReady ? NetworkWiFi : NetworkEthernet;
        if(!wifiReady && !ethernetOn) {
            desktop_.SetNetwork(false,"NET: OFF (WI-FI FAILED, ETHERNET=OFF)");
            if (storageMounted_) {   // 0072: Settings can still scan / start Wi-Fi
            wifiStatusDesktop = &desktop_;
            xdos_wifi_attach(&wlan_, wifiReady, false, false, WifiStatus);
        }
        return;
        }
        if(!wifiReady) {
            desktop_.SetNetwork(false,"ETH: WAIT LINK");
        }
    }

#else
    } else {
        networkMode_=NetworkEthernet;
        desktop_.SetNetwork(false,"ETH: WAIT LINK (no onboard Wi-Fi)");
    }
#endif

#if XDOS_HAS_WIFI
    if (storageMounted_) {   // 0041 Wi-Fi scan service, 0043 cable-in switch to Ethernet
        wifiStatusDesktop = &desktop_;
        xdos_wifi_attach(&wlan_, wifiReady, networkMode_==NetworkWiFi, ethernetOn, WifiStatus);
    }
#endif
    XdosStaticNetwork config{};
    const NetConfigResult configResult = storageMounted_
        ? ReadXdosNetworkConfig(config) : NetConfigMissing;
    const bool useStatic = configResult == NetConfigStatic;
    if (configResult == NetConfigInvalid)
        Debug("[NET] Invalid NET.CFG; using DHCP\r\n");
    Debug(useStatic ? "[NET] Address mode: static\r\n" : "[NET] Address mode: DHCP\r\n");
    net_=new CNetSubSystem(useStatic ? config.ip : nullptr,
             useStatic ? config.mask : nullptr, useStatic ? config.gateway : nullptr,
             useStatic ? config.dns : nullptr, "xdos-arm32",
             networkMode_==NetworkWiFi ? NetDeviceTypeWLAN : NetDeviceTypeEthernet);
    if(!net_) {
        desktop_.SetNetwork(false,"NET: ALLOC FAILED");
        Debug("[NET] Network allocation failed\r\n");
        return;
    }
    LogBootTiming("tcpip_init_start");
    if(!net_->Initialize(FALSE)) { // MUST NOT wait indefinitely for DHCP
        desktop_.SetNetwork(false,"NET: INIT FAILED");
        Debug("[NET] TCP/IP init failed\r\n");
        return;
    }

#if XDOS_HAS_WIFI
    if(networkMode_==NetworkWiFi) {
        desktop_.SetNetwork(false,"WIFI: WPA2/DHCP");
        wpa_=new CWPASupplicant("SD:/wpa_supplicant.conf");
        if(!wpa_ || !wpa_->Initialize()) {
            desktop_.SetNetwork(false,"WIFI: WPA2 FAILED");
            Debug("[NET] WPA supplicant init failed\r\n");
            return;
        }
    } else
#endif
    {
        desktop_.SetNetwork(false,wiredLink?"ETH: WAIT DHCP":"ETH: WAIT LINK");
    }
    // Publish readiness only after the selected network's driver is initialized.
    xdosNetMode = networkMode_==NetworkWiFi ? 2 : 1;
    networkInit_=TRUE;
    LogBootTiming("tcpip_init_end");
    xdos_net_attach(net_);   // R21: network API for apps and sketches
    if (XDOS_TEST_DEBUG) Debug("[NET] Browser HTTP provided by XAPP on request\r\n");
}

void CKernel::QueueKey(unsigned key)
{
    unsigned h=keyHead_,next=(h+1)%QUEUE;
    if(next==keyTail_)return;
    keys_[h]=key;__sync_synchronize();keyHead_=next;
}
// 0168: last raw USB keyboard report (modifier bits + up to 6 HID usages) for apps that
// need key up/down and modifiers (Doom): read with xdos_v2_key_state().
extern "C" { volatile unsigned char xdos_kbd_mods, xdos_kbd_keys[6]; volatile unsigned xdos_kbd_seq; }

void CKernel::DesktopModifierHandler(unsigned char mods,const unsigned char keys[6])
{
    xdos_kbd_mods=mods;
    for (unsigned i=0;i<6;++i) xdos_kbd_keys[i]=keys[i];
    ++xdos_kbd_seq;
    if (!instance_) return;
    // HID keyboard modifier bits 3 and 7 are left and right GUI.
    const bool pressed=(mods&0x88)!=0;
    if (pressed && !instance_->desktopWindowsHeld_) instance_->QueueKey(XdosKeyWindows);
    instance_->desktopWindowsHeld_=pressed;
    bool altF4=false;
    if (mods&0x44) {
        for (unsigned i=0;i<6;++i) if (keys[i]==0x3D) altF4=true;
    }
    if (altF4 && !instance_->desktopAltF4Held_) instance_->QueueKey(XdosKeyAltF4);
    // R19: Ctrl+Alt+Esc leaves kiosk mode for the desktop (and goes back).
    static bool kioskKeyHeld;
    bool kioskKey=false;
    if ((mods&0x11) && (mods&0x44))
        for (unsigned i=0;i<6;++i) if (keys[i]==0x29) kioskKey=true;
    if (kioskKey && !kioskKeyHeld) instance_->QueueKey(XdosKeyKioskToggle);
    kioskKeyHeld=kioskKey;
    instance_->desktopAltF4Held_=altF4;
}

void CKernel::KeyHandler(const char *text)
{
    if(!instance_||!text)return;
    if (*text == '\x1b' && text[1]) {
        static const struct { const char *sequence; XdosTextKey key; } keys[] = {
            {"\x1b[D",XdosKeyLeft}, {"\x1b[C",XdosKeyRight},
            {"\x1b[A",XdosKeyUp}, {"\x1b[B",XdosKeyDown},
            {"\x1b[1~",XdosKeyHome}, {"\x1b[4~",XdosKeyEnd},
            {"\x1b[3~",XdosKeyDelete}, {"\x1b[2~",XdosKeyInsert},
        };
        for (const auto &key : keys) {
            if (!strcmp(text,key.sequence)) {
                instance_->QueueKey(key.key);
                break;
            }
        }
        return;
    }
    while (*text) instance_->QueueKey(static_cast<unsigned char>(*text++));
}
void CKernel::QueueMouse(unsigned event,unsigned buttons,unsigned x,unsigned y)
{
    unsigned h=mouseHead_,next=(h+1)%QUEUE;
    if(next==mouseTail_)return;
    mouseEvents_[h].event=event;mouseEvents_[h].buttons=buttons;
    mouseEvents_[h].x=x;mouseEvents_[h].y=y;
    __sync_synchronize();mouseHead_=next;
}
void CKernel::MouseHandler(TMouseEvent event,unsigned buttons,unsigned x,unsigned y,int wheel)
{
    (void)wheel;
    if(instance_)instance_->QueueMouse((unsigned)event,buttons,x,y);
}
void CKernel::KeyboardRemoved(CDevice *dev,void *ctx)
{(void)dev;(void)ctx;if(instance_)instance_->keyboard_=0;}
void CKernel::MouseRemoved(CDevice *dev,void *ctx)
{(void)dev;(void)ctx;if(instance_) {instance_->mouse_=0;instance_->cursorMoved_=TRUE;}}

void CKernel::AttachDevices(boolean plugUpdated, unsigned nowUs)
{
    // Hotplug gets immediate attention. With no change, scan the device-name
    // registry only 4 times/second instead of every 5 ms GUI iteration.
    static unsigned lastScanUs = 0;
    if (!plugUpdated && lastScanUs != 0 &&
        (unsigned)(nowUs - lastScanUs) < 250000U) return;
    lastScanUs = nowUs;
    if(!keyboard_) {
        CUSBKeyboardDevice *kbd=(CUSBKeyboardDevice*)names_.GetDevice("ukbd1",FALSE);
        if(kbd) {
            keyboard_=kbd;
            kbd->RegisterRemovedHandler(KeyboardRemoved);
            desktopWindowsHeld_=false;
            desktopAltF4Held_=false;
            kbd->RegisterKeyStatusHandlerRaw(DesktopModifierHandler,TRUE);
            kbd->RegisterKeyPressedHandler(KeyHandler);
        }
    }
#if !XDOS_USE_LVGL
    if(!mouse_) {
        CMouseDevice *m=(CMouseDevice*)names_.GetDevice("mouse1",FALSE);
        if(m) {
            CBcmFrameBuffer *fb=screen_.GetFrameBuffer();
            // FALSE disables Circle's software cursor. XD OS draws one cursor
            // after buffer copy, preventing hide/show flicker on every repaint.
            if(m->Setup(fb,FALSE)) {
                mouse_=m;
                m->RegisterRemovedHandler(MouseRemoved);
                m->SetCursor(screenWidth_/2,screenHeight_/2);
                m->RegisterEventHandler(MouseHandler);
                cursorX_=screenWidth_/2;cursorY_=screenHeight_/2;
                cursorMoved_=TRUE;
            }
        }
    }
#endif
    desktop_.SetUSB(keyboard_!=0,
#if XDOS_USE_LVGL
        (lvglMousePresent_ = names_.GetDevice("mouse1",FALSE)!=0)
#else
        mouse_!=0
#endif
    );
}

void CKernel::ProcessInput()
{
    while(keyTail_!=keyHead_) {
        unsigned t=keyTail_;const unsigned key=keys_[t];
        __sync_synchronize();keyTail_=(t+1)%QUEUE;
        if (key==XdosKeyKioskToggle) { kioskToggleRequest=true; continue; }
        // Kiosk: the desktop menu key and Alt+F4 must not close or hide the kiosk app.
        if (workMode==XdosMode::Kiosk && (key==264 || key==265)) continue;
#if XDOS_USE_LVGL
        // 0124 (user 2026-11-25 22:40): TAB moves the desktop focus (XDOS button, running
        // windows, page arrows, icons) and takes the keyboard from the windows; SPACE or
        // Enter acts on it, Esc leaves it. / TAB 輪流桌面焦點，SPACE 模擬點擊。
        if (key=='\t' && workMode!=XdosMode::Kiosk && ui_.AtDesktop()) {
            XappV2Runtime::FocusWindow(-1);
            desktop_.TabNext();
            continue;
        }
        if (desktop_.HasTabFocus() && (key==' ' || key=='\r' || key=='\n' || key==27)) {
            if (key==27) desktop_.ClearTabFocus();
            else desktop_.TabActivate();
            continue;
        }
        if (XappV2Runtime::DeliverKey(key)) continue;   // XDOS MC4
        if (ui_.HandleTaskKey(key) || ui_.OnKey(key)) continue;
        if (desktop_.DesktopNavigationKey(key)) continue;
#endif
        if (key < 256) desktop_.Key(static_cast<char>(key));
    }
    while(mouseTail_!=mouseHead_) {
        unsigned t=mouseTail_;MousePacket p;
        p.event=mouseEvents_[t].event;
        p.buttons=mouseEvents_[t].buttons;
        p.x=mouseEvents_[t].x;
        p.y=mouseEvents_[t].y;
        __sync_synchronize();mouseTail_=(t+1)%QUEUE;
        Desktop::MouseAction action;
        switch(p.event) {
        case MouseEventMouseMove:action=Desktop::Move;break;
        case MouseEventMouseDown:action=Desktop::Down;break;
        case MouseEventMouseUp:action=Desktop::Up;break;
        default:continue;
        }
        if(p.x<screenWidth_ && p.y<screenHeight_) {
            cursorX_=(int)p.x;cursorY_=(int)p.y;cursorMoved_=TRUE;
        }
        // XDOS MC4: a press on a V2 window (and its drag/release) is not a desktop click.
        if (XappV2Runtime::Pointer(action==Desktop::Down ? 1 : action==Desktop::Up ? 2 : 0,
                                   (int)p.x,(int)p.y)) continue;
        desktop_.Mouse(action,p.buttons,(int)p.x,(int)p.y);
    }
}

void CKernel::Blit(int x,int y,int w,int h)
{
    if(!back_||!front_)return;
    if(x<0){w+=x;x=0;}if(y<0){h+=y;y=0;}
    if(x+w>(int)screenWidth_)w=(int)screenWidth_-x;
    if(y+h>(int)screenHeight_)h=(int)screenHeight_-y;
    if(w<=0||h<=0)return;
    unsigned bpp=depth_/8;
    unsigned rowBytes=(unsigned)w*bpp;
    for(int yy=y;yy<y+h;yy++) {
        unsigned offset=(unsigned)yy*pitch_+(unsigned)x*bpp;
        memcpy(front_+offset,back_+offset,rowBytes);
    }
}

void CKernel::RestoreCursor()
{
    if(cursorVisible_) {
        Blit(prevCursorX_,prevCursorY_,14,20);
        cursorVisible_=FALSE;
    }
}
void CKernel::WriteCursorPixel(int x,int y,u32 rgb)
{
    if(x<0||y<0||x>=(int)screenWidth_||y>=(int)screenHeight_)return;
    u8 *p=front_+(unsigned)y*pitch_+(unsigned)x*(depth_/8);
    if(depth_==16) {
        u16 c=(u16)(((rgb>>8)&0xF800)|((rgb>>5)&0x07E0)|((rgb>>3)&0x001F));
        memcpy(p,&c,2);
    } else {
        u32 c=0xFF000000 | rgb;
        memcpy(p,&c,4);
    }
}
void CKernel::DrawCursor()
{
    if(!mouse_)return;
    // Built-in 12x18 arrow; no separate GPU cursor and no cursor-hide flicker.
    static const u16 shape[18] = {
        0x800,0xC00,0xE00,0xF00,0xF80,0xFC0,
        0xFE0,0xFF0,0xFF8,0xFFC,0xFFE,0xFFF,
        0xFC0,0xCC0,0x8C0,0x060,0x060,0x000
    };
    for(unsigned y=0;y<18;y++)for(unsigned x=0;x<12;x++) {
        if(shape[y]&(0x800>>x)) {
            u32 color=(x==0||y==0||x==11)?0x00131E:0xFFFFFF;
            WriteCursorPixel(cursorX_+(int)x,cursorY_+(int)y,color);
        }
    }
    prevCursorX_=cursorX_;prevCursorY_=cursorY_;cursorVisible_=TRUE;
}

namespace {
bool browserV2Claimed,browserV2Busy;
int fullscreenV2Slot=-1;
// V2 everywhere (user 2026-11-23): the old V1 Arduino samples run as V2 sketches.
// Returns the V2 module for a known V1 sample (shortcut or Files), or nullptr.
static bool XdosWindowSketch(const char *v2)   // 0119: sketches built with XDOS_SKETCH_WINDOW
{
    // 0187 (user 2026-11-28 22:12): Internet Radio runs in a window too.
    return v2 && (strstr(v2, "BLINK.XAPP") || strstr(v2, "RADIO.XAPP"));
}
static const char *XdosV2SketchFor(const char *path)
{
    if (!path) return nullptr;
    const char *leaf = path;
    for (const char *p = path; *p; ++p) if (*p == '/') leaf = p + 1;
    static const struct { const char *a, *b, *v2; } map[] = {
        {"LEDBLINK.XAPP", "QNBLINK.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "BLINK.XAPP"},
        {"ARDLVGL.XAPP", "QNLVGL.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "ALVGL.XAPP"},
        {"IMGVIEW.XAPP", "QNIMAGE.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "IMGVW.XAPP"},
        {"RADIO.XAPP", "RADIO.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "RADIO.XAPP"},   // internet radio
        {"WIFI.XAPP", "WIFI.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "WIFI.XAPP"},      // Wi-Fi settings
        {"SETTINGS.XAPP", "SETTINGS.XAPP", "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "SET.XAPP"}, // Settings (0069)
    };
    for (const auto &m : map) {
        if (strcasecmp(leaf, m.a) && strcasecmp(leaf, m.b) && strcasecmp(path, m.v2)) continue;
        FILINFO info{};
        return f_stat(m.v2, &info) == FR_OK ? m.v2 : nullptr;
    }
    return nullptr;
}
class BrowserXappJob : public CTask {
public:
    BrowserXappJob(XdosBrowserFetch fetch,CNetSubSystem *network,Desktop *desktop,
                   const char *url,unsigned id,bool v2=false)
    : fetch_(fetch),network_(network),desktop_(desktop),id_(id),v2_(v2)
    {
        strcpy(url_,url);
        SetName("browser-xapp");
    }

    void Run() override
    {
        if (XDOS_TEST_DEBUG) CLogger::Get()->Write("BROWSER",LogWarning,"XAPP HTTP request started");
        fetch_(network_,desktop_,url_,id_);
        browserV2Busy=false;   // only the V2 Browser fetches (V1 loader removed)
        if (XDOS_TEST_DEBUG) CLogger::Get()->Write("BROWSER",LogWarning,"XAPP HTTP request finished");
    }

private:
    XdosBrowserFetch fetch_;
    CNetSubSystem *network_;
    Desktop *desktop_;
    unsigned id_;
    bool v2_;
    char url_[192];
};
}

bool CKernel::StartBrowserRequest(const char *url)
{
    // V1 workspace Browser only; the V1 loader is removed (user 2026-11-23), the V2
    // Browser fetches through XdosBrowserV2Api.
    (void)url;
    desktop_.BrowserError("Browser V1 removed: open the V2 Browser.");
    return false;
}

void CKernel::UpdateNetworkStatus()
{
    if(!networkInit_ || !net_)return;
    static bool speedRead;   // 0075: link speed for the status panel, read once per link-up
    if(!net_->IsRunning()) {
        desktop_.SetNetwork(false,networkMode_==NetworkWiFi ?
            "WIFI: WAIT WPA/DHCP":"ETH: WAIT DHCP/LINK");
        speedRead=false;
        return;
    }
    if (!speedRead && networkMode_!=NetworkWiFi) {
        speedRead=true;      // a PHY read over USB: not every 250 ms
        CNetDevice *wired=CNetDevice::GetNetDevice(NetDeviceTypeEthernet);
        const TNetDeviceSpeed speed=wired ? wired->GetLinkSpeed() : NetDeviceSpeedUnknown;
        desktop_.SetLinkSpeed(speed<=NetDeviceSpeed10Full ? "10M" : speed<=NetDeviceSpeed100Full ? "100M" :
                              speed<=NetDeviceSpeed1000Full ? "1000M" : "");
    }
    const u8 *ip=net_->GetConfig()->GetIPAddress()->Get();
    if(!ip)return;
    if (!bootNetworkLogged_ && (ip[0] || ip[1] || ip[2] || ip[3])) {
        LogBootTiming("network_ready");
        bootNetworkLogged_=true;
    }
    CString state;
    state.Format("%s %u.%u.%u.%u",networkMode_==NetworkWiFi?"WIFI":"ETH",
        (unsigned)ip[0],(unsigned)ip[1],(unsigned)ip[2],(unsigned)ip[3]);
    desktop_.SetNetwork(true,(const char*)state);
}

#if XDOS_USE_LVGL
// R19: the one frame an IOT-mode XDOS draws (LVGL stops after it).
static void ShowIotNotice()
{
    auto *panel = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    auto *label = lv_label_create(panel);
    lv_label_set_text(label, "XDOS IOT MODE\n\nNo desktop. Control by UART (921600) or network.\n"
                             "Mode is set by MODE= in SD:/XDOS/XDOS.CFG");
    lv_obj_set_style_text_color(label, lv_color_hex(0x7FD4FF), 0);
    lv_obj_center(label);
    lv_refr_now(lv_display_get_default());
    xdos_present_frame();
}
#endif

// 0045 (user 2026-11-24 "全螢幕XAPP 滑鼠指標移動不順"): a full-screen sketch's loop() runs
// inside this kernel loop (ui_.Tick), so delay() in loop() stopped LVGL and the pointer
// for that long (Wi-Fi Settings: 50 ms, Radio: 2 ms per pass). While such a delay waits,
// keep serving LVGL (input, timers, redraw) here. Nested delays (from LVGL callbacks run
// by this pump) just sleep; lv_timer_handler itself refuses re-entry.
static void (*sketchPump)();
static volatile bool inSketchTick, sketchPumping;
extern "C" int xdos_sketch_delay(unsigned long ms)
{
    // Only the kernel loop on core 0 (V2 apps on lent cores call delay() too).
    if (!inSketchTick || sketchPumping || !sketchPump || CMultiCoreSupport::ThisCore() != 0) return 0;
    sketchPumping = true;
    const u64 end = CTimer::GetClockTicks64() + u64(ms) * 1000;
    while (CTimer::GetClockTicks64() < end) {
        sketchPump();
        const u64 now = CTimer::GetClockTicks64();
        if (now < end) CScheduler::Get()->usSleep(end - now > 1000 ? 1000 : unsigned(end - now));
    }
    sketchPumping = false;
    return 1;
}

void CKernel::Run()
{
#if XDOS_USE_LVGL
    static CKernel *pumpOwner = this;
    sketchPump = [] { pumpOwner->lvgl_.Update(FALSE); };
#endif
    Debug("[XDOS] V0.6.2-RC3 XAPP6-PERF7-VC4-AnalyticsRegionGuard-" XDOS_BUILD_TAG " / Pi 3 ARM32\r\n");
#if XDOS_USE_LVGL
    ui_.Initialize(&desktop_,debugSerialReady_ ? &serial_ : 0);
    static CVCHIQDevice gpu(CMemorySystem::Get(),&interrupt_);
    musicInterrupt=&interrupt_;
    const bool gpuReady=gpu.Initialize();
    if (gpuReady) musicGpu=&gpu;
    xdos_vc4_set_rotation(xdos_display_rotation);
    // 0091: LVGL draws straight into two framebuffer pages (landscape); GLES only for video.
    extern volatile int xdos_lv_direct_active __attribute__((weak));
    if (&xdos_lv_direct_active && xdos_lv_direct_active) {
        xdos_vc4_direct_size(screenWidth_,screenHeight_);
        Debug("[VC4 LVGL] LVGL direct page flip; GLES2 only for video\r\n");
    } else if (gpuReady && xdos_vc4_start(screenWidth_,screenHeight_)) {
        if (XDOS_TEST_DEBUG) Debug("[VC4 LVGL] GLES2 presentation active; EGL swap interval=1\r\n");
    } else {
        Debug("[VC4 LVGL] VSyncOpt fallback\r\n");
    }
    auto *lvDisplay=lv_display_get_default();
    unsigned vc4Width,vc4Height,hdmiWidth,hdmiHeight;
    xdos_vc4_get_geometry(&vc4Width,&vc4Height,&hdmiWidth,&hdmiHeight);
    CString geometry;
    geometry.Format("[DISPLAY] XDOS=%ux%u LVGL=%ux%u VC4=%ux%u HDMI=%ux%u\r\n",
                    (unsigned)desktop_.Width(),(unsigned)desktop_.Height(),
                    (unsigned)lv_display_get_horizontal_resolution(lvDisplay),
                    (unsigned)lv_display_get_vertical_resolution(lvDisplay),
                    vc4Width,vc4Height,hdmiWidth,hdmiHeight);
    Debug(geometry);
#endif
    // R19: mount SD and read XDOS.CFG before the first frame, so KIOSK and IOT
    // never show the desktop at boot.
    InitializeDesktopStorage();
    if (bootWarnings_) {   // 0081: repeat boot-check warnings on the desktop
        CString note; note.Format("System check: %u warning(s) - see SD:/XDOS/LOG/BOOTCHK.TXT",bootWarnings_);
        desktop_.ReportAppResult(note);
    }
    if (storageMounted_ && XdosUartService::EnsureCoreClockLock()) {
        Debug("[UART] config.txt: core_freq=400 / core_freq_min=400 added for the mini UART; restarting\r\n");
        xdos_mark_clean_shutdown();
        f_mount(nullptr,"SD:",0);
        storageMounted_=false;
        reboot();
    }
    {   // R19: work mode from SD:/XDOS/XDOS.CFG
        if (storageMounted_) modeCfg = XdosReadModeConfig();
        LogBootTiming("modecfg_end");
        // 0133: SD card DMA / yield from XDOS.CFG (the config itself is read with PIO).
        xdos_sd_dma = modeCfg.sdDma ? 1 : 0;
        xdos_sd_yield = modeCfg.sdYield ? 1 : 0;
        {   // 0135: always report (default ON)
            CString sdLine;
            sdLine.Format("[SD] DMA=%s YIELD=%s\r\n", modeCfg.sdDma ? "ON" : "OFF", modeCfg.sdYield ? "ON" : "OFF");
            Debug((const char *)sdLine);
        }
        workMode = modeCfg.mode;
        autorunPending = modeCfg.autorunCount > 0;
        // 0184 (user 2026-11-28 17:49 "設定啟動自動執行程式沒有自動執行"): in GUI (Desktop) mode the
        // startup app is opened once, like a double-click on its icon, 3 s after the desktop is up.
        desktopStartupPending = workMode == XdosMode::Desktop && modeCfg.kiosk[0];
        desktopStartupAtUs = CTimer::GetClockTicks() + 3000000U;
        CString line;
        line.Format("[MODE] %s (%s%s) kiosk=%s exit=%s autorun=%u bad_lines=%u\r\n",
                    XdosModeName(workMode), modeCfg.found ? "XDOS.CFG" : "default",
                    modeCfg.autoMode ? ", AUTO" : "", modeCfg.kiosk[0] ? modeCfg.kiosk : "-",
                    modeCfg.kioskExit == XdosKioskExit::Restart ? "RESTART" :
                    modeCfg.kioskExit == XdosKioskExit::Desktop ? "DESKTOP" : "REBOOT",
                    modeCfg.autorunCount, modeCfg.badLines);
        Debug((const char *)line);
#if XDOS_USE_LVGL
        // Multi-language (user 2026-11-23): LANG= in XDOS.CFG, text + font files on SD.
        if (storageMounted_ && workMode != XdosMode::Iot) xdos_lang_load(modeCfg.lang);
        LogBootTiming("lang_end");
#endif
        if (workMode == XdosMode::Kiosk) {
            XappV2Runtime::SetKiosk(true);
            desktop_.SetKiosk(true);
            kioskRetryAtUs = CTimer::GetClockTicks();
        }
#if XDOS_USE_LVGL
        if (workMode == XdosMode::Iot) {
            // No LVGL from here on: leave one static notice on any attached display.
            XappV2Runtime::SetHeadless(true);
            ShowIotNotice();
        }
#endif
    }
#if XDOS_USE_LVGL
    LogBootTiming("desktop_render_start");
    lv_refr_now(lv_display_get_default());
    const unsigned flushStartUs=CTimer::GetClockTicks();
    while (xdos_p0_dma_submitted != xdos_p0_dma_completed &&
           (unsigned)(CTimer::GetClockTicks()-flushStartUs) < 100000U) {
        scheduler_.MsSleep(1);
    }
    xdos_present_frame();
    LogBootTiming(xdos_p0_dma_submitted == xdos_p0_dma_completed ?
                  "desktop_first_flush" : "desktop_flush_timeout");
#endif
#if XDOS_USE_LVGL
    if (storageMounted_ && workMode != XdosMode::Iot) {
        ui_.Refresh(CTimer::GetClockTicks());
        lv_refr_now(lv_display_get_default());
        const unsigned iconsFlushStart=CTimer::GetClockTicks();
        while (xdos_p0_dma_submitted != xdos_p0_dma_completed &&
               (unsigned)(CTimer::GetClockTicks()-iconsFlushStart) < 100000U)
            scheduler_.MsSleep(1);
        xdos_present_frame();
        if (xdosBootIconsDrawn) LogBootTiming("icons_first_draw");
    }
#endif
    LogBootTiming("usb_start");
    if (!usb_.Initialize()) {
        Debug("[BOOT ERROR] USB HOST initialization failed\r\n");
        return;
    }
    LogBootTiming("usb_ready");
    AttachDevices(TRUE,CTimer::GetClockTicks());
#if XDOS_USE_LVGL
    if (workMode != XdosMode::Iot) lvgl_.Update(TRUE);
    if (lvglMousePresent_) LogBootTiming("mouse_detected");
#endif
    if (keyboard_) LogBootTiming("keyboard_detected");
    if(!storageTask_)storageTask_=new CStorageTask(&desktop_);
    new CNetworkInitTask(this);
    xdos_arduino_attach_serial(debugSerialReady_ ? &serial_ : 0);
    new CArduinoSketchTask();
    // LCD status updates are event-driven; poll at a bounded UI cadence.
    // This avoids loop-speed-dependent repaint rates on Pi1/2/3/4.
    unsigned lastUiPollUs = 0;
    unsigned lastNetworkPollUs = 0;
    unsigned lastLedPollUs = 0;
    bool iconsReported = xdosBootIconsDrawn;
#if XDOS_USE_LVGL && XDOS_LVGL_PERF
    unsigned perfStartUs = CTimer::GetClockTicks();
    unsigned perfCalls = 0, perfMaxUs = 0;
    u64 perfTotalUs = 0;
    unsigned perfLabels = ui_.TextUpdateCount();
    unsigned perfDmaFlushes = xdos_p0_dma_completed;
    unsigned perfCpuFlushes = xdos_p0_cpu_flushes;
    unsigned idleBaseUs = xdos_wfi_microseconds;
    unsigned idleBaseTicks = perfStartUs;
#endif
    static XdosUartService &uart = TerminalUart();
    Debug("[XDOS UART] READY 1\r\n");
    // R20 safety net for console changes: when SD:/XDOS/INBOX/UARTTEST.FLG exists (written by a
    // test before BOOT), this boot must receive an @XDOS command within 120 s, else the
    // previous config.txt is restored and the Pi restarts into the old kernel.
    bool uartWatchdog=false;
    const unsigned uartWatchdogStart=CTimer::GetClockTicks();
    if (storageMounted_) {
        FILINFO flag{};
        if (f_stat("SD:/XDOS/INBOX/UARTTEST.FLG",&flag)==FR_OK) {
            // Kept until a command arrives, so the guard also covers the restart above.
            uartWatchdog=true;
            Debug("[UART] test watchdog armed: no @XDOS command in 120 s -> previous kernel\r\n");
        }
    }
    unsigned lastClockCheckUs=CTimer::GetClockTicks();
    while(1) {
        xdos_hb_main++; xdos_hb_where = "top";   // 0141 hang monitor heartbeat (circle-lvgl/xdos_lv_os.cpp)
#if XDOS_HANGMON == 1   // 0166: XDOS_HANGMON=2 = [HANG] report only, no watchdog
        {   // 0141 test builds: feed the hardware watchdog (15 s) once a second from the main loop
            static unsigned lastFeed;
            const unsigned nowFeed = CTimer::GetClockTicks();
            if (nowFeed - lastFeed > 1000000U) {
                lastFeed = nowFeed;
                CBcmWatchdog wd;
                // a restart (RESET, BOOT ...) arms the watchdog with 1 s: do not override it.
                // 0162: was "> 5", so after a main-loop stall of 10 s or more (SDBENCH) the
                // watchdog was never fed again and reset the Pi ~5 s later (11-28 11:06).
                if (!wd.IsRunning() || wd.GetTimeLeft() >= 2) wd.Start(15);
            }
        }
#endif
        if (uartWatchdog) {
            if (uart.CommandCount()) {
                uartWatchdog=false;
                if (storageMounted_) f_unlink("SD:/XDOS/INBOX/UARTTEST.FLG");
                Debug("[UART] test watchdog disarmed (command received)\r\n");
            } else if ((unsigned)(CTimer::GetClockTicks()-uartWatchdogStart) > 120000000U) {
                Debug("[UART] test watchdog: no command, restoring previous kernel\r\n");
                if (storageMounted_) f_unlink("SD:/XDOS/INBOX/UARTTEST.FLG");
                const bool restored=XdosUartService::RestorePreviousBoot();
                xdos_mark_clean_shutdown();
                f_mount(nullptr,"SD:",0);
                storageMounted_=false;
                if (restored) reboot();
                uartWatchdog=false;
            }
        }
        if ((unsigned)(CTimer::GetClockTicks()-lastClockCheckUs) >= 1000000U) {
            lastClockCheckUs=CTimer::GetClockTicks();
            if (const unsigned clock=xdos_miniuart_recheck()) {
                CString line;
                line.Format("[UART] core clock changed to %u Hz; mini UART divisor updated\r\n",clock);
                Debug(line);
            }
        }
        if (debugSerialReady_) {
            xdos_serial_pump(serial_);   // R22: sketch Serial output
            uart.SetNetwork(networkInit_ ? net_ : nullptr);
            xdos_hb_where = "uart";
            uart.Poll(serial_,storageMounted_);
            xdos_hb_where = "after-uart";
        }
        boolean plugUpdated=usb_.UpdatePlugAndPlay();
        const unsigned nowUs = CTimer::GetClockTicks();
        AttachDevices(plugUpdated, nowUs);
        ProcessInput();
        using Shortcut = XdosUartService::Shortcut;
        const auto shortcut=uart.TakeOpenRequest();
        const bool uartOpen=shortcut!=Shortcut::None;
#if XDOS_USE_LVGL
        bool v2ShortcutOpened=false;
#endif
#if XDOS_USE_LVGL
        const bool canOpen=ui_.AtDesktop() && !uart.TransferActive();
        const char *fileModule = canOpen && !uartOpen ? XdosFilesTakeLaunch() : nullptr;
        if (fileModule && desktop_.OpenCatalogModule(fileModule)) fileModule=nullptr;
        const auto power=desktop_.TakePowerRequest();
        if (power!=Desktop::PowerRequest::None && ui_.AtDesktop()) {
            if (uart.PowerTransferActive() || desktop_.StorageWorkPending()) {
                desktop_.ReportAppResult("Power action unavailable while storage is busy");
            } else {
                const bool restart=power==Desktop::PowerRequest::Restart;
                if (storageMounted_) {
                    xdos_mark_clean_shutdown();
                    f_mount(nullptr,"SD:",0);
                    storageMounted_=false;
                }
                if (restart) desktop_.ReportAppResult("Restarting XDOS...");
                else desktop_.ShowShutdownNotice();
                ui_.Refresh(CTimer::GetClockTicks());
                lv_refr_now(lv_display_get_default());
                scheduler_.MsSleep(40);
                xdos_present_frame();
                Debug(restart ? "[POWER] Desktop restart\r\n" : "[POWER] Desktop shutdown\r\n");
                if (restart) reboot();
                scheduler_.MsSleep(2000);
                // The cursor lives on the system layer, above the desktop canvas.
                auto *black=lv_obj_create(lv_layer_sys());
                lv_obj_remove_style_all(black);
                lv_obj_set_size(black,lv_pct(100),lv_pct(100));
                lv_obj_set_pos(black,0,0);
                lv_obj_set_style_bg_color(black,lv_color_black(),0);
                lv_obj_set_style_bg_opa(black,LV_OPA_COVER,0);
                lv_obj_move_foreground(black);
                lv_refr_now(lv_display_get_default());
                xdos_present_frame();
                bool hdmiOff=xdos_vc4_power_off_hdmi();
                if (!hdmiOff) {
                    // Firmware framebuffer blank request (tag 0x00040002).
                    struct { TPropertyTag Tag; u32 state; } blank = {{},1};
                    hdmiOff=CBcmPropertyTags().GetTag(0x00040002,&blank,sizeof blank,sizeof blank.state);
                }
                Debug(hdmiOff ? "[POWER] Display off requested\r\n" :
                                "[POWER] Display off failed\r\n");
                scheduler_.MsSleep(150);
                halt();
            }
        }
#endif
        XdosHostApiV1 api={XDOS_ABI_VERSION,sizeof(XdosHostApiV1),this,
                           SDKLog,SDKShowDemo,SDKShowBenchmark};
        static XdosNoteV2Api v2api;
        v2api = {
            api, XDOS_NOTE_V2_CAPABILITY,
            [](void *ctx) -> int {
                return static_cast<CKernel *>(ctx)->desktop_.LoadNote() ? 0 : -1;
            },
            [](void *ctx, const char *text) -> int {
                return text && strlen(text) <= XDOS_NOTE_MAX_BYTES
                    && static_cast<CKernel *>(ctx)->desktop_.SaveNoteText(text) ? 0 : -1;
            },
            [](void *ctx, XdosNoteSnapshot *out) {
                const auto &desktop = static_cast<CKernel *>(ctx)->desktop_;
                *out = {desktop.NoteStorageRevision(), desktop.NoteRevision(),
                        desktop.NoteText(), desktop.NoteStatus()};
            }
        };
        v2api.base.struct_bytes = sizeof v2api;
        XdosTlsServiceSetHost(&v2api.base);   // 0129 TLS core service loads its module with it
        static XdosFilesV2Api filesApi;
        filesApi={api,XDOS_FILES_V2_CAPABILITY,xdos_directory_visit,XdosFilesPreview,
                  [](const char *path) -> int { return XdosDeleteFile(path); },
                  XdosFilesQueueLaunch,XdosFilesClaim,XdosFilesSetPanes};
        filesApi.base.struct_bytes=sizeof filesApi;
        const char *const filesPath="SD:/XDOS/INBOX/" XDOS_APP_PREFIX "FILES.XAPP";
        static XdosTerminalV2Api terminalApi;
        terminalApi={api,XDOS_TERMINAL_V2_CAPABILITY,
            [](void *opaque,const char *text) -> int32_t {
                auto *k=static_cast<CKernel *>(opaque);
                if (!text || !*text || strlen(text)>=160) return -1;
                const XdosCommandReply reply{&k->desktop_,[](void *context,const char *message) {
                    static_cast<Desktop *>(context)->Print(message);
                }};
                // 0123: Linux-style shell first (lower-case cd, ls, help, dmesg, log ...).
                if (XdosShellRun(text,[](void *context,const char *message) {
                        static_cast<Desktop *>(context)->Print(message);
                    },&k->desktop_)) return 0;
                char command[160];
                const char *p=text;
                while (*p==' ' || *p=='\t') ++p;
                unsigned used=0;
                for (; *p; ++p) {
                    const char ch=*p;
                    if (ch=='\r' || ch=='\n') return -1;
                    command[used++]=ch>='a' && ch<='z' ? ch-'a'+'A' : ch;
                }
                while (used && command[used-1]==' ') --used;
                command[used]=0;
                if (!TerminalUart().RunTerminalCommand(command,reply)) {
                    k->desktop_.RunLegacyTerminal(text);
                }
                return 0;
            },
            [](void *ctx) {
                auto *k=static_cast<CKernel *>(ctx);
                // 0123: "log on" prints new console lines into the Terminal.
                XdosShellPump([](void *context,const char *message) {
                    static_cast<Desktop *>(context)->Print(message);
                },&k->desktop_);
                return k->desktop_.TerminalRevision();
            },
            [](void *ctx) { return static_cast<CKernel *>(ctx)->desktop_.TerminalText(); }
        };
        terminalApi.base.struct_bytes=sizeof terminalApi;
        const char *const terminalPath="SD:/XDOS/INBOX/" XDOS_APP_PREFIX "TERM.XAPP";
        const char *const playerPathV2="SD:/XDOS/INBOX/" XDOS_APP_PREFIX "VIDEO.XAPP";
        const char *const musicPathV2="SD:/XDOS/INBOX/" XDOS_APP_PREFIX "MUSIC.XAPP";
        static XdosMediaV2Api videoApi,musicApi;
        videoApi={api,XDOS_MEDIA_V2_CAPABILITY,xdos_directory_visit,
                  [](const char *path) { return QueueVideo(path) ? 0 : -1; },nullptr,nullptr};
        musicApi={api,XDOS_MEDIA_V2_CAPABILITY,xdos_directory_visit,
                  [](const char *path) { return RequestMusic(path,VCHIQSoundDestinationHDMI,__builtin_return_address(0)) ? 0 : -1; },
                  [](const char *path) { return RequestMusic(path,VCHIQSoundDestinationHeadphones,__builtin_return_address(0)) ? 0 : -1; },
                  [] {   // 0192/0194: STOP stops only this app's song (never a radio or game stream)
                      if (AudioOwnedByOther(__builtin_return_address(0)) || musicIsStream) return;
                      pendingMusicDest=-1;
                      if (musicFileOpen) StopMusic();
                  }};
        videoApi.base.struct_bytes=musicApi.base.struct_bytes=sizeof(XdosMediaV2Api);
        const char *const browserPath="SD:/XDOS/INBOX/" XDOS_APP_PREFIX "BROWSE.XAPP";
        static XdosBrowserV2Api browserApi;
        browserApi={api,XDOS_BROWSER_V2_CAPABILITY,
            [](bool claim) {
                if (claim && browserV2Claimed) return false;
                browserV2Claimed=claim;
                return true;
            },
            [](void *ctx,const char *url,XdosBrowserFetch fetch) {
                auto *k=static_cast<CKernel *>(ctx);
                if (browserV2Busy || !fetch) return false;
                if (!k->networkInit_ || !k->net_ || !k->net_->IsRunning()) {
                    k->desktop_.BrowserError("NO NETWORK: Wait for Ethernet or Wi-Fi.");
                    return false;
                }
                char pending[192];
                unsigned id;
                if (!k->desktop_.RequestHttp(url) ||
                    !k->desktop_.TakeBrowserRequest(pending,sizeof pending,id)) return false;
                browserV2Busy=true;
                if (new BrowserXappJob(fetch,k->net_,&k->desktop_,pending,id,true)) return true;
                browserV2Busy=false;
                k->desktop_.BrowserError("Could not start Browser XAPP job.");
                return false;
            },
            [](void *ctx) { static_cast<CKernel *>(ctx)->desktop_.CancelBrowser(); },
            [] { return browserV2Busy; },
            [](void *ctx) { return static_cast<CKernel *>(ctx)->desktop_.BrowserRevision(); },
            [](void *ctx) { return static_cast<CKernel *>(ctx)->desktop_.BrowserText(); },
            [](void *ctx) { return static_cast<CKernel *>(ctx)->desktop_.BrowserMessage(); }
        };
        browserApi.base.struct_bytes=sizeof browserApi;
        auto v2Host=[&](const char *path) {
            if (!strcasecmp(path,filesPath)) return &filesApi.base;
            if (!strcasecmp(path,terminalPath)) return &terminalApi.base;
            if (!strcasecmp(path,playerPathV2)) return &videoApi.base;
            if (!strcasecmp(path,musicPathV2)) return &musicApi.base;
            if (!strcasecmp(path,browserPath)) return &browserApi.base;
            return &v2api.base;
        };

        {   // XDOS_CORE_JOBS: V2 app runtime (core 0)
#if XDOS_USE_LVGL
            if (fullscreenV2Slot>=0 && ui_.AtDesktop()) {
                xdos_v2_exit(fullscreenV2Slot);
                fullscreenV2Slot=-1;
            }
#endif
            XappV2Runtime::Service();
            XdosTlsServicePoll();   // 0129: unload the TLS module after 30 s idle
            // R16-B: while a full-screen app runs (a V1 XAPP or V2 shortcut has the screen,
            // or a V2 app opened with Screen=Full) lend at most 2 cores so one draw core
            // stays with LVGL; otherwise all three may be lent.
            const bool fullScreen = !ui_.AtDesktop() || XappV2Runtime::FullActive();
            xdos_core_set_lend_limit(fullScreen ? 2U : 3U);
            {   // Taskbar: which app runs on which CPU (refreshed every 250 ms).
                static unsigned lastCoreAppsUs;
                const unsigned now = CTimer::GetClockTicks();
                if (now - lastCoreAppsUs >= 250000U) {
                    lastCoreAppsUs = now;
                    char apps[4][64];
                    XappV2Runtime::CoreApps(apps);
                    desktop_.SetCoreApps(apps);
                    int slots[4];
                    char names[4][24];
                    const unsigned windows=XappV2Runtime::Windows(slots,names,4);
                    desktop_.SetTasks(windows,slots,names);   // 0124 taskbar boxes
                }
            }
            {   // 0124: a taskbar box was clicked or chosen with TAB + SPACE.
                const int want = desktop_.TakeTaskFocusRequest();
                if (want >= 0) XappV2Runtime::FocusWindow(want);
            }
            const int slowed = XappV2Runtime::TakeThrottled();
            if (slowed >= 0) {
                CString note;
                note.Format("XAPP: slot %d slowed down (core 0 slices over 10 ms)", slowed);
                desktop_.ReportAppResult((const char *)note);
                note.Append("\r\n");
                Debug((const char *)note);
            }
            {   // R19 work mode: autorun, kiosk app supervision, MODE requests
                CSerialDevice *log = debugSerialReady_ ? &serial_ : nullptr;
                const unsigned now = CTimer::GetClockTicks();
                if (autorunPending && storageMounted_) {
                    autorunPending = false;
                    for (unsigned i = 0; i < modeCfg.autorunCount; ++i) {
                        char path[64];
                        XdosAppPath(modeCfg.autorun[i], path, sizeof path);
                        const int slot = XappV2Runtime::Open(path, v2Host(path), false, XdosScreen::None);
                        CString line;
                        line.Format("[MODE] autorun %s -> %d%s%s\r\n", modeCfg.autorun[i], slot,
                                    slot < 0 ? " " : "", slot < 0 ? XappLoaderV2::LastError() : "");
                        ModeLog(log, (const char *)line);
                    }
                }
                if (audioBusyPending) {   // 0195: "sound is in use by ..." from the music host
                    audioBusyPending = false;
                    desktop_.ReportAppResult(audioBusyText);
                    CLogger::Get()->Write("AUDIO", LogNotice, "%s", audioBusyText);
                }
                if (desktopStartupPending && storageMounted_ && workMode == XdosMode::Desktop &&
                    (int)(now - desktopStartupAtUs) >= 0) {
                    desktopStartupPending = false;
                    char path[64];
                    XdosAppPath(modeCfg.kiosk, path, sizeof path);
                    // Screen and name from its desktop icon when there is one (Doom full screen, ...).
                    // Heap, not static: the kernel .bss must stay below the XAPP area (3 MB).
                    auto *apps = new XdosDesktopApp[XdosDesktopAppLimit];
                    const unsigned count = apps ? XdosReadDesktopApps(
                        *reinterpret_cast<XdosDesktopApp (*)[XdosDesktopAppLimit]>(apps)) : 0;
                    XdosScreen screen = XdosScreen::Window;
                    const char *name = modeCfg.kiosk;
                    for (unsigned i = 0; i < count; ++i)
                        if (!strcasecmp(apps[i].path, path) && !apps[i].incompatible) {
                            screen = apps[i].screen;
                            break;
                        }
                    char nameCopy[41];
                    strncpy(nameCopy, name, sizeof nameCopy - 1);
                    nameCopy[sizeof nameCopy - 1] = 0;
                    for (unsigned i = 0; i < count; ++i)
                        if (!strcasecmp(apps[i].path, path) && !apps[i].incompatible) {
                            strncpy(nameCopy, apps[i].name, sizeof nameCopy - 1);
                            break;
                        }
                    delete[] apps;
                    name = nameCopy;
                    const int slot = XappV2Runtime::FullActive() && screen == XdosScreen::Full ? -1 :
                                     XappV2Runtime::Open(path, v2Host(path), false, screen);
                    if (slot >= 0) XappV2Runtime::SetName(slot, name);
                    CString line;
                    line.Format("[MODE] startup app %s (%s) -> %d%s%s\r\n", modeCfg.kiosk,
                                screen == XdosScreen::Full ? "full" : "window", slot,
                                slot < 0 ? " " : "", slot < 0 ? XappLoaderV2::LastError() : "");
                    ModeLog(log, (const char *)line);
                    CString note;
                    if (slot >= 0) note.Format("XAPP: %s started at startup", name);
                    else note.Format("XAPP: startup app %s not started", modeCfg.kiosk);
                    desktop_.ReportAppResult((const char *)note);
                }
                auto leaveKiosk = [&](const char *why) {
                    workMode = XdosMode::Desktop;
                    XappV2Runtime::SetKiosk(false);
                    desktop_.SetKiosk(false);
                    if (kioskSlot >= 0 && XappV2Runtime::Running(kioskSlot) &&
                        !XappV2Runtime::Close(kioskSlot)) xdos_v2_exit(kioskSlot);
                    kioskSlot = -1;
                    desktop_.ReportAppResult(why);
                    CString line;
                    line.Format("[MODE] DESKTOP (%s)\r\n", why);
                    ModeLog(log, (const char *)line);
                };
                auto enterKiosk = [&]() -> bool {
                    if (!modeCfg.kiosk[0] || workMode != XdosMode::Desktop || XappV2Runtime::FullActive())
                        return false;
                    workMode = XdosMode::Kiosk;
                    XappV2Runtime::SetKiosk(true);
                    desktop_.SetKiosk(true);
                    kioskSlot = -1;
                    kioskOpenFails = 0;
                    kioskRetryAtUs = now;
                    ModeLog(log, "[MODE] KIOSK\r\n");
                    return true;
                };
                if (kioskToggleRequest) {
                    kioskToggleRequest = false;
                    if (workMode == XdosMode::Kiosk) leaveKiosk("Kiosk: Ctrl+Alt+Esc");
                    else enterKiosk();
                }
                if (workMode == XdosMode::Kiosk && storageMounted_) {
                    if (kioskSlot >= 0 && !XappLoaderV2::IsHeld(kioskSlot)) {
                        // The kiosk app ended (closed itself, crashed out, or was closed).
                        kioskSlot = -1;
                        if (modeCfg.kioskExit == XdosKioskExit::Desktop) leaveKiosk("Kiosk app ended");
                        else if (modeCfg.kioskExit == XdosKioskExit::Reboot) {
                            ModeLog(log, "[MODE] kiosk app ended -> reboot\r\n");
                            xdos_mark_clean_shutdown();
                            f_mount(nullptr, "SD:", 0);
                            reboot();
                        } else {
                            ++kioskRestarts;
                            kioskRetryAtUs = now + 1000000U;
                            CString line;
                            line.Format("[MODE] kiosk app ended -> restart #%u in 1 s\r\n", kioskRestarts);
                            ModeLog(log, (const char *)line);
                        }
                    }
                    if (workMode == XdosMode::Kiosk && kioskSlot < 0 && (int)(now - kioskRetryAtUs) >= 0) {
                        char path[64];
                        XdosAppPath(modeCfg.kiosk, path, sizeof path);
                        const int slot = XappV2Runtime::Open(path, v2Host(path), false, XdosScreen::Full);
                        CString line;
                        line.Format("[MODE] kiosk %s -> %d%s%s\r\n", modeCfg.kiosk, slot,
                                    slot < 0 ? " " : "", slot < 0 ? XappLoaderV2::LastError() : "");
                        ModeLog(log, (const char *)line);
                        if (slot >= 0) {
                            kioskSlot = slot;
                            kioskOpenFails = 0;
                        } else if (++kioskOpenFails >= 3) {
                            leaveKiosk("Kiosk app could not start; desktop opened");
                        } else {
                            kioskRetryAtUs = now + 1000000U;
                        }
                    }
                }
                char modeArg[12];
                if (debugSerialReady_ && uart.TakeModeRequest(modeArg, sizeof modeArg)) {
                    bool ok = true;
                    XdosMode wanted;
                    if (!strcmp(modeArg, "?")) {
                    } else if (!XdosParseMode(modeArg, wanted)) {
                        ok = false;
                    } else if (wanted == workMode) {
                    } else if (workMode == XdosMode::Iot) {
                        ok = false;   // leaving IOT needs a restart (the display was never set up)
                    } else if (wanted == XdosMode::Iot) {
                        // Runtime switch to IOT: windowed / full-screen apps close, background
                        // (NONE) apps keep running, LVGL stops after one notice frame.
                        if (workMode == XdosMode::Kiosk) leaveKiosk("UART MODE IOT");
#if XDOS_USE_LVGL
                        if (!ui_.AtDesktop()) ui_.CloseCurrentApp();
#endif
                        const unsigned asked = XappV2Runtime::CloseScreenApps();
                        XappV2Runtime::SetHeadless(true);
                        workMode = XdosMode::Iot;
#if XDOS_USE_LVGL
                        ShowIotNotice();
#endif
                        CString line;
                        line.Format("[MODE] IOT (UART MODE IOT; %u screen app(s) closed)\r\n", asked);
                        ModeLog(log, (const char *)line);
                    } else if (wanted == XdosMode::Desktop) {
                        leaveKiosk("Kiosk: UART MODE DESKTOP");
                    } else {
                        ok = enterKiosk();
                    }
                    CString reply;
                    if (ok) reply.Format("@XDOS MODE %s KIOSK=%s SLOT=%d RESTARTS=%u AUTORUN=%u @XDOS OK\r\n",
                                         XdosModeName(workMode), modeCfg.kiosk[0] ? modeCfg.kiosk : "-",
                                         kioskSlot, kioskRestarts, modeCfg.autorunCount);
                    else reply.Format("@XDOS MODE %s cannot switch to %s @XDOS ERROR\r\n",
                                      XdosModeName(workMode), modeArg);
                    XdosUartService::Send(serial_, (const char *)reply);
                }
            }
            if (debugSerialReady_) {
                char name[40];
                if (uart.TakeXapp2Open(name, sizeof name)) {
                    // "XAPP2 <file> [FULL|WINDOW|NONE]" (screen mode, default WINDOW)
                    XdosScreen screen = workMode == XdosMode::Iot ? XdosScreen::None : XdosScreen::Window;
                    if (char *space = strchr(name, ' ')) {
                        *space = 0;
                        const char *mode = space + 1;
                        while (*mode == ' ') ++mode;
                        if (!strcasecmp(mode, "FULL")) screen = XdosScreen::Full;
                        else if (!strcasecmp(mode, "NONE")) screen = XdosScreen::None;
                        else if (!strcasecmp(mode, "WINDOW")) screen = XdosScreen::Window;
                    }
                    CString path;
                    path.Format("SD:/XDOS/INBOX/%s", name);
                    const int slot = !storageMounted_ ? -1 :
                        screen == XdosScreen::Full && !ui_.AtDesktop() ? XappV2Runtime::SCREEN_BUSY :
                        XappV2Runtime::Open((const char *)path, v2Host(path), false, screen);
                    CString reply;
                    if (slot >= 0) reply.Format("@XDOS XAPP2 SLOT %d @XDOS OK\r\n", slot);
                    else if (slot == XappV2Runtime::SCREEN_BUSY)
                        reply.Format("@XDOS XAPP2 FAILED %d full-screen app already running @XDOS ERROR\r\n", slot);
                    else if (slot == XappV2Runtime::NO_SCREEN)
                        reply.Format("@XDOS XAPP2 FAILED %d IOT mode: only NONE apps @XDOS ERROR\r\n", slot);
                    else reply.Format("@XDOS XAPP2 FAILED %d %s @XDOS ERROR\r\n", slot,
                                      XappLoaderV2::LastError());
                    XdosUartService::Send(serial_, (const char *)reply);
                }
                const int closeSlot = uart.TakeXapp2Close();
                if (closeSlot >= 0)
                    XdosUartService::Send(serial_, XappV2Runtime::Close(closeSlot) ?
                        "@XDOS XAPP2-CLOSE @XDOS OK\r\n" : "@XDOS ERROR\r\n");
                if (uart.TakeXapp2Status()) {
                    char status[220];
                    XappV2Runtime::Status(status, sizeof status);
                    CString reply;
                    reply.Format("@XDOS XAPP2-STATUS %s @XDOS OK\r\n", status);
                    XdosUartService::Send(serial_, (const char *)reply);
                }
            }
        }
#if XDOS_USE_LVGL
        if ((uartOpen ? shortcut==Shortcut::Calculator : desktop_.TakeCalculatorRequest()) &&
            ui_.AtDesktop() && (!uartOpen || canOpen)) {
            const int slot=storageMounted_ ?
                XappV2Runtime::Open("SD:/XDOS/INBOX/" XDOS_APP_PREFIX "CALC.XAPP",&v2api.base) : -1;
            v2ShortcutOpened=slot>=0;
            desktop_.ReportAppResult(slot>=0 ? "Calculator started" : "Calculator could not start");
        }
#endif
#if XDOS_USE_LVGL
        if ((uartOpen ? shortcut==Shortcut::Notepad : desktop_.TakeNotepadRequest()) &&
            ui_.AtDesktop() && (!uartOpen || canOpen)) {
            const int slot = storageMounted_ ?
                XappV2Runtime::Open("SD:/XDOS/INBOX/" XDOS_APP_PREFIX "NOTE.XAPP", &v2api.base) : -1;
            v2ShortcutOpened=slot>=0;
            desktop_.ReportAppResult(slot >= 0 ? "Notepad started" : "Notepad could not start");
        }
#endif
#if XDOS_USE_LVGL
        auto workspace = desktop_.TakeWorkspaceRequest();
        if (uartOpen) {
            switch (shortcut) {
            case Shortcut::Paint: workspace=Desktop::PaintApp; break;
            case Shortcut::Files: workspace=Desktop::FilesApp; break;
            case Shortcut::Browser: workspace=Desktop::BrowserApp; break;
            case Shortcut::Terminal: workspace=Desktop::TerminalApp; break;
            case Shortcut::Player: case Shortcut::Play: workspace=Desktop::PlayerApp; break;
            case Shortcut::Music: workspace=Desktop::MusicApp; break;
            default: workspace=Desktop::NoWorkspace; break;
            }
        }
        if (workspace==Desktop::PaintApp && canOpen) {
            const int slot=storageMounted_ ?
                XappV2Runtime::Open("SD:/XDOS/INBOX/" XDOS_APP_PREFIX "PAINT.XAPP",&v2api.base) : -1;
            v2ShortcutOpened=slot>=0;
            desktop_.ReportAppResult(slot>=0 ? "Paint started" : "Paint could not start");
            workspace=Desktop::NoWorkspace;
        }
        if (workspace==Desktop::TerminalApp && canOpen) {
            const int slot=storageMounted_ ? XappV2Runtime::Open(terminalPath,&terminalApi.base) : -1;
            v2ShortcutOpened=slot>=0;
            desktop_.ReportAppResult(slot>=0 ? "Terminal started" : "Terminal could not start");
            workspace=Desktop::NoWorkspace;
        }
        if ((workspace==Desktop::PlayerApp || workspace==Desktop::MusicApp) && canOpen) {
            const char *path=workspace==Desktop::PlayerApp ? playerPathV2 : musicPathV2;
            if (shortcut!=Shortcut::Play) {
                const int slot=storageMounted_ ? XappV2Runtime::Open(path,v2Host(path)) : -1;
                v2ShortcutOpened=slot>=0;
                desktop_.ReportAppResult(slot>=0 ? "Player started" : "Player could not start");
            }
            workspace=Desktop::NoWorkspace;
        }
        if (workspace==Desktop::BrowserApp && canOpen) {
            const int slot=storageMounted_ ? XappV2Runtime::Open(browserPath,&browserApi.base) : -1;
            v2ShortcutOpened=slot>=0;
            desktop_.ReportAppResult(slot>=0 ? "Browser started" : "Browser could not start");
            workspace=Desktop::NoWorkspace;
        }
        if (workspace==Desktop::FilesApp && canOpen) {
            const int slot=storageMounted_ ? XappV2Runtime::Open(filesPath,&filesApi.base) : -1;
            v2ShortcutOpened=slot>=0;
            if (slot>=0) Debug("[FILES] External V2 window opened\r\n");
            desktop_.ReportAppResult(slot>=0 ? "Files started" : "Files could not start");
            workspace=Desktop::NoWorkspace;
        }
        if (workspace != Desktop::NoWorkspace && ui_.AtDesktop() && (!uartOpen || canOpen)) {
            // Every workspace app is V2 above; reaching here means the desktop is busy.
            desktop_.ReportAppResult(storageMounted_ ? "XAPP: desktop busy" : "XAPP: FAT32 NOT READY");
        }
#endif
        const bool openWidgets = desktop_.TakeAppLaunchRequest();
#if XDOS_USE_LVGL
        XdosArduinoLvglApi sketch = {api, [](void *ctx, XdosSketchRoutine setup,
                                             XdosSketchRoutine loop, XdosSketchRoutine stop,
                                             int measured) -> int32_t {
            return static_cast<CKernel *>(ctx)->ui_.RunArduinoSketch(setup,loop,stop,measured);
        }};
        sketch.base.struct_bytes = sizeof sketch;
        if (fileModule && XdosV2SketchFor(fileModule) && XdosWindowSketch(XdosV2SketchFor(fileModule))) {
            // 0119: LED Blink opens in a window (not full screen). / LED Blink 以視窗開啟。
            const char *v2=XdosV2SketchFor(fileModule);
            const int slot=XappV2Runtime::Open(v2,&v2api.base,false,XdosScreen::Window);
            if (slot>=0) XappV2Runtime::SetName(slot,"LED Blink");
            desktop_.ReportAppResult(slot>=0 ? "XAPP: LED Blink started" : "XAPP: LED Blink not started");
            fileModule=nullptr;
        }
        if (fileModule && XdosV2SketchFor(fileModule) && fullscreenV2Slot<0) {
            // V2 everywhere: a V1 sample opened from Files runs its V2 build instead.
            const char *v2=XdosV2SketchFor(fileModule);
            fullscreenV2Slot=XappV2Runtime::Open(v2,&sketch.base,false,XdosScreen::Full);
            if (fullscreenV2Slot>=0) {
                xdos_v2_register_close(fullscreenV2Slot,[](void *ctx) {
                    static_cast<CKernel *>(ctx)->ui_.CloseCurrentApp();
                },this);
                // Taskbar title (was "LVGL Demo" when opened from Files).
                const char *title=strstr(v2,"BLINK") ? "LED Blink" : strstr(v2,"ALVGL") ? "Arduino LVGL" :
                                  strstr(v2,"IMGVW") ? "Image View" : strstr(v2,"RADIO") ? "Internet Radio" :
                                  strstr(v2,"WIFI") ? "Wi-Fi Settings" :
                                  strstr(v2,"SET.") ? "Settings" : nullptr;
                if (title) {
                    XappV2Runtime::SetName(fullscreenV2Slot,title);
                    ui_.SetAppTaskTitle(title);
                }
            }
            desktop_.ReportAppResult(fullscreenV2Slot>=0 ?
                "XAPP: application started (V2)" : "XAPP: invalid or incompatible application");
            fileModule=nullptr;
        }
        if (fileModule) {
            const char *leaf=fileModule;
            for (const char *p=fileModule;*p;++p) if (*p=='/') leaf=p+1;
            FIL file;
            uint32_t header[2]={};
            UINT bytes=0;
            if (f_open(&file,fileModule,FA_READ)==FR_OK) {
                f_read(&file,header,sizeof header,&bytes);
                f_close(&file);
            }
            const bool v2=bytes==sizeof header && !memcmp(header,"XDAP",4)
                && header[1]==XDOS_XAPP_V2_ABI;
            (void)leaf;
            // V1 loader removed (user 2026-11-23): only XAPP V2 modules run.
            const bool started=v2 && XappV2Runtime::Open(fileModule,v2Host(fileModule))>=0;
            desktop_.ReportAppResult(started ? "XAPP: application started" :
                !v2 ? "XAPP: V1 application not supported (rebuild as XAPP V2)" :
                "XAPP: invalid or incompatible application");
        }
        if (const auto *app=desktop_.TakeDiscoveredApp()) {
            const bool notepad = !strcasecmp(app->path, "SD:/XDOS/APPS/NOTE.XAPP");
            const bool files=!strcasecmp(app->path,"SD:/XDOS/APPS/FILES.XAPP");
            const bool calculator=!strcasecmp(app->path,"SD:/XDOS/APPS/CALC.XAPP");
            const bool paint=!strcasecmp(app->path,"SD:/XDOS/APPS/PAINT.XAPP");
            const bool terminal=!strcasecmp(app->path,"SD:/XDOS/APPS/TERMINAL.XAPP");
            const bool browser=!strcasecmp(app->path,"SD:/XDOS/APPS/BROWSER.XAPP");
            if (files || notepad || calculator || paint || terminal || browser || app->kind==XdosAppKind::CoreApp) {
                // XDOS MC4: V2 app -> lowest free slot; it borrows a free core.
                const char *path=files ? filesPath : notepad ? "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "NOTE.XAPP"
                    : calculator ? "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "CALC.XAPP"
                    : paint ? "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "PAINT.XAPP" : terminal ? terminalPath : browser ? browserPath : app->path;
                // Built-in apps mapped to V2 windows keep Window; ABI=2 apps use their Screen=.
                const XdosScreen screen = app->kind==XdosAppKind::CoreApp ? app->screen : XdosScreen::Window;
                const int slot = !uartOpen && canOpen && storageMounted_ ?
                    XappV2Runtime::Open(path, v2Host(path), false, screen) : -100;
                CString line;
                if (slot >= 0) XappV2Runtime::SetName(slot, app->name);
                if (slot >= 0) line.Format("XAPP: %s started (slot %d)", app->name, slot);
                else if (slot == -100) line = "XAPP: desktop busy";
                else if (slot == XappV2Runtime::SCREEN_BUSY)
                    line.Format("XAPP: %s not started (a full-screen app is already running)", app->name);
                else line.Format("XAPP: %s not started (%s)", app->name, XappLoaderV2::LastError());
                desktop_.ReportAppResult((const char *)line);
                CString log;
                log.Format("[MC4] desktop open %s -> %d\r\n", app->path, slot);
                Debug((const char *)log);
            }
            else if (!uartOpen && canOpen && storageMounted_ && app->kind==XdosAppKind::Arduino &&
                     XdosWindowSketch(XdosV2SketchFor(app->path))) {
                // 0119: LED Blink shortcut -> V2 window (several can be open next to other windows).
                const int slot=XappV2Runtime::Open(XdosV2SketchFor(app->path),&v2api.base,false,XdosScreen::Window);
                if (slot>=0) XappV2Runtime::SetName(slot,app->name);
                CString line;
                if (slot>=0) line.Format("XAPP: %s started (slot %d)", app->name, slot);
                else if (slot == XappV2Runtime::SCREEN_BUSY)
                    line.Format("XAPP: %s not started (a full-screen app is already running)", app->name);
                else line.Format("XAPP: %s not started (%s)", app->name, XappLoaderV2::LastError());
                desktop_.ReportAppResult((const char *)line);
            }
            else if (!uartOpen && canOpen && storageMounted_ && XappV2Runtime::FullActive()) {
                desktop_.ReportAppResult("XAPP: a full-screen app is already running");
            }
            else if (!uartOpen && canOpen && storageMounted_ && app->kind==XdosAppKind::Arduino &&
                     XdosV2SketchFor(app->path) && fullscreenV2Slot<0) {
                // V2 everywhere: LED Blink / Arduino LVGL / Image View shortcuts -> V2 sketch.
                fullscreenV2Slot=XappV2Runtime::Open(XdosV2SketchFor(app->path),&sketch.base,false,XdosScreen::Full);
                if (fullscreenV2Slot>=0) {
                    xdos_v2_register_close(fullscreenV2Slot,[](void *ctx) {
                        static_cast<CKernel *>(ctx)->ui_.CloseCurrentApp();
                    },this);
                    XappV2Runtime::SetName(fullscreenV2Slot, app->name);
                    ui_.SetAppTaskTitle(app->name);
                }
                CString line;
                if (fullscreenV2Slot>=0) line.Format("XAPP: %s started (V2)", app->name);
                else line.Format("XAPP: %s not started (%s)", app->name, XappLoaderV2::LastError());
                desktop_.ReportAppResult((const char *)line);
            }
            else if (!uartOpen && canOpen && storageMounted_) {
                // V1 loader removed (user 2026-11-23): an ABI=1 app needs a V2 build.
                CString line;
                line.Format("XAPP: %s is a V1 app, not supported (rebuild as XAPP V2)", app->name);
                desktop_.ReportAppResult((const char *)line);
            }
        }
        const bool openBuiltinWidgets = desktop_.TakeLVGLRequest();
        const bool wantsWidgets=uartOpen ? shortcut==Shortcut::Widgets : openWidgets || openBuiltinWidgets;
        const bool wantsBenchmark=uartOpen ? shortcut==Shortcut::Benchmark : desktop_.TakeOfficialBenchmarkLaunchRequest();
        if ((wantsWidgets || wantsBenchmark) && canOpen && fullscreenV2Slot<0) {
            const char *path=wantsBenchmark ? "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "BENCH.XAPP" : "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "WIDGET.XAPP";
            fullscreenV2Slot=storageMounted_ ? XappV2Runtime::Open(path,&sketch.base,wantsBenchmark,XdosScreen::Full) : -1;
            if (fullscreenV2Slot>=0) {
                xdos_v2_register_close(fullscreenV2Slot,[](void *ctx) {
                    static_cast<CKernel *>(ctx)->ui_.CloseCurrentApp();
                },this);
                v2ShortcutOpened=true;
            }
            desktop_.ReportAppResult(v2ShortcutOpened ? "LVGL V2 started" : "LVGL V2 could not start");
        }
#else
        if (!uartOpen && openWidgets) {
            desktop_.ReportAppResult(storageMounted_ ?
                XdosRunLVGLShortcut(&api) : "XAPP: FAT32 NOT READY");
        }
#endif
#if XDOS_USE_LVGL

        if (shortcut==Shortcut::Play) {
            const bool accepted=canOpen && storageMounted_ && QueueVideo(uart.PlayPath());
            serial_.Write(accepted ? "@XDOS PLAYING\r\n" : "@XDOS ERROR\r\n",
                          accepted ? 15 : 13);
        }
        else if (shortcut==Shortcut::Close) {
            // Full-screen app first (Benchmark etc., unchanged); otherwise the focused V2
            // window (Calculator, Files, ...), which CLOSE used to refuse (Codex report).
            bool closed=ui_.CloseCurrentApp();
            if (!closed) {
                const int slot=XappV2Runtime::FocusedWindow();
                closed=slot>=0 && XappV2Runtime::Close(slot);
            }
            uart.CompleteClose(serial_,closed);
        }
        else if (uartOpen) uart.CompleteOpen(serial_,v2ShortcutOpened || (canOpen && !ui_.AtDesktop()));
        PollMusic();
        if (playerPath[0]) {
            const int result=RunQueuedVideo(debugSerialReady_ ? &serial_ : nullptr);
            desktop_.ReportAppResult(result ? "MP4 playback failed or unsupported" : "MP4 playback ended");
            if (debugSerialReady_) {
                const char *message=result ? "@XDOS PLAY ERROR\r\n" : "@XDOS PLAY DONE\r\n";
                serial_.Write(message,strlen(message));
            }
            desktop_.RequestFullRepaint();
        }
        if (workMode != XdosMode::Iot) { inSketchTick = true; ui_.Tick(); inSketchTick = false; }
#else
        if (uartOpen) uart.CompleteOpen(serial_,false);
#endif
#if XDOS_USE_LVGL
        if (workMode != XdosMode::Iot &&
            ((unsigned)(nowUs - lastUiPollUs) >= 33000U || lastUiPollUs == 0)) {
            ui_.Refresh(nowUs);  // update model BEFORE LVGL flush
            lastUiPollUs = nowUs;
        }
#if XDOS_LVGL_PERF
        const unsigned lvglStartUs = CTimer::GetClockTicks();
        const unsigned lvglInt0 = xdos_prof_irq_us + xdos_prof_fiq_us;
#endif
        if (workMode != XdosMode::Iot) lvgl_.Update(plugUpdated);
        if (!iconsReported && xdosBootIconsDrawn) {
            LogBootTiming("icons_first_draw");
            iconsReported = true;
        }
#if XDOS_LVGL_PERF
        const unsigned lvglCostUs = (unsigned)(CTimer::GetClockTicks() - lvglStartUs);
        perfTotalUs += lvglCostUs;
        {   // XDOS CPU profile: LVGL time without the interrupts that hit it
            static unsigned netUs0,netCalls0,netFrames0;
            static u64 profLvglUs;
            static unsigned profIrq0, profIrqN0, profFiq0, profFiqN0, profIdleInt0;
            const unsigned lvglInt = xdos_prof_irq_us + xdos_prof_fiq_us - lvglInt0;
            profLvglUs += lvglCostUs > lvglInt ? lvglCostUs - lvglInt : 0U;
            if ((unsigned)(nowUs - perfStartUs) >= 5000000U) {
                const unsigned win = nowUs - idleBaseTicks;
                const unsigned idleUs = xdos_wfi_microseconds - idleBaseUs;
                const unsigned irqUs = xdos_prof_irq_us - profIrq0, fiqUs = xdos_prof_fiq_us - profFiq0;
                const unsigned idleInt = xdos_prof_idle_int_us - profIdleInt0;
                const unsigned busyUs = win > idleUs ? win - idleUs : 0U;
                const unsigned intUs = irqUs + fiqUs > idleInt ? irqUs + fiqUs - idleInt : 0U;
                const unsigned lvUs = (unsigned)profLvglUs;
                const unsigned otherUs = busyUs > intUs + lvUs ? busyUs - intUs - lvUs : 0U;
                auto pm = [win](unsigned us) { return win ? (unsigned)((u64)us * 1000U / win) : 0U; };
                CString line;
                line.Format("[PROF] win=%u busy=%u.%u int=%u.%u (irq %u.%u %u/s, fiq %u.%u %u/s) "
                            "lvgl=%u.%u other=%u.%u idle_int=%u.%u\r\n", win / 1000U,
                            pm(busyUs) / 10, pm(busyUs) % 10, pm(intUs) / 10, pm(intUs) % 10,
                            pm(irqUs) / 10, pm(irqUs) % 10,
                            win ? (unsigned)((u64)(xdos_prof_irq_n - profIrqN0) * 1000000U / win) : 0U,
                            pm(fiqUs) / 10, pm(fiqUs) % 10,
                            win ? (unsigned)((u64)(xdos_prof_fiq_n - profFiqN0) * 1000000U / win) : 0U,
                            pm(lvUs) / 10, pm(lvUs) % 10, pm(otherUs) / 10, pm(otherUs) % 10,
                            pm(idleInt) / 10, pm(idleInt) % 10);
                serial_.Write((const char *)line, line.GetLength());
                {   // 0140: busy share of cores 1..3 over the same window (WFE wait = idle)
                    static unsigned coreIdle0[4];
                    unsigned busyPm[4] = {};
                    for (unsigned c = 1; c < 4; ++c) {
                        const unsigned total = xdos_secondary_idle_total(c);
                        const unsigned waited = total - coreIdle0[c];
                        coreIdle0[c] = total;
                        busyPm[c] = win && waited < win ? pm(win - waited) : 0U;
                    }
                    CString cores;
                    cores.Format("[CORES] cpu1=%u.%u cpu2=%u.%u cpu3=%u.%u\r\n",
                                 busyPm[1] / 10, busyPm[1] % 10, busyPm[2] / 10, busyPm[2] % 10, busyPm[3] / 10, busyPm[3] % 10);
                    serial_.Write((const char *)cores, cores.GetLength());
                    // 0139: the three busiest IRQ lines over the window / 前三名 IRQ 來源
                    static unsigned irq0[IRQ_LINES]; static unsigned mc0;
                    unsigned top[3] = {0, 0, 0}, topN[3] = {0, 0, 0};
                    for (unsigned i = 0; i < IRQ_LINES; ++i) {
                        const unsigned d = xdos_irq_count[i] - irq0[i];
                        irq0[i] = xdos_irq_count[i];
                        for (unsigned k = 0; k < 3; ++k) if (d > topN[k]) {
                            for (unsigned m = 2; m > k; --m) { top[m] = top[m-1]; topN[m] = topN[m-1]; }
                            top[k] = i; topN[k] = d; break;
                        }
                    }
                    CString irqs;
                    irqs.Format("[IRQS] #%u=%u/s #%u=%u/s #%u=%u/s ipi=%u/s wakerace=%u\r\n", top[0], win ? (unsigned)((u64)topN[0]*1000000U/win) : 0U,
                                top[1], win ? (unsigned)((u64)topN[1]*1000000U/win) : 0U, top[2], win ? (unsigned)((u64)topN[2]*1000000U/win) : 0U,
                                win ? (unsigned)((u64)(xdos_irq_local_mc-mc0)*1000000U/win) : 0U, xdos_sched_wake_ready);
                    mc0 = xdos_irq_local_mc;
                    serial_.Write((const char *)irqs, irqs.GetLength());
                }
                {   // 0105: direct page flip state and counters (cumulative)
                    extern volatile int xdos_lv_direct_active __attribute__((weak));
                    extern volatile int xdos_lv_direct_mirror __attribute__((weak));
                    extern volatile unsigned xdos_lv_direct_flip_attempts __attribute__((weak));
                    extern volatile unsigned xdos_lv_direct_flips __attribute__((weak));
                    extern volatile unsigned xdos_lv_direct_flip_fail __attribute__((weak));
                    extern volatile unsigned xdos_lv_direct_vsync_fail __attribute__((weak));
                    if (&xdos_lv_direct_flip_attempts && xdos_lv_direct_flip_attempts) {
                        CString dir;
                        extern volatile unsigned xdos_lv_direct_pages __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_waits __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_wait_timeouts __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_sync_extra __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_wait_unconfirmed __attribute__((weak));
                        dir.Format("[LVDIR] active=%d mirror=%d attempts=%u flips=%u flip_fail=%u vsync_fail=%u pages=%u waits=%u wait_timeouts=%u unconfirmed=%u sync_extra=%u\r\n",
                                   xdos_lv_direct_active, &xdos_lv_direct_mirror ? xdos_lv_direct_mirror : -1,
                                   xdos_lv_direct_flip_attempts, xdos_lv_direct_flips,
                                   xdos_lv_direct_flip_fail, xdos_lv_direct_vsync_fail,
                                   &xdos_lv_direct_pages ? xdos_lv_direct_pages : 2U,
                                   &xdos_lv_direct_waits ? xdos_lv_direct_waits : 0U,
                                   &xdos_lv_direct_wait_timeouts ? xdos_lv_direct_wait_timeouts : 0U,
                                   &xdos_lv_direct_wait_unconfirmed ? xdos_lv_direct_wait_unconfirmed : 0U,
                                   &xdos_lv_direct_sync_extra ? xdos_lv_direct_sync_extra : 0U);
                        serial_.Write(static_cast<const char *>(dir), dir.GetLength());
                        extern volatile unsigned xdos_lv_direct_fbsize __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_hvsch __attribute__((weak));
                        if (&xdos_lv_direct_fbsize) {
                            CString fbl;
                            extern volatile unsigned xdos_lv_direct_hvs_moves __attribute__((weak));
                            fbl.Format("[LVDIR] fb=%u bytes (%u screens) hvs_channel=%u moves/100ms+enable=%08x\r\n", xdos_lv_direct_fbsize,
                                       screenWidth_ && screenHeight_ ? xdos_lv_direct_fbsize / (screenWidth_ * 2 * screenHeight_) : 0U,
                                       xdos_lv_direct_hvsch, &xdos_lv_direct_hvs_moves ? xdos_lv_direct_hvs_moves : 0U);
                            serial_.Write(static_cast<const char *>(fbl), fbl.GetLength());
                        }
                        // 0106: per-frame phase averages over this window (us)
                        extern volatile unsigned xdos_lv_direct_render_us __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_clean_us __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_offset_us __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_vsync_us __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_long __attribute__((weak));
                        extern volatile unsigned xdos_lv_direct_clean_rows __attribute__((weak));
                        extern volatile unsigned xdos_hvs_raw[3] __attribute__((weak));
                        extern volatile unsigned xdos_hvs_d0[3] __attribute__((weak));
                        extern volatile unsigned xdos_hvs_d1[3] __attribute__((weak));
                        extern volatile unsigned xdos_hvs_d2[3] __attribute__((weak));
                        extern volatile unsigned xdos_hvs_pre[3] __attribute__((weak));
                        if (&xdos_hvs_raw) {   // 0109 probe build only
                            CString hv;
                            hv.Format("[HVS] raw %08x %08x %08x | vsync-delta0 %u %u %u | delta1 %u %u %u | delta2+ %u %u %u | moved-before-flip %u %u %u\r\n",
                                      xdos_hvs_raw[0], xdos_hvs_raw[1], xdos_hvs_raw[2],
                                      xdos_hvs_d0[0], xdos_hvs_d0[1], xdos_hvs_d0[2],
                                      xdos_hvs_d1[0], xdos_hvs_d1[1], xdos_hvs_d1[2],
                                      xdos_hvs_d2[0], xdos_hvs_d2[1], xdos_hvs_d2[2],
                                      xdos_hvs_pre[0], xdos_hvs_pre[1], xdos_hvs_pre[2]);
                            serial_.Write(static_cast<const char *>(hv), hv.GetLength());
                        }
                        if (&xdos_lv_direct_render_us) {
                            static unsigned a0, r0, c0, o0, v0, l0, w0;
                            const unsigned n = xdos_lv_direct_flip_attempts - a0;
                            const unsigned r = xdos_lv_direct_render_us - r0, c = xdos_lv_direct_clean_us - c0,
                                           o = xdos_lv_direct_offset_us - o0, v = xdos_lv_direct_vsync_us - v0,
                                           lg = xdos_lv_direct_long - l0, w = xdos_lv_direct_clean_rows - w0;
                            a0 = xdos_lv_direct_flip_attempts; r0 = xdos_lv_direct_render_us;
                            c0 = xdos_lv_direct_clean_us; o0 = xdos_lv_direct_offset_us;
                            v0 = xdos_lv_direct_vsync_us; l0 = xdos_lv_direct_long; w0 = xdos_lv_direct_clean_rows;
                            if (n) {
                                CString ph;
                                ph.Format("[LVDIR] frames=%u render=%u clean=%u offset=%u vsync=%u us/frame rows=%u long=%u\r\n",
                                          n, r / n, c / n, o / n, v / n, w / n, lg);
                                serial_.Write(static_cast<const char *>(ph), ph.GetLength());
                            }
                        }
                    }
                }
                if (networkInit_ && debugSerialReady_) {
                    const unsigned netUs=xdos_net_us,netCalls=xdos_net_n,frames=xdos_net_frames;
                    const unsigned elapsed=netUs-netUs0,calls=netCalls-netCalls0;
                    auto perSecond=[win](unsigned count) {
                        return win ? static_cast<unsigned>(static_cast<u64>(count)*1000000U/win) : 0U;
                    };
                    CString network;
                    network.Format("[NET] calls=%u/s proc=%u.%u (%u us/call) frames=%u/s sleep=%u\r\n",
                                   perSecond(calls),pm(elapsed)/10,pm(elapsed)%10,
                                   calls ? elapsed/calls : 0,perSecond(frames-netFrames0),xdos_net_sleep_ms);
                    serial_.Write(static_cast<const char *>(network),network.GetLength());
                    if (networkMode_!=NetworkWiFi) {   // 0128 LAN7800 bulk-in transfers vs frames, USB wait time
                        static unsigned urb0,rxf0,rxus0,txus0,txf0;
                        const unsigned urb=xdos_lan_urbs,rxf=xdos_lan_rx_frames,rxus=xdos_lan_rx_us,txus=xdos_lan_tx_us,txf=xdos_lan_tx_frames;
                        CString lan;
                        static unsigned gap0,dup0,near0,drop0;
                        const unsigned gap=xdos_tcp_gap,dup=xdos_tcp_dup,dupNear=xdos_tcp_dup_near;
                        static unsigned empty0,defer0;
                        lan.Format("[LAN] urb=%u/s rxframes=%u/s rxwait=%u.%u%% txframes=%u/s txwait=%u.%u%% tcpgap=%u tcpdup=%u (just behind %u) ringdrop=%u empty=%u/s deferred=%u/s idle_n=%u\r\n",
                                   perSecond(urb-urb0),perSecond(rxf-rxf0),pm(rxus-rxus0)/10,pm(rxus-rxus0)%10,
                                   perSecond(txf-txf0),pm(txus-txus0)/10,pm(txus-txus0)%10,gap-gap0,dup-dup0,dupNear-near0,xdos_lan_rx_drops-drop0,
                                   perSecond(xdos_lan_empty-empty0),perSecond(xdos_lan_deferred-defer0),xdos_lan_idle_n);
                        empty0=xdos_lan_empty; defer0=xdos_lan_deferred;
                        gap0=gap; dup0=dup; near0=dupNear; drop0=xdos_lan_rx_drops;
                        urb0=urb; rxf0=rxf; rxus0=rxus; txus0=txus; txf0=txf;
                        serial_.Write(static_cast<const char *>(lan),lan.GetLength());
                        static unsigned fo0;   // 0139 USB: periodic IN frame overruns re-polled; completed requests
                        const unsigned fo=xdos_usb_fo_n;
                        static unsigned done0[4][2];
                        unsigned dn[4][2];
                        for (unsigned t=0;t<4;++t) for (unsigned k=0;k<2;++k) { dn[t][k]=perSecond(xdos_usb_done[t][k]-done0[t][k]); done0[t][k]=xdos_usb_done[t][k]; }
                        CString usb;
                        usb.Format("[USB] overrun_repoll=%u/s (fix %s) done ctl=%u/%u bulk=%u/%u intr=%u/%u (ok/fail) lastfail=%08x@%u\r\n",perSecond(fo-fo0),xdos_usb_fo_fix?"on":"off",
                                   dn[0][1],dn[0][0],dn[1][1],dn[1][0],dn[2][1],dn[2][0],xdos_usb_lastfail,xdos_usb_lastst);
                        fo0=fo;
                        serial_.Write(static_cast<const char *>(usb),usb.GetLength());
                    }
#if XDOS_HAS_WIFI
                    if (networkMode_==NetworkWiFi && &xdos_wl_rx) {   // 0073 Wi-Fi driver counters
                        static unsigned rx0,tx0,w0,wu0,p0,io0,iou0;
                        const unsigned rx=xdos_wl_rx,tx=xdos_wl_tx,w=xdos_wl_waits,wu=xdos_wl_wait_us,
                                       pl=xdos_wl_polls,io=xdos_sd_io,iou=xdos_sd_io_us;
                        CString wl;
                        wl.Format("[WLAN] rx=%u/s tx=%u/s intwait=%u/s %u.%u%% polls=%u/s sdio=%u/s %u.%u%% (%u us/xfer)\r\n",
                                  perSecond(rx-rx0),perSecond(tx-tx0),perSecond(w-w0),pm(wu-wu0)/10,pm(wu-wu0)%10,
                                  perSecond(pl-p0),perSecond(io-io0),pm(iou-iou0)/10,pm(iou-iou0)%10,
                                  io-io0 ? (iou-iou0)/(io-io0) : 0);
                        serial_.Write(static_cast<const char *>(wl),wl.GetLength());
                        if (&xdos_ci_set) {   // 0131 card interrupt: already set / blocked; Intpend 0 but Intstatus set
                            static unsigned cs0,cb0,ss0,dl0,pr0,pd0,ca0;
                            const unsigned pr=&xdos_ci_pre?xdos_ci_pre:0, pd=&xdos_ci_pre_dat1low?xdos_ci_pre_dat1low:0, ca=&xdos_ci_calls?xdos_ci_calls:0;
                            CString ci;
                            ci.Format("[WLANIRQ] mode=%d calls=%u/s pre=%u/s (DAT1 low %u/s) cardint_set=%u/s (DAT1 low %u/s) blocked=%u/s spurious_with_status=%u/s\r\n",
                                      xdos_ci_mode,perSecond(ca-ca0),perSecond(pr-pr0),perSecond(pd-pd0),
                                      perSecond(xdos_ci_set-cs0),perSecond(xdos_ci_dat1low-dl0),perSecond(xdos_ci_block-cb0),perSecond(xdos_wl_spur_st-ss0));
                            cs0=xdos_ci_set; cb0=xdos_ci_block; ss0=xdos_wl_spur_st; dl0=xdos_ci_dat1low; pr0=pr; pd0=pd; ca0=ca;
                            serial_.Write(static_cast<const char *>(ci),ci.GetLength());
                        }
                        if (XDOS_TEST_DEBUG) {   // TX flow-control detail (0073 study)
                            CString tw;
                            tw.Format("[WLANTX] calls=%u busy=%u win=%u fc=%u seq=%u window=%u fcmask=%x\r\n",
                                      xdos_wl_txcalls,xdos_wl_txbusy,xdos_wl_txwin,xdos_wl_txfc,
                                      xdos_wl_seq&0xFF,xdos_wl_win&0xFF,xdos_wl_fc);
                            serial_.Write(static_cast<const char *>(tw),tw.GetLength());
                        }
                        rx0=rx;tx0=tx;w0=w;wu0=wu;p0=pl;io0=io;iou0=iou;
                    }
#endif
                    netUs0=netUs;
                    netCalls0=netCalls;
                    netFrames0=frames;
                }
                profLvglUs = 0;
                profIrq0 = xdos_prof_irq_us; profIrqN0 = xdos_prof_irq_n;
                profFiq0 = xdos_prof_fiq_us; profFiqN0 = xdos_prof_fiq_n;
                profIdleInt0 = xdos_prof_idle_int_us;
            }
        }
        if (lvglCostUs > perfMaxUs) perfMaxUs = lvglCostUs;
        ++perfCalls;
        {   // 0163: System Status CPU0-3 every second (was the 5 s UART stats window)
            static unsigned uiBaseTicks, uiIdleBase;
            if (!uiBaseTicks) { uiBaseTicks = nowUs; uiIdleBase = xdos_wfi_microseconds; }
            const unsigned uiElapsed = nowUs - uiBaseTicks;
            if (uiElapsed >= 1000000U) {
                const unsigned uiIdle = xdos_wfi_microseconds - uiIdleBase;
                const unsigned uiIdlePct = (unsigned)((u64)uiIdle * 100U / uiElapsed);
                ui_.UpdateMonitor(uiIdlePct >= 100U ? 0U : 100U - uiIdlePct);
                uiBaseTicks = nowUs; uiIdleBase = xdos_wfi_microseconds;
            }
        }
        if ((unsigned)(nowUs - perfStartUs) >= 5000000U) {
            const unsigned labels = ui_.TextUpdateCount();
            const unsigned elapsedUs = nowUs-idleBaseTicks;
            const unsigned idleUs = xdos_wfi_microseconds-idleBaseUs;
            const unsigned idlePct = elapsedUs ?
                (unsigned)(((u64)idleUs * 100U / elapsedUs) > 100U ? 100U :
                           ((u64)idleUs * 100U / elapsedUs)) : 0U;
            const unsigned dmaFlushes = xdos_p0_dma_completed;
            const unsigned cpuFlushes = xdos_p0_cpu_flushes;
            const unsigned cpuPercent = 100U-idlePct;
            uart.SetLvglStats({elapsedUs/1000U,
                               perfCalls ? (unsigned)(perfTotalUs / perfCalls) : 0U,
                               perfMaxUs,perfCalls,labels-perfLabels,cpuPercent,
                               dmaFlushes-perfDmaFlushes,cpuFlushes-perfCpuFlushes,idleUs});
            perfDmaFlushes=dmaFlushes;
            perfCpuFlushes=cpuFlushes;
            idleBaseUs=xdos_wfi_microseconds;
            idleBaseTicks=nowUs;
            perfStartUs = nowUs;
            perfCalls = perfMaxUs = 0;
            perfTotalUs = 0;
            perfLabels = labels;
        }
#endif
#endif
        if ((unsigned)(nowUs - lastNetworkPollUs) >= 250000U || lastNetworkPollUs == 0) {
            UpdateNetworkStatus();
            lastNetworkPollUs = nowUs;
        }
#if !XDOS_USE_LVGL
        bool repaint=desktop_.NeedsRedraw();
        if(repaint||cursorMoved_) {
            RestoreCursor();
            if(repaint) {
                int x,y,w,h;
                desktop_.GetDamage(x,y,w,h);
                desktop_.Render(back_,pitch_,depth_); // ARM32 assembly rendering
                Blit(x,y,w,h);                        // only copy completed frame
                desktop_.ClearDamage();
            }
            DrawCursor();
            cursorMoved_=FALSE;
        }
#endif
        if (keyboard_ && ((unsigned)(nowUs - lastLedPollUs) >= 100000U ||
                          lastLedPollUs == 0)) {
            keyboard_->UpdateLEDs();
            lastLedPollUs = nowUs;
        }
        // Main task yields to deferred network task, CNetTask and Browser worker.
        // XDOS Tune: no WFI while an XAPP window is open.
        // C15-3: at the desktop keep the power-saving MsSleep(5), except while the
        // pointer is moving / hovering an icon (adaptive: precise wait for LVGL).
        // 0074: also while the network moves data (net task fast-polling): at the desktop
        // the MsSleep(5) + idle let the net task's 1 ms sleep stretch to a timer tick, so a
        // download ran at ~510 KiB/s there vs ~1000 KiB/s with an app open.
        // 網路有流量時桌面也保持喚醒（桌面下載從約 510 提升到約 1000 KiB/s）。
        xdos_cpu_awake = (!ui_.AtDesktop() ||
                          desktop_.PointerActive(CTimer::GetClockTicks()) ||
                          (net_ && xdos_net_sleep_ms==1U)) ? 1 : 0;
        if (xdos_cpu_awake) {
            scheduler_.Yield();
            // 0051: while a background task polls hardware (WLAN chip start / scan, see
            // xdos_wifi.cpp) keep yielding instead of WFE, so it is not held to one step
            // per LVGL period (the WLAN firmware upload took ~25 s with an app open).
            // 0073: on Wi-Fi the WLAN driver's reader task polls the SDIO card in a yield
            // loop; a WFE here held it to one step per LVGL period, and downloads with an app
            // open ran at ~60 KiB/s (355 KiB/s at the desktop). Keep yielding on Wi-Fi too.
            // Wi-Fi 時不進 WFE，讓 WLAN 讀取工作持續輪詢（開 app 時下載從 60 KiB/s 提升）。
            // 0074 (user "有線網路傳輸優化"): the same on Ethernet while the net task is in
            // its fast-poll mode (frames in the last 20 ms or a FETCH running). A WFE of up
            // to 20 ms held it to ~270 passes/s; with Circle's 10-segment TCP window that
            // capped downloads at ~266 KiB/s. Idle networks still use WFE (power).
            // 有線網路有流量時也不進 WFE（網路閒置時仍省電）。
            // 0138: the Wi-Fi driver's Plan9 glue polls by Yield() (qlock/qunlock); a WFE here
            // held it to one pass per wake and cut Wi-Fi downloads from 4.4 to 2.6 MB/s, so
            // Wi-Fi keeps the yield loop. A "WFE only when no other task ran" variant froze the
            // whole Pi under wired load (stress test 2026-11-26) and was dropped.
            // Wi-Fi 維持讓出迴圈；「沒有其他工作才 WFE」的寫法在有線壓力測試會讓整台當機，已移除。
            if (xdos_background_busy || (xdos_net_spin && networkMode_==NetworkWiFi)) {
                while ((int)(xdos_lvgl_due_us - CTimer::GetClockTicks()) > 300) scheduler_.Yield();
            }
            else if (net_ && xdos_net_sleep_ms==1U) {
                // 0134: wired LAN and SD now wake their tasks by interrupt, so do not spin:
                // run whatever is ready, then halt in WFE until an interrupt or the next
                // event-stream tick (~0.2 ms). / 有線網路已中斷化：不空轉，沒事就 WFE。
                XdosEnableEventStream();
                xdos_hb_where = "net-wait";
                while ((int)(xdos_lvgl_due_us - CTimer::GetClockTicks()) > 300) {
                    scheduler_.Yield();
                    asm volatile("wfe");
                    xdos_hb_main++;
                }
            }
            else XdosIdleUntilLvglDue();
        }
        else scheduler_.MsSleep(5);
    }
}

void CKernel::SDKLog(void *ctx,const char *message)
{
    CKernel *k=static_cast<CKernel*>(ctx);
    if(k) k->Debug(message);
}
int32_t CKernel::SDKShowDemo(void *ctx)
{
    (void)ctx;
    return -1;
}
int32_t CKernel::SDKShowBenchmark(void *ctx)
{
    (void)ctx;
    return -1;
}
