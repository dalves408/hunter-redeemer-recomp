// Memory units for Hunter: The Reckoning - Redeemer (app/memcard.h): a card in each controller is a folder on the PC.
//
// The game's XMountMU (0x2A8872) and XUnmountMU (0x2A89A4) run as recompiled; they reach the memory unit's USB
// device through MU_CreateDeviceObject (0x2A8E31) and MU_CloseDeviceObject (0x2A8DC4), which these replace: the
// card's folder becomes the device \Device\MU_<port * 2 + slot>, and XMountMU maps its drive letter (F: is
// controller 1's top slot) onto it as on the console. The game's MemoryCard class finds the cards through
// XGetDevices (xapi.cpp: the memory units follow the controllers) and their space through GetDiskFreeSpaceEx (an
// 8 MB card, kernel::MountDevice).

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "app/memcard.h"
#include "core/log.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

namespace {

constexpr uint32_t kDeviceNotConnected = 0xC000009D;

std::string DeviceName(uint32_t port, uint32_t slot) {
    char name[24];
    std::snprintf(name, sizeof(name), "\\Device\\MU_%u", port * 2 + slot);
    return name;
}

}  // namespace

// NTSTATUS MU_CreateDeviceObject(port, slot, ANSI_STRING* device_name), stdcall
X86_FUNC(sub_002A8E31) {
    (void)base;
    kernel::Args a{ctx};
    uint32_t port = a[0], slot = a[1], name = a[2];
    std::string dir = port < 4 && slot == 0 ? app::memcard::Folder(int(port)) : std::string();
    if (dir.empty()) {
        kernel::Return(ctx, kDeviceNotConnected, 3);
        return;
    }
    std::string dev = DeviceName(port, slot);
    kernel::MountDevice(dev, dir, app::memcard::Capacity(dir));
    uint16_t max = kernel::R16(name + 2);
    uint32_t buf = kernel::R32(name + 4);
    uint16_t len = uint16_t(std::min<size_t>(dev.size(), max ? max - 1u : 0u));
    std::memcpy(kernel::HostPtr(buf), dev.data(), len);
    *static_cast<char*>(kernel::HostPtr(buf + len)) = 0;
    kernel::W16(name, len);
    // the game looks at a card every few seconds: said once per card
    static std::string said[4];
    if (said[port] != dir) {
        LOGR("memcard: controller %u has a memory unit (%s)", port + 1, dir.c_str());
        said[port] = dir;
    }
    kernel::Return(ctx, 0, 3);
}

// void MU_CloseDeviceObject(port, slot), stdcall
X86_FUNC(sub_002A8DC4) {
    (void)base;
    kernel::Args a{ctx};
    uint32_t port = a[0], slot = a[1];
    kernel::UnmountDevice(DeviceName(port, slot));
    kernel::Return(ctx, 0, 2);
}
