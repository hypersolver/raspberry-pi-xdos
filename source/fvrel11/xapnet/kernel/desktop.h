#include "desktop_apps.h"
#ifndef XDOS_DESKTOP_H
#define XDOS_DESKTOP_H

// Hardware independent desktop. No Linux, no libc heap allocations.
// RGB565 and 32-bit XRGB framebuffer supported.
struct _lv_font_t;
typedef struct _lv_font_t lv_font_t;

class Desktop
{
public:
    // 0078 style B: a floating, centered dock replaces the full-width taskbar. Everything in
    // it (XDOS button, LVGL app button, CPU strip, power menu) is placed from DockLeft().
    int DockLeft() const;
    int DockWidth() const;
    int DockAppButtonX() const { return DockLeft()+8+123+9; }   // LVGL app task button
    int CoreStripX() const { return DockAppButtonX()+210+20; }
    int PowerMenuLeft() const { return DockLeft()+8; }
    int StatusTop() const { return Portrait() ? 65+35 : 65+45*Scale1080()/1000; }
    bool Portrait() const { return height_>width_; }
    // Scale of the mockup: 1920x1080 landscape, 1080x1920 portrait (1000 = 1:1).
    int Scale1080() const { const int kw=width_*1000/(Portrait()?1080:1920), kh=height_*1000/(Portrait()?1920:1080); const int k=kw<kh?kw:kh; return k<420?420:k; }
    unsigned Columns() const { return XdosDesktopColumnsFor(width_,height_); }
    // 0124 desktop pages (user 2026-11-25 22:40). / 桌面分頁。
    unsigned PageCount() const
    { const unsigned n=(discoveredCount_+XdosDesktopPerPage-1)/XdosDesktopPerPage; return n ? n : 1; }
    unsigned PageFirst() const { return page_*XdosDesktopPerPage; }
    unsigned PageEnd() const
    { const unsigned e=PageFirst()+XdosDesktopPerPage; return e<discoveredCount_ ? e : discoveredCount_; }
    bool OnPage(unsigned index) const { return index>=PageFirst() && index<PageEnd(); }
    void SetPage(unsigned page);
    // Arrow box: which 0 = previous page (up / left), 1 = next page (down / right).
    bool PageArrow(int which,int &x,int &y,int &w,int &h) const;
    // TAB focus ring: XDOS button, running windows, page arrows, icons. SPACE / Enter acts.
    void TabNext();
    bool HasTabFocus() const { return tabKind_!=TabNone; }
    void ClearTabFocus();
    void TabActivate();
    // Running XAPP windows for the taskbar (slot and name), from the kernel every 250 ms.
    void SetTasks(unsigned count,const int *slots,const char (*names)[24]);
    // Window the user picked (TAB + SPACE or a click on its taskbar box), or -1.
    int TakeTaskFocusRequest() { const int s=taskFocusRequest_; taskFocusRequest_=-1; return s; }

public:
    enum MouseAction { Move=0, Down=1, Up=2, Wheel=3 };
    enum StorageAction { StorageNone=0, StorageList=1, StorageListRoot=2,
                         StorageLoadNote=3, StorageSaveNote=4, StorageCat=5,
                         StorageUSBList=6, StorageUSBCat=7, StorageUSBWrite=8,
                         StorageUSBEject=9, StorageUSBMount=10 };
    struct StorageRequest {
        StorageAction action;
        char filename[64];
        char data[2048];
        unsigned length;
    };
    Desktop();
    void Resize(int w, int h);
    void ScanDesktopApps();
    bool OpenCatalogModule(const char *path);
    bool OpenAppByName(const char *name);   // UART LAUNCH (tests)
    enum class PowerRequest { None, Restart, ShutDown };
    PowerRequest TakePowerRequest();
    void ShowShutdownNotice() { shutdownNotice_=true; RequestFullRepaint(); }
    void UpdateDesktopPointer(int x,int y);
    bool DesktopNavigationKey(unsigned key);
    void DrawPowerText(int x,int y,const char *text,int scale);   // ABI export: keep
    void ScaledText(int x,int y,const char *text,int scale,unsigned color);
    bool StorageWorkPending() const { return storagePending_ || storageBusy_; }
    const XdosDesktopApp *TakeDiscoveredApp();
    void Mouse(MouseAction action, unsigned buttons, int x, int y);
    void Key(char ch);
    void Render(void *framebuffer, unsigned pitchBytes, unsigned depthBits);
    void Print(const char *s);
    // LVGL optional UI mode retains the original ASM desktop and app data.
    bool TakeLVGLRequest();
    void RequestLVGL(); // SDK host callback, not called from IRQ
    bool TakeOfficialBenchmarkLaunchRequest();
    bool TakeCalculatorRequest();
    bool TakeNotepadRequest();
    enum Workspace { NoWorkspace, PaintApp, FilesApp, BrowserApp, TerminalApp, PlayerApp, MusicApp };
    Workspace TakeWorkspaceRequest();
    bool RequestList() { return QueueStorage(StorageList); }
    bool RequestRead(const char *name) { return QueueStorage(StorageCat, name); }
    bool RequestHttp(const char *url);
    const char *BrowserText() const { return browserContent_; }
    const char *BrowserMessage() const { return browserStatus_; }
    unsigned BrowserRevision() const { return browserRevision_; }
    const char *FilesText() const { return filesContent_; }
    const char *FilesMessage() const { return filesStatus_; }
    unsigned FilesRevision() const { return filesRevision_; }
    bool TakeAppLaunchRequest(); // desktop shortcut requests manifest on FAT32
    void ReportAppResult(const char *message);
    void RequestFullRepaint();
    void RunLegacyTerminal(const char *text);
    const char *TerminalText() const { return terminal_; }
    unsigned TerminalRevision() const { return terminalRevision_; }
    unsigned NetworkRevision() const { return networkRevision_; }
    const char *NetworkStatus() const { return netStatus_; }
    const char *StorageStatus() const { return storageStatus_; }
    const char *USBStorageStatus() const { return usbStorageStatus_; }
    unsigned USBStorageRevision() const { return usbStorageRevision_; }
    const char *NoteText() const { return note_; }
    unsigned NoteRevision() const { return noteRevision_; }
    unsigned NoteStorageRevision() const { return noteStorageRevision_; }
    const char *NoteStatus() const { return noteStatus_; }
    bool SaveNoteText(const char *text) {
        if (!storageReady_ || storageBusy_ || storagePending_) return false;
        SetNoteFromUI(text);
        return SaveNote();
    }
    void SetNoteFromUI(const char *text);
    bool SaveNote() { return QueueStorage(StorageSaveNote); }
    bool LoadNote() { return QueueStorage(StorageLoadNote); }
    bool ListUSB() { return QueueStorage(StorageUSBList); }
    bool EjectUSB() { return QueueStorage(StorageUSBEject); }
    void SetCPUStatus(const char *status);
    const char *CPUStatus() const { return cpuStatus_; }
    bool NeedsRedraw() const { return dirty_; }
    // C15-3 (user 2026-11-23 19:00): the desktop loop sleeps with MsSleep(5) to save
    // CPU; while the pointer moved in the last 0.5 s, hovers an icon or the power
    // menu is open, it waits precisely for the next LVGL frame instead.
    bool PointerActive(unsigned nowUs) const
    {
        return iconFocus_ >= 0 || powerMenuOpen_ ||
               (pointerMovedOnce_ && (unsigned)(nowUs - pointerMovedUs_) < 500000U);
    }
    void SetUSB(bool keyboard, bool mouse);
    void SetNetwork(bool running, const char *status);
    void SetLinkSpeed(const char *speed);   // 0075: shown as "Ethernet : UP (100M)"
    void SetCpuLoad(unsigned cpu0, unsigned cpu1, unsigned cpu2, unsigned cpu3);
    // Taskbar: app names running on CPU0..3 ("" = idle / LVGL draw core).
    void SetCoreApps(const char (*apps)[64]);
    // R19 kiosk mode: no icons, panels or taskbar; a black screen under the kiosk app.
    void SetKiosk(bool kiosk) { if (kiosk_!=kiosk) { kiosk_=kiosk; RequestFullRepaint(); } }
    bool Kiosk() const { return kiosk_; }
    void SetStorage(bool ready, const char *status);
    void SetUSBStorage(bool ready,const char *status);
    bool TakeStorageRequest(StorageRequest &out);
    void StorageCompleted(StorageAction action, bool success, const char *message,
                          const char *data, unsigned length);
    const char *BrowserURL() const { return browserURL_; }
    bool TakeBrowserRequest(char *out, unsigned size, unsigned &requestID);
    bool BrowserRequestActive(unsigned requestID) const;
    void CancelBrowser();
    void BrowserStatus(const char *status);
    void BrowserError(const char *error);
    static constexpr unsigned BrowserTextCapacity() { return sizeof(browserContent_); }
    void BrowserLoaded(const char *text, unsigned length);
    void GetDamage(int &x, int &y, int &w, int &h) const;
    // C15-2: up to MaxDamageRects separate damaged rectangles (x0,y0,x1,y1, x1/y1
    // exclusive). Returns 0 when a full repaint is pending (use GetDamage then).
    static constexpr unsigned MaxDamageRects = 4;
    unsigned GetDamageRects(int (*rects)[4]) const;
    void ClearDamage();
    void RenderDamage(void *framebuffer,unsigned pitchBytes,unsigned depthBits,
                      int x,int y,int w,int h);
    int MouseX() const {return mouseX_;}
    int MouseY() const {return mouseY_;}
    int Width() const { return width_; }
    int Height() const { return height_; }

private:
    enum { NWIN=6 };
    enum App { Terminal, Notepad, Calculator, Paint, Files, Browser };
    struct Window { int x, y, w, h; bool open; };
    static_assert(__builtin_offsetof(Window, x)==0 &&
                  __builtin_offsetof(Window, y)==4 &&
                  __builtin_offsetof(Window, w)==8 &&
                  __builtin_offsetof(Window, h)==12 &&
                  __builtin_offsetof(Window, open)==16,
                  "ASM Window layout offsets must match C++ struct");
    Window windows_[NWIN];
    XdosDesktopApp discoveredApps_[XdosDesktopAppLimit]{};
    unsigned discoveredCount_ = 0;
    bool powerMenuOpen_ = false;
    bool shutdownNotice_ = false;
    int pointerX_ = -1, pointerY_ = -1;
    unsigned pointerMovedUs_ = 0;      // C15-3: last desktop pointer move (system timer, us)
    bool pointerMovedOnce_ = false;
    int iconFocus_ = -1, powerFocus_ = -1;
    unsigned page_ = 0;                        // 0124 current desktop page
    bool pressActive_ = false;                 // 0124 press on the desktop (swipe / click)
    int pressX_ = 0, pressY_ = 0;
    enum TabKind { TabNone, TabXdos, TabTask, TabPrevPage, TabNextPage, TabIcon };
    TabKind tabKind_ = TabNone;
    int tabIndex_ = 0;
    unsigned taskCount_ = 0;
    int taskSlots_[4] = {};
    char taskNames_[4][24] = {};
    int taskFocusRequest_ = -1;
    void DrawPager();
    void DrawArrow(int cx,int cy,int size,int dir,unsigned color);   // dir 0 up 1 down 2 left 3 right
    bool TaskBox(unsigned index,int &x,int &w) const;
    int TaskStripEnd() const;
    bool PressClick(int x,int y);
    void SetIconFocus(int index);
    int IconHighlightSize() const;
    // C6: the single box used to draw, highlight, hover and click an icon.
    void IconBox(unsigned index,int &x,int &y,int &side) const;
    void BlendWhite(int x,int y,int w,int h);
    PowerRequest powerRequest_ = PowerRequest::None;
    int discoveredPending_ = -1;
    void OpenDiscoveredApp(unsigned index);
    Workspace workspacePending_ = NoWorkspace;
    unsigned filesRevision_ = 0, browserRevision_ = 0;
    char filesStatus_[96] = {};
    char terminal_[8192], note_[2048], cmd_[160];
    char browserURL_[192], browserContent_[12000], browserStatus_[110];
    char netStatus_[64];
    char linkSpeed_[16]="";   // 0075: "100M" etc. for the status panel
    unsigned cpuLoad_[4]{101,101,101,101};   // 101 = not sampled yet
    char coreApps_[4][64]{};                  // taskbar: apps per CPU
    bool kiosk_=false;
    char storageStatus_[64], usbStorageStatus_[80], filesContent_[4096], noteStatus_[64];
    bool usbStorageReady_;
    unsigned usbStorageRevision_;
    bool storageReady_, storagePending_, storageBusy_;
    StorageRequest storageRequest_;
    bool netRunning_, browserPending_, browserLoading_;
    unsigned browserRequestID_;
    bool damagePartial_;
    int damageX0_,damageY0_,damageX1_,damageY1_;
    int damageRects_[MaxDamageRects][4] = {};
    void AddDamageRect(int x0,int y0,int x1,int y1);
    unsigned damageCount_ = 0;
    unsigned termLen_, noteLen_, cmdLen_;
    bool calculatorPending_ = false;
    bool notepadPending_ = false;
    unsigned noteStorageRevision_ = 0;
    int width_, height_, active_, dragIndex_, dragDX_, dragDY_;
    int mouseX_, mouseY_;
    bool officialBenchPending_ = false;
    bool dirty_, keyboard_, mouse_, lvglRequested_, appLaunchPending_;
    char cpuStatus_[80];
    unsigned noteRevision_;
    unsigned terminalRevision_, networkRevision_;
    void *framebuffer_;
    unsigned pitchBytes_, depth_;

    static int Clamp(int value, int lo, int hi);
    static bool Contains(int x,int y,int rx,int ry,int rw,int rh);
    void Fill(int x,int y,int w,int h,unsigned color);
    // Rounded rectangle, rows [rowFrom,rowTo) of it only (0075 icons / status panel).
    void RoundFill(int x,int y,int w,int h,int r,unsigned color,int rowFrom=0,int rowTo=-1);
    int StatusPanelHeight() const;
    void RoundBlend(int x,int y,int w,int h,int r,unsigned color,unsigned alpha);   // 0076 shadow
    void DrawIconTile(int x,int y,int side,unsigned base);                          // 0076 3D tile
    // 0078: proportional text in an LVGL font (TC font when present, else Montserrat).
    int SansText(int x,int y,const char *s,unsigned color,int size);
    int SansWidth(const char *s,int size) const;
    int StatusPanelX() const;
    int StatusPanelW() const;
    void DrawStatusPanel();
    void Frame(int x,int y,int w,int h,unsigned color);
    void Text(int x,int y,const char *str,unsigned color);
    void TextLines(int x,int y,int right,int bottom,const char *str,unsigned color,int maxCols=0);
    void Prompt();
    bool QueueStorage(StorageAction action, const char *name=0,
                      const char *text=0);
    void Open(int index);
    void DrawWindow(int index);
    void DrawDesktop();
    void PixelText(int x,int y,const char *,unsigned color);
    // Multi-language (user 2026-11-23): UTF-8 text; non-ASCII glyphs come from the
    // language font on SD (xdos_lang_font), ASCII keeps the built-in 8x16 font.
    int TextWidth(const char *s) const;              // at scale 1
    int FontGlyph(int x,int y,unsigned cp,unsigned color,int scale,const lv_font_t *font=nullptr);   // returns advance
    void UnicodeText(int x,int y,const char *s,unsigned color,int scale);
    void DrawIcons();
    void DrawTerminal(int i);
    void DrawPlaceholder(int i);
    void SubmitBrowserURL();
    void MarkDamage(int x0,int y0,int x1,int y1);
    bool clipRender_ = false;
    int clipX0_ = 0, clipY0_ = 0, clipX1_ = 0, clipY1_ = 0;
    void DragDamage(int oldX,int oldY,int newX,int newY,int w,int h);
    void DrawTaskbar();
    int HitWindow(int x,int y) const;
};
#endif
