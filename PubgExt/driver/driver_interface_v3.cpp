// driver_interface_v3.cpp
// Implements the driver interface on top of pubg_rw.sys (\\.\WinCacheMgr).
//   IOCTL 0x222004 : read  - in: 24-byte header {u32 pid,u32 flags,u64 va,u64 size} (+payload)
//   IOCTL 0x222008 : write - same layout, payload follows the header
#include "driver_interface_v3.h"
#include "common.h"
#include "../PerfStats.h"

#include <tlhelp32.h>
#include <winternl.h>
#include <psapi.h>
#include <vector>
#include <string>
#include <cstring>
#include <random>
#include <thread>
#include <chrono>

#pragma pack(push, 1)
struct RW_HDR
{
    ULONG     pid;
    ULONG     flags;
    ULONGLONG va;
    ULONGLONG size;
};
#pragma pack(pop)

typedef LONG(WINAPI* pNtQueryInformationProcess)(HANDLE, ULONG, PVOID, ULONG, PULONG);

struct PROCESS_BASIC_INFORMATION_X
{
    PVOID Reserved1;
    PVOID PebBaseAddress;
    PVOID Reserved2[2];
    ULONG_PTR UniqueProcessId;
    PVOID Reserved3;
};

static pNtQueryInformationProcess GetNtQueryInformationProcess()
{
    static pNtQueryInformationProcess fn = nullptr;
    if (!fn)
    {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll)
            fn = (pNtQueryInformationProcess)GetProcAddress(ntdll, "NtQueryInformationProcess");
    }
    return fn;
}

DriverInterfaceV3::~DriverInterfaceV3()
{
    Cleanup();
}

bool DriverInterfaceV3::Initialize()
{
    if (m_device != INVALID_HANDLE_VALUE)
        return true;

    m_device = CreateFileW(PUBG_RW_DEVICE, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (m_device == INVALID_HANDLE_VALUE)
        return false;

    BYTE out[16] = { 0 };
    DWORD returned = 0;
    DeviceIoControl(m_device, PUBG_RW_IOCTL_PING, nullptr, 0, out, sizeof(out), &returned, nullptr);
    return true;
}

void DriverInterfaceV3::Cleanup()
{
    if (m_device != INVALID_HANDLE_VALUE)
    {
        CloseHandle(m_device);
        m_device = INVALID_HANDLE_VALUE;
    }
}

DWORD DriverInterfaceV3::GetProcessId(const wchar_t* processName)
{
    // PUBG spawns two TslGame.exe processes (loader + game). Pick the one with
    // the largest working set.
    DWORD bestPid = 0;
    SIZE_T bestMem = 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe))
    {
        do
        {
            if (_wcsicmp(pe.szExeFile, processName) != 0)
                continue;
            if (bestPid == 0)
                bestPid = pe.th32ProcessID;

            HANDLE hq = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (hq)
            {
                PROCESS_MEMORY_COUNTERS_EX pmc{};
                if (GetProcessMemoryInfo(hq, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)))
                {
                    if (pmc.WorkingSetSize > bestMem)
                    {
                        bestMem = pmc.WorkingSetSize;
                        bestPid = pe.th32ProcessID;
                    }
                }
                CloseHandle(hq);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return bestPid;
}

bool DriverInterfaceV3::ReadMemory(int pid, uintptr_t address, void* buffer, size_t size, const char* debugName)
{
    (void)debugName;
    if (m_device == INVALID_HANDLE_VALUE || !pid || !address || !buffer || !size)
        return false;

    BYTE* dst = (BYTE*)buffer;
    size_t done = 0;
    std::vector<BYTE> in, out;

    while (done < size)
    {
        size_t n = size - done;
        if (n > PUBG_RW_MAX_XFER)
            n = PUBG_RW_MAX_XFER;

        size_t total = sizeof(RW_HDR) + n;
        in.assign(total, 0);
        out.assign(total, 0);

        RW_HDR* hdr = (RW_HDR*)in.data();
        hdr->pid = (ULONG)pid;
        hdr->va = (ULONGLONG)(address + done);
        hdr->size = (ULONGLONG)n;

        DWORD returned = 0;
        BOOL ok = DeviceIoControl(m_device, PUBG_RW_IOCTL_READ, in.data(), (DWORD)total,
                                  out.data(), (DWORD)total, &returned, nullptr);
        GPerf.ioctl.fetch_add(1, std::memory_order_relaxed);
        if (!ok)
        {
            GPerf.readFails.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        GPerf.ioctlBytes.fetch_add(n, std::memory_order_relaxed);

        memcpy(dst + done, out.data() + sizeof(RW_HDR), n);
        done += n;
    }
    return true;
}

bool DriverInterfaceV3::WriteMemory(int pid, uintptr_t address, const void* buffer, size_t size)
{
    if (m_device == INVALID_HANDLE_VALUE || !pid || !address || !buffer || !size)
        return false;

    const BYTE* src = (const BYTE*)buffer;
    size_t done = 0;
    std::vector<BYTE> in, out;

    while (done < size)
    {
        size_t n = size - done;
        if (n > PUBG_RW_MAX_XFER)
            n = PUBG_RW_MAX_XFER;

        size_t total = sizeof(RW_HDR) + n;
        in.assign(total, 0);
        out.assign(total, 0);

        RW_HDR* hdr = (RW_HDR*)in.data();
        hdr->pid = (ULONG)pid;
        hdr->va = (ULONGLONG)(address + done);
        hdr->size = (ULONGLONG)n;
        memcpy(in.data() + sizeof(RW_HDR), src + done, n);

        DWORD returned = 0;
        BOOL ok = DeviceIoControl(m_device, PUBG_RW_IOCTL_WRITE, in.data(), (DWORD)total,
                                  out.data(), (DWORD)total, &returned, nullptr);
        GPerf.ioctl.fetch_add(1, std::memory_order_relaxed);
        if (!ok) return false;

        done += n;
    }
    return true;
}

bool DriverInterfaceV3::BatchReadMemory(int pid, BatchReadEntry* entries, size_t count, unsigned char* status)
{
    if (!entries)
        return false;
    bool all = true;
    for (size_t i = 0; i < count; ++i)
    {
        bool ok = false;
        if (entries[i].buffer && entries[i].size && entries[i].address)
            ok = ReadMemory(pid, entries[i].address, entries[i].buffer, entries[i].size);
        if (status)
            status[i] = ok ? 1 : 0;
        if (!ok)
            all = false;
    }
    return all;
}

size_t DriverInterfaceV3::GetModuleBase(int pid, const wchar_t* moduleName)
{
    auto ntQuery = GetNtQueryInformationProcess();
    if (!ntQuery || !pid)
        return 0;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!hProc)
        return 0;

    PROCESS_BASIC_INFORMATION_X pbi{};
    ULONG retLen = 0;
    LONG st = ntQuery(hProc, 0, &pbi, sizeof(pbi), &retLen);
    CloseHandle(hProc);
    if (st < 0 || !pbi.PebBaseAddress)
        return 0;

    uintptr_t peb = (uintptr_t)pbi.PebBaseAddress;
    uintptr_t ldr = 0;
    if (!ReadMemory(pid, peb + 0x18, &ldr, sizeof(ldr)) || !ldr)
        return 0;

    uintptr_t head = ldr + 0x10;
    uintptr_t cur = 0;
    if (!ReadMemory(pid, head, &cur, sizeof(cur)))
        return 0;

    for (int guard = 0; guard < 512 && cur && cur != head; ++guard)
    {
        BYTE entry[0x80] = { 0 };
        if (!ReadMemory(pid, cur, entry, sizeof(entry)))
            break;

        uintptr_t dllBase = *(uintptr_t*)(entry + 0x30);
        USHORT nameLen = *(USHORT*)(entry + 0x58);
        uintptr_t nameBuf = *(uintptr_t*)(entry + 0x60);

        if (dllBase && nameBuf && nameLen && nameLen < 512)
        {
            wchar_t name[260] = { 0 };
            USHORT copyLen = nameLen < sizeof(name) - 2 ? nameLen : (USHORT)(sizeof(name) - 2);
            if (ReadMemory(pid, nameBuf, name, copyLen))
            {
                if (_wcsicmp(name, moduleName) == 0)
                    return dllBase;
            }
        }
        uintptr_t next = 0;
        if (!ReadMemory(pid, cur, &next, sizeof(next)))
            break;
        cur = next;
    }
    return 0;
}

void DriverInterfaceV3::InjectMouseMove(int dx, int dy)
{
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    input.mi.dx = dx;
    input.mi.dy = dy;
    SendInput(1, &input, sizeof(INPUT));
}

void DriverInterfaceV3::TestRandomMouseMoveLoop(std::atomic_bool& running)
{
    std::mt19937 rng((unsigned)GetTickCount());
    std::uniform_int_distribution<int> dist(-2, 2);
    while (running)
    {
        InjectMouseMove(dist(rng), dist(rng));
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}
