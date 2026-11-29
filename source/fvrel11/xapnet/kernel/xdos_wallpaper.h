#pragma once
// 0078 (user 2026-11-25, desktop style B: "背景圖的顏色漸層顆粒混色", "漸層顏色上下反過來"):
// wallpaper = vertical gradient, teal at the top to deep navy at the bottom, built from
// 8x8 pixel grains. Each cell picks one of six shades: the chance of the next shade rises
// with y, plus random jitter, so neighbouring shades mix; then a small brightness jitter.
// The random numbers come from a hash of the cell position, so a partial redraw paints
// exactly the same grains. Same rules as tools/xdos_grain_wallpaper.py (the mockup).
// 桌布：上青綠、下深藍的顆粒漸層；每格 8x8 依位置雜湊取亂數，局部重畫結果相同。
inline unsigned XdosWallpaperHash(unsigned x, unsigned y)
{
    unsigned h = x * 0x9E3779B1u ^ y * 0x85EBCA77u ^ 0x5A17u;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

// Color (0xRRGGBB) of the grain covering pixel (x, y) on a screen `height` rows tall.
inline unsigned XdosWallpaper(int x, int y, int height)
{
    static const unsigned stops[6] = {   // top -> bottom
        0x166368, 0x145262, 0x15405C, 0x143050, 0x10223C, 0x0B1628,
    };
    const unsigned cx = unsigned(x) >> 3, cy = unsigned(y) >> 3;
    const unsigned h = XdosWallpaperHash(cx, cy);
    if (height < 8) height = 8;
    // position in stops, 8.8 fixed point, plus jitter of about +-0.55 stop
    int t = int((cy * 8 + 4) * 5 * 256 / unsigned(height)) + (int(h & 255) - 128) * 141 / 128;
    if (t < 0) t = 0;
    if (t > 5 * 256) t = 5 * 256;
    unsigned i = unsigned(t) >> 8;
    if (i < 5 && ((h >> 8) & 255) < unsigned(t & 255)) ++i;
    const int j = int((h >> 16) % 11) - 5;    // brightness jitter
    const unsigned c = stops[i];
    int r = int((c >> 16) & 255) + j, g = int((c >> 8) & 255) + j, b = int(c & 255) + j;
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return unsigned(r) << 16 | unsigned(g) << 8 | unsigned(b);
}
