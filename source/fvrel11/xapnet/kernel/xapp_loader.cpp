// XAPP V1 loader removed (user 2026-11-23: "移除 V1 載入器"). Every app now ships as an
// XAPP V2 module (XappLoaderV2 / XappV2Runtime). These entry points stay so the kernel
// ABI export list (abi-exports.txt) is unchanged; they refuse every V1 module.
#include "xapp_loader.h"
#include <circle/logger.h>

bool XappLoaderV1::HoldSlot() { return false; }

void XappLoaderV1::ReleaseSlot() {}

XappLoaderV1::Result XappLoaderV1::ExecuteFile(const char *path, const XdosHostApiV1 *, bool)
{
    CLogger::Get()->Write("XAPP", LogWarning, "V1 module refused (V1 loader removed): %s",
                          path ? path : "-");
    return FORMAT_INVALID;
}
