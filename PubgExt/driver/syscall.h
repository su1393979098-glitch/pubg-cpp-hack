#pragma once
// Minimal replacements for the NtAllocateVirtualMemory wrappers used by the
// original project (only needed to host the copied decrypt stub in RWX memory).
#include <windows.h>
#include <cstdint>

typedef LONG DRV_NTSTATUS;

inline DRV_NTSTATUS SyscallNtAllocateVirtualMemory(HANDLE hProcess, PVOID* baseAddress,
                                                   ULONG_PTR zeroBits, PSIZE_T regionSize,
                                                   ULONG allocationType, ULONG protect)
{
    (void)hProcess; (void)zeroBits;
    void* p = ::VirtualAlloc(*baseAddress, *regionSize, allocationType, protect);
    if (!p)
        return (DRV_NTSTATUS)0xC0000000u;
    *baseAddress = p;
    return 0;
}

inline DRV_NTSTATUS SyscallNtFreeVirtualMemory(HANDLE hProcess, PVOID* baseAddress,
                                               PSIZE_T regionSize, ULONG freeType)
{
    (void)hProcess;
    SIZE_T sz = (regionSize ? *regionSize : 0);
    if (::VirtualFree(*baseAddress, sz, freeType))
        return 0;
    return (DRV_NTSTATUS)0xC0000000u;
}
