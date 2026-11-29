/* XDOS Doom port: the C library pieces doomgeneric needs, on top of the XDOS kernel exports.
 * 0169 (2026-11-28, user approved the Doom port). Part of Z7DOOM.XAPP, which links
 * doomgeneric (GPL-2.0-only), so this file is distributed under GPL-2.0 with it.
 *
 * - stdio files on FatFs (f_open / f_read / ...); stdout and stderr go to the UART log.
 * - malloc / calloc / realloc / free wrap the kernel heap and keep a list, so every block
 *   Doom took (its 6 MB zone included) is returned when the game closes.
 * - exit() / I_Quit / I_Error jump back to the game task (xdos_doom_exit), never into the kernel.
 * Doom 移植用的 C 函式庫：檔案走 FatFs、輸出到 UART、記憶體關閉時全部歸還、exit 跳回遊戲工作。 */
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/reent.h>
#include <fatfs/ff.h>

unsigned xdos_serial_write(const void *data, unsigned len);
void *xdos_kmalloc(size_t size) __asm__("malloc");   /* the kernel's allocator (imported) */
void xdos_kfree(void *p) __asm__("free");

/* ---- memory: Doom's own malloc family, renamed at compile time (-Dmalloc=doom_malloc ...) ---- */
typedef struct Block { struct Block *prev, *next; size_t size; size_t pad; } Block;   /* 16 bytes keeps 8-byte alignment */
static Block *g_blocks;
void *doom_malloc(size_t size)
{
    Block *b = (Block *)xdos_kmalloc(sizeof(Block) + size);
    if (!b) return 0;
    b->size = size; b->prev = 0; b->next = g_blocks;
    if (g_blocks) g_blocks->prev = b;
    g_blocks = b;
    return b + 1;
}
void doom_free(void *p)
{
    if (!p) return;
    Block *b = (Block *)p - 1;
    if (b->prev) b->prev->next = b->next; else g_blocks = b->next;
    if (b->next) b->next->prev = b->prev;
    xdos_kfree(b);
}
void *doom_calloc(size_t n, size_t size)
{
    const size_t total = n * size;
    void *p = doom_malloc(total);
    if (p) memset(p, 0, total);
    return p;
}
void *doom_realloc(void *p, size_t size)
{
    if (!p) return doom_malloc(size);
    if (!size) { doom_free(p); return 0; }
    const size_t old = ((Block *)p - 1)->size;
    void *q = doom_malloc(size);
    if (!q) return 0;
    memcpy(q, p, old < size ? old : size);
    doom_free(p);
    return q;
}
int doom_vsnprintf(char *out, size_t size, const char *fmt, va_list ap);
int doom_snprintf(char *out, size_t size, const char *fmt, ...);
void xdos_doom_free_all(void)
{
    while (g_blocks) { Block *b = g_blocks; g_blocks = b->next; xdos_kfree(b); }
}
char *strdup(const char *s)
{
    const size_t n = strlen(s) + 1;
    char *p = (char *)doom_malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---- ctype table and reent block for newlib's header macros ---- */
#define U _U
#define L _L
#define N _N
#define S _S
#define P _P
#define C _C
#define X _X
#define B _B
const char _ctype_[1 + 256] = {
    0,
    C, C, C, C, C, C, C, C, C, C|S, C|S, C|S, C|S, C|S, C, C,
    C, C, C, C, C, C, C, C, C, C, C, C, C, C, C, C,
    S|B, P, P, P, P, P, P, P, P, P, P, P, P, P, P, P,
    N, N, N, N, N, N, N, N, N, N, P, P, P, P, P, P,
    P, U|X, U|X, U|X, U|X, U|X, U|X, U, U, U, U, U, U, U, U, U,
    U, U, U, U, U, U, U, U, U, U, U, P, P, P, P, P,
    P, L|X, L|X, L|X, L|X, L|X, L|X, L, L, L, L, L, L, L, L, L,
    L, L, L, L, L, L, L, L, L, L, L, P, P, P, P, C,
};
#undef U
#undef L
#undef N
#undef S
#undef P
#undef C
#undef X
#undef B

typedef struct DoomFile { FIL fil; int console; int eof; } DoomFile;
static DoomFile g_stdout = {{0}, 1, 0}, g_stderr = {{0}, 1, 0};
static struct _reent g_reent;
struct _reent *_impure_ptr = &g_reent;
void xdos_doom_libc_init(void)
{
    g_reent._stdout = (FILE *)&g_stdout;
    g_reent._stderr = (FILE *)&g_stderr;
    g_reent._stdin = (FILE *)&g_stderr;
}

/* ---- console output: one UART line per Doom line, prefixed [DOOM] ---- */
static char g_line[200];
static unsigned g_lineLen;
static void ConsolePut(char c)
{
    if (c == '\n' || g_lineLen >= sizeof g_line - 3) {
        if (g_lineLen) {
            xdos_serial_write("[DOOM] ", 7);
            xdos_serial_write(g_line, g_lineLen);
            xdos_serial_write("\r\n", 2);
        }
        g_lineLen = 0;
        if (c == '\n') return;
    }
    if (c != '\r') g_line[g_lineLen++] = c;
}
static void ConsoleWrite(const char *s, size_t n) { while (n--) ConsolePut(*s++); }

/* ---- files ---- */
static char *XdosPath(const char *path, char *out, size_t size)
{
    /* Doom's paths are relative to the data folder, or absolute "SD:/..." from -iwad */
    if (!strncmp(path, "SD:", 3) || !strncmp(path, "USB:", 4)) doom_snprintf(out, size, "%s", path);
    else doom_snprintf(out, size, "SD:/XDOS/DOOM/%s", path[0] == '/' ? path + 1 : (path[0] == '.' && path[1] == '/' ? path + 2 : path));
    return out;
}
FILE *fopen(const char *path, const char *mode)
{
    char full[160];
    BYTE flags = 0;
    if (mode[0] == 'r') flags = FA_READ | (strchr(mode, '+') ? FA_WRITE : 0);
    else if (mode[0] == 'w') flags = FA_WRITE | FA_CREATE_ALWAYS | (strchr(mode, '+') ? FA_READ : 0);
    else if (mode[0] == 'a') flags = FA_WRITE | FA_OPEN_APPEND | (strchr(mode, '+') ? FA_READ : 0);
    else return 0;
    DoomFile *f = (DoomFile *)doom_calloc(1, sizeof(DoomFile));
    if (!f) return 0;
    if (f_open(&f->fil, XdosPath(path, full, sizeof full), flags) != FR_OK) { doom_free(f); errno = ENOENT; return 0; }
    return (FILE *)f;
}
int fclose(FILE *stream)
{
    DoomFile *f = (DoomFile *)stream;
    if (!f || f->console) return 0;
    const int r = f_close(&f->fil) == FR_OK ? 0 : EOF;
    doom_free(f);
    return r;
}
size_t fread(void *buf, size_t size, size_t count, FILE *stream)
{
    DoomFile *f = (DoomFile *)stream;
    if (!f || f->console || !size) return 0;
    UINT got = 0;
    if (f_read(&f->fil, buf, (UINT)(size * count), &got) != FR_OK) return 0;
    if (got < size * count) f->eof = 1;
    return got / size;
}
size_t fwrite(const void *buf, size_t size, size_t count, FILE *stream)
{
    DoomFile *f = (DoomFile *)stream;
    if (!f || !size) return 0;
    if (f->console) { ConsoleWrite((const char *)buf, size * count); return count; }
    UINT put = 0;
    if (f_write(&f->fil, buf, (UINT)(size * count), &put) != FR_OK) return 0;
    return put / size;
}
int fseek(FILE *stream, long offset, int whence)
{
    DoomFile *f = (DoomFile *)stream;
    if (!f || f->console) return -1;
    FSIZE_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? f_tell(&f->fil) : f_size(&f->fil);
    f->eof = 0;
    return f_lseek(&f->fil, base + offset) == FR_OK ? 0 : -1;
}
long ftell(FILE *stream)
{
    DoomFile *f = (DoomFile *)stream;
    return f && !f->console ? (long)f_tell(&f->fil) : -1;
}
int fflush(FILE *stream)
{
    DoomFile *f = (DoomFile *)stream;
    if (f && !f->console) f_sync(&f->fil);
    return 0;
}
int fputc(int c, FILE *stream) { char ch = (char)c; return fwrite(&ch, 1, 1, stream) == 1 ? (unsigned char)c : EOF; }
int fputs(const char *s, FILE *stream) { return fwrite(s, 1, strlen(s), stream) ? 0 : EOF; }
int putchar(int c) { ConsolePut((char)c); return c; }
int puts(const char *s) { ConsoleWrite(s, strlen(s)); ConsolePut('\n'); return 0; }
int vfprintf(FILE *stream, const char *fmt, va_list ap)
{
    char buf[512];
    const int n = doom_vsnprintf(buf, sizeof buf, fmt, ap);
    if (n > 0) fwrite(buf, 1, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1, stream);
    return n;
}
int fprintf(FILE *stream, const char *fmt, ...) { va_list ap; va_start(ap, fmt); const int n = vfprintf(stream, fmt, ap); va_end(ap); return n; }
int printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); const int n = vfprintf((FILE *)&g_stdout, fmt, ap); va_end(ap); return n; }
int mkdir(const char *path, ...) { char full[160]; const FRESULT r = f_mkdir(XdosPath(path, full, sizeof full)); return r == FR_OK || r == FR_EXIST ? 0 : -1; }
int remove(const char *path) { char full[160]; return f_unlink(XdosPath(path, full, sizeof full)) == FR_OK ? 0 : -1; }
int rename(const char *from, const char *to)
{
    char a[160], b[160];
    XdosPath(from, a, sizeof a); XdosPath(to, b, sizeof b);
    f_unlink(b);
    return f_rename(a, b) == FR_OK ? 0 : -1;
}
int system(const char *command) { (void)command; return -1; }

/* ---- numbers: the few conversions Doom's config and misc code use ---- */
char *strrchr(const char *s, int c)
{
    const char *last = 0;
    do { if (*s == (char)c) last = s; } while (*s++);
    return (char *)last;
}
static int ParseInt(const char **ps, int base, long *out)
{
    const char *s = *ps; int neg = 0; long v = 0; int any = 0;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    for (;; ++s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d; any = 1;
    }
    if (!any) return 0;
    *out = neg ? -v : v; *ps = s;
    return 1;
}
/* sscanf for the patterns Doom uses: literals, spaces, %d %i %x %o (int *) */
int sscanf(const char *str, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int done = 0;
    const char *s = str;
    for (; *fmt; ++fmt) {
        if (isspace((unsigned char)*fmt)) { while (isspace((unsigned char)*s)) ++s; continue; }
        if (*fmt != '%') { if (*s != *fmt) break; ++s; continue; }
        ++fmt;
        while (isspace((unsigned char)*s)) ++s;
        long v; int base = 10;
        if (*fmt == 'x' || *fmt == 'X') base = 16;
        else if (*fmt == 'o') base = 8;
        else if (*fmt == 'i') {
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
            else if (s[0] == '0' && s[1]) base = 8;
        } else if (*fmt != 'd' && *fmt != 'u') break;
        if (!ParseInt(&s, base, &v)) break;
        *va_arg(ap, int *) = (int)v;
        ++done;
    }
    va_end(ap);
    return done;
}
double atof(const char *s)
{
    double v = 0, scale = 1; int neg = 0;
    while (isspace((unsigned char)*s)) ++s;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    if (*s == '.') for (++s; *s >= '0' && *s <= '9'; ++s) { scale /= 10; v += (*s - '0') * scale; }
    return neg ? -v : v;
}
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }   /* 0180: -O2 build */

/* ---- printf formatting: the kernel's vsnprintf has no precision for integers, and Doom
 * builds lump names with "%.3d" (STCFN033). Flags - 0 + space #, width, precision, l/h/z,
 * conversions d i u x X o c s p f %. Used through -Dvsnprintf=doom_vsnprintf etc. ---- */
typedef struct { char *out; size_t size, len; } Sink;
static void SinkPut(Sink *k, char c) { if (k->len + 1 < k->size) k->out[k->len] = c; k->len++; }
static void SinkPad(Sink *k, char c, int n) { while (n-- > 0) SinkPut(k, c); }
static void FmtNumber(Sink *k, unsigned long long v, int neg, unsigned base, int upper,
                      int left, int zero, int plus, int space, int alt, int width, int prec)
{
    char digits[32]; int n = 0;
    const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0 && prec != 0) digits[n++] = '0';
    while (v) { digits[n++] = set[v % base]; v /= base; }
    int zeros = prec > n ? prec - n : 0;
    char sign = neg ? '-' : plus ? '+' : space ? ' ' : 0;
    const char *prefix = alt && base == 16 && n ? (upper ? "0X" : "0x") : alt && base == 8 && !zeros ? "0" : "";
    int total = n + zeros + (sign ? 1 : 0) + (int)strlen(prefix);
    if (zero && !left && prec < 0) { zeros += width > total ? width - total : 0; total = width > total ? width : total; }
    if (!left) SinkPad(k, ' ', width - total);
    if (sign) SinkPut(k, sign);
    for (const char *p = prefix; *p; ++p) SinkPut(k, *p);
    SinkPad(k, '0', zeros);
    while (n) SinkPut(k, digits[--n]);
    if (left) SinkPad(k, ' ', width - total);
}
int doom_vsnprintf(char *out, size_t size, const char *fmt, va_list ap)
{
    Sink k = {out, size, 0};
    for (; *fmt; ++fmt) {
        if (*fmt != '%') { SinkPut(&k, *fmt); continue; }
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0, width = 0, prec = -1, lng = 0;
        for (;; ++fmt) {
            const char c = fmt[1];
            if (c == '-') left = 1; else if (c == '0') zero = 1; else if (c == '+') plus = 1;
            else if (c == ' ') space = 1; else if (c == '#') alt = 1; else break;
        }
        ++fmt;
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } ++fmt; }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            ++fmt; prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); ++fmt; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z') { if (*fmt == 'l') ++lng; ++fmt; }
        switch (*fmt) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : lng ? va_arg(ap, long) : va_arg(ap, int);
            FmtNumber(&k, v < 0 ? (unsigned long long)-v : (unsigned long long)v, v < 0, 10, 0, left, zero, plus, space, 0, width, prec);
            break; }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v = lng >= 2 ? va_arg(ap, unsigned long long) : lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            FmtNumber(&k, v, 0, *fmt == 'o' ? 8 : *fmt == 'u' ? 10 : 16, *fmt == 'X', left, zero, 0, 0, alt, width, prec);
            break; }
        case 'p':
            FmtNumber(&k, (uintptr_t)va_arg(ap, void *), 0, 16, 0, left, 0, 0, 0, 1, width, -1);
            break;
        case 'c': {
            if (!left) SinkPad(&k, ' ', width - 1);
            SinkPut(&k, (char)va_arg(ap, int));
            if (left) SinkPad(&k, ' ', width - 1);
            break; }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int n = (int)strlen(s);
            if (prec >= 0 && n > prec) n = prec;
            if (!left) SinkPad(&k, ' ', width - n);
            for (int i = 0; i < n; ++i) SinkPut(&k, s[i]);
            if (left) SinkPad(&k, ' ', width - n);
            break; }
        case 'f': case 'g': case 'e': {
            double v = va_arg(ap, double);
            if (prec < 0) prec = 6;
            int neg = v < 0; if (neg) v = -v;
            double r = 0.5; for (int i = 0; i < prec; ++i) r /= 10;
            v += r;
            unsigned long long ip = (unsigned long long)v;
            double frac = v - (double)ip;
            char tmp[48]; Sink t = {tmp, sizeof tmp, 0};
            FmtNumber(&t, ip, neg, 10, 0, 0, 0, plus, space, 0, 0, -1);
            if (prec > 0) { SinkPut(&t, '.'); for (int i = 0; i < prec; ++i) { frac *= 10; int d = (int)frac; SinkPut(&t, (char)('0' + d)); frac -= d; } }
            const int n = (int)(t.len < sizeof tmp ? t.len : sizeof tmp - 1);
            if (!left) SinkPad(&k, zero ? '0' : ' ', width - n);
            for (int i = 0; i < n; ++i) SinkPut(&k, tmp[i]);
            if (left) SinkPad(&k, ' ', width - n);
            break; }
        case '%': SinkPut(&k, '%'); break;
        case 0: --fmt; break;
        default: SinkPut(&k, '%'); SinkPut(&k, *fmt); break;
        }
    }
    if (size) out[k.len < size ? k.len : size - 1] = 0;
    return (int)k.len;
}
int doom_snprintf(char *out, size_t size, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    const int n = doom_vsnprintf(out, size, fmt, ap);
    va_end(ap);
    return n;
}
int fgetc(FILE *stream)
{
    unsigned char c;
    return fread(&c, 1, 1, stream) == 1 ? c : EOF;
}
void __assert_func(const char *file, int line, const char *func, const char *expr)
{
    printf("assertion failed: %s (%s:%d %s)\n", expr, file, line, func ? func : "");
    exit(1);
}
void abort(void) { printf("abort\n"); exit(1); }   /* 0180 */
