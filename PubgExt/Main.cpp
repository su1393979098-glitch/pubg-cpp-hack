#include "pch.h"
#include "Memory.h"
#include "Globals.h"
#include "Engine.h"
#include "ESP/PlayerEsp.h"
#include "SDK/Aimbot.h"
#include "OS-ImGui/OS-ImGui.h"
#include "OS-ImGui/DiscordOverlay.h"

#include "Config/ConfigUtilities.h"
#include "SDK/Camera.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <thread>
#include <mutex>
#include <chrono>
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include "SharedState.h"
#include "ESP/Radar.h"
#include "PerfStats.h"

SharedData GSharedData;
std::mutex GDataMutex;
bool GIsRunning = true;

PerfCounters GPerf;

std::shared_ptr<Engine> EngineInstance;
Radar GRadar;
std::string ProcessName = "TslGame.exe";

bool ShowMenu = false; 
int ActiveTab = 0;
bool IsFrozen = false;
std::vector<std::shared_ptr<ActorEntity>> FrozenActors;
bool RunDrawingTest = false;

bool TestMouseEnabled = false;
std::atomic_bool TestMouseRunning = false;
std::thread TestMouseThread;

std::string GLiveLogs;
std::mutex GLiveLogsMutex;

void BaseLog(const char* fmt, ...) {
	static char buf[8192];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);

	printf("%s", buf);

	std::ofstream logFile("logs.txt", std::ios::app);
	if (logFile.is_open()) {
		logFile << buf;
	}

	std::lock_guard<std::mutex> lock(GLiveLogsMutex);
	GLiveLogs += buf;
	if (GLiveLogs.size() > 100000) {
		GLiveLogs.erase(0, GLiveLogs.size() - 50000);
	}
}



bool InitializeFeatures() {
	LOG("[*] Initializing Engine/Features...\n");

	// Wait until the game is running (the overlay may start before PUBG)
	while (GIsRunning) {
		if (TargetProcess.Init("TslGame.exe", true, false))
			break;
		LOG("[!] TslGame.exe not found, retrying in 3s...\n");
		std::this_thread::sleep_for(std::chrono::seconds(3));
	}
	if (!GIsRunning)
		return false;

	while (GIsRunning && !TargetProcess.FixCr3()) {
		std::this_thread::sleep_for(std::chrono::seconds(3));
	}

	EngineInstance = std::make_shared<Engine>();
	EngineInstance->Cache();

	LOG("[+] Features initialized successfully.\n");
	return true;
}

static void MemoryLoopInner();

// Last executed stage inside the memory loop (for crash localisation)
static volatile int g_MemStage = 0;
static const char* MemStageName(int s) {
	switch (s) {
	case 1: return "Cache";
	case 2: return "UpdatePlayers";
	case 3: return "UpdateGrenades";
	case 4: return "RefreshViewMatrix";
	case 5: return "CopySharedData";
	case 6: return "AimbotTick";
	case 7: return "FaultRecovery";
	default: return "idle";
	}
}

// Guard the memory thread: a bad read must not take the process down.
void MemoryLoop() {
	while (GIsRunning) {
		__try {
			MemoryLoopInner();
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			static int n = 0;
			if (n++ < 10)
				LOG("[!] MemoryLoop exception code=0x%08X at stage=%s (total %d), restarting\n",
					GetExceptionCode(), MemStageName(g_MemStage), n);
			Sleep(50);
		}
	}
}

// ===========================================================================
// 性能采样（P0 测量层）
// 每秒汇总一次：IOCTL/轮、IOCTL/秒、单轮耗时、实际 Hz、各阶段耗时、快照年龄、FPS
// ===========================================================================
static void PerfSample(double iterUs, size_t players, size_t actorTotal)
{
	static uint64_t lastQpc = 0;
	static uint64_t lastIoctl = 0, lastBytes = 0, lastIters = 0;
	static uint64_t lastStage[7] = { 0 };

	const uint64_t nowQ = PerfQpcNow();
	if (lastQpc == 0) {
		lastQpc = nowQ;
		lastIoctl = GPerf.ioctl.load(std::memory_order_relaxed);
		lastBytes = GPerf.ioctlBytes.load(std::memory_order_relaxed);
		lastIters = GPerf.iters.load(std::memory_order_relaxed);
		for (int i = 0; i < 7; ++i) lastStage[i] = GPerf.stageUs[i].load(std::memory_order_relaxed);
		return;
	}

	const double windowUs = (double)(nowQ - lastQpc) * 1e6 / (double)PerfQpcFreq();
	if (windowUs < 1000000.0) return;

	const uint64_t ioctlNow = GPerf.ioctl.load(std::memory_order_relaxed);
	const uint64_t bytesNow = GPerf.ioctlBytes.load(std::memory_order_relaxed);
	const uint64_t iterNow  = GPerf.iters.load(std::memory_order_relaxed);
	const uint64_t dIter  = iterNow - lastIters;
	const uint64_t dIoctl = ioctlNow - lastIoctl;
	const uint64_t dBytes = bytesNow - lastBytes;
	const double   secs   = windowUs / 1e6;

	if (dIter > 0) {
		GPerf.loopHz.store((uint32_t)(dIter / secs));
		GPerf.ioctlPerSec.store((uint32_t)(dIoctl / secs));
		GPerf.ioctlPerIter.store((uint32_t)(dIoctl / dIter));
		GPerf.kbPerIter.store((uint32_t)(dBytes / dIter / 1024));
		GPerf.kbPerSec.store((uint32_t)(dBytes / secs / 1024));
		GPerf.iterUs.store((uint32_t)iterUs);
		GPerf.players.store((uint32_t)players);
		GPerf.actorTotal.store((uint32_t)actorTotal);

		for (int i = 0; i < 7; ++i) {
			const uint64_t cur = GPerf.stageUs[i].load(std::memory_order_relaxed);
			GPerf.stageAvgUs[i].store((uint32_t)((cur - lastStage[i]) / dIter));
			lastStage[i] = cur;
		}

		LOG("[PERF] hz=%u iter=%.2fms | ioctl/s=%u ioctl/轮=%u | %u KB/轮 %u KB/s | 玩家=%zu 实体=%zu 非玩家缓存=%u 跳过=%u\n",
			GPerf.loopHz.load(), iterUs / 1000.0,
			GPerf.ioctlPerSec.load(), GPerf.ioctlPerIter.load(),
			GPerf.kbPerIter.load(), GPerf.kbPerSec.load(),
			players, actorTotal, GPerf.nonPlayerCount.load(), GPerf.skippedActors.load());
		LOG("[PERF]   cache=%uus pos=%uus hp=%uus mesh+bone=%uus grenade=%uus cam=%uus copy=%uus | 快照=%ums fps=%u fails=%llu\n",
			GPerf.stageAvgUs[0].load(), GPerf.stageAvgUs[1].load(), GPerf.stageAvgUs[2].load(),
			GPerf.stageAvgUs[3].load(), GPerf.stageAvgUs[4].load(), GPerf.stageAvgUs[5].load(),
			GPerf.stageAvgUs[6].load(),
			GPerf.snapAgeMs.load(), GPerf.fps.load(),
			(unsigned long long)GPerf.readFails.load());
	}

	lastQpc = nowQ;
	lastIoctl = ioctlNow;
	lastBytes = bytesNow;
	lastIters = iterNow;
}

static void MemoryLoopInner() {
	while (GIsRunning) {
		// 读取频率（快层）限制在 30~120 Hz：再高也只是把 IOCTL 数量翻倍，肉眼看不出
		int rate = Configs.Survivor.MemoryUpdateRate;
		if (rate < 30) rate = 30;
		if (rate > 120) rate = 120;

		auto target = std::chrono::microseconds(1000000 / rate);
		auto start = std::chrono::high_resolution_clock::now();
		const uint64_t iterStartQpc = PerfQpcNow();

		size_t players = 0, actorTotal = 0;

		if (EngineInstance) {
			EngineInstance->SetLoopRate(rate);
			try {
				g_MemStage = 1;
				uint64_t t0 = PerfQpcNow();
				EngineInstance->Cache();
				GPerf.stageUs[0].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);

				if (!EngineInstance->FrameTranslateError && EngineInstance->PlayerCameraManager != 0) {
					g_MemStage = 2; EngineInstance->UpdatePlayers();

					g_MemStage = 3;
					t0 = PerfQpcNow();
					EngineInstance->UpdateGrenades();
					GPerf.stageUs[4].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);

					g_MemStage = 4;
					t0 = PerfQpcNow();
					EngineInstance->RefreshViewMatrix();
					GPerf.stageUs[5].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);
				}

				g_MemStage = 5; bool dataChanged = false;
				t0 = PerfQpcNow();
				{
					std::lock_guard<std::mutex> lock(GDataMutex);
					if (GSharedData.Actors.size() != EngineInstance->Actors.size() || !EngineInstance->FrameTranslateError) {
						GSharedData.Actors = EngineInstance->Actors;
					GSharedData.GrenadeActors = EngineInstance->GrenadeActors;
						GSharedData.CameraCache = EngineInstance->GetCameraCache();
						GSharedData.UWorld = EngineInstance->UWorld;
						GSharedData.GNames = EngineInstance->GNames;
						GSharedData.GameInstance = EngineInstance->GameInstance;
						GSharedData.AcknowledgedPawn = EngineInstance->AcknowledgedPawn;
						GSharedData.LocalCharacterPawn = EngineInstance->LocalCharacterPawn;
						GSharedData.CameraManagerAddr = EngineInstance->PlayerCameraManager;
						GSharedData.Recoil = Local.Recoil;
						GSharedData.MemoryThreadId = GetCurrentThreadId();
						GSharedData.LastUpdateTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
						dataChanged = true;
					}
				}
				GPerf.stageUs[6].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);

				players = EngineInstance->Actors.size();
				actorTotal = EngineInstance->ActorCache.size();

				if (dataChanged) {
					g_MemStage = 6; Aimbot::Tick();
				}

				static int consecutiveFaults = 0;
				if (EngineInstance->FrameTranslateError) {
					consecutiveFaults++;
					if (consecutiveFaults > 10) {
						TargetProcess.FixCr3();
						consecutiveFaults = 0;
					}
				} else {
					consecutiveFaults = 0;
				}

			} catch (...) {}
		}

		GPerf.iters.fetch_add(1, std::memory_order_relaxed);
		PerfSample((double)PerfQpcUsSince(iterStartQpc), players, actorTotal);

		auto end = std::chrono::high_resolution_clock::now();
		auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
		
		if (elapsed < target) {
			std::this_thread::sleep_for(target - elapsed);
		}
	}
}

static void RenderFrameInner();

// Guard the whole frame: a single bad pointer must not kill the process.
void RenderFrame() {
	__try {
		RenderFrameInner();
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		static int n = 0;
		if (n++ < 10)
			LOG("[!] RenderFrame exception code=0x%08X (total %d)\n", GetExceptionCode(), n);
	}
}

static void RenderFrameInner() {
	static bool homeKeyWasPressed = false;
	bool homeKeyIsPressed = (GetAsyncKeyState(VK_HOME) & 0x8000) != 0;
	if (homeKeyIsPressed && !homeKeyWasPressed) {
		ShowMenu = !ShowMenu;
	}
	homeKeyWasPressed = homeKeyIsPressed;

	// Overlay must not swallow mouse input while the menu is closed.
	static int lastMenuState = -1;
	if ((int)ShowMenu != lastMenuState) {
		lastMenuState = (int)ShowMenu;
		HWND hw = Gui.Window.hWnd;
		if (hw) {
			LONG ex = GetWindowLongW(hw, GWL_EXSTYLE);
			if (ShowMenu) ex &= ~WS_EX_TRANSPARENT;
			else          ex |= WS_EX_TRANSPARENT;
			SetWindowLongW(hw, GWL_EXSTYLE, ex);
		}
	}

	if (TestMouseEnabled) {
		bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
		if (altDown && !TestMouseRunning.load(std::memory_order_relaxed)) {
			TestMouseRunning.store(true, std::memory_order_relaxed);
			if (!TestMouseThread.joinable()) {
				TestMouseThread = std::thread([] { 
					TargetProcess.driver.TestRandomMouseMoveLoop(TestMouseRunning); 
				});
			}
		} else if (!altDown && TestMouseRunning.load(std::memory_order_relaxed)) {
			TestMouseRunning.store(false, std::memory_order_relaxed);
			if (TestMouseThread.joinable()) {
				TestMouseThread.join();
			}
		}
	} else if (!TestMouseEnabled && TestMouseRunning.load(std::memory_order_relaxed)) {
		TestMouseRunning.store(false, std::memory_order_relaxed);
		if (TestMouseThread.joinable()) {
			TestMouseThread.join();
		}
	}

	SharedData frameData;
	{
		std::lock_guard<std::mutex> lock(GDataMutex);
		frameData = GSharedData;
	}

	if (frameData.CameraManagerAddr != 0) {
		frameData.CameraCache.POV = Camera::GetCurrentView(frameData.CameraManagerAddr);
	}

	// 性能计数：快照年龄（实体数据落后渲染多少 ms）+ 帧率
	{
		const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		long long age = nowMs - frameData.LastUpdateTime;
		if (age < 0) age = 0;
		if (age > 2000) age = 2000;
		GPerf.snapAgeMs.store((uint32_t)age, std::memory_order_relaxed);
		GPerf.fps.store((uint32_t)(ImGui::GetIO().Framerate + 0.5f), std::memory_order_relaxed);
	}

	if (ShowMenu) {
		ImGui::SetNextWindowSize(ImVec2(580, 620));
		if (ImGui::Begin("##menu", nullptr, 
			ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | 
			ImGuiWindowFlags_NoTitleBar)) {
			
			if (ImGui::Button("视觉", ImVec2(100, 30))) ActiveTab = 0;
			ImGui::SameLine();
			if (ImGui::Button("调试", ImVec2(100, 30))) ActiveTab = 1;
			ImGui::SameLine();
			if (ImGui::Button("玩家列表", ImVec2(100, 30))) ActiveTab = 2;
			ImGui::SameLine();
			if (ImGui::Button("日志", ImVec2(100, 30))) ActiveTab = 3;
			ImGui::SameLine();
			if (ImGui::Button("自瞄", ImVec2(100, 30))) ActiveTab = 4;
			
			ImGui::Separator();

			if (ActiveTab == 0) {
				ImGui::Text("透视设置");
				ImGui::SliderInt("读取线程频率 (Hz)", &Configs.Survivor.MemoryUpdateRate, 30, 120);
				ImGui::Checkbox("显示名字", &Configs.Survivor.Name);
				ImGui::Checkbox("显示距离", &Configs.Survivor.Distance);
				ImGui::SliderInt("最大距离", &Configs.Survivor.MaxDistance, 100, 3000);
				ImGui::Checkbox("绘制方框", &Configs.Survivor.Box);
				ImGui::Checkbox("绘制骨骼", &Configs.Survivor.Skeleton);
				ImGui::Checkbox("显示弹道预判", &Configs.Survivor.Prediction);
				ImGui::Checkbox("绘制测试（屏幕中心白框）", &RunDrawingTest);
				
				ImGui::Separator();
				if (ImGui::Button("保存配置", ImVec2(150, 30))) {
					SaveConfig(L"Default");
				}
				
				ImGui::Spacing();
				ImGui::Separator();
				ImGui::Text("输入通道自检");
				ImGui::Text("按住 ALT 随机移动鼠标（测试注入）");
				ImGui::Checkbox("启用 ALT 测试", &TestMouseEnabled);
				ImGui::Separator();

				ImGui::Checkbox("雷达", &Configs.Survivor.Radar);
				if (Configs.Survivor.Radar) {
					ImGui::SliderFloat("雷达大小", &Configs.Survivor.RadarSize, 100.0f, 400.0f, "%.0f");
					ImGui::SliderFloat("雷达范围", &Configs.Survivor.RadarRange, 50.0f, 500.0f, "%.0fm");
				}
			}
			else if (ActiveTab == 1) {
				ImGui::TextColored(ImVec4(0, 1, 1, 1), "性能计数器（每秒刷新）");
				ImGui::BulletText("读取线程: %u Hz | 单轮 %.2f ms", GPerf.loopHz.load(), GPerf.iterUs.load() / 1000.0);
				ImGui::BulletText("IOCTL: %u /s | %.1f /轮 | %u KB/轮 (%u KB/s)",
					GPerf.ioctlPerSec.load(), (double)GPerf.ioctlPerIter.load(),
					GPerf.kbPerIter.load(), GPerf.kbPerSec.load());
				ImGui::BulletText("阶段(us/轮): cache %u | pos %u | hp %u | mesh+bone %u | grenade %u | cam %u | copy %u",
					GPerf.stageAvgUs[0].load(), GPerf.stageAvgUs[1].load(), GPerf.stageAvgUs[2].load(),
					GPerf.stageAvgUs[3].load(), GPerf.stageAvgUs[4].load(), GPerf.stageAvgUs[5].load(),
					GPerf.stageAvgUs[6].load());
				ImGui::BulletText("快照年龄: %u ms | 渲染: %u fps | 读取失败: %llu",
					GPerf.snapAgeMs.load(), GPerf.fps.load(), (unsigned long long)GPerf.readFails.load());

				ImGui::Spacing();
				ImGui::TextColored(ImVec4(0, 1, 1, 1), "引擎核心数据");
				ImGui::BulletText("UWorld: 0x%llX", frameData.UWorld);
				ImGui::BulletText("GNames: 0x%llX", frameData.GNames);
				
				ImGui::Spacing();
				ImGui::TextColored(ImVec4(1, 0, 1, 1), "本地玩家状态");
				ImGui::BulletText("Pawn: 0x%llX", frameData.AcknowledgedPawn);
				ImGui::BulletText("队伍 ID: %d", Local.Teamid);
				ImGui::BulletText("观战人数: %d", Local.SpectatedCount);
				ImGui::BulletText("子弹初速: %.1f m/s", EngineInstance->GetCurrentBulletSpeed());
				ImGui::BulletText("重力: %.2f", EngineInstance->GetCurrentGravity());

				ImGui::Spacing();
				ImGui::TextColored(ImVec4(1, 1, 0, 1), "相机 / 投影");
				auto& pov = frameData.CameraCache.POV;
				ImGui::BulletText("坐标: [%.0f, %.0f, %.0f]", pov.Location.X, pov.Location.Y, pov.Location.Z);
				ImGui::BulletText("视场角(FOV): %.1f", pov.FOV);

				ImGui::Spacing();
				ImGui::TextColored(ImVec4(0, 1, 0, 1), "实体诊断");
				ImGui::BulletText("实体总数: %zu", frameData.Actors.size());
				
				if (!frameData.Actors.empty()) {
					auto& first = frameData.Actors[0];
					Vector3 pos = first->GetPosition();
					Vector2 screen = Camera::WorldToScreen(pov, pos);
					ImGui::BulletText("首个实体: %s", first->objName.c_str());
					ImGui::BulletText("  -> 世界坐标: [%.1f, %.1f, %.1f]", pos.x, pos.y, pos.z);
					ImGui::BulletText("  -> 屏幕坐标: [%.1f, %.1f]", screen.x, screen.y);
				}

				ImGui::Separator();
				if (ImGui::Button("复制完整调试报告", ImVec2(200, 40))) {
					std::ostringstream oss;
					oss << "=== GLOBAL STATE ===\n";
					oss << "UWorld: 0x" << std::hex << frameData.UWorld << "\n";
					oss << "GNames: 0x" << frameData.GNames << "\n";
					oss << "AcknowledgedPawn: 0x" << frameData.AcknowledgedPawn << "\n";
					oss << "LocalTeamID: " << std::dec << Local.Teamid << "\n";
					oss << "LocalSpectators: " << Local.SpectatedCount << "\n";
					oss << "Actors Found: " << frameData.Actors.size() << "\n";
					oss << "Camera FOV: " << pov.FOV << "\n";
					oss << "Camera Pos: [" << pov.Location.X << ", " << pov.Location.Y << ", " << pov.Location.Z << "]\n";
					oss << "Camera Rot: [" << pov.Rotation.Pitch << ", " << pov.Rotation.Yaw << ", " << pov.Rotation.Roll << "]\n\n";
					
					oss << "=== ACTOR SNAPSHOT ===\n";
					for (size_t i = 0; i < frameData.Actors.size(); ++i) {
						auto& a = frameData.Actors[i];
						Vector3 pos = a->GetPosition();
						Vector2 headScreen = Camera::WorldToScreen(pov, Vector3(a->Head3D.X, a->Head3D.Y, a->Head3D.Z + 10.0f));
						Vector2 footScreen = Camera::WorldToScreen(pov, pos);
						float dist = Vector3::Distance(Vector3(pov.Location.X, pov.Location.Y, pov.Location.Z), pos) / 100.0f;
						
						oss << "--- ACTOR[" << std::dec << i << "] ---\n";
						oss << "Name: " << a->objName << "\n";
						oss << "PlayerType: " << a->PlayerType << " | PlayerRole: " << a->PlayerRole << " | id: " << a->id << "\n";
						oss << "Team: " << a->LastTeamNum << " | Health: " << a->Health << "\n";
						oss << "isDie: " << (a->isDie ? "true" : "false") << " | isCheck: " << (a->isCheck ? "true" : "false") << "\n";
						oss << "Address (Class): 0x" << std::hex << a->Class << "\n";
						oss << "Mesh: 0x" << a->Mesh << " | BoneArray: 0x" << a->BoneArray << "\n";
						oss << "WorldPos (Vec3): [" << std::dec << pos.x << ", " << pos.y << ", " << pos.z << "]\n";
						oss << "Head3D: [" << a->Head3D.X << ", " << a->Head3D.Y << ", " << a->Head3D.Z << "]\n";
						oss << "Neck3D: [" << a->neck3D.X << ", " << a->neck3D.Y << ", " << a->neck3D.Z << "]\n";
						oss << "Pelvis3D: [" << a->pelvis3D.X << ", " << a->pelvis3D.Y << ", " << a->pelvis3D.Z << "]\n";
						oss << "Distance: " << dist << "m\n";
						oss << "Head Screen (W2S): [" << headScreen.x << ", " << headScreen.y << "]\n";
						oss << "Foot Screen (W2S): [" << footScreen.x << ", " << footScreen.y << "]\n\n";
					}
					
					std::string str = oss.str();
					ImGui::SetClipboardText(str.c_str());
				}
			}
			else if (ActiveTab == 2) {
				ImGui::Text("已捕获实体（前 30 个）");
				ImGui::Separator();
				if (ImGui::BeginTable("玩家表", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 300))) {
					ImGui::TableSetupColumn("类型", ImGuiTableColumnFlags_WidthFixed, 60.0f);
					ImGui::TableSetupColumn("队伍", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("血量", ImGuiTableColumnFlags_WidthFixed, 50.0f);
					ImGui::TableSetupColumn("距离", ImGuiTableColumnFlags_WidthFixed, 60.0f);
					ImGui::TableSetupColumn("名称");
					ImGui::TableHeadersRow();

					int idx = 0;
					for (auto& actor : frameData.Actors) {
						if (idx++ >= 30) break;
						ImGui::TableNextRow();
						
						ImGui::TableSetColumnIndex(0);
						ImGui::Text("%s", actor->PlayerType == 1 ? "机器人" : (actor->PlayerType == 2 ? "玩家" : "其他"));
						
						ImGui::TableSetColumnIndex(1);
						ImGui::Text("%d", actor->LastTeamNum);
						
						ImGui::TableSetColumnIndex(3);
						float dist = Vector3::Distance(Vector3(frameData.CameraCache.POV.Location.X, frameData.CameraCache.POV.Location.Y, frameData.CameraCache.POV.Location.Z), actor->GetPosition()) / 100.0f;
						ImGui::Text("%.0fm", dist);
						
						ImGui::TableSetColumnIndex(4);
						ImGui::Text("%s", actor->objName.c_str());
					}
					ImGui::EndTable();
				}
				ImGui::Spacing();
				ImGui::Text("勾选「视觉 → 绘制测试」可在游戏中看到中心白框。");
			}
			else if (ActiveTab == 3) {
				ImGui::Text("程序运行日志");
				ImGui::Separator();
				
				std::string logCopy;
				{
					std::lock_guard<std::mutex> lock(GLiveLogsMutex);
					logCopy = GLiveLogs;
				}

				if (logCopy.empty()) {
					logCopy = "等待日志...\n";
				}

				logCopy.reserve(logCopy.size() + 1);
				ImGui::InputTextMultiline("##logs", logCopy.data(), logCopy.capacity(), ImVec2(-FLT_MIN, -FLT_MIN), ImGuiInputTextFlags_ReadOnly);
			}
			else if (ActiveTab == 4) {
				ImGui::Text("自瞄设置");
				ImGui::Separator();
				
				ImGui::Checkbox("启用自瞄", &Configs.Aimbot.Enabled);
				ImGui::Checkbox("可见性检测", &Configs.Aimbot.VisibilityCheck);
				ImGui::Checkbox("自动选择骨骼", &Configs.Aimbot.AutoBone);

				const char* keys[] = { "左 Alt", "鼠标右键", "Shift", "鼠标侧键5", "鼠标侧键4", "鼠标左键" };
				ImGui::Combo("触发按键", &Configs.Aimbot.Hotkey, keys, IM_ARRAYSIZE(keys));

				if (!Configs.Aimbot.AutoBone) {
				    const char* bones[] = { "头部", "颈部", "胸部", "骨盆" };
				    ImGui::Combo("目标骨骼", &Configs.Aimbot.TargetBone, bones, IM_ARRAYSIZE(bones));
				}

				ImGui::SliderFloat("自瞄范围（度）", &Configs.Aimbot.FOV, 1.0f, 90.0f, "%.1f deg");
				
				ImGui::Spacing();
				ImGui::Text("后坐力控制 (RCS)");
				ImGui::SliderFloat("RCS 垂直（俯仰）", &Configs.Aimbot.AR_RecoilValue, 0.0f, 100.0f, "%.0f%%");
				ImGui::SliderFloat("RCS 水平（偏航）", &Configs.Aimbot.AR_RecoilYaw, 0.0f, 100.0f, "%.0f%%");

				ImGui::Spacing();
				ImGui::Text("平滑参数");
				ImGui::SliderFloat("步枪平滑值", &Configs.Aimbot.AR_SmoothValue, 0.1f, 10.0f, "%.1f");
				ImGui::SliderFloat("狙击基础平滑", &Configs.Aimbot.SR_baseSmooth, 0.1f, 10.0f, "%.1f");
				ImGui::SliderInt("最大单帧偏移（防瞬移）", &Configs.Aimbot.MaxDelta, 1, 50);

				ImGui::Spacing();
				ImGui::Text("追踪强度");
				ImGui::SliderFloat("强度", &Configs.Aimbot.Aggression, 0.5f, 3.0f, "%.2f");
				ImGui::SliderFloat("驱动系数", &Configs.Aimbot.DriverScale, 0.10f, 0.50f, "%.2f");
				ImGui::Checkbox("锁定目标", &Configs.Aimbot.LockOnTarget);
			}
		}

			// ---- 退出按钮（放在菜单最下方） ----
			ImGui::Separator();
			ImGui::Spacing();
			if (ImGui::Button("关闭程序", ImVec2(140, 34))) {
				GIsRunning = false;
				PostQuitMessage(0);
			}
			ImGui::SameLine();
			ImGui::TextDisabled("按 HOME 隐藏/显示菜单");
		ImGui::End();
	}

	if (RunDrawingTest) {
		float cx = Gui.Window.Size.x / 2.0f;
		float cy = Gui.Window.Size.y / 2.0f;
		Gui.Rectangle(Vec2(cx - 50, cy - 50), Vec2(100, 100), IM_COL32(255, 255, 255, 255), 2.0f);
	}
	if (Configs.Aimbot.Enabled) {
		float cx = Gui.Window.Size.x / 2.0f;
		float cy = Gui.Window.Size.y / 2.0f;
		float fovRad = Configs.Aimbot.FOV * 3.14159265f / 180.0f;
		float radius = std::tan(fovRad * 0.5f) * Gui.Window.Size.y;
		if (radius < 10.0f) radius = 10.0f;
		if (radius > Gui.Window.Size.y * 0.5f) radius = Gui.Window.Size.y * 0.5f;
		Gui.Circle(Vec2(cx, cy), radius, IM_COL32(255, 255, 255, 80), 1.0f, 64);
	}

	extern void DrawPlayerEsp(const SharedData& data);
	DrawPlayerEsp(frameData);
	
	GRadar.Render(frameData);
}

// ============================================================================
// ENTRY POINT
// ============================================================================
int Run() {
	// Console removed for stealth
	// If you need debug output, use OutputDebugStringA or logs
	// AllocConsole();
	// freopen_s(&fDummy, "CONIN$", "r", stdin);
	// freopen_s(&fDummy, "CONOUT$", "w", stderr);
	// freopen_s(&fDummy, "CONOUT$", "w", stdout);

	timeBeginPeriod(1);

	LOG("[*] Setup configuration loader...\n");
	SetUpConfig();

	LOG("[*] Ready | Menu Key: HOME\n");

	if (!InitializeFeatures()) {
		LOG("[-] Initialization FAILED.\n");
		Sleep(5000);
		timeEndPeriod(1);
		return 1;
	}

	std::thread memThread(MemoryLoop);
	memThread.detach();

	// Console already hidden since we don't allocate one
	// ShowWindow(GetConsoleWindow(), SW_HIDE);

	// Use our own transparent overlay window (no Discord overlay required)
	int screenW = GetSystemMetrics(SM_CXSCREEN);
	int screenH = GetSystemMetrics(SM_CYSCREEN);
	LOG("[*] Starting external overlay window %dx%d ...\n", screenW, screenH);
	try {
		Gui.NewWindow("overlay", Vec2((float)screenW, (float)screenH), []() {
			RenderFrame();
		});
	}
	catch (const std::exception& e) {
		LOG("[-] Overlay window failed: %s\n", e.what());
	}

	GIsRunning = false;
	timeEndPeriod(1);
	return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
	return Run();
}

