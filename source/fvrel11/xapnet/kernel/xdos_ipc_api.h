#ifndef XDOS_IPC_API_H
#define XDOS_IPC_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* XAPP-to-XAPP messages. Every running XAPP slot has a mailbox of 8 messages of up to
 * 64 bytes. An endpoint is slot + generation, so an endpoint of an app that was closed
 * (and maybe reopened) is refused instead of reaching the new app.
 * 0122: all calls work from any core (they run on core 0); apps can register a name and
 * find each other by it. For Arduino sketches use the XdosIPC library (XdosIPC.h).
 * XAPP 之間傳訊息：每個 slot 有 8 則 × 64 bytes 的信箱；0122 起可在任何核心呼叫並用名稱尋找。 */
#define XDOS_IPC_PAYLOAD 64
typedef struct {
    unsigned slot;
    uint32_t generation;
} XdosIpcEndpoint;
typedef struct {
    XdosIpcEndpoint source;
    unsigned size;
    uint8_t data[XDOS_IPC_PAYLOAD];
} XdosIpcMessage;

enum { XDOS_IPC_OK, XDOS_IPC_INVALID_ENDPOINT, XDOS_IPC_FULL,
       XDOS_IPC_EMPTY, XDOS_IPC_INVALID_PAYLOAD };

/* Zero generation identifies an inactive slot. */
XdosIpcEndpoint xdos_ipc_endpoint(unsigned slot);
int xdos_ipc_send(XdosIpcEndpoint source, XdosIpcEndpoint target,
                  const void *data, unsigned size);
int xdos_ipc_receive(XdosIpcEndpoint receiver, XdosIpcMessage *message);
/* 0122 */
int xdos_ipc_register(unsigned slot, const char *name);         /* 0 ok; name <= 23 chars */
int xdos_ipc_find(const char *name, XdosIpcEndpoint *out);      /* registered or window name */
int xdos_ipc_name_of(XdosIpcEndpoint endpoint, char *out24);    /* 0 ok */
int xdos_ipc_broadcast(XdosIpcEndpoint source, const void *data, unsigned size); /* receivers */
#ifdef __cplusplus
}
#endif
#endif
