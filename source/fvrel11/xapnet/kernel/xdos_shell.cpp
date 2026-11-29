// 0123 Terminal shell: Linux-style commands and the console log. See xdos_shell.h.
// Paths: "/" is the SD card (SD:/), "/usb" the USB drive (USB:/).
// 路徑："/" 是 SD 卡，"/usb" 是 USB 隨身碟。
#include "xdos_shell.h"
#include "xdos_ipc_api.h"
#include <circle/timer.h>
#include <circle/string.h>
#include <fatfs/ff.h>
#include <string.h>
#include <stdarg.h>

// Circle has no snprintf: format with CString and copy (truncating). / Circle 沒有 snprintf。
static int snprintf(char *out, unsigned size, const char *format, ...)
{
    CString s;
    va_list args;
    va_start(args, format);
    s.FormatV(format, args);
    va_end(args);
    const char *t = (const char *)s;
    unsigned n = 0;
    for (; t[n] && n + 1 < size; ++n) out[n] = t[n];
    if (size) out[n] = 0;
    return int(n);
}

namespace {

// ---- console log ring (any core writes, core 0 reads) ----
constexpr unsigned kLogBytes = 32 * 1024;   // power of two
char logRing[kLogBytes];
volatile unsigned logHead;                   // total bytes ever written
unsigned followPos;                          // next byte "log on" prints
bool following, followQuiet;

// ---- shell state ----
char cwd[128] = "/";

void Out(XdosShellPrint print, void *ctx, const char *text) { if (text && *text) print(ctx, text); }

void Outf(XdosShellPrint print, void *ctx, const char *format, ...)
{
    CString s;
    va_list args;
    va_start(args, format);
    s.FormatV(format, args);
    va_end(args);
    Out(print, ctx, (const char *)s);
}

// Normalise `path` (relative to cwd) into a virtual absolute path in `out`.
bool Resolve(const char *path, char *out, unsigned size)
{
    char work[256];
    if (!path || !*path) path = ".";
    if (path[0] == '~') {                    // ~ = /XDOS (the XDOS home folder)
        snprintf(work, sizeof work, "/XDOS%s", path + 1);
    } else if (path[0] == '/') {
        snprintf(work, sizeof work, "%s", path);
    } else {
        snprintf(work, sizeof work, "%s/%s", cwd, path);
    }
    // Split and rebuild, handling "." and "..".
    char parts[16][64];
    unsigned count = 0;
    for (char *p = work; *p;) {
        while (*p == '/') ++p;
        if (!*p) break;
        char *end = p;
        while (*end && *end != '/') ++end;
        const unsigned n = unsigned(end - p);
        if (n == 1 && p[0] == '.') {
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            if (count) --count;
        } else {
            if (count == 16 || n >= 64) return false;
            memcpy(parts[count], p, n);
            parts[count][n] = 0;
            ++count;
        }
        p = end;
    }
    unsigned used = 0;
    out[0] = 0;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned n = strlen(parts[i]);
        if (used + n + 2 >= size) return false;
        out[used++] = '/';
        memcpy(out + used, parts[i], n);
        used += n;
    }
    if (!used) { out[0] = '/'; used = 1; }
    out[used] = 0;
    return true;
}

bool IsUsb(const char *v)
{
    return (v[0] == '/') && ((v[1] | 32) == 'u') && ((v[2] | 32) == 's') && ((v[3] | 32) == 'b') &&
           (v[4] == 0 || v[4] == '/');
}

// Virtual path -> FatFs path.
void ToFat(const char *v, char *out, unsigned size)
{
    if (IsUsb(v)) snprintf(out, size, "USB:/%s", v[4] ? v + 5 : "");
    else snprintf(out, size, "SD:%s", v);
}

bool UsbMounted()
{
    DIR dir;
    if (f_opendir(&dir, "USB:/") != FR_OK) return false;
    f_closedir(&dir);
    return true;
}

bool IsDir(const char *v)
{
    if (!strcmp(v, "/")) return true;
    char fat[200];
    ToFat(v, fat, sizeof fat);
    if (IsUsb(v) && !v[4]) return UsbMounted();
    FILINFO info{};
    return f_stat(fat, &info) == FR_OK && (info.fattrib & AM_DIR);
}

const char *Error(FRESULT r)
{
    switch (r) {
    case FR_NO_FILE: return "No such file";
    case FR_NO_PATH: return "No such directory";
    case FR_EXIST: return "File exists";
    case FR_DENIED: return "Permission denied or directory not empty";
    case FR_NOT_READY: return "Drive not ready";
    case FR_INVALID_NAME: return "Invalid name";
    case FR_WRITE_PROTECTED: return "Write protected";
    default: return "I/O error";
    }
}

// Tokenise: spaces separate, "..." keeps spaces. Returns argc.
unsigned Split(char *line, char *argv[], unsigned max)
{
    unsigned argc = 0;
    for (char *p = line; *p && argc < max;) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '"') {
            argv[argc++] = ++p;
            while (*p && *p != '"') ++p;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') ++p;
        }
        if (*p) *p++ = 0;
    }
    return argc;
}

void Ls(XdosShellPrint print, void *ctx, const char *arg, bool longFormat)
{
    char v[128];
    if (!Resolve(arg, v, sizeof v)) { Out(print, ctx, "ls: bad path\n"); return; }
    char fat[200];
    ToFat(v, fat, sizeof fat);
    DIR dir;
    FRESULT r = f_opendir(&dir, fat);
    if (r != FR_OK) {
        FILINFO info{};
        if (f_stat(fat, &info) == FR_OK) {   // a file: show it
            if (longFormat) Outf(print, ctx, "-  %10lu  %s\n", (unsigned long)info.fsize, info.fname);
            else Outf(print, ctx, "%s\n", info.fname);
            return;
        }
        Outf(print, ctx, "ls: %s: %s\n", arg ? arg : v, Error(r));
        return;
    }
    CString line;
    unsigned shown = 0, column = 0;
    FILINFO entry{};
    while (f_readdir(&dir, &entry) == FR_OK && entry.fname[0]) {
        const bool d = entry.fattrib & AM_DIR;
        if (longFormat) {
            Outf(print, ctx, "%c  %10lu  %04u-%02u-%02u  %s%s\n", d ? 'd' : '-',
                 (unsigned long)entry.fsize, 1980 + (entry.fdate >> 9), (entry.fdate >> 5) & 15,
                 entry.fdate & 31, entry.fname, d ? "/" : "");
        } else {
            CString item;
            item.Format("%s%s", entry.fname, d ? "/" : "");
            line.Append((const char *)item);
            const unsigned pad = item.GetLength() < 20 ? 20 - item.GetLength() : 2;
            if (++column == 4) { line.Append("\n"); column = 0; }
            else for (unsigned i = 0; i < pad; ++i) line.Append(" ");
            if (line.GetLength() > 1000) { Out(print, ctx, (const char *)line); line = ""; }
        }
        ++shown;
    }
    f_closedir(&dir);
    if (!strcmp(v, "/") && UsbMounted()) {   // the USB drive appears as /usb
        if (longFormat) Out(print, ctx, "d           -  ----------  usb/\n");
        else { line.Append("usb/"); ++column; }
        ++shown;
    }
    if (column) line.Append("\n");
    Out(print, ctx, (const char *)line);
    if (!shown) Out(print, ctx, "(empty)\n");
}

void Cat(XdosShellPrint print, void *ctx, const char *arg)
{
    char v[128], fat[200];
    if (!Resolve(arg, v, sizeof v)) { Out(print, ctx, "cat: bad path\n"); return; }
    ToFat(v, fat, sizeof fat);
    FIL f;
    FRESULT r = f_open(&f, fat, FA_READ);
    if (r != FR_OK) { Outf(print, ctx, "cat: %s: %s\n", arg, Error(r)); return; }
    static char buf[4097];
    UINT got = 0;
    const FSIZE_t size = f_size(&f);
    f_read(&f, buf, sizeof buf - 1, &got);
    f_close(&f);
    buf[got] = 0;
    for (UINT i = 0; i < got; ++i)   // keep the terminal readable
        if ((unsigned char)buf[i] < 32 && buf[i] != '\n' && buf[i] != '\t') buf[i] = buf[i] == '\r' ? ' ' : '.';
    Out(print, ctx, buf);
    if (got && buf[got - 1] != '\n') Out(print, ctx, "\n");
    if (size > got) Outf(print, ctx, "... (%lu more bytes)\n", (unsigned long)(size - got));
}

bool CopyFile(const char *from, const char *to, XdosShellPrint print, void *ctx)
{
    FIL in, out;
    FRESULT r = f_open(&in, from, FA_READ);
    if (r != FR_OK) { Outf(print, ctx, "cp: %s\n", Error(r)); return false; }
    r = f_open(&out, to, FA_WRITE | FA_CREATE_ALWAYS);
    if (r != FR_OK) { f_close(&in); Outf(print, ctx, "cp: %s\n", Error(r)); return false; }
    static char buf[4096];
    UINT got = 0, put = 0;
    bool ok = true;
    while (f_read(&in, buf, sizeof buf, &got) == FR_OK && got) {
        if (f_write(&out, buf, got, &put) != FR_OK || put != got) { ok = false; break; }
    }
    f_close(&in);
    if (f_close(&out) != FR_OK) ok = false;
    if (!ok) Out(print, ctx, "cp: write failed\n");
    return ok;
}

// Destination for cp / mv: into a directory keeps the source name.
void Target(const char *src, const char *dstArg, char *fat, unsigned size)
{
    char v[128];
    Resolve(dstArg, v, sizeof v);
    if (IsDir(v)) {
        const char *leaf = src;
        for (const char *p = src; *p; ++p) if (*p == '/') leaf = p + 1;
        char joined[160];
        snprintf(joined, sizeof joined, "%s/%s", strcmp(v, "/") ? v : "", leaf);
        ToFat(joined, fat, size);
    } else {
        ToFat(v, fat, size);
    }
}

bool PeriodicLine(const char *line)
{
    return !strncmp(line, "[NET]", 5) || !strncmp(line, "[PROF]", 6) || !strncmp(line, "[LVDIR]", 7);
}

// Print log bytes [from, to) as lines (drops a partial first line after an overrun).
void PrintLog(XdosShellPrint print, void *ctx, unsigned from, unsigned to, bool quiet)
{
    static char chunk[2048];
    unsigned used = 0;
    char line[512];
    unsigned lineLen = 0;
    for (unsigned i = from; i != to; ++i) {
        const char c = logRing[i & (kLogBytes - 1)];
        if (c == '\r') continue;
        if (lineLen < sizeof line - 2) line[lineLen++] = c;
        if (c != '\n') continue;
        line[lineLen] = 0;
        if (!(quiet && PeriodicLine(line))) {
            if (used + lineLen >= sizeof chunk) { chunk[used] = 0; Out(print, ctx, chunk); used = 0; }
            memcpy(chunk + used, line, lineLen);
            used += lineLen;
        }
        lineLen = 0;
    }
    chunk[used] = 0;
    Out(print, ctx, chunk);
}

const char kHelp[] =
    "XDOS shell (Linux style). Paths: / = SD card, /usb = USB drive, ~ = /XDOS\n"
    "  ls [-l] [path]     list files          cd [path]       change directory\n"
    "  pwd                current directory   cat FILE        show a text file\n"
    "  mkdir DIR          make a directory    rmdir DIR       remove an empty directory\n"
    "  rm FILE            delete a file       touch FILE      create an empty file\n"
    "  cp SRC DST         copy a file         mv SRC DST      move / rename\n"
    "  echo TEXT [> FILE | >> FILE]           df              free space\n"
    "  ps                 running XAPPs       uptime          time since boot\n"
    "  uname [-a]         system name         clear           clear the screen\n"
    "  dmesg [-q]         console log (what XDOS sends to the UART; -q hides the 5 s statistics)\n"
    "  log on [-q] | log off                  follow the console log live in Terminal\n"
    "XDOS commands still work: NET, MODE, LANG, FILE ..., browse URL, usb ... (HELP for the UART list)\n";

} // namespace

void XdosLogAppend(const void *data, unsigned length)
{
    if (!data || !length) return;
    if (length > kLogBytes) {
        data = static_cast<const char *>(data) + (length - kLogBytes);
        length = kLogBytes;
    }
    const unsigned at = __atomic_fetch_add(&logHead, length, __ATOMIC_ACQ_REL);
    const char *p = static_cast<const char *>(data);
    for (unsigned i = 0; i < length; ++i) logRing[(at + i) & (kLogBytes - 1)] = p[i];
}

void XdosShellPump(XdosShellPrint print, void *ctx)
{
    if (!following) return;
    unsigned head = __atomic_load_n(&logHead, __ATOMIC_ACQUIRE);
    if (head - followPos > kLogBytes) followPos = head - kLogBytes;   // overrun: skip ahead
    // Only whole lines; at most 2 KiB per call so the UI stays responsive.
    unsigned end = followPos;
    for (unsigned i = followPos; i != head && i - followPos < 2048; ++i)
        if (logRing[i & (kLogBytes - 1)] == '\n') end = i + 1;
    if (end == followPos) return;
    PrintLog(print, ctx, followPos, end, followQuiet);
    followPos = end;
}

bool XdosShellRun(const char *text, XdosShellPrint print, void *ctx)
{
    if (!text) return false;
    char line[256];
    snprintf(line, sizeof line, "%s", text);
    char *argv[8];
    char copy[256];
    snprintf(copy, sizeof copy, "%s", line);
    const unsigned argc = Split(copy, argv, 8);
    if (!argc) return false;
    const char *cmd = argv[0];
    static const char *const known[] = {"help", "ls", "cd", "pwd", "cat", "mkdir", "rmdir", "rm",
        "touch", "cp", "mv", "echo", "df", "ps", "uptime", "uname", "clear", "dmesg", "log"};
    bool isShell = false;
    for (const char *k : known) if (!strcmp(cmd, k)) isShell = true;   // lower case only
    if (!isShell) return false;

    Outf(print, ctx, "xdos:%s$ %s\n", cwd, line);
    char v[128], fat[200];
    if (!strcmp(cmd, "help")) {
        Out(print, ctx, kHelp);
    } else if (!strcmp(cmd, "ls")) {
        bool longFormat = false;
        const char *path = nullptr;
        for (unsigned i = 1; i < argc; ++i) {
            if (argv[i][0] == '-') longFormat = longFormat || strchr(argv[i], 'l');
            else path = argv[i];
        }
        Ls(print, ctx, path, longFormat);
    } else if (!strcmp(cmd, "cd")) {
        const char *path = argc > 1 ? argv[1] : "~";
        if (!Resolve(path, v, sizeof v) || !IsDir(v)) Outf(print, ctx, "cd: %s: No such directory\n", path);
        else snprintf(cwd, sizeof cwd, "%s", v);
    } else if (!strcmp(cmd, "pwd")) {
        Outf(print, ctx, "%s\n", cwd);
    } else if (!strcmp(cmd, "cat")) {
        if (argc < 2) Out(print, ctx, "usage: cat FILE\n");
        for (unsigned i = 1; i < argc; ++i) Cat(print, ctx, argv[i]);
    } else if (!strcmp(cmd, "mkdir") || !strcmp(cmd, "rmdir") || !strcmp(cmd, "rm") || !strcmp(cmd, "touch")) {
        if (argc < 2) Outf(print, ctx, "usage: %s NAME\n", cmd);
        for (unsigned i = 1; i < argc; ++i) {
            if (argv[i][0] == '-') continue;                        // rm -f etc.: ignored
            if (!Resolve(argv[i], v, sizeof v) || !strcmp(v, "/") || (IsUsb(v) && !v[4])) {
                Outf(print, ctx, "%s: %s: not allowed\n", cmd, argv[i]);
                continue;
            }
            ToFat(v, fat, sizeof fat);
            FRESULT r = FR_OK;
            if (!strcmp(cmd, "mkdir")) r = f_mkdir(fat);
            else if (!strcmp(cmd, "touch")) {
                FIL f;
                r = f_open(&f, fat, FA_OPEN_ALWAYS | FA_WRITE);
                if (r == FR_OK) f_close(&f);
            } else {
                FILINFO info{};
                r = f_stat(fat, &info);
                const bool dir = r == FR_OK && (info.fattrib & AM_DIR);
                if (r == FR_OK && dir != !strcmp(cmd, "rmdir"))
                    Outf(print, ctx, "%s: %s: %s\n", cmd, argv[i], dir ? "is a directory (use rmdir)" : "not a directory");
                else if (r == FR_OK) r = f_unlink(fat);   // FatFs removes only empty directories
                if (r == FR_OK) continue;
            }
            if (r != FR_OK) Outf(print, ctx, "%s: %s: %s\n", cmd, argv[i], Error(r));
        }
    } else if (!strcmp(cmd, "cp") || !strcmp(cmd, "mv")) {
        if (argc != 3) { Outf(print, ctx, "usage: %s SRC DST\n", cmd); return true; }
        char src[200], dst[200];
        if (!Resolve(argv[1], v, sizeof v)) { Out(print, ctx, "bad path\n"); return true; }
        ToFat(v, src, sizeof src);
        Target(v, argv[2], dst, sizeof dst);
        if (!strcmp(cmd, "cp")) CopyFile(src, dst, print, ctx);
        else {
            const bool sameDrive = (!strncmp(src, "USB:", 4)) == (!strncmp(dst, "USB:", 4));
            FRESULT r = sameDrive ? f_rename(src, dst) : FR_INVALID_DRIVE;
            if (r == FR_INVALID_DRIVE) {                     // across drives: copy + delete
                if (CopyFile(src, dst, print, ctx)) f_unlink(src);
            } else if (r != FR_OK) Outf(print, ctx, "mv: %s\n", Error(r));
        }
    } else if (!strcmp(cmd, "echo")) {
        // echo TEXT [> FILE | >> FILE] (text from the original line keeps its spaces)
        const char *rest = line + 4;
        while (*rest == ' ') ++rest;
        const char *redirect = strchr(rest, '>');
        if (!redirect) { Outf(print, ctx, "%s\n", rest); return true; }
        const bool append = redirect[1] == '>';
        char body[200];
        unsigned n = unsigned(redirect - rest);
        while (n && rest[n - 1] == ' ') --n;
        if (n >= sizeof body - 2) n = sizeof body - 2;
        memcpy(body, rest, n);
        body[n++] = '\n';
        body[n] = 0;
        const char *name = redirect + (append ? 2 : 1);
        while (*name == ' ') ++name;
        if (!*name || !Resolve(name, v, sizeof v)) { Out(print, ctx, "echo: missing file name\n"); return true; }
        ToFat(v, fat, sizeof fat);
        FIL f;
        FRESULT r = f_open(&f, fat, FA_WRITE | (append ? FA_OPEN_APPEND : FA_CREATE_ALWAYS));
        UINT put = 0;
        if (r == FR_OK) { r = f_write(&f, body, n, &put); f_close(&f); }
        if (r != FR_OK) Outf(print, ctx, "echo: %s\n", Error(r));
    } else if (!strcmp(cmd, "df")) {
        static const char *const drives[][2] = {{"SD:", "/"}, {"USB:", "/usb"}};
        Out(print, ctx, "Drive       Size MB    Free MB\n");
        for (const auto &d : drives) {
            DWORD freeClusters = 0;
            FATFS *fs = nullptr;
            if (f_getfree(d[0], &freeClusters, &fs) != FR_OK || !fs) continue;
            const unsigned long long cluster = (unsigned long long)fs->csize * 512;
            Outf(print, ctx, "%-8s %10lu %10lu\n", d[1],
                 (unsigned long)(((unsigned long long)(fs->n_fatent - 2) * cluster) >> 20),
                 (unsigned long)(((unsigned long long)freeClusters * cluster) >> 20));
        }
    } else if (!strcmp(cmd, "ps")) {
        Out(print, ctx, "SLOT  NAME\n");
        unsigned n = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const XdosIpcEndpoint ep = xdos_ipc_endpoint(i);
            char name[24];
            if (!ep.generation || xdos_ipc_name_of(ep, name)) continue;
            Outf(print, ctx, "%4u  %s\n", i, name[0] ? name : "(no name)");
            ++n;
        }
        if (!n) Out(print, ctx, "(no XAPP running)\n");
    } else if (!strcmp(cmd, "uptime")) {
        const unsigned s = CTimer::GetClockTicks() / 1000000;
        Outf(print, ctx, "up %u:%02u:%02u\n", s / 3600, (s / 60) % 60, s % 60);
    } else if (!strcmp(cmd, "uname")) {
        Out(print, ctx, argc > 1 ? "XDOS V0.6.2-RC3 armv7l Raspberry Pi 3 (Circle, LVGL 9)\n" : "XDOS\n");
    } else if (!strcmp(cmd, "clear")) {
        return false;   // the older handler clears the Terminal text
    } else if (!strcmp(cmd, "dmesg")) {
        const bool quiet = argc > 1 && !strcmp(argv[1], "-q");
        const unsigned head = __atomic_load_n(&logHead, __ATOMIC_ACQUIRE);
        // The Terminal keeps 8 KiB of text: show the last ~6 KiB of the log.
        unsigned from = head > 6000 ? head - 6000 : 0;
        while (from != head && from && logRing[(from - 1) & (kLogBytes - 1)] != '\n') ++from;
        PrintLog(print, ctx, from, head, quiet);
    } else if (!strcmp(cmd, "log")) {
        if (argc > 1 && !strcmp(argv[1], "on")) {
            following = true;
            followQuiet = argc > 2 && !strcmp(argv[2], "-q");
            followPos = __atomic_load_n(&logHead, __ATOMIC_ACQUIRE);
            Out(print, ctx, followQuiet ? "Following the console log (statistics hidden). log off to stop.\n"
                                        : "Following the console log. log off to stop.\n");
        } else if (argc > 1 && !strcmp(argv[1], "off")) {
            following = false;
            Out(print, ctx, "Console log off.\n");
        } else {
            Outf(print, ctx, "log is %s. Usage: log on [-q] | log off\n", following ? "on" : "off");
        }
    }
    return true;
}
