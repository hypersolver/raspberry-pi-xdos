// 0129 TLS core service (user 2026-11-26 02:21 "TLS 要做成核心服務"; chose "核心 API +
// 按需載入模組"). mbedTLS (~200 KB) does not fit below the 0x300000 kernel limit, so the
// kernel keeps only this small front end: xdos_tls_* are kernel exports for every XAPP and
// forward to the TLS service module, loaded into a V2 slot on demand and unloaded when no
// session has been open for 30 s.
// TLS 核心服務：核心只保留轉接層，mbedTLS 放在按需載入的共用模組。
#include "xdos_tls_api.h"
#include "xapp_v2_runtime.h"
#include "xapp_loader_v2.h"
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/string.h>
#include <circle/util.h>

#ifndef XDOS_APP_PREFIX
#define XDOS_APP_PREFIX "Z7"
#endif

extern "C" void xdos_v2_exit(int slot);

namespace {
const char FromTls[] = "TLS";
const char *const ModulePath = "SD:/XDOS/INBOX/" XDOS_APP_PREFIX "TLS.XAPP";
constexpr unsigned IdleUnloadUs = 30U * 1000000U;

const XdosHostApiV1 *host;
const XdosTlsOps *ops;
int slot = -1;
unsigned sessions;
unsigned lastUse;

void Error(char *error, unsigned size, const char *text)
{
    if (error && size) { strncpy(error, text, size - 1); error[size - 1] = 0; }
}

bool Load(char *error, unsigned size)
{
    if (ops && slot >= 0 && XappV2Runtime::Running(slot)) return true;
    ops = nullptr;
    slot = -1;
    if (!host) { Error(error, size, "TLS service not ready"); return false; }
    const unsigned t0 = CTimer::GetClockTicks();
    const int s = XappV2Runtime::Open(ModulePath, host, false, XdosScreen::None);
    if (s < 0) {
        CString text;
        text.Format("TLS service %s: %s", ModulePath, XappLoaderV2::LastError());
        Error(error, size, (const char *)text);
        CLogger::Get()->Write(FromTls, LogWarning, "%s", (const char *)text);
        return false;
    }
    XappV2Runtime::SetName(s, "TLS service");
    if (!ops) {   // entry did not call xdos_tls_provide
        xdos_v2_exit(s);
        Error(error, size, "TLS service module did not register");
        return false;
    }
    slot = s;
    CLogger::Get()->Write(FromTls, LogNotice, "service loaded in slot %d (%u ms)",
                          s, (CTimer::GetClockTicks() - t0) / 1000);
    return true;
}
}

// Called by the main loop (kernel.cpp) once the V2 host API exists. / 主迴圈設定 host API。
void XdosTlsServiceSetHost(const XdosHostApiV1 *api) { host = api; }

// Main loop: unload the module after 30 s without sessions. / 閒置 30 秒後釋放模組。
void XdosTlsServicePoll()
{
    if (slot < 0) return;
    if (!XappV2Runtime::Running(slot)) { ops = nullptr; slot = -1; sessions = 0; return; }
    if (sessions || CTimer::GetClockTicks() - lastUse < IdleUnloadUs) return;
    ops = nullptr;
    xdos_v2_exit(slot);
    CLogger::Get()->Write(FromTls, LogNotice, "service unloaded from slot %d (idle)", slot);
    slot = -1;
}

extern "C" int xdos_tls_provide(const XdosTlsOps *o)
{
    if (!o || o->struct_bytes < sizeof(XdosTlsOps) || !o->open || !o->send || !o->recv ||
        !o->info || !o->close) return -1;
    ops = o;
    return 0;
}

extern "C" unsigned xdos_tls_sessions(void) { return sessions; }

extern "C" XdosTls *xdos_tls_open(void *socket, const char *host_name, unsigned timeout_ms,
                                  int (*alive)(void *ctx), void *ctx, char *error, unsigned error_size)
{
    if (!Load(error, error_size)) return nullptr;
    ++sessions;   // keeps the module loaded while the handshake waits / 握手期間不卸載
    XdosTls *t = ops->open(socket, host_name, timeout_ms, alive, ctx, error, error_size);
    if (!t) --sessions;
    lastUse = CTimer::GetClockTicks();
    return t;
}

extern "C" int xdos_tls_send(XdosTls *t, const void *data, unsigned size)
{
    return t && ops ? ops->send(t, data, size) : -1;
}

extern "C" int xdos_tls_recv(XdosTls *t, void *data, unsigned size)
{
    return t && ops ? ops->recv(t, data, size) : -1;
}

extern "C" const char *xdos_tls_info(XdosTls *t)
{
    return t && ops ? ops->info(t) : "";
}

extern "C" void xdos_tls_close(XdosTls *t)
{
    if (!t || !ops) return;
    ops->close(t);
    if (sessions) --sessions;
    lastUse = CTimer::GetClockTicks();
}
