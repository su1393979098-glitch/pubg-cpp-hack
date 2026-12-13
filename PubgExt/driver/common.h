#pragma once
// Device / IOCTL definitions of pubg_rw.sys
#include <windows.h>
#include <cstdint>
#include <string>

#define PUBG_RW_DEVICE      L"\\\\.\\WinCacheMgr"
#define PUBG_RW_IOCTL_READ  0x222004
#define PUBG_RW_IOCTL_WRITE 0x222008
#define PUBG_RW_IOCTL_PING  0x22200C
#define PUBG_RW_MAX_XFER    (1024 * 1024)
