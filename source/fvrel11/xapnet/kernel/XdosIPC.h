// XdosIPC - Arduino library for messages between XDOS apps (XAPP V2).  0122
// XDOS 應用程式之間互傳訊息的 Arduino 函式庫。
//
//   #include <XdosIPC.h>
//   void setup() { IPC.begin("Sensor"); }               // name others use to find this app
//   void loop()  {
//       IPC.send("LED Blink", "rate 200");              // to one app (by IPC name or window name)
//       IPC.broadcast("temp 23.5");                     // to every other running app
//       while (IPC.available()) {                       // read the mailbox
//           Serial.println(IPC.from());                 // sender name
//           Serial.println(IPC.text());                 // message as text
//       }
//   }
// Or IPC.onMessage(handler) and call IPC.poll() in loop().
// Messages are up to 64 bytes; each app keeps up to 8 unread messages (send() returns
// false when the receiver's mailbox is full or the app is not running).
#ifndef XDOS_IPC_LIBRARY_H
#define XDOS_IPC_LIBRARY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "xdos_ipc_api.h"

extern "C" int xdos_v2_slot_of(const void *address);

class XdosIPCClass {
public:
    typedef void (*Handler)(const char *from, const uint8_t *data, size_t length);

    // Register this app under `name` (up to 23 characters). Returns false outside an XAPP.
    bool begin(const char *name)
    {
        const int slot = xdos_v2_slot_of(reinterpret_cast<const void *>(this));
        if (slot < 0) return false;
        self_ = xdos_ipc_endpoint(unsigned(slot));
        if (!self_.generation) return false;
        return xdos_ipc_register(unsigned(slot), name ? name : "") == 0;
    }

    bool send(const char *to, const void *data, size_t length)
    {
        XdosIpcEndpoint target;
        if (!self_.generation || length > XDOS_IPC_PAYLOAD || xdos_ipc_find(to, &target)) return false;
        return xdos_ipc_send(self_, target, data, unsigned(length)) == XDOS_IPC_OK;
    }
    bool send(const char *to, const char *text) { return send(to, text, text ? strlen(text) + 1 : 0); }

    // Returns how many apps received it.
    int broadcast(const void *data, size_t length)
    {
        if (!self_.generation || length > XDOS_IPC_PAYLOAD) return 0;
        return xdos_ipc_broadcast(self_, data, unsigned(length));
    }
    int broadcast(const char *text) { return broadcast(text, text ? strlen(text) + 1 : 0); }

    // Take the next message from the mailbox (false when empty).
    bool available()
    {
        if (!self_.generation || xdos_ipc_receive(self_, &message_) != XDOS_IPC_OK) return false;
        if (message_.size < XDOS_IPC_PAYLOAD) message_.data[message_.size] = 0;
        else message_.data[XDOS_IPC_PAYLOAD - 1] = 0;
        if (xdos_ipc_name_of(message_.source, from_)) from_[0] = 0;
        return true;
    }
    const char *from() const { return from_; }
    const uint8_t *data() const { return message_.data; }
    size_t length() const { return message_.size; }
    const char *text() const { return reinterpret_cast<const char *>(message_.data); }
    bool fromIs(const char *name) const
    {
        for (const char *a = from_, *b = name; ; ++a, ++b) {
            char x = *a, y = b ? *b : 0;
            if (x >= 'A' && x <= 'Z') x += 32;
            if (y >= 'A' && y <= 'Z') y += 32;
            if (x != y) return false;
            if (!x) return true;
        }
    }

    void onMessage(Handler handler) { handler_ = handler; }
    // Call from loop(): delivers every waiting message to the onMessage handler.
    void poll()
    {
        while (available()) if (handler_) handler_(from_, message_.data, message_.size);
    }

private:
    // No initializers: the object lives in zeroed .bss (XAPPs run no global constructors).
    XdosIpcEndpoint self_;
    XdosIpcMessage message_;
    char from_[24];
    Handler handler_;
};

static XdosIPCClass IPC;
#endif
