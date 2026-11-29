// 0088: boot-check decisions without FatFs, so the error paths can be tested on a host
// with injected results (Codex review of 0081/0084). The kernel passes a small adapter
// over FatFs; xapnet/tests/bootcheck_test.cpp passes a fake file system.
// 開機檢查的判斷邏輯，不依賴 FatFs；主機測試可注入任意錯誤碼。
#pragma once

// FatFs result codes used here (same values as fatfs/ff.h FRESULT).
enum : int { XdosFrOk = 0, XdosFrNoFile = 4, XdosFrExist = 8 };

// --- RUNNING.FLG -----------------------------------------------------------------------
enum class XdosShutdown { Clean, Unclean, Unknown };

// f_stat result of RUNNING.FLG -> what the previous session did.
inline XdosShutdown XdosClassifyRunningFlag(int statResult)
{
    if (statResult == XdosFrOk) return XdosShutdown::Unclean;      // flag left behind
    if (statResult == XdosFrNoFile) return XdosShutdown::Clean;    // or a fresh card
    return XdosShutdown::Unknown;                                 // SD read error etc.
}

// --- SD write probe --------------------------------------------------------------------
// Fs must provide:
//   int  OpenNew(const char *name);            // FA_WRITE | FA_CREATE_NEW
//   int  Write(const void *p, unsigned n, unsigned &written);
//   int  Close();
//   int  OpenRead(const char *name);
//   int  Read(void *p, unsigned n, unsigned &got);
//   int  Unlink(const char *name);
// All return FatFs result codes. Only a probe this run created is ever deleted, and an
// existing file is never opened for writing.
enum class XdosProbe { Ok, NoFreeName, CreateFailed, WriteFailed, ReadBackFailed, CleanupFailed };

struct XdosProbeResult {
    XdosProbe result;
    bool created;          // a probe file was created this run
    bool removed;          // ... and deleted again
    char name[32];         // the probe's name (when created)
};

template <class Fs>
XdosProbeResult XdosRunWriteProbe(Fs &fs, unsigned seed, unsigned char (&pattern)[512],
                                 unsigned char (&back)[512])
{
    XdosProbeResult r{XdosProbe::NoFreeName, false, false, {0}};
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < sizeof pattern; ++i) pattern[i] = (unsigned char)(i * 37 + seed);
    for (unsigned tries = 0; tries < 8 && !r.created; ++tries) {
        const unsigned v = (seed + tries * 7919U) & 0xFFFFU;
        char *p = r.name;
        for (const char *s = "SD:/XDOS/BCHK"; *s; ) *p++ = *s++;
        for (int sh = 12; sh >= 0; sh -= 4) *p++ = hex[(v >> sh) & 15];
        for (const char *s = ".TMP"; *s; ) *p++ = *s++;
        *p = 0;
        const int fr = fs.OpenNew(r.name);
        if (fr == XdosFrOk) r.created = true;
        else if (fr != XdosFrExist) { r.result = XdosProbe::CreateFailed; r.name[0] = 0; return r; }
    }
    if (!r.created) { r.name[0] = 0; return r; }                  // eight names all taken

    unsigned n = 0;
    bool ok = fs.Write(pattern, sizeof pattern, n) == XdosFrOk && n == sizeof pattern;
    ok = fs.Close() == XdosFrOk && ok;
    r.result = ok ? XdosProbe::Ok : XdosProbe::WriteFailed;
    if (ok) {
        if (fs.OpenRead(r.name) != XdosFrOk) r.result = XdosProbe::ReadBackFailed;
        else {
            bool same = fs.Read(back, sizeof back, n) == XdosFrOk && n == sizeof back;
            for (unsigned i = 0; same && i < sizeof back; ++i) same = back[i] == pattern[i];
            if (fs.Close() != XdosFrOk) same = false;
            if (!same) r.result = XdosProbe::ReadBackFailed;
        }
    }
    r.removed = fs.Unlink(r.name) == XdosFrOk;
    if (!r.removed && r.result == XdosProbe::Ok) r.result = XdosProbe::CleanupFailed;
    return r;
}

inline const char *XdosProbeText(XdosProbe p)
{
    switch (p) {
    case XdosProbe::Ok: return "write test OK";
    case XdosProbe::NoFreeName: return "write test skipped - no free probe name";
    case XdosProbe::CreateFailed: return "write test FAILED - cannot create a file (read-only card?)";
    case XdosProbe::WriteFailed: return "write test FAILED - write error";
    case XdosProbe::ReadBackFailed: return "write test FAILED - read-back mismatch (failing card?)";
    case XdosProbe::CleanupFailed: return "write test FAILED - probe file not removed";
    }
    return "write test FAILED";
}
