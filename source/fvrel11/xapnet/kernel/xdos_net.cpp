// XDOS network API for apps and sketches on any core (R21, see xdos_net_api.h).
//
// Callers on any core only touch per-handle SPSC rings and state words. Core 0 runs
// one manager task (spawns per-handle tasks for new requests) and one Circle task per
// handle, which makes the blocking CSocket / CDNSClient calls.
#include "xdos_net_api.h"
#include <circle/net/netsubsystem.h>
#include <circle/net/socket.h>
#include <circle/net/in.h>
#include <circle/net/dnsclient.h>
#include <circle/net/ipaddress.h>
#include <circle/sched/task.h>
#include <circle/sched/scheduler.h>
#include <circle/synchronize.h>
#include <circle/net/netconfig.h>
#include <circle/string.h>
#include <string.h>

extern "C" int xdos_v2_slot_of(const void *address);

namespace {
constexpr unsigned kHandles = 8;
constexpr unsigned kRing = 4096;            // power of two
constexpr unsigned kDgrams = 4, kDgramBytes = 1472;

enum Kind : int { Free = 0, Tcp, Listener, Udp, Dns };
enum Phase : int { Idle = 0, Requested, Running, Closing };

struct Ring {
    volatile u32 head = 0, tail = 0;         // head: producer, tail: consumer
    u8 data[kRing];
    unsigned Used() const { return head - tail; }
    unsigned Space() const { return kRing - Used(); }
    unsigned Put(const u8 *p, unsigned n)
    {
        if (n > Space()) n = Space();
        for (unsigned i = 0; i < n; ++i) data[(head + i) & (kRing - 1)] = p[i];
        DataMemBarrier();
        head += n;
        return n;
    }
    unsigned Get(u8 *p, unsigned n)
    {
        if (n > Used()) n = Used();
        for (unsigned i = 0; i < n; ++i) p[i] = data[(tail + i) & (kRing - 1)];
        DataMemBarrier();
        tail += n;
        return n;
    }
};

struct Dgram { u8 ip[4]; u16 port; u16 len; u8 data[kDgramBytes]; };
struct DgramQueue {
    volatile u32 head = 0, tail = 0;
    Dgram slot[kDgrams];
    bool Full() const { return head - tail >= kDgrams; }
    bool Empty() const { return head == tail; }
};

struct Handle {
    volatile int kind = Free;
    volatile int phase = Idle;
    volatile int state = 0;                  // TCP: 0 connecting, 1 connected, <0 error; DNS: 0/1/<0
    volatile int closeRequested = 0;
    int owner = -1;                          // V2 slot of the opener (-1: kernel / unknown)
    u8 ip[4] = {};
    u16 port = 0;
    char host[64] = {};
    CSocket *socket = nullptr;               // core 0 only
    int listener = -1;                       // accepted handle: its listener
    volatile int acceptReady = 0;            // listener: a handle waits for accept()
    Ring rx, tx;
    DgramQueue urx, utx;
};

Handle handles[kHandles];
CNetSubSystem *net;
volatile u32 claimLock;

void Lock() { while (__atomic_exchange_n(&claimLock, 1, __ATOMIC_ACQUIRE)) {} }
void Unlock() { __atomic_store_n(&claimLock, 0, __ATOMIC_RELEASE); }

int Claim(int kind, const void *caller)
{
    Lock();
    for (unsigned i = 0; i < kHandles; ++i) {
        Handle &h = handles[i];
        if (h.kind != Free) continue;
        h.phase = Idle;
        h.state = 0;
        h.closeRequested = 0;
        h.socket = nullptr;
        h.listener = -1;
        h.acceptReady = 0;
        h.rx.head = h.rx.tail = h.tx.head = h.tx.tail = 0;
        h.urx.head = h.urx.tail = h.utx.head = h.utx.tail = 0;
        h.owner = caller ? xdos_v2_slot_of(caller) : -1;
        h.kind = kind;
        Unlock();
        return (int)i;
    }
    Unlock();
    return XDOS_NET_EBUSY;
}

Handle *Get(int id, int kind)
{
    if (id < 0 || id >= (int)kHandles) return nullptr;
    Handle &h = handles[id];
    return h.kind == kind ? &h : nullptr;
}

void Request(Handle &h)
{
    DataMemBarrier();
    h.phase = Requested;
}

// ---- core 0 side -----------------------------------------------------------------
class CHandleTask : public CTask {
public:
    explicit CHandleTask(unsigned id) : CTask(16 * 1024), id_(id) {}
    void Run() override;
private:
    void RunTcp(Handle &h);
    void RunListener(Handle &h);
    void RunUdp(Handle &h);
    void RunDns(Handle &h);
    unsigned id_;
};

void Pump(Handle &h)                          // TCP data in both directions
{
    // 0190: one CSocket::Receive returns one whole TCP segment and silently drops what does
    // not fit the buffer. With 1024 bytes every larger segment lost its tail (internet radio:
    // ~10 bytes cut from each ~1034-byte segment, so the MP3 never synced). A segment is at
    // most one Ethernet frame (< 1600 bytes). / 緩衝要裝得下整個 TCP 段，否則尾端被丟掉。
    u8 buffer[2048];
    unsigned pending = 0, offset = 0;
    while (!h.closeRequested || h.tx.Used()) {
        bool busy = false;
        if (h.tx.Used()) {
            const unsigned n = h.tx.Get(buffer, sizeof buffer);
            if (h.socket->Send(buffer, n, 0) < 0) { h.state = XDOS_NET_ECLOSED; return; }
            busy = true;
            continue;
        }
        if (!pending) {
            const int n = h.socket->Receive(buffer, sizeof buffer, MSG_DONTWAIT);
            if (n < 0) { h.state = XDOS_NET_ECLOSED; return; }
            pending = (unsigned)n;
            offset = 0;
            busy = n > 0;
        }
        if (pending) {
            const unsigned put = h.rx.Put(buffer + offset, pending);
            offset += put;
            pending -= put;
            busy |= put > 0;
        }
        if (!busy) CScheduler::Get()->MsSleep(2);
        else CScheduler::Get()->Yield();
    }
}

void CHandleTask::RunTcp(Handle &h)
{
    if (!h.socket) {                          // client: connect here (blocking)
        h.socket = new CSocket(net, IPPROTO_TCP);
        CIPAddress ip(h.ip);
        if (!h.socket || h.socket->Connect(ip, h.port) < 0) { h.state = XDOS_NET_EFAIL; return; }
    }
    h.state = 1;
    Pump(h);
}

void CHandleTask::RunListener(Handle &h)
{
    h.socket = new CSocket(net, IPPROTO_TCP);
    if (!h.socket || h.socket->Bind(h.port) < 0 || h.socket->Listen() < 0) { h.state = XDOS_NET_EFAIL; return; }
    h.state = 1;
    while (!h.closeRequested) {
        if (h.acceptReady >= 0 && h.acceptReady) { CScheduler::Get()->MsSleep(5); continue; }
        CIPAddress ip;
        u16 port = 0;
        CSocket *peer = h.socket->Accept(&ip, &port);     // blocking
        if (!peer) continue;
        const int id = Claim(Tcp, nullptr);
        if (id < 0) { delete peer; continue; }
        Handle &c = handles[id];
        c.owner = h.owner;
        c.socket = peer;
        ip.CopyTo(c.ip);
        c.port = port;
        c.listener = (int)id_;
        c.state = 1;
        Request(c);                            // manager starts its pump task
        h.acceptReady = id + 1;                // accept() takes it
    }
}

void CHandleTask::RunUdp(Handle &h)
{
    h.socket = new CSocket(net, IPPROTO_UDP);
    if (!h.socket || h.socket->Bind(h.port) < 0) { h.state = XDOS_NET_EFAIL; return; }
    h.state = 1;
    Dgram in;
    while (!h.closeRequested) {
        bool busy = false;
        if (!h.utx.Empty()) {
            Dgram &d = h.utx.slot[h.utx.tail % kDgrams];
            CIPAddress ip(d.ip);
            h.socket->SendTo(d.data, d.len, 0, ip, d.port);
            DataMemBarrier();
            ++h.utx.tail;
            busy = true;
        }
        if (!h.urx.Full()) {
            CIPAddress ip;
            u16 port = 0;
            const int n = h.socket->ReceiveFrom(in.data, sizeof in.data, MSG_DONTWAIT, &ip, &port);
            if (n > 0) {
                Dgram &d = h.urx.slot[h.urx.head % kDgrams];
                memcpy(d.data, in.data, n);
                d.len = (u16)n;
                ip.CopyTo(d.ip);
                d.port = port;
                DataMemBarrier();
                ++h.urx.head;
                busy = true;
            }
        }
        if (!busy) CScheduler::Get()->MsSleep(2);
    }
}

void CHandleTask::RunDns(Handle &h)
{
    CDNSClient dns(net);
    CIPAddress ip;
    if (dns.Resolve(h.host, &ip)) { ip.CopyTo(h.ip); DataMemBarrier(); h.state = 1; }
    else h.state = XDOS_NET_EFAIL;
}

void CHandleTask::Run()
{
    Handle &h = handles[id_];
    switch (h.kind) {
    case Tcp: RunTcp(h); break;
    case Listener: RunListener(h); break;
    case Udp: RunUdp(h); break;
    case Dns: RunDns(h); break;
    default: break;
    }
    // DNS results stay readable until poll/close; sockets end here.
    if (h.kind == Dns && !h.closeRequested) {
        while (!h.closeRequested) CScheduler::Get()->MsSleep(20);
    }
    while (!h.closeRequested) CScheduler::Get()->MsSleep(20);   // keep state for the caller
    delete h.socket;
    h.socket = nullptr;
    h.phase = Idle;
    DataMemBarrier();
    h.kind = Free;
}

class CNetManager : public CTask {
public:
    void Run() override
    {
        for (;;) {
            for (unsigned i = 0; i < kHandles; ++i) {
                Handle &h = handles[i];
                if (h.phase != Requested) continue;
                h.phase = Running;
                if (!new CHandleTask(i)) { h.state = XDOS_NET_EFAIL; h.phase = Idle; }
            }
            CScheduler::Get()->MsSleep(2);
        }
    }
};
} // namespace

// Kernel side: called on core 0 once the network subsystem is initialized.
extern "C" void xdos_net_attach(CNetSubSystem *subsystem)
{
    if (net || !subsystem) return;
    net = subsystem;
    new CNetManager;
}

// Kernel side: close every handle an app left open (its slot is being released).
extern "C" void xdos_net_release_slot(int slot)
{
    for (unsigned i = 0; i < kHandles; ++i)
        if (handles[i].kind != Free && handles[i].owner == slot) handles[i].closeRequested = 1;
}

// ---- any core ------------------------------------------------------------------
extern "C" int xdos_net_ready(void)
{
    return net && net->IsRunning() ? 1 : 0;
}

extern "C" void xdos_net_local_ip(uint8_t ip[4])
{
    memset(ip, 0, 4);
    if (net && net->IsRunning()) net->GetConfig()->GetIPAddress()->CopyTo(ip);
}

// UART "@XDOS NET" (network changes, user 2026-11-23): current address so the PC
// tools can find the Pi when the LAN changed. Core 0.
extern "C" unsigned xdos_net_describe(char *out, unsigned size)
{
    if (!out || size < 16) return 0;
    if (!net) { strncpy(out, "up=0 init=0", size); out[size - 1] = 0; return strlen(out); }
    CNetConfig *c = net->GetConfig();
    uint8_t ip[4] = {}, gw[4] = {};
    c->GetIPAddress()->CopyTo(ip);
    if (c->GetDefaultGateway()) c->GetDefaultGateway()->CopyTo(gw);
    const uint8_t *m = c->GetNetMask();
    CString s;
    s.Format("up=%u mode=%s ip=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u",
             net->IsRunning() ? 1U : 0U, c->IsDHCPUsed() ? "dhcp" : "static",
             ip[0], ip[1], ip[2], ip[3], m ? m[0] : 0, m ? m[1] : 0, m ? m[2] : 0, m ? m[3] : 0,
             gw[0], gw[1], gw[2], gw[3]);
    strncpy(out, (const char *)s, size); out[size - 1] = 0;
    return strlen(out);
}

extern "C" int xdos_dns_start(const char *host)
{
    if (!xdos_net_ready()) return XDOS_NET_EDOWN;
    if (!host || strlen(host) >= sizeof handles[0].host) return XDOS_NET_EFAIL;
    const int id = Claim(Dns, __builtin_return_address(0));
    if (id < 0) return id;
    strcpy(handles[id].host, host);
    Request(handles[id]);
    return id;
}

extern "C" int xdos_dns_poll(int query, uint8_t ip[4])
{
    Handle *h = Get(query, Dns);
    if (!h) return XDOS_NET_EBADF;
    const int state = h->state;
    if (state == 0) return 0;
    if (state > 0) memcpy(ip, h->ip, 4);
    h->closeRequested = 1;                    // one answer per query
    return state;
}

extern "C" int xdos_tcp_open(const uint8_t ip[4], uint16_t port)
{
    if (!xdos_net_ready()) return XDOS_NET_EDOWN;
    const int id = Claim(Tcp, __builtin_return_address(0));
    if (id < 0) return id;
    memcpy(handles[id].ip, ip, 4);
    handles[id].port = port;
    Request(handles[id]);
    return id;
}

extern "C" int xdos_tcp_state(int id)
{
    Handle *h = Get(id, Tcp);
    if (!h) return XDOS_NET_EBADF;
    if (h->state < 0 && h->rx.Used()) return 1;   // still data to read
    return h->state;
}

extern "C" int xdos_tcp_send(int id, const void *data, unsigned len)
{
    Handle *h = Get(id, Tcp);
    if (!h || h->closeRequested) return XDOS_NET_EBADF;
    if (h->state < 0) return h->state;
    return (int)h->tx.Put(static_cast<const u8 *>(data), len);
}

extern "C" int xdos_tcp_available(int id)
{
    Handle *h = Get(id, Tcp);
    return h ? (int)h->rx.Used() : XDOS_NET_EBADF;
}

extern "C" int xdos_tcp_recv(int id, void *buffer, unsigned len)
{
    Handle *h = Get(id, Tcp);
    if (!h) return XDOS_NET_EBADF;
    const unsigned n = h->rx.Get(static_cast<u8 *>(buffer), len);
    if (!n && h->state < 0) return XDOS_NET_ECLOSED;
    return (int)n;
}

extern "C" void xdos_tcp_close(int id)
{
    if (Handle *h = Get(id, Tcp)) h->closeRequested = 1;
    else if (Handle *l = Get(id, Listener)) l->closeRequested = 1;
}

extern "C" int xdos_tcp_listen(uint16_t port)
{
    if (!xdos_net_ready()) return XDOS_NET_EDOWN;
    const int id = Claim(Listener, __builtin_return_address(0));
    if (id < 0) return id;
    handles[id].port = port;
    Request(handles[id]);
    return id;
}

extern "C" int xdos_tcp_accept(int listener)
{
    Handle *h = Get(listener, Listener);
    if (!h) return XDOS_NET_EBADF;
    const int ready = h->acceptReady;
    if (ready <= 0) return -1;
    h->acceptReady = 0;
    return ready - 1;
}

extern "C" int xdos_udp_open(uint16_t local_port)
{
    if (!xdos_net_ready()) return XDOS_NET_EDOWN;
    const int id = Claim(Udp, __builtin_return_address(0));
    if (id < 0) return id;
    handles[id].port = local_port;
    Request(handles[id]);
    return id;
}

extern "C" int xdos_udp_sendto(int id, const uint8_t ip[4], uint16_t port, const void *data, unsigned len)
{
    Handle *h = Get(id, Udp);
    if (!h || h->closeRequested) return XDOS_NET_EBADF;
    if (h->state < 0) return h->state;
    if (h->utx.Full()) return 0;
    if (len > kDgramBytes) len = kDgramBytes;
    Dgram &d = h->utx.slot[h->utx.head % kDgrams];
    memcpy(d.ip, ip, 4);
    d.port = port;
    d.len = (u16)len;
    memcpy(d.data, data, len);
    DataMemBarrier();
    ++h->utx.head;
    return (int)len;
}

extern "C" int xdos_udp_recvfrom(int id, void *buffer, unsigned len, uint8_t ip[4], uint16_t *port)
{
    Handle *h = Get(id, Udp);
    if (!h) return XDOS_NET_EBADF;
    if (h->urx.Empty()) return 0;
    Dgram &d = h->urx.slot[h->urx.tail % kDgrams];
    const unsigned n = d.len < len ? d.len : len;
    memcpy(buffer, d.data, n);
    if (ip) memcpy(ip, d.ip, 4);
    if (port) *port = d.port;
    DataMemBarrier();
    ++h->urx.tail;
    return (int)n;
}

extern "C" void xdos_udp_close(int id)
{
    if (Handle *h = Get(id, Udp)) h->closeRequested = 1;
}
