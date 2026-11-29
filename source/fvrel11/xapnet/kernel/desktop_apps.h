#pragma once

enum class XdosAppKind {
    Host, Arduino, Terminal, Notepad, Calculator, Paint, Files, Browser,
    Widgets, Benchmark, Player, Music, CoreApp
};

// How an app uses the screen (.APP "Screen=Full|Window|None", R16-B). Only one Full
// app may run at a time, and while one runs a draw core is kept from lending.
// Default: V1 XAPPs are Full (they take over the screen), ABI=2 apps are Window.
enum class XdosScreen : unsigned char { Full, Window, None };

struct XdosDesktopApp {
    char name[41];
    char path[96];
    XdosAppKind kind;
    XdosScreen screen;
    bool incompatible;        // 0081: XAPP cannot load on this kernel (boot check)
    char why[40];
};

// 0124 (user 2026-11-25 22:40): pages of icons. Landscape 6 x 4, portrait 4 x 6 (phone
// style); 24 per page, up to 3 pages. / 桌面分頁：橫式每頁 6x4、直式 4x6，最多 3 頁。
constexpr unsigned XdosDesktopColumns = 6;
constexpr unsigned XdosDesktopRows = 4;
constexpr unsigned XdosDesktopPortraitColumns = 4;
constexpr unsigned XdosDesktopPortraitRows = 6;
constexpr unsigned XdosDesktopPerPage = 24;
constexpr unsigned XdosDesktopPages = 3;
constexpr unsigned XdosDesktopAppLimit = XdosDesktopPerPage * XdosDesktopPages;
inline unsigned XdosDesktopColumnsFor(int width,int height)
{ return height>width ? XdosDesktopPortraitColumns : XdosDesktopColumns; }
constexpr int XdosPortraitCardH = 250;    // status card height in portrait (px, not scaled)
unsigned XdosReadDesktopApps(XdosDesktopApp (&apps)[XdosDesktopAppLimit]);
// R17 ABI export list keeps the old 21-entry form (7 x 3 desktop): first 21 apps. / 舊 ABI。
unsigned XdosReadDesktopApps(XdosDesktopApp (&apps)[21]);
