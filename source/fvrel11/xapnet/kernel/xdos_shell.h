// 0123 Terminal shell (user 2026-11-25 21:49 / 21:59): Linux-style commands (cd, ls, help ...)
// and the debug console log (everything sent to the UART) shown in Terminal.
// Terminal 的 Linux 風格命令列，以及把原本送到 UART 的訊息顯示在 Terminal。
#ifndef XDOS_SHELL_H
#define XDOS_SHELL_H

typedef void (*XdosShellPrint)(void *ctx, const char *text);

// Any core: copy console output into the log ring (called by the UART device's Write).
void XdosLogAppend(const void *data, unsigned length);

// Core 0: run one Terminal line. Returns false when it is not a shell command, so the
// caller can try the older XDOS commands.
bool XdosShellRun(const char *line, XdosShellPrint print, void *ctx);

// Core 0, called often (Terminal refresh): prints new log lines while "log on" is active.
void XdosShellPump(XdosShellPrint print, void *ctx);

#endif
