#include "pixel_bbs.h"
#include "desktop_apps.h"

namespace {
char DesktopAppInitial(const char *name)
{
    for (; *name; ++name) {
        if (*name>='A' && *name<='Z') return *name;
        if (*name>='a' && *name<='z') return char('A'+(*name-'a'));
    }
    return '?';
}

unsigned DesktopAppColor(char initial)
{
    // A-Z. Assign broadly separated hues to common initials (E, T, A, O, I, N, S).
    constexpr unsigned palette[]={
        0x007361,0x676125,0x1F6490,0x5E3979,0xA7303C,0x873851,0x63692C,
        0x226680,0x6F3D9E,0x4D4789,0xAE415A,0x5E6725,0x92442C,0x475F1F,
        0x965324,0x6B4B9A,0x6F5024,0x9D365B,0x225AA3,0x7B4E1E,0x87401F,
        0x126D74,0x963F71,0x33608E,0x006758,0x70376D,
    };
    return initial>='A' && initial<='Z' ? palette[initial-'A'] : 0x4B5566;
}

// 0078 style B (user 2026-11-25 "B版"): 7 columns, rows of 190 px, 84 px tiles, the
// 1920x1080 mockup scaled to the screen (k/1000). x/width = the column cell, y = tile top,
// height = tile + gap + label line. / 依 1920x1080 模擬圖等比例縮放。
PixelBbs::Shortcut PlaceDiscoveredApp(int width,int height,unsigned index)
{
    index%=XdosDesktopPerPage;   // 0124: position on its page / 在該頁的位置
    if (height>width) {
        // 0078 portrait, 方案 A: 1080x1920 mockup, status card on top, 4 columns below.
        const int kw=width*1000/1080, kh=height*1000/1920;
        int k=kw<kh ? kw : kh;
        if (k<420) k=420;
        const int cols=int(XdosDesktopPortraitColumns);
        const int column=int(index)%cols, row=int(index)/cols;
        const int left=60*k/1000, pitch=(width-2*left)/cols;
        const int top=65+35+XdosPortraitCardH+40*k/1000;
        const int icon=104*k/1000, gap=12*k/1000;
        const int label=k>=800 ? 26 : 20;
        return {left+column*pitch+8,top+row*(220*k/1000),pitch-16,icon+gap+label,icon,gap};
    }
    const int kw=width*1000/1920, kh=height*1000/1080;
    int k=kw<kh ? kw : kh;
    if (k<420) k=420;
    const int column=int(index%XdosDesktopColumns), row=int(index/XdosDesktopColumns);
    const int left=120*k/1000, pitch=190*k/1000, cellW=150*k/1000;
    const int top=65+95*k/1000;   // 0124: room for the up arrow and page number above
    const int icon=84*k/1000, gap=12*k/1000;
    const int label=k>=800 ? 26 : 20;
    return {left+column*pitch,top+row*pitch,cellW,icon+gap+label,icon,gap};
}
}

#include "desktop.h"
#include "xdos_wallpaper.h"
extern "C" const lv_font_t *xdos_lv_font_tc(int px);
#include "xdos_text_keys.h"
#include "xdos_lang_api.h"
#include <lvgl/lvgl.h>
#include <stdint.h>
#include "asm_gui.h"
#include <circle/chargenerator.h>
#include <circle/font.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <string.h>
#include <strings.h>

namespace {
static const unsigned BG=0x122238, BG2=0x182F48, NAV=0x0A1727;
static const unsigned SURFACE=0xF8FAFD, FRAME=0xB6C4D3, INK=0x203047;
static const unsigned DIM=0x72859A, ACCENT=0x4FC7BB, WHITE=0xFFFFFF;
static const unsigned BAR=0x294A6A, RED=0xF27771, CYAN=0xBEECE6;
static const char *names[] = {"Terminal","Notepad","Calculator","Paint","Files","Browser"};
static const char *icons[] = {"$","N","+","P","F","W"};
static CCharGenerator font(Font8x16);
static void LongToString(long n, char out[32])
{
    char tmp[32]; unsigned idx=0, pos=0;
    bool neg=n<0;
    unsigned long v=neg ? (unsigned long)(-(n+1))+1u : (unsigned long)n;
    do {tmp[idx++]=(char)('0'+v%10u);v/=10u;} while(v && idx<sizeof(tmp)-1);
    if(neg)out[pos++]='-';
    while(idx)out[pos++]=tmp[--idx];
    out[pos]=0;
}
}

namespace {
bool HasUnicode(const char *s)
{
    for (; *s; ++s) if ((unsigned char)*s>=0x80) return true;
    return false;
}
unsigned NextCodepoint(const char *&s)
{
    const unsigned char c=(unsigned char)*s++;
    if (c<0x80) return c;
    int extra=c>=0xF0 ? 3 : c>=0xE0 ? 2 : c>=0xC0 ? 1 : 0;
    unsigned cp=c & (0x3F>>extra);
    for (; extra>0 && ((unsigned char)*s & 0xC0)==0x80; --extra) cp=(cp<<6) | ((unsigned char)*s++ & 0x3F);
    return extra ? '?' : cp;
}
lv_draw_buf_t *glyphBuffer;   // A8 scratch for one glyph, core 0 (desktop) only
}

int Desktop::Clamp(int value,int lo,int hi) { return value<lo?lo:(value>hi?hi:value); }
bool Desktop::Contains(int x,int y,int rx,int ry,int rw,int rh)
{ return x>=rx && y>=ry && x<rx+rw && y<ry+rh; }

static Desktop *g_desktop;   // UART LAUNCH: the single desktop instance
extern "C" void xdos_desktop_repaint(void) { if (g_desktop) g_desktop->RequestFullRepaint(); }
Desktop::Desktop() :
    netRunning_(false),browserPending_(false),browserLoading_(false),
    browserRequestID_(0),
    damagePartial_(false),damageX0_(0),damageY0_(0),damageX1_(0),damageY1_(0),
    termLen_(0),noteLen_(0),cmdLen_(0),
    width_(1024),height_(768),active_(-1),dragIndex_(-1),dragDX_(0),dragDY_(0),
    mouseX_(0),mouseY_(0),dirty_(true),keyboard_(false),mouse_(false),lvglRequested_(false),appLaunchPending_(false),noteRevision_(0),terminalRevision_(0),networkRevision_(0),
    framebuffer_(0),pitchBytes_(0),depth_(0)
{
    g_desktop=this;
    windows_[0]={152,120,626,380,false};
    windows_[1]={440,250,468,360,false};
    windows_[2]={280,185,360,420,false};
    windows_[3]={220,155,620,440,false};
    windows_[4]={260,170,500,350,false};
    windows_[5]={300,200,520,340,false};
    terminal_[0]=note_[0]=cmd_[0]='\0';
    strcpy(browserURL_,"http://example.com/");
    strcpy(browserContent_,"Enter an http:// or https:// URL and press Enter to load.\n");
    strcpy(browserStatus_,"Ready - HTTP only");
    strcpy(netStatus_,"NET: AFTER DESKTOP");
    strcpy(cpuStatus_,"CPU: WFI initializing");
    strcpy(storageStatus_,"FAT32: INITIALIZING");
    strcpy(usbStorageStatus_,"USB: WAIT DEVICE");
    usbStorageReady_=false;
    usbStorageRevision_=0;
    strcpy(filesContent_,"FAT32 storage not mounted yet.\n");
    strcpy(noteStatus_,"SD:/XDOS/NOTE.TXT");
    storageReady_=storagePending_=storageBusy_=false;
    memset(&storageRequest_,0,sizeof(storageRequest_));
    Print("XD OS ARM32 V0.6.2 RC3 | Raspberry Pi 3 bare-metal\n");
    Print("Circle USB / LVGL 9 / FAT32 / deferred ETH/WIFI\n");
    Print("Type help then Enter to see commands.\n\n");
    Prompt();
}

void Desktop::Resize(int w,int h)
{
    width_=w; height_=h; RequestFullRepaint();
    for (int i=0;i<NWIN;i++) {
        if (windows_[i].w>width_-20) windows_[i].w=width_-20;
        if (windows_[i].h>height_-65) windows_[i].h=height_-65;
        windows_[i].x=Clamp(windows_[i].x,0,width_-windows_[i].w);
        windows_[i].y=Clamp(windows_[i].y,0,height_-windows_[i].h-42);
    }
}

void Desktop::SetUSB(bool keyboard,bool mouse)
{
    if (keyboard_!=keyboard || mouse_!=mouse) MarkDamage(StatusPanelX(),StatusTop(),StatusPanelX()+StatusPanelW(),StatusTop()+StatusPanelHeight());
    keyboard_=keyboard;
    mouse_=mouse;
}

void Desktop::SetNetwork(bool running,const char *status)
{
    if(!status)status="NETWORK ERROR";
    if(netRunning_!=running || strcmp(netStatus_,status)) {
        ++networkRevision_;
        netRunning_=running;
        strncpy(netStatus_,status,sizeof(netStatus_)-1);
        netStatus_[sizeof(netStatus_)-1]=0;
        MarkDamage(StatusPanelX(),StatusTop(),StatusPanelX()+StatusPanelW(),StatusTop()+StatusPanelHeight());
    }
}
void Desktop::SetCpuLoad(unsigned cpu0,unsigned cpu1,unsigned cpu2,unsigned cpu3)
{
    const unsigned v[4]={cpu0>100?100:cpu0,cpu1>100?100:cpu1,cpu2>100?100:cpu2,cpu3>100?100:cpu3};
    if (!memcmp(v,cpuLoad_,sizeof v)) return;
    memcpy(cpuLoad_,v,sizeof v);
    MarkDamage(StatusPanelX(),StatusTop(),StatusPanelX()+StatusPanelW(),StatusTop()+StatusPanelHeight());
}
void Desktop::SetLinkSpeed(const char *speed)
{
    if (!speed) speed="";
    if (!strcmp(linkSpeed_,speed)) return;
    strncpy(linkSpeed_,speed,sizeof linkSpeed_-1);
    linkSpeed_[sizeof linkSpeed_-1]=0;
    MarkDamage(StatusPanelX(),StatusTop(),StatusPanelX()+StatusPanelW(),StatusTop()+StatusPanelHeight());
}
void Desktop::SetCoreApps(const char (*apps)[64])
{
    if (!memcmp(apps,coreApps_,sizeof coreApps_)) return;
    memcpy(coreApps_,apps,sizeof coreApps_);
    MarkDamage(DockAppButtonX(),height_-49,DockLeft()+DockWidth(),height_);
}
void Desktop::SetStorage(bool ready,const char *status)
{
    if(!status) status="FAT32: ERROR";
    storageReady_=ready;
    strncpy(storageStatus_,status,sizeof(storageStatus_)-1);
    storageStatus_[sizeof(storageStatus_)-1]=0;
    if(!ready) strncpy(filesContent_,"FAT32 volume not available.\n",sizeof(filesContent_)-1);
    if (windows_[Files].open) RequestFullRepaint();
    else MarkDamage(22,height_-95,width_,height_-79);
}

void Desktop::SetUSBStorage(bool ready,const char *status)
{
    if(!status)status="USB: UNKNOWN";
    if(usbStorageReady_ != ready || strcmp(usbStorageStatus_,status)) {
        usbStorageReady_=ready;
        strncpy(usbStorageStatus_,status,sizeof(usbStorageStatus_)-1);
        usbStorageStatus_[sizeof(usbStorageStatus_)-1]=0;
        ++usbStorageRevision_;
        RequestFullRepaint();
    }
}

bool Desktop::QueueStorage(StorageAction action,const char *name,const char *text)
{
    const bool usbAction=action>=StorageUSBList && action<=StorageUSBMount;
    const bool requiresUSB=usbAction &&
        action!=StorageUSBMount && action!=StorageUSBEject;
    if(requiresUSB && !usbStorageReady_) {
        Print("USB not mounted. Use 'usb status' or 'usb mount'.\n");
        return false;
    }
    if(!usbAction && !storageReady_) {
        Print("FAT32 SD not ready. Check storage status.\n");
        return false;
    }
    if(storageBusy_||storagePending_) {
        Print("FAT32: previous operation still running.\n");
        return false;
    }
    StorageRequest &r=storageRequest_;
    memset(&r,0,sizeof(r));
    r.action=action;
    if(name) {
        strncpy(r.filename,name,sizeof(r.filename)-1);
        r.filename[sizeof(r.filename)-1]=0;
    }
    if(action==StorageSaveNote) {
        r.length=noteLen_;
        if(r.length>=sizeof(r.data))r.length=sizeof(r.data)-1;
        memcpy(r.data,note_,r.length);
    }
    if(action==StorageUSBWrite) {
        if(!text || !*text || strlen(text)>120) {
            Print("usb write: text must be 1..120 characters.\n");
            return false;
        }
        r.length=(unsigned)strlen(text);
        memcpy(r.data,text,r.length);
    }
    storagePending_=true;
    storageBusy_=true;
    if(usbAction) {
        ++usbStorageRevision_;
        strncpy(usbStorageStatus_,"USB: BUSY",sizeof(usbStorageStatus_)-1);
        usbStorageStatus_[sizeof(usbStorageStatus_)-1]=0;
    } else {
        strncpy(storageStatus_,"FAT32: BUSY",sizeof(storageStatus_)-1);
        storageStatus_[sizeof(storageStatus_)-1]=0;
    }
    RequestFullRepaint();
    return true;
}

bool Desktop::TakeStorageRequest(StorageRequest &out)
{
    if(!storagePending_)return false;
    out=storageRequest_;
    storagePending_=false;
    return true;
}

void Desktop::StorageCompleted(StorageAction action,bool success,const char *message,
                               const char *data,unsigned length)
{
    storageBusy_=false;
    if(!message)message=success?"OK":"ERROR";
    const bool usbAction=action>=StorageUSBList && action<=StorageUSBMount;
    if(usbAction) {
        // Preserve an explicit mount/eject/error status emitted by worker,
        // but clear the transient USB BUSY banner after ordinary commands.
        if(!strcmp(usbStorageStatus_,"USB: BUSY")) {
            strncpy(usbStorageStatus_,usbStorageReady_?
                    "USB: FAT MOUNTED (USB:/)":"USB: NOT MOUNTED",
                    sizeof(usbStorageStatus_)-1);
            usbStorageStatus_[sizeof(usbStorageStatus_)-1]=0;
        }
        ++usbStorageRevision_;
    } else {
        strncpy(storageStatus_,success?"FAT32: READY":"FAT32: ERROR",sizeof(storageStatus_)-1);
        storageStatus_[sizeof(storageStatus_)-1]=0;
    }
    if(action==StorageSaveNote || action==StorageLoadNote) {
        ++noteStorageRevision_;
        strncpy(noteStatus_,message,sizeof(noteStatus_)-1);
        noteStatus_[sizeof(noteStatus_)-1]=0;
        if(action==StorageLoadNote && success && data) {
            if(length>=sizeof(note_))length=sizeof(note_)-1;
            memcpy(note_,data,length);note_[length]=0;noteLen_=length;
        }
    }
    if(action==StorageLoadNote && success) ++noteRevision_;
    if (action == StorageList || action == StorageListRoot || action == StorageUSBList ||
        action == StorageCat || action == StorageUSBCat) {
        strncpy(filesStatus_,message,sizeof filesStatus_-1);
        filesStatus_[sizeof filesStatus_-1] = 0;
        ++filesRevision_;
        if (action == StorageCat || action == StorageUSBCat) {
            if (success && data) {
                const unsigned n = length < sizeof filesContent_-1 ? length : sizeof filesContent_-1;
                memcpy(filesContent_,data,n);
                filesContent_[n] = 0;
            } else filesContent_[0] = 0;
        }
    }
    if((action==StorageList||action==StorageListRoot||action==StorageUSBList) && success && data) {
        if(length>=sizeof(filesContent_))length=sizeof(filesContent_)-1;
        memcpy(filesContent_,data,length);filesContent_[length]=0;
        Print(filesContent_); // Terminal 'ls' and Files window share the same listing.
    }
    if((action==StorageCat||action==StorageUSBCat) && success && data) {
        char limited[4096];
        if(length>=sizeof(limited))length=sizeof(limited)-1;
        memcpy(limited,data,length);limited[length]=0;
        Print(limited);
        if(length && limited[length-1]!='\n')Print("\n");
    }
    Print(message);Print("\n");
    RequestFullRepaint();
}

bool Desktop::RequestHttp(const char *url)
{
    if (!url || !*url || strlen(url) >= sizeof(browserURL_) || browserLoading_) return false;
    strcpy(browserURL_,url);
    SubmitBrowserURL();
    return true;
}

void Desktop::BrowserStatus(const char *message)
{
    ++browserRevision_;
    if(!message)message="";
    // 0125: Browser progress / errors also go to the console log (UART, Terminal dmesg).
    if (*message) CLogger::Get()->Write("BROWSER",LogWarning,"%s",message);
    strncpy(browserStatus_,message,sizeof(browserStatus_)-1);
    browserStatus_[sizeof(browserStatus_)-1]=0;
    RequestFullRepaint();
}
void Desktop::BrowserError(const char *message)
{
    browserLoading_=false;
    BrowserStatus(message);
    strncpy(browserContent_,message,sizeof(browserContent_)-1);
    browserContent_[sizeof(browserContent_)-1]=0;
    RequestFullRepaint();
}
void Desktop::SubmitBrowserURL()
{
    if(browserLoading_)return;
    ++browserRequestID_;
    browserPending_=true;
    browserLoading_=true;
    strcpy(browserContent_,"Loading page...");
    BrowserStatus("Queued HTTP GET...");
}
void Desktop::CancelBrowser()
{
    if (!browserLoading_) return;
    ++browserRequestID_; // invalidate results from the previous request
    browserPending_=false;
    browserLoading_=false;
    BrowserStatus("Cancelled - press Enter to retry");
    strcpy(browserContent_, "Page loading cancelled.\n");
}
bool Desktop::BrowserRequestActive(unsigned requestID) const
{
    return browserLoading_ && browserRequestID_ == requestID;
}
bool Desktop::TakeBrowserRequest(char *out,unsigned size,unsigned &requestID)
{
    if(!browserPending_||!out||size<sizeof(browserURL_))return false;
    strcpy(out,browserURL_);
    requestID=browserRequestID_;
    browserPending_=false;
    return true;
}
void Desktop::BrowserLoaded(const char *text,unsigned length)
{
    const unsigned size = length < sizeof(browserContent_)-1 ? length : sizeof(browserContent_)-1;
    memcpy(browserContent_,text,size);
    browserContent_[size]=0;
    browserLoading_=false;
    BrowserStatus("HTTP 200 OK - text extracted");
}
void Desktop::DragDamage(int oldX,int oldY,int newX,int newY,int w,int h)
{
    int x0=oldX<newX?oldX:newX;
    int y0=oldY<newY?oldY:newY;
    int x1=(oldX>newX?oldX:newX)+w+8;
    int y1=(oldY>newY?oldY:newY)+h+10;
    MarkDamage(x0,y0,x1,y1);
}
void Desktop::MarkDamage(int x0,int y0,int x1,int y1)
{
    if(x0<0)x0=0;
    if(y0<0)y0=0;
    if(x1>width_)x1=width_;
    if(y1>height_)y1=height_;
    if(x0>=x1 || y0>=y1)return;
    if(!dirty_) {
        damagePartial_=true;
        damageX0_=x0;damageY0_=y0;damageX1_=x1;damageY1_=y1;
        damageCount_=0;
    }else if(damagePartial_) {
        if(x0<damageX0_)damageX0_=x0;
        if(y0<damageY0_)damageY0_=y0;
        if(x1>damageX1_)damageX1_=x1;
        if(y1>damageY1_)damageY1_=y1;
    }
    if(damagePartial_) AddDamageRect(x0,y0,x1,y1);
    dirty_=true;
}
// C15-2: keep separate rectangles (e.g. the CPU panel top right and the CPU strip at
// the bottom) instead of one bounding box. Touching/overlapping ones are merged; when
// all slots are used the new one joins the rectangle that grows the least.
void Desktop::AddDamageRect(int x0,int y0,int x1,int y1)
{
    auto area=[](const int *r){ return (long)(r[2]-r[0])*(r[3]-r[1]); };
    int add[4]={x0,y0,x1,y1};
    for(bool merged=true; merged;) {
        merged=false;
        for(unsigned i=0;i<damageCount_;++i) {
            int *r=damageRects_[i];
            if(add[0]>r[2] || r[0]>add[2] || add[1]>r[3] || r[1]>add[3]) continue;   // apart
            add[0]=add[0]<r[0]?add[0]:r[0]; add[1]=add[1]<r[1]?add[1]:r[1];
            add[2]=add[2]>r[2]?add[2]:r[2]; add[3]=add[3]>r[3]?add[3]:r[3];
            for(unsigned j=i+1;j<damageCount_;++j) memcpy(damageRects_[j-1],damageRects_[j],sizeof damageRects_[0]);
            --damageCount_;
            merged=true;
            break;
        }
    }
    if(damageCount_<MaxDamageRects) { memcpy(damageRects_[damageCount_++],add,sizeof add); return; }
    unsigned best=0; long bestGrow=-1;
    for(unsigned i=0;i<damageCount_;++i) {
        const int *r=damageRects_[i];
        const int u[4]={add[0]<r[0]?add[0]:r[0],add[1]<r[1]?add[1]:r[1],add[2]>r[2]?add[2]:r[2],add[3]>r[3]?add[3]:r[3]};
        const long grow=area(u)-area(r);
        if(bestGrow<0 || grow<bestGrow) { bestGrow=grow; best=i; }
    }
    int *r=damageRects_[best];
    r[0]=add[0]<r[0]?add[0]:r[0]; r[1]=add[1]<r[1]?add[1]:r[1];
    r[2]=add[2]>r[2]?add[2]:r[2]; r[3]=add[3]>r[3]?add[3]:r[3];
}
unsigned Desktop::GetDamageRects(int (*rects)[4]) const
{
    if(!damagePartial_) return 0;
    for(unsigned i=0;i<damageCount_;++i) memcpy(rects[i],damageRects_[i],sizeof damageRects_[0]);
    return damageCount_;
}
void Desktop::GetDamage(int &x,int &y,int &w,int &h) const
{
    if(!damagePartial_) {x=0;y=0;w=width_;h=height_;return;}
    x=damageX0_;y=damageY0_;
    w=damageX1_-damageX0_;h=damageY1_-damageY0_;
}
void Desktop::ClearDamage() {damagePartial_=false;damageCount_=0;dirty_=false;}   // C15-10: LVGL draws later

void Desktop::Print(const char *s)
{
    if (!s || !*s) return;
    ++terminalRevision_;
    unsigned n=(unsigned)strlen(s);
    if (n>sizeof(terminal_)-1) {s+=n-(sizeof(terminal_)-1);n=sizeof(terminal_)-1;}
    if (termLen_+n>=sizeof(terminal_)) {
        unsigned remove=termLen_+n-(sizeof(terminal_)-1);
        memmove(terminal_,terminal_+remove,termLen_-remove);
        termLen_-=remove;
    }
    memcpy(terminal_+termLen_,s,n); termLen_+=n; terminal_[termLen_]=0;
    RequestFullRepaint();
}
void Desktop::Prompt() { Print("xdos> "); }

bool Desktop::TakeCalculatorRequest()
{
    const bool pending = calculatorPending_;
    calculatorPending_ = false;
    return pending;
}

bool Desktop::TakeNotepadRequest()
{
    const bool pending = notepadPending_;
    notepadPending_ = false;
    return pending;
}

Desktop::Workspace Desktop::TakeWorkspaceRequest()
{
    const auto request = workspacePending_;
    workspacePending_ = NoWorkspace;
    return request;
}

void Desktop::Open(int i)
{
    if (i == Terminal) {
        workspacePending_ = TerminalApp;
        return;
    }
    if (i == Paint || i == Files || i == Browser) {
        workspacePending_ = i == Paint ? PaintApp : (i == Files ? FilesApp : BrowserApp);
        return;
    }
    if (i == Notepad) {
        notepadPending_ = true;
        return;
    }
    if (i == Calculator) {
        calculatorPending_ = true;
        return;
    }
    if(i<0||i>=NWIN)return;
    windows_[i].open=true;active_=i;RequestFullRepaint();
}

int Desktop::HitWindow(int x,int y) const
{
    if(active_>=0 && xdos_arm_hit_window(&windows_[active_], x, y)) return active_;
    for(int i=NWIN-1;i>=0;--i) if(i!=active_&&
        xdos_arm_hit_window(&windows_[i], x, y)) return i;
    return -1;
}



namespace {

struct PowerMenuLayout {
    int top, width, row, scale, text;   // text: label font px, same as the desktop icon labels
};

PowerMenuLayout GetPowerMenuLayout(int width,int height)
{
    // scale still sizes the shutdown notice; the Restart / Shutdown menu itself uses the icon
    // label font (0185, user 2026-11-28 21:57: menu text was much larger than icon text).
    const int scale=width>=1440 && height>=900 ? 3 : width>=640 && height>=400 ? 2 : 1;
    const auto slot=PlaceDiscoveredApp(width,height,0);
    const int text=slot.height-slot.icon-slot.gap>=26 ? 20 : 16;
    const int row=text+14;
    return {height-49-6-2*row,text*7+24,row,scale,text};
}
}

// 0078: centered floating dock, 55 % of the width (640..1100 px), in the bottom 49 rows.
int Desktop::DockWidth() const
{
    int w=width_*(Portrait() ? 90 : 55)/100;   // portrait: 90 % (方案 A)
    if (w<640) w=640;
    if (w>1100) w=1100;
    return w<width_-16 ? w : width_-16;
}
int Desktop::DockLeft() const { return (width_-DockWidth())/2; }

void Desktop::DrawPowerText(int x,int y,const char *text,int scale) { ScaledText(x,y,text,scale,WHITE); }

void Desktop::ScaledText(int x,int y,const char *text,int scale,unsigned color)
{
    if (HasUnicode(text)) { UnicodeText(x,y,text,color,scale); return; }
    for (; *text; ++text,x+=8*scale) {
        for (int row=0;row<16;++row) {
            const auto bits=font.GetPixelLine(*text,row);
            for (int column=0;column<8;++column) {
                if (font.GetPixel(column,bits))
                    Fill(x+column*scale,y+row*scale,scale,scale,color);
            }
        }
    }
}

int Desktop::IconHighlightSize() const
{
    const auto slot=PlaceDiscoveredApp(width_,height_,0);
    const auto next=PlaceDiscoveredApp(width_,height_,1);
    const int side=slot.height+(Portrait() ? 20 : 12);
    const int room=next.x-slot.x-6;
    return side<room ? side : room;
}

void Desktop::IconBox(unsigned index,int &x,int &y,int &side) const
{
    const auto slot=PlaceDiscoveredApp(width_,height_,index);
    side=IconHighlightSize();
    // Never reach into the next row: rows are one pitch apart.
    const auto first=PlaceDiscoveredApp(width_,height_,0);
    const auto below=PlaceDiscoveredApp(width_,height_,Columns());
    const int pitch=below.y-first.y;
    if (pitch>0 && side>pitch) side=pitch;
    if (side<slot.height) side=slot.height<=slot.width ? slot.height : slot.width;
    x=slot.x+(slot.width-side)/2;
    y=slot.y+(slot.height-side)/2;
    // 0099 (user 2026-11-25): 10 px wider and taller and 5 px higher at 1080p, scaled with
    // the screen. / 反白框在 1080p 時長寬各加 10 px、上移 5 px，依螢幕比例縮放。
    const int k=Scale1080();
    const int grow=10*k/1000, lift=5*k/1000;
    side+=grow;
    x-=grow/2;
    y-=grow/2+lift;
}

void Desktop::SetIconFocus(int index)
{
    if (index==iconFocus_) return;
    const int affected[]={iconFocus_,index};
    for (const int i : affected) {
        if (i<0 || unsigned(i)>=discoveredCount_) continue;
        int x,y,side;
        IconBox(unsigned(i),x,y,side);
        MarkDamage(x,y,x+side,y+side);
    }
    iconFocus_=index;
}

void Desktop::UpdateDesktopPointer(int x,int y)
{
    if (x==pointerX_ && y==pointerY_) return;
    if (x>=0 && y>=0) { pointerMovedUs_=CTimer::GetClockTicks(); pointerMovedOnce_=true; }
    pointerX_=x; pointerY_=y;
    if (powerMenuOpen_) {
        const auto menu=GetPowerMenuLayout(width_,height_);
        const int row=Contains(x,y,PowerMenuLeft(),menu.top,menu.width,2*menu.row)
            ? (y-menu.top)/menu.row : -1;
        if (row!=powerFocus_) {
            powerFocus_=row;
            MarkDamage(PowerMenuLeft(),menu.top,PowerMenuLeft()+menu.width,menu.top+2*menu.row);
        }
        return;
    }
    int hovered=-1;
    for (unsigned i=PageFirst();i<PageEnd();++i) {
        int bx,by,side;
        IconBox(i,bx,by,side);
        if (Contains(x,y,bx,by,side,side)) {
            hovered=int(i);
            break;
        }
    }
    SetIconFocus(hovered);
}

bool Desktop::DesktopNavigationKey(unsigned key)
{
    if (key==XdosKeyWindows) {
        powerMenuOpen_=!powerMenuOpen_;
        powerFocus_=-1;
        RequestFullRepaint();
        return true;
    }
    const bool enter=key=='\r' || key=='\n';
    if (powerMenuOpen_) {
        if (key==XdosKeyUp || key==XdosKeyDown) {
            powerFocus_=powerFocus_<0 ? (key==XdosKeyUp ? 1 : 0) : 1-powerFocus_;
            RequestFullRepaint();
            return true;
        }
        if (enter) {
            if (powerFocus_<0) return true;
            powerRequest_=powerFocus_==0 ? PowerRequest::Restart : PowerRequest::ShutDown;
            powerMenuOpen_=false;
            RequestFullRepaint();
            return true;
        }
        return false;
    }
    if (enter && iconFocus_>=0) {
        OpenDiscoveredApp(unsigned(iconFocus_));
        return true;
    }
    if (key!=XdosKeyLeft && key!=XdosKeyRight && key!=XdosKeyUp && key!=XdosKeyDown)
        return false;
    if (!discoveredCount_) return true;
    // 0124: arrows move inside the page; leaving the page at its edge turns the page
    // (landscape up / down, portrait left / right). / 方向鍵在頁內移動，到邊緣換頁。
    const unsigned C=Columns(), first=PageFirst(), end=PageEnd();
    const bool portrait=Portrait();
    int index=iconFocus_;
    if (index<0 || !OnPage(unsigned(index))) { SetIconFocus(int(first)); return true; }
    const unsigned at=unsigned(index)-first;
    const bool prevPage=(portrait ? key==XdosKeyLeft && at%C==0 : key==XdosKeyUp && at<C) && page_>0;
    const bool nextPage=(portrait ? key==XdosKeyRight && (at%C==C-1 || unsigned(index)+1==end)
                                  : key==XdosKeyDown && at/C==(end-first-1)/C)
                        && page_+1<PageCount();
    if (prevPage || nextPage) {
        SetPage(page_+(nextPage ? 1 : -1));
        SetIconFocus(int(PageFirst()));
        return true;
    }
    if (key==XdosKeyLeft && at%C>0) --index;
    else if (key==XdosKeyRight && at%C<C-1 && unsigned(index+1)<end) ++index;
    else if (key==XdosKeyUp && at>=C) index-=C;
    else if (key==XdosKeyDown && unsigned(index)+C<end) index+=C;
    else if (key==XdosKeyDown && at/C<(end-first-1)/C) index=int(end)-1;   // shorter last row
    SetIconFocus(index);
    return true;
}

void Desktop::BlendWhite(int x,int y,int w,int h)
{
    const int x0=Clamp(x,clipRender_ ? clipX0_ : 0,width_);
    const int y0=Clamp(y,clipRender_ ? clipY0_ : 0,height_);
    const int x1=Clamp(x+w,0,clipRender_ ? clipX1_ : width_);
    const int y1=Clamp(y+h,0,clipRender_ ? clipY1_ : height_);
    // Blend 25% white with the wallpaper or menu surface already rendered.
    for (int row=y0;row<y1;++row) {
        auto *base=static_cast<unsigned char *>(framebuffer_)+row*pitchBytes_;
        if (depth_==16) {
            auto *pixels=reinterpret_cast<uint16_t *>(base);
            for (int col=x0;col<x1;++col) {
                const unsigned p=pixels[col], r=p>>11, g=(p>>5)&63, b=p&31;
                pixels[col]=uint16_t(((3*r+31)/4)<<11 | ((3*g+63)/4)<<5 | ((3*b+31)/4));
            }
        } else {
            auto *pixels=reinterpret_cast<uint32_t *>(base);
            for (int col=x0;col<x1;++col) {
                const unsigned p=pixels[col], r=(p>>16)&255, g=(p>>8)&255, b=p&255;
                pixels[col]=(p&0xFF000000u) | ((3*r+255)/4)<<16 |
                    ((3*g+255)/4)<<8 | ((3*b+255)/4);
            }
        }
    }
}

Desktop::PowerRequest Desktop::TakePowerRequest()
{
    const auto request=powerRequest_;
    powerRequest_=PowerRequest::None;
    return request;
}

void Desktop::Mouse(MouseAction action,unsigned buttons,int x,int y)
{
    mouseX_=x;mouseY_=y;
    if(action==Up) {
        dragIndex_=-1;
        // 0124: a press that ends here is a swipe (turns the page) or a click (arrow / icon).
        if (pressActive_) {
            pressActive_=false;
            const int dx=x-pressX_, dy=y-pressY_;
            const int adx=dx<0 ? -dx : dx, ady=dy<0 ? -dy : dy;
            const int threshold=60*Scale1080()/1000;
            const bool swipe=Portrait() ? adx>threshold && adx>ady : ady>threshold && ady>adx;
            if (swipe) {
                const bool next=Portrait() ? dx<0 : dy<0;   // finger moves up / left: next page
                if (next && page_+1<PageCount()) SetPage(page_+1);
                else if (!next && page_>0) SetPage(page_-1);
            } else if (adx<=threshold && ady<=threshold) {
                PressClick(pressX_,pressY_);
            }
        }
        return;
    }
    if(action==Move) {
        if(dragIndex_>=0 && (buttons&1)) {
            Window &w=windows_[dragIndex_];
            int ox=w.x, oy=w.y;
            if(xdos_arm_drag_window(&w, x, y, dragDX_, dragDY_,
                                    width_-w.w, height_-w.h-41))
                DragDamage(ox,oy,w.x,w.y,w.w,w.h);
        }
        return;
    }
    if(action!=Down||!(buttons&1)) return;
    if (Contains(x,y,DockLeft()+8,height_-42,123,33)) {
        powerMenuOpen_=!powerMenuOpen_;
        powerFocus_=-1;
        RequestFullRepaint();
        return;
    }
    if (powerMenuOpen_) {
        const auto menu=GetPowerMenuLayout(width_,height_);
        if (Contains(x,y,PowerMenuLeft(),menu.top,menu.width,2*menu.row))
            powerRequest_=y<menu.top+menu.row ? PowerRequest::Restart : PowerRequest::ShutDown;
        powerMenuOpen_=false;
        RequestFullRepaint();
        return;
    }
    int i=HitWindow(x,y);
    if(i>=0) {
        Window &w=windows_[i];active_=i;RequestFullRepaint();
        if (Contains(x,y,w.x+w.w-36,w.y+5,29,25)) {w.open=false;active_=-1;for(int z=0;z<NWIN;z++)if(windows_[z].open)active_=z;return;}
        if (Contains(x,y,w.x,w.y,w.w,34)) {dragIndex_=i;dragDX_=x-w.x;dragDY_=y-w.y;return;}
        if(i==Files && Contains(x,y,w.x+w.w-100,w.y+46,86,27)) {
            QueueStorage(StorageList);return;
        }
        return;
    }
    // LVGL launch always uses the FAT32 .APP manifest and .XAPP native module.
    if(y>=height_-48 && Contains(x,y,width_-303,height_-42,110,33)) {
        appLaunchPending_=true;
        return;
    }
    // 0124: taskbar boxes of running windows focus that window.
    for (unsigned t=0;t<taskCount_;++t) {
        int tx,tw;
        if (TaskBox(t,tx,tw) && Contains(x,y,tx,height_-42,tw,33)) {
            taskFocusRequest_=taskSlots_[t];
            return;
        }
    }
    if (y>=height_-49) return;
    // Icons and page arrows act on release (a press may become a swipe). / 放開時才動作。
    if (tabKind_!=TabNone) ClearTabFocus();
    pressActive_=true;
    pressX_=x;
    pressY_=y;
}

bool Desktop::PressClick(int x,int y)
{
    for (int which=0;which<2;++which) {
        int ax,ay,aw,ah;
        if (PageArrow(which,ax,ay,aw,ah) && Contains(x,y,ax,ay,aw,ah)) {
            SetPage(page_+(which ? 1 : -1));
            return true;
        }
    }
    for (unsigned i=PageFirst(); i<PageEnd(); ++i) {
        int bx,by,side;
        IconBox(i,bx,by,side);
        if (Contains(x,y,bx,by,side,side)) {
            OpenDiscoveredApp(i);
            return true;
        }
    }
    return false;
}

void Desktop::SetPage(unsigned page)
{
    const unsigned count=PageCount();
    if (page>=count) page=count-1;
    if (page==page_) return;
    page_=page;
    iconFocus_=-1;
    RequestFullRepaint();
}

// Arrow boxes (generous, for fingers). Landscape: up arrow above the icons, down arrow above
// the taskbar, both centred on the icon grid. Portrait: left / right at the screen sides.
bool Desktop::PageArrow(int which,int &x,int &y,int &w,int &h) const
{
    if (which==0 ? page_==0 : page_+1>=PageCount()) return false;
    const int k=Scale1080();
    if (Portrait()) {
        const auto first=PlaceDiscoveredApp(width_,height_,0);
        const auto last=PlaceDiscoveredApp(width_,height_,XdosDesktopPerPage-1);
        w=56*k/1000; h=140*k/1000;
        y=(first.y+last.y+last.height)/2-h/2;
        x=which==0 ? 4 : width_-4-w;
        return true;
    }
    const auto first=PlaceDiscoveredApp(width_,height_,0);
    const auto last=PlaceDiscoveredApp(width_,height_,XdosDesktopColumns-1);
    const int cx=(first.x+last.x+last.width)/2;
    w=160*k/1000; h=50*k/1000;
    x=cx-w/2;
    if (which==0) y=65+4*k/1000;
    else {
        const auto bottom=PlaceDiscoveredApp(width_,height_,XdosDesktopPerPage-1);
        y=bottom.y+bottom.height+16*k/1000;
    }
    return true;
}

void Desktop::DrawArrow(int cx,int cy,int size,int dir,unsigned color)
{
    // Chevron-like solid triangle, `size` px wide. / 實心三角形箭頭。
    const int half=size/2;
    for (int i=0;i<=half/1;++i) {
        const int len=(half-i)*2;           // row length shrinks toward the tip
        if (len<=0) break;
        // 0124 (user 22:52 "透明白色箭頭"): translucent white; `color` is the alpha (0..255).
        const unsigned alpha=color;
        // The widest row is the base, the shortest the tip. / 最寬那列是底，最短的是尖端。
        if (dir==0) RoundBlend(cx-len/2,cy+half/2-i,len,1,0,0xFFFFFF,alpha);          // up: tip on top
        else if (dir==1) RoundBlend(cx-len/2,cy-half/2+i,len,1,0,0xFFFFFF,alpha);     // down
        else if (dir==2) RoundBlend(cx+half/2-i,cy-len/2,1,len,0,0xFFFFFF,alpha);     // left
        else RoundBlend(cx-half/2+i,cy-len/2,1,len,0,0xFFFFFF,alpha);                  // right
    }
}

void Desktop::DrawPager()
{
    const unsigned count=PageCount();
    if (count<2) return;
    const int k=Scale1080();
    char text[12]={char('0'+page_+1),'/',char('0'+count),0};
    const bool portrait=Portrait();
    for (int which=0;which<2;++which) {
        int x,y,w,h;
        if (!PageArrow(which,x,y,w,h)) continue;
        const bool focused=tabKind_==(which ? TabNextPage : TabPrevPage);
        // Keyboard focus: a faint rounded box behind the arrow. / 鍵盤焦點：淡色圓角框。
        if (focused) RoundBlend(x,y,w,h,(w<h ? w : h)/3,0xFFFFFF,60);
        const int size=portrait ? w*8/10 : 72*k/1000;
        const int dir=portrait ? (which ? 3 : 2) : (which ? 1 : 0);
        DrawArrow(x+w/2,portrait ? y+h/2-14*k/1000 : y+h/2,size,dir,focused ? 230 : 150);
        // Page number under the arrow. / 箭頭下方顯示頁數。
        const int tw=SansWidth(text,16);
        if (portrait) SansText(x+(w-tw)/2,y+h/2+size/2+2,text,WHITE,16);
        else SansText(x+(w-tw)/2,y+h+2,text,WHITE,16);
    }
}

bool Desktop::TaskBox(unsigned index,int &x,int &w) const
{
    if (index>=taskCount_) return false;
    x=DockAppButtonX();
    for (unsigned i=0;i<=index;++i) {
        unsigned n=strlen(taskNames_[i]);
        if (n>14) n=14;
        w=int(n)*8+20;
        if (i<index) x+=w+6;
    }
    return x+w<=DockLeft()+DockWidth()-12;
}

int Desktop::TaskStripEnd() const
{
    int end=DockAppButtonX(), x, w;
    for (unsigned t=0;t<taskCount_;++t) if (TaskBox(t,x,w)) end=x+w;
    return end;
}

void Desktop::SetTasks(unsigned count,const int *slots,const char (*names)[24])
{
    if (count>4) count=4;
    bool same=count==taskCount_;
    for (unsigned i=0;same && i<count;++i)
        same=slots[i]==taskSlots_[i] && !strcmp(names[i],taskNames_[i]);
    if (same) return;
    taskCount_=count;
    for (unsigned i=0;i<count;++i) {
        taskSlots_[i]=slots[i];
        strncpy(taskNames_[i],names[i],23);
        taskNames_[i][23]=0;
    }
    if (tabKind_==TabTask && tabIndex_>=int(count)) ClearTabFocus();
    MarkDamage(DockLeft(),height_-49,DockLeft()+DockWidth(),height_);
}

void Desktop::ClearTabFocus()
{
    if (tabKind_==TabNone) return;
    tabKind_=TabNone;
    SetIconFocus(-1);
    RequestFullRepaint();
}

// TAB order: XDOS button, running windows, previous / next page arrows (when shown), icons
// of this page, then back to XDOS. / TAB 順序：XDOS、執行中的視窗、換頁箭頭、本頁圖示。
void Desktop::TabNext()
{
    struct Item { TabKind kind; int index; };
    Item items[2+4+XdosDesktopPerPage];
    unsigned n=0;
    items[n++]={TabXdos,0};
    for (unsigned t=0;t<taskCount_;++t) items[n++]={TabTask,int(t)};
    int ax,ay,aw,ah;
    if (PageArrow(0,ax,ay,aw,ah)) items[n++]={TabPrevPage,0};
    if (PageArrow(1,ax,ay,aw,ah)) items[n++]={TabNextPage,0};
    for (unsigned i=PageFirst();i<PageEnd();++i) items[n++]={TabIcon,int(i)};
    unsigned at=0;
    if (tabKind_!=TabNone) {
        for (unsigned i=0;i<n;++i)
            if (items[i].kind==tabKind_ && (tabKind_==TabPrevPage || tabKind_==TabNextPage || items[i].index==tabIndex_)) {
                at=(i+1)%n;
                break;
            }
    }
    tabKind_=items[at].kind;
    tabIndex_=items[at].index;
    SetIconFocus(tabKind_==TabIcon ? tabIndex_ : -1);
    RequestFullRepaint();
}

void Desktop::TabActivate()
{
    switch (tabKind_) {
    case TabXdos:
        powerMenuOpen_=!powerMenuOpen_;
        powerFocus_=-1;
        break;
    case TabTask:
        if (tabIndex_<int(taskCount_)) taskFocusRequest_=taskSlots_[tabIndex_];
        tabKind_=TabNone;
        break;
    case TabPrevPage:
    case TabNextPage: {
        const bool next=tabKind_==TabNextPage;
        SetPage(page_+(next ? 1 : -1));
        int ax,ay,aw,ah;
        if (!PageArrow(next ? 1 : 0,ax,ay,aw,ah)) tabKind_=next ? TabPrevPage : TabNextPage;  // keep a usable arrow
        if (!PageArrow(tabKind_==TabNextPage ? 1 : 0,ax,ay,aw,ah)) tabKind_=TabXdos;
        break;
    }
    case TabIcon:
        if (OnPage(unsigned(tabIndex_))) OpenDiscoveredApp(unsigned(tabIndex_));
        break;
    default: break;
    }
    RequestFullRepaint();
}

void Desktop::RunLegacyTerminal(const char *text)
{
    cmdLen_=0;
    cmd_[0]=0;
    for (; *text; ++text) Key(*text);
    Key('\n');
}

void Desktop::Key(char ch)
{
    if (powerMenuOpen_) {
        if (ch=='r' || ch=='R') powerRequest_=PowerRequest::Restart;
        else if (ch=='s' || ch=='S') powerRequest_=PowerRequest::ShutDown;
        else if (ch!=27) return;
        powerMenuOpen_=false;
        RequestFullRepaint();
        return;
    }
#if !XDOS_USE_LVGL
    if(active_!=Terminal && active_!=Notepad && active_!=Browser)return;
#endif
    // In LVGL mode, the terminal is a dashboard pane, not a legacy Window.
    // Accept USB keyboard commands even when the ASM Terminal is not open.

    if(ch=='\b'||ch==127) {
        if(cmdLen_>0){cmdLen_--;cmd_[cmdLen_]=0;if(termLen_>0){terminal_[--termLen_]=0;}}
    } else if(ch=='\r'||ch=='\n') {
        Print("\n");cmd_[cmdLen_]=0;
        if(!strcmp(cmd_,"help")) Print("help about clear ver net browse <url> stop echo <text> lvgl lvgl builtin cpu\nSD: storage ls ls / cat <name> save load files\nUSB: usb status | usb ls | usb cat FILE | usb write FILE TEXT | usb eject | usb mount\n");
        else if(!strcmp(cmd_,"lvgl")) {appLaunchPending_=true; Print("Starting LVGL Widgets...\n");}
        else if(!strcmp(cmd_,"lvgl builtin")) {lvglRequested_=true; Print("Loading external LVGLDEMO.XAPP...\n");}
        else if(!strcmp(cmd_,"cpu")) {Print(cpuStatus_);Print("\n");}
        else if(!strcmp(cmd_,"clear")) {termLen_=0;terminal_[0]=0;}
        else if(!strcmp(cmd_,"about")||!strcmp(cmd_,"ver")) Print("XD OS ARM32 V0.6.2-RC3 / Circle / Pi 3B / USB MSC\n");
        else if(!strcmp(cmd_,"net")) {Print(netStatus_);Print("\n");}
        else if(!strcmp(cmd_,"stop")) {CancelBrowser();Print("Browser cancelled.\n");}
        else if(!strncmp(cmd_,"browse ",7)) {
            strncpy(browserURL_,cmd_+7,sizeof(browserURL_)-1);
            browserURL_[sizeof(browserURL_)-1]=0;
            workspacePending_=BrowserApp;
        }
        else if(!strcmp(cmd_,"storage")) {Print(storageStatus_);Print("\n");}
        else if(!strcmp(cmd_,"usb") || !strcmp(cmd_,"usb status")) {
            Print(usbStorageStatus_);Print("\n");
        }
        else if(!strcmp(cmd_,"usb ls") || !strcmp(cmd_,"usb dir")) QueueStorage(StorageUSBList);
        else if(!strncmp(cmd_,"usb cat ",8)) QueueStorage(StorageUSBCat,cmd_+8);
        else if(!strcmp(cmd_,"usb eject")) QueueStorage(StorageUSBEject);
        else if(!strcmp(cmd_,"usb mount")) QueueStorage(StorageUSBMount);
        else if(!strncmp(cmd_,"usb write ",10)) {
            char *filename=cmd_+10;
            char *space=strchr(filename,' ');
            if(!space || !space[1])Print("Usage: usb write FILE.TXT TEXT\n");
            else {
                *space=0;
                QueueStorage(StorageUSBWrite,filename,space+1);
            }
        }
        else if(!strcmp(cmd_,"ls") || !strcmp(cmd_,"dir")) QueueStorage(StorageList);
        else if(!strcmp(cmd_,"ls /") || !strcmp(cmd_,"dir /")) QueueStorage(StorageListRoot);
        else if(!strncmp(cmd_,"cat ",4)) QueueStorage(StorageCat,cmd_+4);
        else if(!strcmp(cmd_,"save")) QueueStorage(StorageSaveNote);
        else if(!strcmp(cmd_,"load")) QueueStorage(StorageLoadNote);
        else if(!strcmp(cmd_,"files")) Open(Files);
        else if(!strncmp(cmd_,"echo ",5)) {Print(cmd_+5);Print("\n");}
        else if(cmdLen_>0) Print("Unknown command. Type help.\n");
        cmdLen_=0;cmd_[0]=0;Prompt();
    } else if(ch>=32 && ch<=126 && cmdLen_<sizeof(cmd_)-1) {
        cmd_[cmdLen_++]=ch;cmd_[cmdLen_]=0;
        char s[2]={ch,0};Print(s);
    }
    RequestFullRepaint();
}

void Desktop::Fill(int x,int y,int w,int h,unsigned color)
{
    if (clipRender_) {
        const int right=Clamp(x+w,clipX0_,clipX1_);
        const int bottom=Clamp(y+h,clipY0_,clipY1_);
        x=Clamp(x,clipX0_,clipX1_);
        y=Clamp(y,clipY0_,clipY1_);
        w=right-x;
        h=bottom-y;
        if (w<=0 || h<=0) return;
    }
    // Addressing honors the real GPU pitch, including padding.
    xdos_arm_rect(framebuffer_, pitchBytes_, width_, height_,
                  x, y, w, h, color, depth_);
}
void Desktop::Frame(int x,int y,int w,int h,unsigned color)
{Fill(x,y,w,1,color);Fill(x,y+h-1,w,1,color);Fill(x,y,1,h,color);Fill(x+w-1,y,1,h,color);}

// 0075: horizontal inset of row `row` of a w x h rectangle with corner radius r.
static int RoundInset(int row,int h,int r)
{
    const int edge=row<r ? r-1-row : row>=h-r ? row-(h-r) : -1;    // rows into the corner
    if (edge<0) return 0;
    // inset = r - sqrt(r^2 - (edge+0.5)^2), integer
    const int d2=r*r*4-(2*edge+1)*(2*edge+1);                       // (2r)^2-(2e+1)^2
    int q=0;
    while ((q+1)*(q+1)<=d2) ++q;
    return r-(q+1)/2;
}

// 0075: rounded rectangle filled one row at a time; rows outside [rowFrom,rowTo) skipped.
void Desktop::RoundFill(int x,int y,int w,int h,int r,unsigned color,int rowFrom,int rowTo)
{
    if (rowTo<0 || rowTo>h) rowTo=h;
    if (r*2>w) r=w/2;
    if (r*2>h) r=h/2;
    for (int row=rowFrom<0 ? 0 : rowFrom; row<rowTo; ++row) {
        const int inset=RoundInset(row,h,r);
        Fill(x+inset,y+row,w-2*inset,1,color);
    }
}

// 0076: rounded rectangle blended over what is already drawn (alpha/255 of color).
void Desktop::RoundBlend(int x,int y,int w,int h,int r,unsigned color,unsigned alpha)
{
    if (r*2>w) r=w/2;
    if (r*2>h) r=h/2;
    const unsigned cr=(color>>16)&255, cg=(color>>8)&255, cb=color&255, ia=255-alpha;
    const int cx0=clipRender_ ? clipX0_ : 0, cy0=clipRender_ ? clipY0_ : 0;
    const int cx1=clipRender_ ? clipX1_ : width_, cy1=clipRender_ ? clipY1_ : height_;
    for (int row=0;row<h;++row) {
        const int py=y+row;
        if (py<cy0 || py>=cy1 || py<0 || py>=height_) continue;
        const int inset=RoundInset(row,h,r);
        const int x0=Clamp(x+inset,cx0<0?0:cx0,width_), x1=Clamp(x+w-inset,0,cx1>width_?width_:cx1);
        auto *base=static_cast<unsigned char *>(framebuffer_)+py*pitchBytes_;
        for (int px=x0;px<x1;++px) {
            if (depth_==16) {
                auto *q=reinterpret_cast<uint16_t *>(base)+px;
                const unsigned r5=(*q>>11)<<3, g6=((*q>>5)&63)<<2, b5=(*q&31)<<3;
                const unsigned nr=(cr*alpha+r5*ia)/255, ng=(cg*alpha+g6*ia)/255, nb=(cb*alpha+b5*ia)/255;
                *q=uint16_t((nr>>3)<<11 | (ng>>2)<<5 | (nb>>3));
            } else {
                auto *q=reinterpret_cast<uint32_t *>(base)+px;
                const unsigned pr=(*q>>16)&255, pg=(*q>>8)&255, pb=*q&255;
                *q=(*q&0xFF000000u) | ((cr*alpha+pr*ia)/255)<<16 | ((cg*alpha+pg*ia)/255)<<8 | ((cb*alpha+pb*ia)/255);
            }
        }
    }
}

static unsigned Mix(unsigned a,unsigned b,unsigned t)   // t/255 of b over a
{
    const unsigned ar=(a>>16)&255, ag=(a>>8)&255, ab=a&255, br=(b>>16)&255, bg=(b>>8)&255, bb=b&255;
    return ((ar*(255-t)+br*t)/255)<<16 | ((ag*(255-t)+bg*t)/255)<<8 | (ab*(255-t)+bb*t)/255;
}

// 0076 (user 2026-11-24: "分析這個 ICON 的上半外框高亮、下半外框變暗的方式，轉成可以程式產生"):
// rules measured on the user's sample icon (blue globe, ~170 px tile):
//   corner radius ~20 % of the side
//   top rim    ~7 % of the height: base + 55 % white (first row + 70 %)
//   bottom rim ~6 % of the height: base + 55 % black
//   sides      1 px (2 px from 64 px): base + 30 % black, following the corners
//   body       vertical gradient: +22 % white at the top, base in the middle, +22 % black
//              at the bottom (sample: 97,163,240 -> 56,127,219 -> 29,105,202)
//   shadow     the tile shape, 2 px lower, black at 35 % under the tile
// 依使用者範例圖示量測：上緣 7% 高亮帶、下緣 6% 暗帶、兩側細暗邊、本體上亮下暗漸層、下方淡陰影。
void Desktop::DrawIconTile(int x,int y,int s,unsigned base)
{
    const int r=s/5;
    const int top=s*7/100>2 ? s*7/100 : 2;
    const int bottom=s*6/100>2 ? s*6/100 : 2;
    const int side=s>=64 ? 2 : 1;
    const int drop=s>=40 ? 2 : 1;
    RoundBlend(x,y+drop,s,s,r,0x000000,90);                          // soft shadow below
    RoundFill(x,y,s,s,r,Mix(base,0xFFFFFF,180),0,1);                 // brightest top row
    RoundFill(x,y,s,s,r,Mix(base,0xFFFFFF,140),1,top);               // top rim
    RoundFill(x,y,s,s,r,Mix(base,0x000000,77),top,s-bottom);         // side edges
    RoundFill(x,y,s,s,r,Mix(base,0x000000,140),s-bottom,s);          // bottom rim
    // Body: follows the outer outline (inset + side edge) so no notches appear under the top
    // rim; the first two rows blend from the rim into the body like the sample (soft edge).
    // 本體沿外框內縮，上緣兩列由亮帶漸變到本體（範例的柔和過渡）。
    const unsigned rim=Mix(base,0xFFFFFF,140);
    const int bh=s-top-bottom;
    for (int k=0;k<bh;++k) {
        const int row=top+k;
        const int t=bh>1 ? k*510/(bh-1) : 255;                       // 0..510 down the body
        unsigned c=t<255 ? Mix(base,0xFFFFFF,unsigned((255-t)*56/255))
                         : Mix(base,0x000000,unsigned((t-255)*56/255));
        if (k==0) c=Mix(rim,c,128);
        else if (k==1) c=Mix(rim,c,200);
        const int inset=RoundInset(row,s,r)+side;
        Fill(x+inset,y+row,s-2*inset,1,c);
    }
}

// 0075 (user 2026-11-24, the "USB / NETWORK" sample, original colors kept): header bar,
// one item per row with aligned ": ", a divider, then CPU0-3. Screens below 900 rows use a
// compact form (no IP row, two CPUs per row) so the panel stays above the first icon row.
// 右上狀態框改成標題列＋「項目 : 值」逐行對齊＋分隔線＋CPU0–3，保留原本顏色。
// 0078 style B: glass status card at the top right (user's mockup "系統狀態"):
// title, Keyboard / Mouse / Ethernet or Wi-Fi / IP / Storage rows, a divider, CPU0-3 bars.
// Original colors: labels CYAN, good values ACCENT, problems RED, bars ACCENT.
// 半透明狀態卡：項目列＋分隔線＋CPU 長條，沿用原本顏色。
int Desktop::StatusPanelW() const
{
    if (Portrait()) return width_-2*(48*Scale1080()/1000);
    return 400*Scale1080()/1000<300 ? 300 : 400*Scale1080()/1000;
}
int Desktop::StatusPanelX() const
{
    return Portrait() ? 48*Scale1080()/1000 : width_-48*Scale1080()/1000-StatusPanelW();
}
int Desktop::StatusPanelHeight() const
{
    return Portrait() ? XdosPortraitCardH : 22+26+12+5*24+12+1+12+4*24+18;
}

void Desktop::DrawStatusPanel()
{
    const int x=StatusPanelX(), y=StatusTop(), w=StatusPanelW(), h=StatusPanelHeight();
    RoundBlend(x,y,w,h,18,ACCENT,140);                  // 1 px teal border...
    RoundBlend(x+1,y+1,w-2,h-2,17,0x10263A,225);        // ...and the tinted glass inside
    const int pad=Portrait() ? 28 : 24, lx=x+pad;
    // Portrait (方案 A): items in the left half, CPU bars in the right half, divider between.
    const int mid=x+w/2;
    const int rx=Portrait() ? mid-24 : x+w-pad;
    const int step=Portrait() ? 34 : 24;
    SansText(lx,y+20,xdos_tr("STATUS.TITLE","System Status"),WHITE,20);
    int row=y+22+26+12;
    auto item=[&](const char *label,const char *value,unsigned color) {
        SansText(lx,row,label,CYAN,16);
        SansText(rx-SansWidth(value,16),row,value,color,16);
        row+=step;
    };
    item("Keyboard",keyboard_?"ON":"OFF",keyboard_?ACCENT:RED);
    item("Mouse",mouse_?"ON":"OFF",mouse_?ACCENT:RED);
    // netStatus_: "ETH 1.2.3.4" / "WIFI 1.2.3.4" when up, "ETH: ...", "WIFI: ...", "NET: ..." otherwise.
    const bool wifi=!strncmp(netStatus_,"WIFI",4);
    const bool eth=!strncmp(netStatus_,"ETH",3);
    char link[24];
    if (netRunning_) {
        strcpy(link,"UP");
        if (eth && linkSpeed_[0]) { strcat(link," / "); strcat(link,linkSpeed_); }
    } else strcpy(link, !strncmp(netStatus_,"NET: OFF",8) ? "OFF" : "WAIT");
    item(wifi ? "Wi-Fi" : eth ? "Ethernet" : "Network",link,netRunning_?ACCENT:RED);
    const char *ip=strchr(netStatus_,' ');
    item("IP",netRunning_ && ip ? ip+1 : "---",netRunning_?ACCENT:DIM);
    item("Storage",storageReady_?"READY":"---",storageReady_?ACCENT:RED);
    int cx=lx, cw=w-2*pad;
    if (Portrait()) {
        Fill(mid,y+66,1,h-66-22,Mix(ACCENT,0x10263A,150));            // vertical divider
        row=y+22+26+12+6;
        cx=mid+24; cw=x+w-pad-cx;
    } else {
        row+=12;
        Fill(lx,row-12+6,w-2*pad,1,Mix(ACCENT,0x10263A,150));        // divider
        row+=1;
    }
    for (unsigned core=0;core<4;++core) {
        char label[6]={'C','P','U',char('0'+core),0};
        const unsigned v=cpuLoad_[core];
        char value[6];
        if (v>100) strcpy(value,"--%");
        else { char *p=value; if (v>=100) *p++='1'; if (v>=10) *p++=char('0'+(v/10)%10); *p++=char('0'+v%10); *p++='%'; *p=0; }
        SansText(cx,row,label,CYAN,16);
        const int bx=cx+60, bw=cw-60-52, by=row+5;
        RoundFill(bx,by,bw,10,5,0x102A3A);
        const int fw=v>100 ? 0 : int(v)*bw/100;
        if (fw>0) RoundFill(bx,by,fw<10 ? 10 : fw,10,5,ACCENT);
        SansText(cx+cw-SansWidth(value,16),row,value,WHITE,16);
        row+=Portrait() ? 40 : 24;
    }
}

// 0078: text in an LVGL font, TC font when its file is on the card, else built-in Montserrat.
int Desktop::SansWidth(const char *s,int size) const
{
    const lv_font_t *f=xdos_lv_font_tc(size);
    int width=0;
    while (*s) {
        const unsigned cp=NextCodepoint(s);
        lv_font_glyph_dsc_t g;
        width+=f && lv_font_get_glyph_dsc(f,&g,cp,0) ? g.adv_w : size/2;
    }
    return width;
}

int Desktop::SansText(int x,int y,const char *s,unsigned color,int size)
{
    const lv_font_t *f=xdos_lv_font_tc(size);
    const int x0=x;
    while (*s) x+=FontGlyph(x,y,NextCodepoint(s),color,1,f);
    return x-x0;
}

int Desktop::TextWidth(const char *s) const
{
    const lv_font_t *f=xdos_lang_font();
    int width=0;
    while (*s) {
        const unsigned cp=NextCodepoint(s);
        if (cp<0x80 || !f) { width+=8; continue; }
        lv_font_glyph_dsc_t g;
        width+=lv_font_get_glyph_dsc(f,&g,cp,0) ? g.adv_w : 8;
    }
    return width;
}

int Desktop::FontGlyph(int x,int y,unsigned cp,unsigned color,int scale,const lv_font_t *font)
{
    const lv_font_t *f=font ? font : xdos_lang_font();
    lv_font_glyph_dsc_t g;
    if (!f || !lv_font_get_glyph_dsc(f,&g,cp,0)) {
        const char q[2]={'?',0};
        if (scale==1) Text(x,y,q,color); else ScaledText(x,y,q,scale,color);
        return 8*scale;
    }
    if (!glyphBuffer) glyphBuffer=lv_draw_buf_create(64,64,LV_COLOR_FORMAT_A8,LV_STRIDE_AUTO);
    if (!glyphBuffer || g.box_w>64 || g.box_h>64) return g.adv_w*scale;
    g.req_raw_bitmap=0;
    // LVGL 9.4 bitmap fonts decode into the draw buffer as A8 and return the buffer.
    if (!lv_font_get_glyph_bitmap(&g,glyphBuffer)) return g.adv_w*scale;
    const auto *bitmap=static_cast<const uint8_t *>(glyphBuffer->data);
    const unsigned stride=lv_draw_buf_width_to_stride(g.box_w,LV_COLOR_FORMAT_A8);
    // Baseline at row 12 of the 16-row ASCII cell, like Circle's 8x16 font.
    const int top=y+scale*(12-(g.box_h+g.ofs_y));
    const int left=x+scale*g.ofs_x;
    const unsigned cr=(color>>16)&255, cg=(color>>8)&255, cb=color&255;
    const int cx0=clipRender_ ? clipX0_ : 0, cy0=clipRender_ ? clipY0_ : 0;
    const int cx1=clipRender_ ? clipX1_ : width_, cy1=clipRender_ ? clipY1_ : height_;
    for (int row=0;row<g.box_h*scale;++row) {
        const int py=top+row;
        if (py<cy0 || py>=cy1 || py<0 || py>=height_) continue;
        const uint8_t *src=bitmap+(row/scale)*stride;
        auto *base=static_cast<unsigned char *>(framebuffer_)+py*pitchBytes_;
        for (int col=0;col<g.box_w*scale;++col) {
            const int px=left+col;
            if (px<cx0 || px>=cx1 || px<0 || px>=width_) continue;
            const unsigned a=src[col/scale];
            if (a<16) continue;
            if (depth_==16) {
                auto *p=reinterpret_cast<uint16_t *>(base)+px;
                const unsigned r=(*p>>11)<<3, gg=((*p>>5)&63)<<2, b=(*p&31)<<3;
                const unsigned nr=(cr*a+r*(255-a))/255, ng=(cg*a+gg*(255-a))/255, nb=(cb*a+b*(255-a))/255;
                *p=uint16_t((nr>>3)<<11 | (ng>>2)<<5 | (nb>>3));
            } else {
                auto *p=reinterpret_cast<uint32_t *>(base)+px;
                const unsigned r=(*p>>16)&255, gg=(*p>>8)&255, b=*p&255;
                *p=(*p&0xFF000000u) | ((cr*a+r*(255-a))/255)<<16 | ((cg*a+gg*(255-a))/255)<<8 | ((cb*a+b*(255-a))/255);
            }
        }
    }
    return g.adv_w*scale;
}

void Desktop::UnicodeText(int x,int y,const char *s,unsigned color,int scale)
{
    while (*s) {
        const unsigned cp=NextCodepoint(s);
        if (cp<0x80) {
            const char one[2]={char(cp),0};
            if (scale==1) Text(x,y,one,color); else ScaledText(x,y,one,scale,color);
            x+=8*scale;
        } else {
            x+=FontGlyph(x,y,cp,color,scale);
        }
    }
}

void Desktop::Text(int x,int y,const char *s,unsigned color)
{
    if (HasUnicode(s)) { UnicodeText(x,y,s,color,1); return; }
    // Source font is still decoded by Circle's known-good Font8x16 helper.
    // Glyph rasterization / clipping / pixel writes run in ARM assembly.
    if (clipRender_ && (y+16<=clipY0_ || y>=clipY1_)) return;
    while(*s) {
        if (clipRender_ && x>=clipX1_) break;
        unsigned char c=(unsigned char)*s++;
        if (clipRender_ && x+8<=clipX0_) {
            x+=8;
            continue;
        }
        if(c<32||c>126)c='?';
        unsigned short rows[16];
        for(unsigned yy=0;yy<16;yy++) {
            CCharGenerator::TPixelLine line=font.GetPixelLine((char)c,yy);
            unsigned short mask=0;
            if (!clipRender_ || (y+(int)yy>=clipY0_ && y+(int)yy<clipY1_)) {
                for(unsigned xx=0;xx<8;xx++)
                    if ((!clipRender_ || (x+(int)xx>=clipX0_ && x+(int)xx<clipX1_)) &&
                        font.GetPixel(xx,line)) mask|=(unsigned short)(1u<<(7-xx));
            }
            rows[yy]=mask;
        }
        xdos_arm_glyph(framebuffer_,pitchBytes_,width_,height_,
                       x,y,rows,color,depth_);
        x+=8;
    }
}
void Desktop::TextLines(int x,int y,int right,int bottom,const char *s,unsigned color,int maxCols)
{
    const int left=x;
    int count=0;
    if(maxCols<=0)maxCols=(right-left)/8;
    for(;*s && y+16<=bottom;s++) {
        if(*s=='\r')continue;
        if(*s=='\n'||count>=maxCols){x=left;y+=17;count=0;if(*s=='\n')continue;}
        if(y+16>bottom)break;
        char one[2]={*s,0};Text(x,y,one,color);x+=8;count++;
    }
}
void Desktop::PixelText(int x,int y,const char *label,unsigned color)
{
    if (HasUnicode(label)) { UnicodeText(x,y,label,color,width_>=1280 && height_>=900 ? 2 : 1); return; }
    if (width_<1280 || height_<900) {
        Text(x,y,label,color);
        return;
    }
    if (clipRender_ && (y+32<=clipY0_ || y>=clipY1_)) return;
    for (;*label;++label,x+=16) {
        if (clipRender_ && x>=clipX1_) break;
        if (clipRender_ && x+16<=clipX0_) continue;
        for (unsigned row=0;row<16;++row) {
            const auto bits=font.GetPixelLine(*label,row);
            for (unsigned column=0;column<8;++column)
                if (font.GetPixel(column,bits)) Fill(x+column*2,y+row*2,2,2,color);
        }
    }
}

void Desktop::ScanDesktopApps()
{
    discoveredPending_ = -1;
    iconFocus_ = -1;
    discoveredCount_ = XdosReadDesktopApps(discoveredApps_);
    if (page_>=PageCount()) page_=PageCount()-1;
    RequestFullRepaint();
}

const XdosDesktopApp *Desktop::TakeDiscoveredApp()
{
    const int index = discoveredPending_;
    discoveredPending_ = -1;
    return index >= 0 ? &discoveredApps_[index] : nullptr;
}

void Desktop::OpenDiscoveredApp(unsigned index)
{
    if (discoveredApps_[index].incompatible) {     // 0081: refuse instead of a load error later
        char message[96]="Cannot open: ";
        strncat(message,discoveredApps_[index].why,sizeof message-strlen(message)-1);
        ReportAppResult(message);
        return;
    }
    switch (discoveredApps_[index].kind) {
    case XdosAppKind::Terminal: Open(Terminal); break;
    case XdosAppKind::Notepad: Open(Notepad); break;
    case XdosAppKind::Calculator: Open(Calculator); break;
    case XdosAppKind::Paint: Open(Paint); break;
    case XdosAppKind::Files: Open(Files); break;
    case XdosAppKind::Browser: Open(Browser); break;
    case XdosAppKind::Widgets: appLaunchPending_=true; break;
    case XdosAppKind::Benchmark: officialBenchPending_=true; break;
    case XdosAppKind::Player: workspacePending_=PlayerApp; break;
    case XdosAppKind::Music: workspacePending_=MusicApp; break;
    default: discoveredPending_=index; break;
    }
}

extern bool xdosBootIconsDrawn;
void Desktop::DrawIcons()
{
    if (discoveredCount_) xdosBootIconsDrawn = true;
    if (page_>=PageCount()) page_=PageCount()-1;
    for (unsigned i=PageFirst(); i<PageEnd(); ++i) {
        const auto slot=PlaceDiscoveredApp(width_,height_,i);
        const auto &app=discoveredApps_[i];
        const char glyph[]={DesktopAppInitial(app.name),0};
        const int centerX=slot.x+slot.width/2;
        const int iconX=centerX-slot.icon/2;
        if (int(i)==iconFocus_ && !powerMenuOpen_) {      // hover / keyboard focus
            int bx,by,side;
            IconBox(i,bx,by,side);
            RoundBlend(bx,by,side,side,side/6,0xFFFFFF,52);   // 0078: rounded like the tiles / 圓角反白框
        }
        // 0076/0078: rounded 3D tile (rules from the user's sample), ~25 % brighter colors.
        // 0081: an XAPP this kernel cannot load is drawn grey (boot check).
        DrawIconTile(iconX,slot.y,slot.icon,app.incompatible ? 0x5D6673u : Mix(DesktopAppColor(glyph[0]),0xFFFFFF,64));
        const int gs=slot.icon>=72 ? 3 : slot.icon>=48 ? 2 : 1;          // letter scale
        ScaledText(centerX-4*gs,slot.y+(slot.icon-16*gs)/2,glyph,gs,WHITE);
        char key[48]="APP.";
        strncat(key,app.name,sizeof key-5);
        const char *label=xdos_tr(key,app.name);   // SD:/XDOS/LANG/<LANG>.TXT: APP.<name>=...
        const int size=slot.height-slot.icon-slot.gap>=26 ? 20 : 16;
        const int pitch=PlaceDiscoveredApp(width_,height_,1).x-PlaceDiscoveredApp(width_,height_,0).x;
        const int w=SansWidth(label,size);
        if (w<=pitch-6) SansText(centerX-w/2,slot.y+slot.icon+slot.gap,label,app.incompatible ? 0x8A95A5u : WHITE,size);
    }
    DrawPager();
}

void Desktop::DrawTaskbar()
{
    if (kiosk_) { Fill(0,height_-49,width_,49,0); return; }
    // 0078 style B: wallpaper under the bottom strip, then a floating rounded glass dock.
    for (int y=(height_-49)&~7;y<height_;y+=8)
        for (int x=0;x<width_;x+=8) {
            const int y0=y<height_-49 ? height_-49 : y;
            Fill(x,y0,8,y+8-y0,XdosWallpaper(x,y,height_));
        }
    const int dx=DockLeft(), dw=DockWidth();
    RoundBlend(dx,height_-47,dw,42,12,ACCENT,120);
    RoundBlend(dx+1,height_-46,dw-2,40,11,0x0A1727,215);
    RoundFill(dx+8,height_-42,123,33,8,tabKind_==TabXdos ? WHITE : ACCENT);
    Text(dx+8+(123-32)/2,height_-33,"XDOS",NAV);
    // 0124: one box per running XAPP window (click / TAB + SPACE focuses it).
    for (unsigned t=0;t<taskCount_;++t) {
        int tx,tw;
        if (!TaskBox(t,tx,tw)) break;
        const bool focused=tabKind_==TabTask && tabIndex_==int(t);
        RoundFill(tx,height_-42,tw,33,8,focused ? WHITE : 0x1F4D6E);
        char shown[16];
        strncpy(shown,taskNames_[t],14);
        shown[14]=0;
        Text(tx+10,height_-33,shown,focused ? NAV : WHITE);
    }
    // What runs on each CPU, so background apps (no window) are visible too.
    // Right of the LVGL app-task button (x 146..356). Hidden while no XAPP runs.
    bool anyApp=false;
    for (unsigned core=0;core<4;++core) anyApp|=coreApps_[core][0]!=0;
    if (anyApp) {
        int x=CoreStripX();
        if (taskCount_ && TaskStripEnd()+20>x) x=TaskStripEnd()+20;
        const int limit=DockLeft()+DockWidth()-12;
        for (unsigned core=0;core<4 && x<limit;++core) {
            char label[8]={'C','P','U',char('0'+core),0};
            Text(x,height_-33,label,CYAN);
            x+=5*8;
            const char *name=coreApps_[core][0] ? coreApps_[core] : core ? "draw" : "desktop";
            char shown[40];
            const int room=(limit-x)/8;
            const unsigned max=room<0 ? 0 : unsigned(room)<sizeof shown-1 ? unsigned(room) : sizeof shown-1;
            strncpy(shown,name,max);
            shown[max]=0;
            Text(x,height_-33,shown,coreApps_[core][0] ? WHITE : 0x7F9AAE);
            x+=int(strlen(shown))*8+20;
        }
    }
    if (powerMenuOpen_) {
        const auto menu=GetPowerMenuLayout(width_,height_);
        const int labelX=PowerMenuLeft()+12;
        const int labelY=menu.top+(menu.row-menu.text)/2-2;
        Fill(PowerMenuLeft(),menu.top,menu.width,2*menu.row,BG2);
        if (powerFocus_>=0)
            BlendWhite(PowerMenuLeft(),menu.top+powerFocus_*menu.row,menu.width,menu.row);
        Frame(PowerMenuLeft(),menu.top,menu.width,2*menu.row,ACCENT);
        Fill(PowerMenuLeft()+1,menu.top+menu.row,menu.width-2,1,0x42637A);
        const char *restart=xdos_tr("MENU.RESTART","Restart");
        const char *shutdown=xdos_tr("MENU.SHUTDOWN","Shutdown");
        SansText(labelX,labelY,restart,WHITE,menu.text);
        SansText(labelX,labelY+menu.row,shutdown,WHITE,menu.text);
    }
    if (shutdownNotice_) {
        const int scale=GetPowerMenuLayout(width_,height_).scale;
        const int w=224*scale, h=70*scale;
        const int x=(width_-w)/2, y=(height_-h)/2;
        Fill(x+4,y+5,w,h,0x071522);
        Fill(x,y,w,h,BG2);
        Frame(x,y,w,h,ACCENT);
        Fill(x+1,y+28*scale,w-2,1,ACCENT);
        DrawPowerText(x+8*scale,y+6*scale,xdos_tr("SHUTDOWN.TITLE","XDOS Shut Down"),scale);
        DrawPowerText(x+8*scale,y+42*scale,xdos_tr("SHUTDOWN.SAFE","Safe to disconnect power."),scale);
    }
}
void Desktop::DrawDesktop()
{
    if (kiosk_) { Fill(0,0,width_,height_-49,0); return; }
    // 0078 style B: grain-gradient wallpaper over the whole screen (the dock floats on it),
    // only the 8x8 cells inside the damage rectangle.
    const int left=clipRender_ ? Clamp(clipX0_,0,width_) : 0;
    const int top=clipRender_ ? Clamp(clipY0_,65,height_) : 65;
    const int right=clipRender_ ? Clamp(clipX1_,0,width_) : width_;
    const int bottom=clipRender_ ? Clamp(clipY1_,65,height_) : height_;
    for (int y=top&~7;y<bottom;y+=8) {
        for (int x=left&~7;x<right && left<right;x+=8) {
            const int y0=y<65 ? 65 : y;
            Fill(x,y0,8,y+8-y0,XdosWallpaper(x,y,height_));
        }
    }

    // XDOS logo as a watermark at the lower right. 0095 (user 2026-11-25): 1.5x larger and
    // brighter (41 % light teal, was 22 %). / 0095：浮水印放大 1.5 倍並調亮。
    const int k=Scale1080();
    const int cell=Clamp(24*k/1000,9,27);
    const int logoX=width_-80*k/1000-23*cell;
    const int logoY=height_-49-110*k/1000-7*cell;
    static const unsigned logoTintByRow[7] = {
        0xA0FFEF, 0x90F9E9, 0x80F3E4, 0x70ECDE, 0x63E1D3, 0x56D6C8, 0x49CBBD,
    };
    static const unsigned logoAlphaByRow[7] = {155, 145, 135, 125, 115, 105, 105};
    if (right>logoX && left<logoX+23*cell && bottom>logoY && top<logoY+8*cell) {
        for (unsigned letter=0;letter<4;++letter)
            for (unsigned row=0;row<7;++row)
                for (unsigned column=0;column<5;++column)
                    if (PixelBbs::Logo[letter][row] & (16u>>column))
                        RoundBlend(logoX+int(letter*6+column)*cell,logoY+int(row)*cell,cell-1,cell-1,0,logoTintByRow[row],logoAlphaByRow[row]);
    }

    // Slim top bar: dark, thin teal line, proportional text. / 細標題列。
    Fill(0,0,width_,64,0x0A1727);
    Fill(0,64,width_,1,ACCENT);
    // Big logo also in portrait 1080x1920 (PixelText only doubles at >=1280x900).
    const bool bigLogo=(width_>=1280 && height_>=900) || (Portrait() && width_>=1000);
    ScaledText(23,bigLogo ? 16 : 24,"XD OS",bigLogo ? 2 : 1,WHITE);
    const int sub=bigLogo ? 23+5*16+24 : 23+5*8+16;
    SansText(sub,22,"ARM32 / V0.6.2-RC3 / LVGL / FAT32",CYAN,16);
    const char *board="Raspberry Pi 3B / Circle";
    SansText(width_-32-SansWidth(board,16),22,board,WHITE,16);
    DrawIcons();
    DrawStatusPanel();
}
void Desktop::DrawTerminal(int i)
{
    Window &w=windows_[i];
    Fill(w.x+10,w.y+42,w.w-20,w.h-55,0x102232);
    int maxRows=(w.h-70)/17;
    const char *begin=terminal_;
    int lines=0;
    for(const char *p=terminal_;*p;p++)if(*p=='\n')lines++;
    int skip=lines-(maxRows-1);
    while(skip>0&&*begin){if(*begin++=='\n')skip--;}
    TextLines(w.x+21,w.y+53,w.x+w.w-15,w.y+w.h-16,begin,0x8AF2C3,(w.w-50)/8);
}

void Desktop::DrawPlaceholder(int i)
{
    Window &w=windows_[i];
    const char *msg = i==Files?"FAT32 Files integrated":"Network and browser are not integrated yet";
    Text(w.x+23,w.y+63,msg,INK);
    Text(w.x+23,w.y+98,"Future XD OS ARM32 milestone",DIM);
}
void Desktop::DrawWindow(int i)
{
    Window &w=windows_[i];
    Fill(w.x+5,w.y+7,w.w,w.h,0x071522);
    Fill(w.x,w.y,w.w,w.h,SURFACE);
    Frame(w.x,w.y,w.w,w.h,FRAME);
    Fill(w.x,w.y,w.w,35,i==active_?BAR:0x52687C);
    Fill(w.x,w.y,w.w,2,i==active_?ACCENT:0x89B2BE);
    char titleKey[24]="APP.";
    strncat(titleKey,names[i],sizeof titleKey-5);
    Text(w.x+14,w.y+11,xdos_tr(titleKey,names[i]),WHITE);
    Fill(w.x+w.w-36,w.y+5,29,25,RED);
    Text(w.x+w.w-25,w.y+10,"X",WHITE);
    switch(i){case Terminal:DrawTerminal(i);break;
    
        default:DrawPlaceholder(i);}
}
void Desktop::Render(void *fb,unsigned pitchBytes,unsigned depthBits)
{
    if(!fb || (depthBits!=16 && depthBits!=32) || pitchBytes==0)return;
    depth_=depthBits;
    framebuffer_=fb;
    pitchBytes_=pitchBytes;
    DrawDesktop();
    for(int i=0;i<NWIN;i++)if(i!=active_&&windows_[i].open)DrawWindow(i);
    if(active_>=0&&windows_[active_].open)DrawWindow(active_);
    DrawTaskbar();
    dirty_=false;
}

void Desktop::RenderDamage(void *fb,unsigned pitch,unsigned depth,int x,int y,int w,int h)
{
    clipX0_=Clamp(x,0,width_);
    clipY0_=Clamp(y,0,height_);
    clipX1_=Clamp(x+w,0,width_);
    clipY1_=Clamp(y+h,0,height_);
    if (clipX0_>=clipX1_ || clipY0_>=clipY1_) return;
    // Always clip: with C15-10 the target is an LVGL partial draw buffer, and fb is the
    // (virtual) address of desktop (0,0) in it; nothing outside the clip may be touched.
    clipRender_=true;
    Render(fb,pitch,depth);
    clipRender_=false;
}

// Optional LVGL mode; switching does not reset existing app state.
bool Desktop::TakeLVGLRequest()
{
    bool result=lvglRequested_;
    lvglRequested_=false;
    return result;
}
void Desktop::RequestFullRepaint() { dirty_=true;damagePartial_=false;damageCount_=0; }
void Desktop::SetNoteFromUI(const char *text)
{
    if(!text)return;
    strncpy(note_,text,sizeof(note_)-1);
    note_[sizeof(note_)-1]=0;
    noteLen_=(unsigned)strlen(note_);
    ++noteRevision_;
    RequestFullRepaint();
}
void Desktop::SetCPUStatus(const char *status)
{
    if(!status)return;
    if(strcmp(cpuStatus_,status)) {
        strncpy(cpuStatus_,status,sizeof(cpuStatus_)-1);
        cpuStatus_[sizeof(cpuStatus_)-1]=0;
        RequestFullRepaint();
    }
}

void Desktop::RequestLVGL() { lvglRequested_=true; }
bool Desktop::TakeAppLaunchRequest()
{
    const bool pending=appLaunchPending_;
    appLaunchPending_=false;
    return pending;
}
void Desktop::ReportAppResult(const char *message)
{
    Print(message ? message : "XAPP: unknown error");
    Print("\n");
    RequestFullRepaint();
}

bool Desktop::TakeOfficialBenchmarkLaunchRequest() {
    const bool pending = officialBenchPending_;
    officialBenchPending_ = false;
    return pending;
}


extern "C" int xdos_desktop_launch(const char *name)
{
    return g_desktop && g_desktop->OpenAppByName(name) ? 1 : 0;
}
bool Desktop::OpenAppByName(const char *name)
{

    for (unsigned i=0;i<discoveredCount_;++i) {
        if (strcasecmp(discoveredApps_[i].name,name)) continue;
        OpenDiscoveredApp(i);
        return true;
    }
    return false;
}

bool Desktop::OpenCatalogModule(const char *path)
{
    for (unsigned i=0;i<discoveredCount_;++i) {
        if (strcasecmp(discoveredApps_[i].path,path)) continue;
        OpenDiscoveredApp(i);
        return true;
    }
    return false;
}
