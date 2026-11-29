#include <circle/synchronize.h>   // 0091: splash writes go through the cache
#include "pixel_bbs.h"
#include "boot_splash.h"
#include "xdos_wallpaper.h"

// Boot steps on the splash; the progress bar is step_ / BootSteps (0 % ... 100 %).
static const unsigned BootSteps=7;   // 0081: 07 SYSTEM CHECK
#include <string.h>

namespace {
    const u32 BG      = 0x081525;
    const u32 DEEP    = 0x10263B;
    const u32 PANEL   = 0x101D2F;
    const u32 EDGE    = 0x34516A;
    const u32 MINT    = 0x5CE0C9;
    const u32 WHITE   = 0xE9F5FB;
    const u32 SECOND  = 0x9CB7C8;
    const u32 AMBER   = 0xF3BD64;
    const u32 RED     = 0xF28D89;
}

CBootSplash::CBootSplash()
: base_(0),width_(0),height_(0),pitch_(0),depth_(0),count_(0),step_(0),
  initialized_(FALSE),done_(FALSE),font_(Font8x16)
{
    final_[0] = '\0';
    memset(lines_,0,sizeof(lines_));
    memset(statuses_,0,sizeof(statuses_));
}

boolean CBootSplash::Begin(CBcmFrameBuffer *fb,unsigned rotation)
{
    if (!fb || !fb->GetBuffer()) return FALSE;
    physW_=fb->GetWidth(); physH_=fb->GetHeight();
    pitch_=fb->GetPitch(); depth_=fb->GetDepth();
    if ((depth_!=16 && depth_!=32) || physW_<640 || physH_<480 ||
        physW_>4096 || physH_>2160 || pitch_<physW_*(depth_/8)) return FALSE;
    // 0082 (直立時開機畫面跟著轉): same turn as the desktop's GPU presentation.
    rotation_=rotation==90 || rotation==180 || rotation==270 ? rotation : 0;
    const bool sideways=rotation_==90 || rotation_==270;
    width_=sideways ? physH_ : physW_;
    height_=sideways ? physW_ : physH_;
    base_=(u8*)(unsigned long)fb->GetBuffer();
    count_=step_=completed_=0; done_=FALSE; initialized_=TRUE; shownPercent_=~0u;
    FullBackground();
    RefreshProgress();
    RefreshConsole();
    return TRUE;
}

void CBootSplash::Add(char *dst,unsigned cap,const char *src)
{
    if (!src || !cap) return;
    unsigned n=(unsigned)strlen(dst);
    while (*src && n+1<cap) dst[n++]=*src++;
    dst[n]=0;
}

u32 CBootSplash::Color(u32 rgb) const
{
    if (depth_==16) {
        return ((rgb>>8)&0xF800) | ((rgb>>5)&0x07E0) | ((rgb>>3)&0x001F);
    }
    return 0xFF000000u | (rgb&0xFFFFFFu);
}

void CBootSplash::Pixel(unsigned x,unsigned y,u32 rgb)
{
    if (!initialized_ || x>=width_ || y>=height_) return;
    unsigned px=x, py=y;                       // logical -> physical (see Begin)
    if (rotation_==90)       { px=physW_-1-y; py=x; }
    else if (rotation_==270) { px=y; py=physH_-1-x; }
    else if (rotation_==180) { px=physW_-1-x; py=physH_-1-y; }
    u8 *dst=base_+py*pitch_+px*(depth_/8);
    const u32 converted=Color(rgb);
    if (depth_==16) {
        const u16 v=(u16)converted;
        memcpy(dst,&v,2);
    } else {
        memcpy(dst,&converted,4);
    }
}

void CBootSplash::Rect(int x,int y,int w,int h,u32 rgb)
{
    if (!initialized_ || w<=0 || h<=0) return;
    if (x<0) {w+=x; x=0;} if(y<0) {h+=y; y=0;}
    if (x+w>(int)width_) w=(int)width_-x;
    if (y+h>(int)height_) h=(int)height_-y;
    if (w<=0 || h<=0) return;
    if (rotation_) {                           // logical rect -> physical rect
        int px=x, py=y, pw=w, ph=h;
        if (rotation_==90)       { px=int(physW_)-(y+h); py=x; pw=h; ph=w; }
        else if (rotation_==270) { px=y; py=int(physH_)-(x+w); pw=h; ph=w; }
        else                     { px=int(physW_)-(x+w); py=int(physH_)-(y+h); }
        x=px; y=py; w=pw; h=ph;
    }
    const u32 color=Color(rgb);
    const unsigned bpp=depth_/8;
    for(int yy=y; yy<y+h; ++yy) {
        u8 *dst=base_+(unsigned)yy*pitch_+(unsigned)x*bpp;
        if (bpp==4) {
            for(int xx=0;xx<w;xx++) memcpy(dst+xx*4,&color,4);
        } else {
            const u16 c=(u16)color;
            for(int xx=0;xx<w;xx++) memcpy(dst+xx*2,&c,2);
        }
    }
}

void CBootSplash::Text(int x,int y,const char *msg,u32 rgb,unsigned scale)
{
    if (!msg || !scale) return;
    const unsigned fw=font_.GetCharWidth();
    const unsigned fh=font_.GetCharHeight();
    const int x0=x;
    while (*msg) {
        char ch=*msg++;
        if (ch=='\n') {y+=(int)(fh*scale); x=x0; continue;}
        if (ch<' ' || ch>126) ch='?';
        if (x+(int)(fw*scale)>(int)width_) break;
        for(unsigned cy=0; cy<fh; ++cy) {
            const CCharGenerator::TPixelLine bits=font_.GetPixelLine(ch,cy);
            for(unsigned cx=0;cx<fw;cx++) {
                if(font_.GetPixel(cx,bits)) {
                    for(unsigned sy=0;sy<scale;sy++)for(unsigned sx=0;sx<scale;sx++)
                        Pixel((unsigned)(x+(int)((cx*scale)+sx)),
                              (unsigned)(y+(int)((cy*scale)+sy)),rgb);
                }
            }
        }
        x+=(int)(fw*scale);
    }
}

// 0078 (user 2026-11-25 "用這個風格修改現在的開機畫面"): desktop style B on the splash:
// grain-gradient wallpaper, glass cards with rounded corners, no solid bars.
// 開機畫面改用 B 版風格：顆粒漸層桌布＋半透明圓角卡片。
static u32 MixRgb(u32 a,u32 b,unsigned t)   // t/255 of b over a
{
    const u32 ar=(a>>16)&255, ag=(a>>8)&255, ab=a&255, br=(b>>16)&255, bg=(b>>8)&255, bb=b&255;
    return ((ar*(255-t)+br*t)/255)<<16 | ((ag*(255-t)+bg*t)/255)<<8 | (ab*(255-t)+bb*t)/255;
}

static int CornerInset(int row,int h,int r)
{
    const int edge=row<r ? r-1-row : row>=h-r ? row-(h-r) : -1;
    if (edge<0) return 0;
    const int d2=r*r*4-(2*edge+1)*(2*edge+1);
    int q=0;
    while ((q+1)*(q+1)<=d2) ++q;
    return r-(q+1)/2;
}

static const u32 CardBorder=0x4FC7BB, CardTint=0x10263A;
static const unsigned CardBorderAlpha=120, CardAlpha=225;

void CBootSplash::Wallpaper(int x,int y,int w,int h)
{
    for (int yy=y&~7; yy<y+h; yy+=8)
        for (int xx=x&~7; xx<x+w; xx+=8) {
            const int x0=xx<x ? x : xx, y0=yy<y ? y : yy;
            const int x1=xx+8>x+w ? x+w : xx+8, y1=yy+8>y+h ? y+h : yy+8;
            Rect(x0,y0,x1-x0,y1-y0,XdosWallpaper(xx,yy,int(height_)));
        }
}

// The wallpaper is constant inside each 8x8 cell, so the glass color is too: fill each row
// in cell-wide runs (one color per run) instead of computing every pixel. Keeps the splash
// redraw per boot step cheap. / 以 8 像素一段填色，避免每個像素重算拖慢開機。
static inline u32 GlassColor(u32 wall,u32 tint,unsigned alpha) { return MixRgb(wall,tint,alpha); }

void CBootSplash::Glass(int x,int y,int w,int h,int r,u32 tint,unsigned alpha)
{
    for (int row=0; row<h; ++row) {
        const int inset=CornerInset(row,h,r), yy=y+row;
        for (int col=x+inset; col<x+w-inset; ) {
            const int end=((col>>3)+1)<<3, stop=end<x+w-inset ? end : x+w-inset;
            Rect(col,yy,stop-col,1,GlassColor(XdosWallpaper(col,yy,int(height_)),tint,alpha));
            col=stop;
        }
    }
}

void CBootSplash::Card(int x,int y,int w,int h,int r)
{
    for (int row=0; row<h; ++row) {
        const int inset=CornerInset(row,h,r), yy=y+row;
        for (int col=x+inset; col<x+w-inset; ) {
            const int end=((col>>3)+1)<<3, stop=end<x+w-inset ? end : x+w-inset;
            const u32 wall=XdosWallpaper(col,yy,int(height_));
            Rect(col,yy,stop-col,1,MixRgb(MixRgb(wall,CardBorder,CardBorderAlpha),CardTint,CardAlpha));
            col=stop;
        }
    }
}

// 0083 (user 2026-11-25 「邊距加寬，縮短診斷區」): in portrait the content gets 64 px
// margins, the diagnostics card is only as tall as its 16 lines, and the whole block is
// centered vertically. Landscape keeps the 0078 layout. / 直立：邊距加寬、診斷區縮短並置中。
namespace {
struct SplashLayout { int left, contentW, oy, cardTop, cardH, cardBottom, consoleTop, consoleH; };
SplashLayout Layout(int W,int H,unsigned maxLines)
{
    SplashLayout l{};
    const bool portrait=H>W;
    l.left=portrait ? 64 : ((W-1120)/2>22 ? (W-1120)/2 : 22);
    l.contentW=W-2*l.left;
    if (portrait) {
        l.cardH=46+int(maxLines)*19+70;                 // header + lines + final + UART
        const int block=304-54+l.cardH;                 // logo top .. card bottom
        l.oy=(H-40-block)/2-54;
        if (l.oy<0) l.oy=0;
    } else {
        l.oy=0;
        l.cardH=H-363;
    }
    l.cardTop=304+l.oy;
    l.cardBottom=l.cardTop+l.cardH;
    l.consoleTop=350+l.oy;
    l.consoleH=portrait ? l.cardBottom-l.consoleTop-70 : H-434;   // landscape: as 0078
    return l;
}
}

void CBootSplash::FullBackground()
{
    const int W=(int)width_,H=(int)height_;
    Wallpaper(0,0,W,H);

    const SplashLayout L=Layout(W,H,MAX_LINES);
    const int left=L.left, contentW=L.contentW, oy=L.oy;
    const int cell=W>=1280 ? 9 : 6;
    for (unsigned letter=0;letter<4;++letter)
        for (unsigned row=0;row<7;++row)
            for (unsigned column=0;column<5;++column)
                if (PixelBbs::Logo[letter][row] & (16u>>column))
                    Rect(left+(letter*6+column)*cell,54+oy+row*cell,
                         cell-1,cell-1,PixelBbs::Ink(row));
    Text(left,131+oy,"ARM32 BARE-METAL  /  RASPBERRY PI 3B / 3B+",WHITE,1);
    Text(left,198+oy,"SYSTEM INITIALIZATION",MINT,1);

    // Glass card for the diagnostics: 1 px teal border, tinted inside.
    Glass(left,L.cardTop,contentW,L.cardH,18,CardBorder,CardBorderAlpha);
    Card(left+1,L.cardTop+1,contentW-2,L.cardH-2,17);
    Text(left+20,L.cardTop+15,"BOOT DIAGNOSTICS",MINT,1);
    Text(left+20,L.cardBottom-17,"Serial UART: 921600 baud / 8N1",SECOND,1);
    Text(left,H-29,"XD OS ARM32  |  Circle USB / SDIO / Ethernet  |  NO LINUX",SECOND,1);
    CleanDataCache();   // 0091: framebuffer may be write-back cached
}

void CBootSplash::RefreshProgress()
{
    if (!initialized_) return;
    const int W=(int)width_;
    const SplashLayout L=Layout(W,(int)height_,MAX_LINES);
    const int left=L.left, contentW=L.contentW, by=239+L.oy;
    const unsigned percent=done_ || step_>=BootSteps ? 100 : step_*100/BootSteps;
    if (percent==shownPercent_) return;   // 0146 boot speed: unchanged bar is not redrawn
    shownPercent_=percent;
    const int barHeight=W>=1280 ? 46 : 36;
    const int r=barHeight/2;
    Glass(left,by,contentW,barHeight,r,CardBorder,CardBorderAlpha);
    Card(left+2,by+2,contentW-4,barHeight-4,r-2);
    const int fill=(contentW-8)*int(percent)/100;
    if (fill>0) {                                   // rounded teal fill, lighter upper half
        for (int row=0; row<barHeight-8; ++row) {
            const int inset=CornerInset(row,barHeight-8,r-4<fill/2 ? r-4 : fill/2);
            Rect(left+4+inset,by+4+row,fill-2*inset,1,row<(barHeight-8)/2 ? 0x3FB8A8 : 0x2C9A8C);
        }
    }
    char label[5];
    unsigned n=0;
    if (percent>=100) label[n++]='1';
    if (percent>=10) label[n++]=char('0'+percent/10%10);
    label[n++]=char('0'+percent%10);
    label[n++]='%';
    label[n]=0;
    const int scale=W>=1280 ? 2 : 1;
    Text(left+(contentW-int(n)*8*scale)/2,by+(barHeight-16*scale)/2,label,WHITE,scale);
}

void CBootSplash::RefreshConsole()
{
    if(!initialized_)return;
    const int W=(int)width_,H=(int)height_;
    const SplashLayout L=Layout(W,H,MAX_LINES);
    const int left=L.left, contentW=L.contentW;
    const int top=L.consoleTop;
    const int available=L.consoleH;
    if(available<=0)return;
    Card(left+13,top,contentW-26,available,0);
    unsigned visible=(unsigned)available/19;
    if(visible>MAX_LINES)visible=MAX_LINES;
    unsigned start=count_>visible?count_-visible:0;
    for(unsigned i=start;i<count_;++i){
        const int y=top+(int)((i-start)*19);
        u32 color=WHITE;
        if(statuses_[i]==WARNING || statuses_[i]==PENDING)color=AMBER;
        if(statuses_[i]==ERROR)color=RED;
        Text(left+20,y,lines_[i],color,1);
    }
    if(done_) {
        Card(left+16,L.cardBottom-61,contentW-32,24,6);
        Text(left+25,L.cardBottom-57,final_,MINT,1);
    }
}

void CBootSplash::Report(unsigned step,const char *component,const char *detail,TStatus status)
{
    if(!initialized_)return;
    // Only the boot steps shown on the splash count (01 DISPLAY, 02 UART, 03 LOGGER, 04 IRQ,
    // 05 TIMER, 06 VIDEO RAM); work that starts after the splash (USB, network, Wi-Fi, DHCP,
    // desktop) is not a boot step (user 2026-11-24). Percent = finished steps / BootSteps.
    // 只計算開機畫面上的 6 個步驟；百分比 = 完成步驟數 ÷ 6（UART 失敗改走 HDMI 也算完成）。
    // 0081: step 7 has one line per check (POWER, SD CARD, ...); it is finished by its
    // "SYSTEM CHECK" summary line, OK or WARNING. / 第 7 步以「SYSTEM CHECK」總結行完成。
    const bool summary=step!=7 || (component && !strcmp(component,"SYSTEM CHECK"));
    if (!done_ && summary && (status==OK || ((step==2 || step==7) && status==WARNING)) &&
        step>=1 && step<=BootSteps) {
        const unsigned flag=1u<<step;
        if (!(completed_&flag)) {
            completed_|=flag;
            ++step_;
        }
    }
    bool scrolled=false;
    if(count_>=MAX_LINES){
        scrolled=true;
        memmove(lines_,lines_+1,sizeof(lines_)-sizeof(lines_[0]));
        memmove(statuses_,statuses_+1,sizeof(statuses_)-sizeof(statuses_[0]));
        count_=MAX_LINES-1;
    }
    char *dst=lines_[count_]; dst[0]='\0';
    Add(dst,MAX_CHARS,"[");
    if(step<10)Add(dst,MAX_CHARS,"0");
    char number[3];number[0]=(char)('0'+(step/10)%10);number[1]=(char)('0'+step%10);number[2]=0;
    if(step<10)Add(dst,MAX_CHARS,number+1);
    else Add(dst,MAX_CHARS,number);
    Add(dst,MAX_CHARS,"] ");
    switch(status){
        case OK: Add(dst,MAX_CHARS,"OK   ");break;
        case PENDING:Add(dst,MAX_CHARS,"WAIT ");break;
        case WARNING:Add(dst,MAX_CHARS,"WARN ");break;
        default:Add(dst,MAX_CHARS,"FAIL ");break;
    }
    Add(dst,MAX_CHARS,component?component:"");
    Add(dst,MAX_CHARS," - ");
    Add(dst,MAX_CHARS,detail?detail:"");
    statuses_[count_]=status;
    ++count_;
    // 0146 boot speed: a full console repaint (glass card + every line) cost ~26 ms per
    // boot step; while the new line fits without scrolling only that line is drawn.
    // 開機加速：未捲動時只畫新增的那一行，不重畫整個診斷區。
    RefreshProgress();
    if (scrolled || !DrawLastLine()) RefreshConsole();
    CleanDataCache();   // 0091: framebuffer may be write-back cached
}

bool CBootSplash::DrawLastLine()
{
    if(!initialized_ || !count_)return false;
    const SplashLayout L=Layout((int)width_,(int)height_,MAX_LINES);
    if(L.consoleH<=0)return false;
    unsigned visible=(unsigned)L.consoleH/19;
    if(visible>MAX_LINES)visible=MAX_LINES;
    if(count_>visible)return false;            // scrolling: caller repaints everything
    const unsigned i=count_-1;
    const int y=L.consoleTop+(int)(i*19);
    int h=19;
    if(y+h>L.consoleTop+L.consoleH)h=L.consoleTop+L.consoleH-y;
    Card(L.left+13,y,L.contentW-26,h,0);       // r=0: a strip of the card is identical
    u32 color=WHITE;
    if(statuses_[i]==WARNING || statuses_[i]==PENDING)color=AMBER;
    if(statuses_[i]==ERROR)color=RED;
    Text(L.left+20,y,lines_[i],color,1);
    return true;
}

void CBootSplash::Finish(const char *message)
{
    if(!initialized_)return;
    done_=TRUE;
    final_[0]='\0';
    Add(final_,sizeof(final_),message ? message : "BOOT COMPLETE. Opening desktop...");
    RefreshProgress();
    RefreshConsole();
    CleanDataCache();   // 0091: framebuffer may be write-back cached
}
