#ifndef XDOS_BOOT_SPLASH_H
#define XDOS_BOOT_SPLASH_H

#include <circle/types.h>
#include <circle/bcmframebuffer.h>
#include <circle/chargenerator.h>
#include <circle/font.h>

// Boot diagnostics use ASCII because Circle's built-in Font8x16 is Latin-only.
// This module draws directly to the live HDMI framebuffer until XD OS desktop takes over.
// It is deliberately independent of Circle's terminal cursor/escape rendering.
class CBootSplash
{
public:
    enum TStatus { OK, PENDING, WARNING, ERROR };
    CBootSplash();
    // rotation 0/90/180/270 (cmdline.txt xdos_rotate): the splash is laid out in the
    // rotated (logical) size and turned like the desktop (lvgl_vc4.c). 0082.
    boolean Begin(CBcmFrameBuffer *fb,unsigned rotation=0);
    void Report(unsigned step, const char *component, const char *detail, TStatus status = OK);
    void Finish(const char *message);
    unsigned GetLineCount() const { return count_; }
    const char *GetLine(unsigned index) const { return index < count_ ? lines_[index] : ""; }

private:
    static const unsigned MAX_LINES = 16;
    static const unsigned MAX_CHARS = 100;
    void FullBackground();
    void RefreshConsole();
    void RefreshProgress();
    bool DrawLastLine();   // 0146: draw only the new console line (no scroll)
    void Rect(int x,int y,int w,int h,u32 color);
    void Text(int x,int y,const char *message,u32 color,unsigned scale=1);
    void Pixel(unsigned x,unsigned y,u32 color);
    // 0078 style B: wallpaper and glass cards (see xdos_wallpaper.h).
    void Wallpaper(int x,int y,int w,int h);
    void Glass(int x,int y,int w,int h,int r,u32 tint,unsigned alpha);   // tint over wallpaper
    void Card(int x,int y,int w,int h,int r);                           // card fill (inside the border)
    u32 Color(u32 rgb) const;
    static void Add(char *dst,unsigned cap,const char *s);

    u8 *base_;
    unsigned width_,height_,pitch_,depth_;   // width_/height_: logical (rotated) size
    unsigned physW_=0,physH_=0,rotation_=0;
    unsigned count_,step_,completed_=0;
    unsigned shownPercent_=~0u;   // 0146: progress bar redrawn only when it changes
    boolean initialized_,done_;
    char lines_[MAX_LINES][MAX_CHARS];
    TStatus statuses_[MAX_LINES];
    char final_[80];
    CCharGenerator font_;
};

#endif
