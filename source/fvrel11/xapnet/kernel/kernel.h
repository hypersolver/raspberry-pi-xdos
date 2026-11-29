#ifndef XDOS_KERNEL_H
#define XDOS_KERNEL_H
#include <circle/actled.h>
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/screen.h>
#include <circle/serial.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbkeyboard.h>
#include <circle/input/mouse.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/net/netsubsystem.h>
#ifndef XDOS_HAS_WIFI
#define XDOS_HAS_WIFI (RASPPI >= 3)
#endif
#include <SDCard/emmc.h>
#include <fatfs/ff.h>
#if XDOS_HAS_WIFI
#include <wlan/bcm4343.h>
#include <wlan/hostap/wpa_supplicant/wpasupplicant.h>
#else
#define XDOS_HAS_WIFI 0
#endif
#ifndef XDOS_USE_LVGL
#define XDOS_USE_LVGL 1
#endif
#if XDOS_USE_LVGL
#include "../../addon/lvgl/lvgl.h"
#include "xdos_lvgl.h"
#endif
#include <circle/types.h>
#include "xdos_sdk_v1.h"
#include "boot_splash.h"
#include "desktop.h"
#include "xdos_shell.h"

// 0123: the debug UART also feeds the console log Terminal shows (dmesg / log on).
// 送到 UART 的訊息同時存進 console log，Terminal 可以看。
class CXdosSerial : public CSerialDevice {
public:
    explicit CXdosSerial(CInterruptSystem *interrupt) : CSerialDevice(interrupt) {}
    int Write(const void *buffer, size_t count) override
    {
        XdosLogAppend(buffer, unsigned(count));
        return CSerialDevice::Write(buffer, count);
    }
    void PanicFlush() { Flush(); }   // 0167: drains the TX ring buffer by polling once xdos_serial_panic is set
};
#include "storage.h"

class CNetworkInitTask;

class CKernel
{
public:
    CKernel();
    ~CKernel();
    boolean Initialize();
    void Run();
    // 0072: Settings app "Save & reconnect" without a restart (see kernel.cpp).
    static int ReconnectWifi();
    void StartWifiLate();
private:
    bool wifiLateStarted_ = false;
    friend class CNetworkInitTask;
    void InitializeDesktopStorage();
    void InitializeNetworkAfterDesktop();
    enum NetworkMode { NetworkNone, NetworkEthernet, NetworkWiFi };
    struct MousePacket {unsigned event, buttons, x, y;};
    static const unsigned QUEUE=64;
    static void KeyHandler(const char *text);
    static void DesktopModifierHandler(unsigned char mods,const unsigned char keys[6]);
    bool desktopWindowsHeld_ = false;
    bool desktopAltF4Held_ = false;
    static void MouseHandler(TMouseEvent event,unsigned buttons,unsigned x,unsigned y,int wheel);
    static void KeyboardRemoved(CDevice *dev,void *ctx);
    static void MouseRemoved(CDevice *dev,void *ctx);
    void Debug(const char *message);
    void Boot(unsigned stage,const char *component,const char *detail,CBootSplash::TStatus status=CBootSplash::OK);
    void AttachDevices(boolean plugUpdated, unsigned nowUs);
    void ProcessInput();
    void QueueKey(unsigned key);
    void QueueMouse(unsigned event,unsigned buttons,unsigned x,unsigned y);
    void Blit(int x,int y,int w,int h);
    void RestoreCursor();
    void DrawCursor();
    void WriteCursorPixel(int x,int y,u32 color);
    void UpdateNetworkStatus();
    static void SDKLog(void *ctx,const char *message);
    static int32_t SDKShowDemo(void *ctx);
    static int32_t SDKShowBenchmark(void *ctx);
    static CKernel *instance_;

    // Do not reorder: Circle hardware / scheduler initialization order matters.
    CActLED actLED_;
    CKernelOptions options_;
    CDeviceNameService names_;
    CScreenDevice screen_;
    CExceptionHandler exception_;
    CInterruptSystem interrupt_;
    CXdosSerial serial_;
    CTimer timer_;
    CLogger logger_;
    CUSBHCIDevice usb_;
    unsigned bootStartUs_ = 0;
    bool bootNetworkLogged_ = false;
    void LogBootTiming(const char *stage);
    CScheduler scheduler_;
    CEMMCDevice emmc_;
    FATFS filesystem_;
#if XDOS_HAS_WIFI
    CBcm4343Device wlan_;
#endif
    CNetSubSystem *net_;       // Circle network stack selected AFTER desktop is visible.
#if XDOS_HAS_WIFI
    CWPASupplicant *wpa_;
#endif  // instantiate after network stack, like Circle hello_wlan
    CBootSplash boot_;
#if XDOS_USE_LVGL
    CLVGL lvgl_;
    XDOSLVGL ui_;
#endif
    Desktop desktop_;
    XdosBrowserFetch browserFetch_ = nullptr;
    bool StartBrowserRequest(const char *url);
    CStorageTask *storageTask_;
    bool storageMounted_;
    // 0081 boot system check (07 SYSTEM CHECK on the splash): SD is mounted during the
    // splash, InitializeDesktopStorage() reuses that result.
    void SystemCheck();
    bool earlyMountTried_ = false, earlyHostOk_ = false;
    int earlyMountResult_ = -1;
    unsigned bootWarnings_ = 0;
    CUSBKeyboardDevice *volatile keyboard_;
    CMouseDevice *volatile mouse_;
    volatile unsigned keyHead_,keyTail_,mouseHead_,mouseTail_;
    volatile unsigned keys_[QUEUE];
    volatile MousePacket mouseEvents_[QUEUE];
    boolean debugSerialReady_,networkInit_,cursorVisible_;
    boolean lvglMousePresent_;
    NetworkMode networkMode_;
    u8 *back_;
    u8 *front_;
    unsigned pitch_, depth_, screenWidth_,screenHeight_;
    int cursorX_,cursorY_,prevCursorX_,prevCursorY_;
    boolean cursorMoved_;
};
#endif
