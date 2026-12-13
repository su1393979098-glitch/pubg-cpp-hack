#pragma once
// ============================================================================
// PerfStats.h - 全局性能计数器（P0 测量层）
//
// 优化之前先把数摸清楚，别拍脑袋：
//   · ioctl / ioctlBytes / readFails 在驱动适配层最底层自增（每次 DeviceIoControl）
//   · stageUs[] 是「累计微秒」，各阶段自己做 QPC 计时后累加：
//       0 cache / 1 坐标+速度 / 2 血量+队伍 / 3 Mesh+骨骼 / 4 投掷物 / 5 相机 / 6 快照拷贝
//   · 内存线程每秒把增量除回「每轮」和「每秒」，打一行 [PERF] 日志，菜单「调试」页同步显示
//   · 渲染线程每帧写快照年龄和 FPS
// 只被内存线程 / 渲染线程写，读侧全用 atomic load，无锁。
// ============================================================================
#include <windows.h>
#include <atomic>
#include <cstdint>

inline uint64_t PerfQpcFreq()
{
    static uint64_t f = 0;
    if (!f) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = (uint64_t)q.QuadPart; }
    return f;
}

inline uint64_t PerfQpcNow()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
}

inline uint64_t PerfQpcUsSince(uint64_t since)
{
    return (uint64_t)((double)(PerfQpcNow() - since) * 1e6 / (double)PerfQpcFreq());
}

struct PerfCounters
{
    // ---- 驱动层（driver_interface_v3.cpp 自增）----
    std::atomic<uint64_t> ioctl{ 0 };        // 提交的 IOCTL 次数
    std::atomic<uint64_t> ioctlBytes{ 0 };   // 驱动搬运的字节数
    std::atomic<uint64_t> readFails{ 0 };    // 失败次数

    // ---- 内存线程 ----
    std::atomic<uint64_t> iters{ 0 };        // 轮数
    std::atomic<uint64_t> stageUs[7];        // 各阶段累计微秒

    // ---- 最近一秒的统计（供菜单显示）----
    std::atomic<uint32_t> loopHz{ 0 };
    std::atomic<uint32_t> iterUs{ 0 };
    std::atomic<uint32_t> stageAvgUs[7];
    std::atomic<uint32_t> players{ 0 };
    std::atomic<uint32_t> actorTotal{ 0 };
    std::atomic<uint32_t> skippedActors{ 0 };
    std::atomic<uint32_t> nonPlayerCount{ 0 };   // 已确认非玩家、不再读 ObjectID 的地址数
    std::atomic<uint32_t> ioctlPerSec{ 0 };
    std::atomic<uint32_t> ioctlPerIter{ 0 };
    std::atomic<uint32_t> kbPerIter{ 0 };
    std::atomic<uint32_t> kbPerSec{ 0 };

    // ---- 渲染线程 ----
    std::atomic<uint32_t> snapAgeMs{ 0 };
    std::atomic<uint32_t> fps{ 0 };
    std::atomic<uint32_t> espMs{ 0 };
};

extern PerfCounters GPerf;
