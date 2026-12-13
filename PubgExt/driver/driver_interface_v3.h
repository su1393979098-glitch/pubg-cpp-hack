#pragma once
// driver_interface_v3.h
// Adapter for the local kernel driver pubg_rw.sys (device \\.\WinCacheMgr).
// Keeps the same API surface used by the rest of the PubgExt sources.
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <atomic>

static constexpr int MAX_BATCH_ENTRIES = 128;

class DriverInterfaceV3
{
public:
    struct BatchReadEntry
    {
        uintptr_t address;
        size_t    size;
        void*     buffer;
    };

    DriverInterfaceV3() = default;
    ~DriverInterfaceV3();

    bool  Initialize();
    void  Cleanup();

    DWORD GetProcessId(const wchar_t* processName);
    void  SetCurrentPid(int pid)   { m_pid = pid; }
    void  SetBaseAddress(size_t b) { m_base = b; }

    size_t GetModuleBase(int pid, const wchar_t* moduleName);

    bool ReadMemory(int pid, uintptr_t address, void* buffer, size_t size, const char* debugName = nullptr);
    bool WriteMemory(int pid, uintptr_t address, const void* buffer, size_t size);
    bool BatchReadMemory(int pid, BatchReadEntry* entries, size_t count);

    // The driver attaches via KeStackAttachProcess, no CR3 needed. Kept for API compatibility.
    uintptr_t FindRealCr3(int pid, size_t baseAddress, uintptr_t anchor)
    {
        (void)pid; (void)baseAddress; (void)anchor; return 0;
    }
    uintptr_t GetProcessCr3(int pid) { (void)pid; return 0; }

    void InjectMouseMove(int dx, int dy);
    void TestRandomMouseMoveLoop(std::atomic_bool& running);

private:
    HANDLE m_device = INVALID_HANDLE_VALUE;
    int    m_pid = 0;
    size_t m_base = 0;
};
