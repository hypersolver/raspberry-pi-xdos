// 0088 host test for kernel/xdos_bootcheck.h: RUNNING.FLG classification and the SD write
// probe, with FatFs errors injected (Codex review of 0081/0084).
// Build: g++ -std=c++17 -I../kernel bootcheck_test.cpp && ./a.out
#include "xdos_bootcheck.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

enum { FR_DISK_ERR = 1, FR_NOT_READY = 3, FR_DENIED = 7, FR_WRITE_PROTECTED = 10 };

// In-memory file system; every call can be told to fail once.
struct FakeFs {
    std::map<std::string, std::vector<unsigned char>> files;
    std::string open;                       // currently open file
    int failOpenNew = 0, failWrite = 0, failClose = 0, failOpenRead = 0, failRead = 0, failUnlink = 0;
    bool shortWrite = false, corruptRead = false;
    int closes = 0;
    int OpenNew(const char *name) {
        if (failOpenNew) return failOpenNew;
        if (files.count(name)) return XdosFrExist;
        files[name]; open = name; return XdosFrOk;
    }
    int Write(const void *p, unsigned n, unsigned &w) {
        if (failWrite) { w = 0; return failWrite; }
        w = shortWrite ? n / 2 : n;
        auto &f = files[open]; f.assign((const unsigned char *)p, (const unsigned char *)p + w); return XdosFrOk;
    }
    int Close() { ++closes; return failClose && closes == 1 ? failClose : XdosFrOk; }
    int OpenRead(const char *name) {
        if (failOpenRead) return failOpenRead;
        if (!files.count(name)) return XdosFrNoFile;
        open = name; return XdosFrOk;
    }
    int Read(void *p, unsigned n, unsigned &g) {
        if (failRead) { g = 0; return failRead; }
        auto &f = files[open]; g = f.size() < n ? (unsigned)f.size() : n;
        memcpy(p, f.data(), g); if (corruptRead && g) ((unsigned char *)p)[g / 2] ^= 0x40; return XdosFrOk;
    }
    int Unlink(const char *name) {
        if (failUnlink) return failUnlink;
        return files.erase(name) ? XdosFrOk : XdosFrNoFile;
    }
};

static int fails = 0;
static void Check(const char *what, bool ok) { printf("%-60s %s\n", what, ok ? "OK" : "FAIL"); if (!ok) ++fails; }

int main()
{
    // RUNNING.FLG: Codex's table (exists -> warning, FR_NO_FILE -> OK, errors -> unknown).
    Check("flag present -> Unclean (warning)", XdosClassifyRunningFlag(XdosFrOk) == XdosShutdown::Unclean);
    Check("FR_NO_FILE -> Clean (no unclean shutdown detected)", XdosClassifyRunningFlag(XdosFrNoFile) == XdosShutdown::Clean);
    Check("FR_DISK_ERR -> Unknown", XdosClassifyRunningFlag(FR_DISK_ERR) == XdosShutdown::Unknown);
    Check("FR_NOT_READY -> Unknown", XdosClassifyRunningFlag(FR_NOT_READY) == XdosShutdown::Unknown);

    unsigned char pattern[512], back[512];
    {   FakeFs fs; auto r = XdosRunWriteProbe(fs, 0x1234, pattern, back);
        Check("healthy card -> Ok, probe created and removed", r.result == XdosProbe::Ok && r.created && r.removed && fs.files.empty()); }
    {   // A file with the first probe name already exists: it must stay untouched.
        FakeFs fs; const char *name = "SD:/XDOS/BCHK1234.TMP";
        fs.files[name] = {1, 2, 3, 4};
        auto r = XdosRunWriteProbe(fs, 0x1234, pattern, back);
        Check("existing same-name file kept byte for byte", fs.files.count(name) && fs.files[name] == std::vector<unsigned char>({1, 2, 3, 4}));
        Check("... probe used another name and passed", r.result == XdosProbe::Ok && strcmp(r.name, name) != 0 && fs.files.size() == 1); }
    {   FakeFs fs; for (unsigned t = 0; t < 8; ++t) { char n[32]; snprintf(n, sizeof n, "SD:/XDOS/BCHK%04X.TMP", (0x10 + t * 7919U) & 0xFFFF); fs.files[n] = {9}; }
        auto r = XdosRunWriteProbe(fs, 0x10, pattern, back);
        Check("8 names taken -> NoFreeName, nothing deleted", r.result == XdosProbe::NoFreeName && !r.created && fs.files.size() == 8); }
    {   FakeFs fs; fs.failOpenNew = FR_WRITE_PROTECTED; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("write-protected card -> CreateFailed, no unlink", r.result == XdosProbe::CreateFailed && !r.created); }
    {   FakeFs fs; fs.failOpenNew = FR_DISK_ERR; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("disk error on create -> CreateFailed", r.result == XdosProbe::CreateFailed); }
    {   FakeFs fs; fs.failWrite = FR_DISK_ERR; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("write error -> WriteFailed, own probe removed", r.result == XdosProbe::WriteFailed && r.removed && fs.files.empty()); }
    {   FakeFs fs; fs.shortWrite = true; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("short write -> WriteFailed", r.result == XdosProbe::WriteFailed && fs.files.empty()); }
    {   FakeFs fs; fs.failClose = FR_DISK_ERR; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("close error after write -> WriteFailed", r.result == XdosProbe::WriteFailed); }
    {   FakeFs fs; fs.failOpenRead = FR_DISK_ERR; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("cannot reopen -> ReadBackFailed, removed", r.result == XdosProbe::ReadBackFailed && r.removed); }
    {   FakeFs fs; fs.failRead = FR_DISK_ERR; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("read error -> ReadBackFailed", r.result == XdosProbe::ReadBackFailed && fs.files.empty()); }
    {   FakeFs fs; fs.corruptRead = true; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("read-back mismatch -> ReadBackFailed", r.result == XdosProbe::ReadBackFailed && fs.files.empty()); }
    {   FakeFs fs; fs.failUnlink = FR_DENIED; auto r = XdosRunWriteProbe(fs, 1, pattern, back);
        Check("cannot delete probe -> CleanupFailed", r.result == XdosProbe::CleanupFailed && !r.removed); }
    printf("%d failure(s)\n", fails);
    return fails;
}
