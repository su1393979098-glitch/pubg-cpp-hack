#include "pch.h"
#include "Engine.h"
#include "ActorEntity.h"
#include "Globals.h"
#include "../Config/ConfigUtilities.h"
#include "../driver/syscall.h"
#include "../PerfStats.h"
#include <codecvt>
#include <locale>
#include <algorithm>
#include <cstring>
Engine::Engine()
{
	CachedBaseAddress = TargetProcess.GetBaseAddress(ProcessName);

	if (InitDecrypt(SDK.Decrypt)) {
		GetGNames();
	}

	// 合并读的块布局一次性打出来，训练场日志里可以核对是否和偏移表一致
	LOG("[PERF] 读块布局: 坐标+速度=0x%X (速度@+0x%X) | 血量块=0x760 (Mesh@+0x%X) | Mesh块=0x%X (可见@+0x%X 骨骼@+0x%X) | 相机块=0x5B4\n",
		(unsigned)(SDK.ComponentVelocity - SDK.ComponentLocation + sizeof(Vector3)),
		(unsigned)(SDK.ComponentVelocity - SDK.ComponentLocation),
		(unsigned)(SDK.Mesh - 0x380),
		(unsigned)(SDK.StaticMesh + sizeof(uint64_t) - SDK.ComponentToWorld),
		(unsigned)(SDK.LastRenderTimeOnScreen - SDK.ComponentToWorld),
		(unsigned)(SDK.StaticMesh - SDK.ComponentToWorld));
}
typedef int64_t(__fastcall* DecryptFunctoin)(uintptr_t key, uintptr_t argv);
inline DecryptFunctoin fnDecryptFunctoin = NULL;
inline uint64_t Tmpadd;
inline bool g_IsLeaInstruction = false;

Engine::~Engine()
{
	if (fnDecryptFunctoin) {
		PVOID freeAddr = (PVOID)fnDecryptFunctoin;
		SIZE_T freeSize = 0;
		SyscallNtFreeVirtualMemory((HANDLE)-1, &freeAddr, &freeSize, MEM_RELEASE);
		fnDecryptFunctoin = NULL;
	}
}


inline bool Engine::InitDecrypt(uint64_t offset)
{
	uint64_t base = CachedBaseAddress;
	uintptr_t DecryptAddr = base + offset;
	
	
	uintptr_t DecryptPtr = 0;
	bool read_success = TargetProcess.Read(DecryptAddr, &DecryptPtr, sizeof(uintptr_t), "DecryptPtr_Init");
	
	int wait_count = 0;
	while (!DecryptPtr || !read_success)
	{
		if (wait_count % 5 == 0) {
			if (!read_success) {
				printf("[-] [CRITICAL] Driver failed the read command entirely at offset 0x%llx\n", offset);
			} else {
				printf("[-] Waiting for DecryptPtr... (Read offset 0x%llx returned 0)\n", offset);
			}
			printf("    -> Potential CR3/DTB isolation. Try restarting game/driver.\n");
		}
		
		if (wait_count > 20) {
			printf("[!] Timeout waiting for DecryptPtr. Continuing for diagnostics...\n");
			break; 
		}

		wait_count++;
		Sleep(1000);
		read_success = TargetProcess.Read(DecryptAddr, &DecryptPtr, sizeof(uintptr_t), "DecryptPtr_Retry");
	}
	
	if (DecryptPtr) {
	} else {
		return false;
	}
	
	unsigned char ShellcodeBuff[1024] = { NULL };
	ShellcodeBuff[0] = 0x90; // nop
	ShellcodeBuff[1] = 0x90; // nop
		if (!TargetProcess.Read(DecryptPtr, &ShellcodeBuff[2], sizeof(ShellcodeBuff) - 2, "DecryptShellcode")) {
		return false;
	}
	int32_t Tmp1Add = *(int32_t*)&ShellcodeBuff[5];
	Tmpadd = Tmp1Add + DecryptPtr + 7;
	if (ShellcodeBuff[3] == 0x8D) {
		g_IsLeaInstruction = true;
	} else if (ShellcodeBuff[3] == 0x8B) {
		g_IsLeaInstruction = false;
	} else {
		g_IsLeaInstruction = false;
	}

	ShellcodeBuff[2] = 0x48;
	ShellcodeBuff[3] = 0x8B;
	ShellcodeBuff[4] = 0xC1;
	ShellcodeBuff[5] = 0x90;
	ShellcodeBuff[6] = 0x90;
	ShellcodeBuff[7] = 0x90;
	ShellcodeBuff[8] = 0x90;
	
	PVOID allocAddr = NULL;
	SIZE_T allocSize = sizeof(ShellcodeBuff) + 4;
	SyscallNtAllocateVirtualMemory((HANDLE)-1, &allocAddr, 0,
		&allocSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	fnDecryptFunctoin = (DecryptFunctoin)allocAddr;
	if (!fnDecryptFunctoin) return false;
	RtlCopyMemory((LPVOID)fnDecryptFunctoin, (LPVOID)ShellcodeBuff, sizeof(ShellcodeBuff));
	return 1;
}
void Engine::UpdateWeaponPhysics()
{
	if (!AcknowledgedPawn || bIsDriving) return;

	auto now = std::chrono::steady_clock::now();
	if (std::chrono::duration_cast<std::chrono::milliseconds>(now - LastWeaponUpdateTimestamp).count() < 200) return;
	LastWeaponUpdateTimestamp = now;

	uintptr_t weaponProcessor = SafeRead<uintptr_t>(AcknowledgedPawn + SDK.WeaponProcessor, "WeaponProcessor");
	if (!weaponProcessor || weaponProcessor < 0x10000000000ULL || (weaponProcessor & 7) != 0) return;

	uint8_t weaponIndex = 0;
	uintptr_t equippedWeaponsPtr = 0;
	{
		DriverInterfaceV3::BatchReadEntry wpBatch[2];
		wpBatch[0] = { weaponProcessor + SDK.CurrentWeaponIndex, sizeof(uint8_t), &weaponIndex };
		wpBatch[1] = { weaponProcessor + SDK.EquippedWeapons, sizeof(uintptr_t), &equippedWeaponsPtr };
		TargetProcess.BatchRead(wpBatch, 2);
	}
	if (!IsAddrValid(equippedWeaponsPtr) || equippedWeaponsPtr < 0x10000000000ULL || weaponIndex > 4) return;

	uintptr_t currentWeapon = SafeRead<uintptr_t>(equippedWeaponsPtr + (weaponIndex * 8), "CurrentWeapon");
	if (!IsAddrValid(currentWeapon)) return;

	static uintptr_t lastCurrentWeapon = 0;
	if (currentWeapon == lastCurrentWeapon) return;
	lastCurrentWeapon = currentWeapon;

	LOG("[WeaponPhysics] New Weapon Selected: 0x%llX | Index: %u\n", currentWeapon, weaponIndex);


	if (weaponIndex >= 1 && weaponIndex <= 3) {
		uintptr_t actorPtr = SafeRead<uintptr_t>(currentWeapon + SDK.WeaponTrajectoryData, "Actor_TrajectoryPtr");
		uintptr_t procPtr = SafeRead<uintptr_t>(weaponProcessor + SDK.WeaponTrajectoryData, "Processor_TrajectoryPtr");

		auto IsHeapValid = [](uintptr_t p) { return p > 0x10000000000ULL && (p & 7) == 0; };
		uintptr_t validTrajectoryData = IsHeapValid(actorPtr) ? actorPtr : 
										(IsHeapValid(procPtr) ? procPtr : 0);

		if (IsAddrValid(validTrajectoryData)) {
			uintptr_t trajectoryConfigAddr = validTrajectoryData + SDK.TrajectoryConfig;

				float bulletSpeed = 0.0f, substepTime = 0.0f, vDrag = 0.0f;
			{
				DriverInterfaceV3::BatchReadEntry trajBatch[3];
				trajBatch[0] = { trajectoryConfigAddr + 0x0, sizeof(float), &bulletSpeed };
				trajBatch[1] = { trajectoryConfigAddr + 0x40, sizeof(float), &substepTime };
				trajBatch[2] = { trajectoryConfigAddr + 0x44, sizeof(float), &vDrag };
				TargetProcess.BatchRead(trajBatch, 3);
			}

			CurrentBulletSpeed = bulletSpeed;
			CurrentSimulationSubstepTime = (substepTime > 0.0f) ? substepTime : 0.016f;
			CurrentVDragCoefficient = vDrag;
			CurrentGravity = -9.8f;

			LOG("[WeaponPhysics] InitialSpeed: %f | Gravity: %f | Drag: %f\n", CurrentBulletSpeed, CurrentGravity, CurrentVDragCoefficient);
		}
		else {
			CurrentGravity = -9.8f;
			LOG("[WeaponPhysics] No trajectory data, using default Gravity: %f\n", CurrentGravity);
		}
	} else {
		CurrentBulletSpeed = 0.0f;
		CurrentSimulationSubstepTime = 0.016f;
		CurrentVDragCoefficient = 0.0f;
		CurrentGravity = 0.0f;
		LOG("[WeaponPhysics] Resetting ballistics for non-firearm index: %u\n", weaponIndex);
	}
}

Vector3 Engine::GetPrediction(const std::shared_ptr<ActorEntity>& target, const Vector3& targetPos, float& dropPitchOffset)
{
	dropPitchOffset = 0.0f;
	if (CurrentBulletSpeed <= 100.0f) return targetPos;

	Vector3 localPos = Vector3(CameraEntry.POV.Location.X, CameraEntry.POV.Location.Y, CameraEntry.POV.Location.Z);
	float distanceMax = Vector3::Distance(localPos, targetPos);
	
	float internalGravityZ = abs(CurrentGravity); 
	float substepTime = CurrentSimulationSubstepTime > 0.0f ? CurrentSimulationSubstepTime : 0.016f; 
	float dragCoef = CurrentVDragCoefficient > 0.0f ? CurrentVDragCoefficient : 1.0f;

	float flyTime = 0.0f;
	float drop = 0.0f;
	float travelDistance = 0.0f;
	float ballisticSubstepDropVelocity = 0.0f;

	float zeroingDistance = 100.0f * 100.0f; 
	float dropOffset = 0.0f;

	for (int i = 0; i < 500; i++)
	{
		float v = CurrentBulletSpeed * 100.0f;
		
		drop += ballisticSubstepDropVelocity * substepTime;
		travelDistance += substepTime * v;
		flyTime += substepTime;

		if (travelDistance >= zeroingDistance && dropOffset == 0.0f) {
			dropOffset = drop;
		}

		if (travelDistance >= distanceMax)
		{
			flyTime -= (travelDistance - distanceMax) / v;
			drop -= ((travelDistance - distanceMax) / v) * ballisticSubstepDropVelocity;
			break;
		}
		
		ballisticSubstepDropVelocity += substepTime * internalGravityZ * 100.0f * dragCoef;
	}

	float scopZ = 5.0f; 
	const float RAD_TO_DEG = 57.2957795f; 
	dropPitchOffset = (((abs(scopZ) + drop) / distanceMax) * RAD_TO_DEG) -
					 (((abs(scopZ) + dropOffset) / zeroingDistance) * RAD_TO_DEG);

	if (distanceMax > zeroingDistance) {
		if (distanceMax >= 90000.0f)      dropPitchOffset -= 0.0310f;
		else if (distanceMax >= 80000.0f) dropPitchOffset -= 0.0285f;
		else if (distanceMax >= 70000.0f) dropPitchOffset -= 0.0265f;
		else if (distanceMax >= 60000.0f) dropPitchOffset -= 0.0245f;
		else if (distanceMax >= 50000.0f) dropPitchOffset -= 0.0222f;
		else if (distanceMax >= 40000.0f) dropPitchOffset -= 0.0200f;
		else if (distanceMax >= 30000.0f) dropPitchOffset -= 0.0175f;
		else if (distanceMax >= 20000.0f) dropPitchOffset -= 0.0115f;
		else                             dropPitchOffset -= 0.0150f;
	}

	Vector3 predictionPos = targetPos + (target->Velocity * flyTime);
	
	return predictionPos;
}

uintptr_t Engine::xe_decrypt(const uintptr_t encrypted)
{
	if (!encrypted) return 0;
	
	uint64_t key = g_IsLeaInstruction ? Tmpadd : CachedDecryptKey;
	
	if (!key) return 0;
	
	uintptr_t data = fnDecryptFunctoin(key, encrypted); 
	return data;
}

DWORD Engine::DecryptCIndex(DWORD value)
{
	// build 27219588锛歺ored = v ^ 0x661B9583; ((xored<<11)&0xFFFF0000) ^ ror(xored,5) ^ 0x76DB613C
	DWORD xored = value ^ (DWORD)SDK.NameIndexXor1;
	DWORD rot = _rotr(xored, 5);
	return (((xored << 11) & 0xFFFF0000) ^ rot ^ (DWORD)SDK.NameIndexXor2);
}

void Engine::HealthDecipher(uint8_t* a1, uint32_t a3)
{
	uint32_t XorKeys[16];
	XorKeys[0] = (uint32_t)SDK.HealthXorKey0;
	XorKeys[1] = (uint32_t)SDK.HealthXorKey1;
	XorKeys[2] = (uint32_t)SDK.HealthXorKey2;
	XorKeys[3] = (uint32_t)SDK.HealthXorKey3;
	XorKeys[4] = (uint32_t)SDK.HealthXorKey4;
	XorKeys[5] = (uint32_t)SDK.HealthXorKey5;
	XorKeys[6] = (uint32_t)SDK.HealthXorKey6;
	XorKeys[7] = (uint32_t)SDK.HealthXorKey7;
	XorKeys[8] = (uint32_t)SDK.HealthXorKey8;
	XorKeys[9] = (uint32_t)SDK.HealthXorKey9;
	XorKeys[10] = (uint32_t)SDK.HealthXorKey10;
	XorKeys[11] = (uint32_t)SDK.HealthXorKey11;
	XorKeys[12] = (uint32_t)SDK.HealthXorKey12;
	XorKeys[13] = (uint32_t)SDK.HealthXorKey13;
	XorKeys[14] = (uint32_t)SDK.HealthXorKey14;
	XorKeys[15] = (uint32_t)SDK.HealthXorKey15;

	for (int i = 0; i < 4; i++)
	{
		uint8_t v1 = (i + a3) & 0x3F;
		a1[i] ^= *((uint8_t*)XorKeys + v1);
	}
}

float Engine::DecryptHealth(uint8_t* buffer)
{
	uint32_t HeaFlag_Local = SDK.HeaFlag - 0x380;
	uint32_t Health1_Local = SDK.Health1 - 0x380;
	uint32_t Health2_Local = SDK.Health2 - 0x380;
	uint32_t Health3_Local = SDK.Health3 - 0x380;
	uint32_t Health4_Local = SDK.Health4 - 0x380;
	uint32_t Health5_Local = SDK.Health5 - 0x380;
	uint32_t Health6_Local = SDK.Health6 - 0x380;

	// Safety: all indices must stay inside the 0x760-byte health buffer.
	if (HeaFlag_Local >= 0x760 || Health1_Local + 4 > 0x760 || Health2_Local + 4 > 0x760 ||
		Health3_Local >= 0x760 || Health4_Local + 4 > 0x760 || Health5_Local >= 0x760 ||
		Health6_Local + 4 > 0x760)
		return 0.0f;

	if (buffer[HeaFlag_Local] != 3 && *(uint32_t*)&buffer[Health1_Local])
	{
		uint8_t v2 = buffer[Health3_Local];
		if (v2 + Health4_Local + 4 > 0x760) return 0.0f; 

		float v5 = *(float*)&buffer[v2 + Health4_Local];

		if (buffer[Health5_Local] != 0)
		{
			HealthDecipher((uint8_t*)&v5, *(uint32_t*)&buffer[Health6_Local]);
			return v5;
		}
		return v5; 
	}
	
	return *(float*)&buffer[Health2_Local];
}
std::wstring string_to_wstring(const std::string& str) {
	std::wstring ws(str.begin(), str.end());
	return ws;
}
bool contains(const std::string& haystack, const std::string& needle) {
	return haystack.find(needle) != std::string::npos;
}
void Engine::Cache()
{
	// P0-3：所有降频层都以这个计数取模
	++TickCounter;

	uintptr_t base_data = CachedBaseAddress;
	if (!base_data) return;

	FrameTranslateError = false;


	uint64_t localDecryptKey = 0;
	uintptr_t localRawUWorld = 0;
	
	DriverInterfaceV3::BatchReadEntry topBatch[2];
	int topCount = 0;
	if (!g_IsLeaInstruction) {
	    topBatch[topCount++] = { Tmpadd, 8, &localDecryptKey };
	}
	topBatch[topCount++] = { base_data + SDK.UWorld, 8, &localRawUWorld };
	
	if (topCount > 0) {
		if (!TargetProcess.BatchRead(topBatch, topCount)) {
			FrameTranslateError = true;
		}
	}

	if (!g_IsLeaInstruction) {
		CachedDecryptKey = localDecryptKey;
		if (!CachedDecryptKey) return;
	}

	uintptr_t rawUWorld = localRawUWorld;
	if (!rawUWorld) return;
	
	static uint64_t last_UWorld = 0;
	if (rawUWorld != last_UWorld || !UWorld) {
		UWorld = xe_decrypt(rawUWorld);
		last_UWorld = rawUWorld;
		if (!IsAddrValid(UWorld)) UWorld = 0;
		CurrentLevel = 0;
		GameInstance = 0;
		LocalPlayers = 0;
		PlayerController = 0;
		PlayerCameraManager = 0;
		AcknowledgedPawn = 0;
		OwningActor = 0;
		ActorCache.clear(); 
		Local.KV.clear();
		m_knownNonPlayers.clear();
		m_lastActorsArray = 0;
		bTeamKnown = false;
		bIsMapInitialized = false;
	}
	if (!IsAddrValid(UWorld)) {
		return;
	}

	// P0-3 分频：拓扑层（UWorld -> Level -> Actors -> Pawn -> 相机管理器）~10 Hz 就够。
	// 还没进图（bIsMapInitialized == false）时每轮都跑，保证进图/切图不会变慢。
	if (bIsMapInitialized && (TickCounter % DivCache) != 0) {
		return;
	}

	auto now = std::chrono::steady_clock::now();
	static std::chrono::steady_clock::time_point lastUWorldIdCheckTime;
	static uint32_t cachedRawUWorldId = 0;
	if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastUWorldIdCheckTime).count() > 1000 || cachedRawUWorldId == 0) {
		cachedRawUWorldId = SafeRead<uint32_t>(UWorld + SDK.ObjectID, "UWorld_ObjectID");
		lastUWorldIdCheckTime = now;
	}
	uint32_t rawUworldId = cachedRawUWorldId;
	if (FrameTranslateError) {
		static std::chrono::steady_clock::time_point lastFault1;
		if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastFault1).count() > 2000) {
			LOG("[-] FAULT on UWorld_ObjectID! UWorld: 0x%p | rawUWorld: 0x%p | DecryptKey: 0x%p\n", UWorld, (void*)rawUWorld, (void*)CachedDecryptKey);
			lastFault1 = now;
		}
		return;
	}

	auto UWorldID = DecryptCIndex(rawUworldId);
	std::string MapName = GetNamesFromList(UWorldID);
	
	if (MapName.empty() || MapName == "Unknown" || MapName == "UNKOWNNAME") {
		MapName = GetNames(UWorldID);
		if (!MapName.empty() && MapName != "UNKOWNNAME") {
			Local.KV[UWorldID] = MapName;
		}
	}

	if (MapName.find("Lobby") != std::string::npos || MapName.empty() || MapName.find("Unknown") != std::string::npos) {
		static bool lobbyLogged = false;
		if (!lobbyLogged) {
			LOG("[!] WARNING: Map check triggered Lobby/Reset state. MapName: '%s' | UWorldID: %u | UWorld: 0x%p\n", MapName.c_str(), UWorldID, (void*)UWorld);
			lobbyLogged = true;
		}
		oldMapName = "";
		MaxPacket = 0;
		PlayerCameraManager = 0;    
		AcknowledgedPawn = 0;
		bIsMapInitialized = false;   
		return;
	}

	if (MapName != oldMapName) {
		MaxPacket = 0;
		LOG("[+] Map Changed: %s\n", MapName.c_str());
		bIsMapInitialized = false;
	}
	oldMapName = MapName;

	if (!bIsMapInitialized) {
		CurrentLevel = xe_decrypt(SafeRead<uint64_t>(UWorld + SDK.CurrentLevel, "CurrentLevel"));
		if (!IsAddrValid(CurrentLevel) || FrameTranslateError) return;

		GameInstance = xe_decrypt(SafeRead<uint64_t>(UWorld + SDK.GameInstance, "GameInstance"));
		if (!IsAddrValid(GameInstance) || FrameTranslateError) return;

		LocalPlayers = xe_decrypt(SafeRead<uint64_t>(SafeRead<uint64_t>(GameInstance + SDK.LocalPlayers, "LocalPlayers_Ptr"), "LocalPlayers_Val"));
		if (!IsAddrValid(LocalPlayers) || FrameTranslateError) return;

		PlayerController = xe_decrypt(SafeRead<uint64_t>(LocalPlayers + SDK.PlayerController, "PlayerController"));
		if (!IsAddrValid(PlayerController) || FrameTranslateError) return;

		OwningActor = xe_decrypt(SafeRead<uint64_t>(CurrentLevel + SDK.Actors, "ActorsArray"));
		if (!IsAddrValid(OwningActor) || FrameTranslateError) return;

		bIsMapInitialized = true;
	}

	static uint64_t lastRawPawn = 0;
	uint64_t rawPawn = 0;
	uint64_t rawCameraManager = 0;
	int spectatedCount = 0;
	int maxPacket = 0;
	uint64_t actorsArray = 0;

	DriverInterfaceV3::BatchReadEntry cacheBatch[6];
	int bCount = 0;
	
	cacheBatch[bCount++] = { PlayerController + SDK.PlayerCameraManager, 8, &rawCameraManager };
	cacheBatch[bCount++] = { PlayerController + SDK.AcknowledgedPawn, 8, &rawPawn };
	if (AcknowledgedPawn) cacheBatch[bCount++] = { AcknowledgedPawn + SDK.SpectatedCount, 4, &spectatedCount };
	cacheBatch[bCount++] = { OwningActor, 8, &actorsArray };
	cacheBatch[bCount++] = { OwningActor + 8, 4, &maxPacket };

	if (bCount > 0) TargetProcess.BatchRead(cacheBatch, bCount);

	PlayerCameraManager = rawCameraManager;
	if (!IsAddrValid(PlayerCameraManager)) {
		return;
	}

	if (rawPawn != lastRawPawn || !AcknowledgedPawn) {
		AcknowledgedPawn = xe_decrypt(rawPawn);
		if (!IsAddrValid(AcknowledgedPawn)) AcknowledgedPawn = 0;
		lastRawPawn = rawPawn;

		// P0-2：本地 Pawn 只在这里读一次 ObjectID 判明身份（坐在载具里时它不是玩家 Pawn）
		bIsDriving = false;
		bTeamKnown = false;
		LocalCharacterPawn = 0;
		if (AcknowledgedPawn) {
			uint32_t pawnRawId = 0;
			if (TargetProcess.Read(AcknowledgedPawn + SDK.ObjectID, &pawnRawId, sizeof(pawnRawId), "PawnObjectID") && pawnRawId) {
				const uint32_t pawnId = DecryptCIndex(pawnRawId);
				std::string pawnName = GetNamesFromList(pawnId);
				if (pawnName.empty()) {
					pawnName = GetNames(pawnId);
					Local.KV[pawnId] = pawnName;
				}
				if (IsPlayer(pawnName) == 0) bIsDriving = true;
				else LocalCharacterPawn = AcknowledgedPawn;
			} else {
				LocalCharacterPawn = AcknowledgedPawn;   // 读失败先按玩家处理
			}
		}
	}

	Local.SpectatedCount = spectatedCount;
	MaxPacket = maxPacket;
	uint64_t ActorsArray = actorsArray;

	if (MaxPacket <= 0 || MaxPacket > 20000 || !IsAddrValid(ActorsArray)) return;

	// P0-2：先过滤再读。
	// 旧逻辑每秒把 490 个 actor 的 ObjectID 全部重读一遍（490 次 IOCTL，一次性 ~2.5 ms 卡顿）；
	// 现在只对「没见过的地址」读 ObjectID，已确认的玩家 / 投掷物 / 非玩家全部跳过。
	if (std::chrono::duration_cast<std::chrono::milliseconds>(now - LastActorRefreshTimestamp).count() > 1000 || Actors.empty()) {
		std::vector<uint64_t> entitylist(MaxPacket);
		if (!TargetProcess.Read(ActorsArray, entitylist.data(), MaxPacket * sizeof(uint64_t), "ActorEntityBuffer")) {
			return;
		}

		// 关卡/数组换了：地址可能被复用，非玩家缓存作废
		if (ActorsArray != m_lastActorsArray) {
			m_lastActorsArray = ActorsArray;
			m_knownNonPlayers.clear();
			bTeamKnown = false;
		}

		m_present.clear();
		m_present.reserve(entitylist.size() * 2);
		for (uint64_t addr : entitylist) {
			if (addr >= 0x1000000) m_present.insert(addr);
		}

		// 已经销毁的实体 / 已不存在的地址，从缓存里清掉
		for (auto it = ActorCache.begin(); it != ActorCache.end(); ) {
			if (!m_present.count(it->first)) it = ActorCache.erase(it);
			else ++it;
		}
		for (auto it = m_knownNonPlayers.begin(); it != m_knownNonPlayers.end(); ) {
			if (!m_present.count(*it)) it = m_knownNonPlayers.erase(it);
			else ++it;
		}

		// 真正没见过的地址（稳定状态下每轮 0~几个，不再是一秒 490 次）
		m_newAddrs.clear();
		for (uint64_t addr : entitylist) {
			if (addr < 0x1000000) continue;
			if (ActorCache.count(addr) || m_knownNonPlayers.count(addr)) continue;
			m_newAddrs.push_back(addr);
		}

		for (size_t off = 0; off < m_newAddrs.size(); off += MAX_BATCH_ENTRIES) {
			const size_t chunk = std::min((size_t)MAX_BATCH_ENTRIES, m_newAddrs.size() - off);
			m_batch.resize(chunk);
			m_status.assign(chunk, 0);
			uint32_t ids[MAX_BATCH_ENTRIES] = { 0 };

			for (size_t j = 0; j < chunk; ++j)
				m_batch[j] = { m_newAddrs[off + j] + SDK.ObjectID, sizeof(uint32_t), &ids[j] };

			TargetProcess.BatchRead(m_batch.data(), chunk, m_status.data());

			for (size_t j = 0; j < chunk; ++j) {
				if (!m_status[j] || ids[j] == 0) continue;      // 读失败/空 ID：下一轮再试
				const uint64_t addr = m_newAddrs[off + j];

				const int id = DecryptCIndex(ids[j]);
				std::string name = GetNamesFromList(id);
				if (name.empty()) {
					name = GetNames(id);
					Local.KV[id] = name;
				}

				const int playerType = IsPlayer(name);
				if (playerType == 0) {
					const int explosionRadius = IsProjectile(name);
					if (explosionRadius > 0) {
						auto grenade = std::make_shared<ActorEntity>(addr);
						grenade->id = (int)ids[j];
						grenade->PlayerType = 3;
						grenade->objName = name;
						grenade->ExplosionRadius = (float)explosionRadius;
						ActorCache[addr] = grenade;
					} else {
						m_knownNonPlayers.insert(addr);
					}
					continue;
				}

				auto entity = std::make_shared<ActorEntity>(addr);
				entity->id = (int)ids[j];
				entity->PlayerType = playerType;
				entity->objName = name;
				entity->TempId = id;
				GetIndex(entity->index, entity->objName);
				ActorCache[addr] = entity;
			}
		}

		// 重建绘制列表
		Actors.clear();
		GrenadeActors.clear();
		Actors.reserve(ActorCache.size());
		for (auto& kv : ActorCache) {
			auto& e = kv.second;
			if (!e) continue;
			if (e->PlayerType == 3) { GrenadeActors.push_back(e); continue; }
			if (e->RootComponent) e->isCheck = true;
			Actors.push_back(e);
		}
		std::sort(Actors.begin(), Actors.end(),
			[](const std::shared_ptr<ActorEntity>& a, const std::shared_ptr<ActorEntity>& b) { return a->Class < b->Class; });

		GPerf.nonPlayerCount.store((uint32_t)m_knownNonPlayers.size(), std::memory_order_relaxed);
		LastActorRefreshTimestamp = now;
	}

}

int Engine::IsPlayer(std::string entity_name) {
	if (entity_name.empty() || entity_name == "" || entity_name == "Unknown") { return 0; }
	if (entity_name == "AIPawn_Base_Female_C") { return 1; }
	if (entity_name == "AIPawn_Base_Male_C") { return 1; }
	if (entity_name == "UltAIPawn_Base_C") { return 1; }
	if (entity_name == "UltAIPawn_Base_Female_C") { return 1; }
	if (entity_name == "UltAIPawn_Base_Male_C") {return 1; }
	if (entity_name == "UltAIPawn_Base_Pillar_C") {return 1; }
	if (entity_name == "UltAIPawn_Base_Female_Pillar_C") {return 1; }
	if (entity_name == "UltAIPawn_Base_Male_Pillar_C") {return 1; }
	if (entity_name == "BP_MarketAI_Pawn_C") {return 1; }
	if (entity_name == "RegistedPlayer") {return 2; }
	if (entity_name == "PlayerMale_A") {return 2; }
	if (entity_name == "PlayerMale_A_C") {return 2; }
	if (entity_name == "PlayerFemale_A") {return 2; }
	if (entity_name == "PlayerFemale_A_C") {return 2; }
	return 0;
}
int Engine::IsProjectile(const std::string& name) {
	if (name == "ProjGrenade_C")      return 500;  
	if (name == "ProjMolotov_C")      return 200;  
	return 0;
}

void Engine::UpdateGrenades() {
	if (GrenadeActors.empty()) return;
	if ((TickCounter % DivGrenade) != 0) return;   // P0-3：投掷物 15 Hz 足够

	struct GrenadeReadInfo {
		std::shared_ptr<ActorEntity> actor;
		float timeTillExplosion = 0.0f;
		uint32_t explodeState = 0;
		UEVector pos = {};
		uint64_t encryptedRoot = 0;
		uint8_t  bulk[0x720] = { 0 };   // Class+0xF8 .. +0x818：RootComponent + 引信 + 状态
	};

	std::vector<GrenadeReadInfo> infos(GrenadeActors.size());

	// P0-1：原来 3 次小读（0xF8 / 0x80C / 0x600）合并成 1 次 0x720
	std::vector<DriverInterfaceV3::BatchReadEntry> batch1;
	for (size_t i = 0; i < GrenadeActors.size(); i++) {
		infos[i].actor = GrenadeActors[i];
		auto addr = GrenadeActors[i]->Class;
		if (!addr) continue;

		batch1.push_back({ addr + SDK.RootComponent, sizeof(infos[i].bulk), infos[i].bulk });
	}

	for (size_t i = 0; i < batch1.size(); i += MAX_BATCH_ENTRIES) {
		size_t chunk = std::min((size_t)MAX_BATCH_ENTRIES, batch1.size() - i);
		TargetProcess.BatchRead(&batch1[i], chunk);
	}

	for (auto& info : infos) {
		if (!info.actor) continue;
		memcpy(&info.encryptedRoot, info.bulk, sizeof(uint64_t));
		memcpy(&info.timeTillExplosion, info.bulk + (SDK.TimeTillExplosion - SDK.RootComponent), sizeof(float));
		memcpy(&info.explodeState, info.bulk + (SDK.ExplodeState - SDK.RootComponent), sizeof(uint32_t));
	}

	std::vector<DriverInterfaceV3::BatchReadEntry> batch2;
	for (size_t i = 0; i < infos.size(); i++) {
		if (!infos[i].encryptedRoot) continue;
		auto root = xe_decrypt(infos[i].encryptedRoot);
		if (!IsAddrValid(root)) continue;
		infos[i].actor->RootComponent = root;
		batch2.push_back({ root + SDK.ComponentLocation, sizeof(UEVector), &infos[i].pos });
	}

	for (size_t i = 0; i < batch2.size(); i += MAX_BATCH_ENTRIES) {
		size_t chunk = std::min((size_t)MAX_BATCH_ENTRIES, batch2.size() - i);
		TargetProcess.BatchRead(&batch2[i], chunk);
	}

	for (size_t i = 0; i < infos.size(); i++) {
		auto& a = infos[i].actor;
		a->TimeTillExplosion = infos[i].timeTillExplosion;
		a->ExplodeState = infos[i].explodeState;
		if (infos[i].pos.X != 0.0 || infos[i].pos.Y != 0.0) {
			a->UEPosition = infos[i].pos;
			a->LastGoodPosition = infos[i].pos;
		}
	}
}
void Engine::GetGNames()
{
	GNames = xe_decrypt(SafeRead<uint64_t>(CachedBaseAddress + SDK.GNames, "GNamesArray"));
	GNames = xe_decrypt(SafeRead<uint64_t>(GNames + SDK.GNames_offset, "GNamesPtr"));
}
struct StringA
{
	char buffer[1024];
};
std::string Engine::GetNamesFromList(DWORD ID)
{
	return Local.KV[ID];
}
std::string Engine::GetNames(DWORD ID)
{
	std::string emp = "UNKOWNNAME";
	if (ID <= 0) return emp;
	uint32_t IdDiv = ID / SDK.ElementsPerChunk;
	uint32_t Idtemp = ID % SDK.ElementsPerChunk;
	uint64_t Serial = TargetProcess.Read<uint64_t>(GNames + IdDiv * 0x8, "GNamesChunk");

	if (!Serial || Serial < 0x100000)
		return emp;
	uint64_t pName = TargetProcess.Read<uint64_t>(Serial + 0x8 * Idtemp, "GNamesSerial");

	if (!pName || pName < 0x100000)
		return emp;

	StringA names = TargetProcess.Read<StringA>(pName + 0x10, "GNamesStringA");
	names.buffer[1023] = '\0'; 


	char te[256];
	memset(&te, 0, 256);
	if (memcmp(names.buffer, te, 256) == 0)
		return emp;
	std::string str(names.buffer);
	return str;
}
// ===========================================================================
// P0 性能改造后的取数管线
//
// 旧 UpdatePlayers() 对每个 actor 每轮打 5 次独立 IOCTL
// （队伍 4B / 坐标 12B / 速度 12B / 血量 1888B / Mesh 指针 8B），
// 再加 Mesh 大块 2800B 和最多 15 份骨骼，144 Hz 下约 3~4 万次 IOCTL/秒。
// 驱动里每次 IOCTL 都要 PsLookupProcessByProcessId + KeStackAttachProcess，
// 实测跨进程 ~3~6 us（9 KB 大块 ~20 us），这就是掉帧的直接来源。
//
// 现在的做法：
//   P0-1 合并读：坐标+速度 = 1 次 0x118；血量+Mesh 指针 = 1 次 0x760；
//                Mesh 大块收窄到 0x7C0（只覆盖 ToWorld / LastRenderTime / BoneArray）
//   P0-2 先过滤：已确认非玩家不再重复读 ObjectID；队友（非本地）不读
//   P0-3 分频：  坐标 90 Hz、血量 9 Hz、队伍 2 Hz、Mesh 15 Hz、骨骼 18 Hz
// ===========================================================================
void Engine::SetLoopRate(int fastHz)
{
	if (fastHz < 30) fastHz = 30;
	if (fastHz > 120) fastHz = 120;
	if (fastHz == m_fastHz) return;
	m_fastHz = fastHz;

	auto div = [fastHz](int targetHz) -> uint32_t {
		int d = fastHz / (targetHz > 0 ? targetHz : 1);
		return (uint32_t)(d < 1 ? 1 : d);
	};
	DivCache   = div(10);
	DivHealth  = div(9);
	DivTeam    = div(2);
	DivMesh    = div(15);
	DivBones   = div(18);
	DivGrenade = div(15);

	LOG("[PERF] 分频: 快层 %d Hz -> 拓扑 %d Hz, 血量 %d Hz, 队伍 %d Hz, Mesh %d Hz, 骨骼 %d Hz, 投掷物 %d Hz\n",
		fastHz, fastHz / (int)DivCache, fastHz / (int)DivHealth, fastHz / (int)DivTeam,
		fastHz / (int)DivMesh, fastHz / (int)DivBones, fastHz / (int)DivGrenade);
}

void Engine::UpdatePlayers()
{
	uint64_t t0 = PerfQpcNow();
	UpdateWeaponPhysics();
	if (Actors.empty()) return;

	// 每轮的「快」层：坐标 + 速度
	UpdateFastPositions();
	GPerf.stageUs[1].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);

	// 降频层：血量/队伍、Mesh/骨骼（TickCounter 在 Cache() 里自增）
	if ((TickCounter % DivHealth) == 0) {
		t0 = PerfQpcNow();
		UpdateHealthTeam();
		GPerf.stageUs[2].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);
	}
	if ((TickCounter % DivMesh) == 0) {
		t0 = PerfQpcNow();
		UpdateMeshBones();
		GPerf.stageUs[3].fetch_add(PerfQpcUsSince(t0), std::memory_order_relaxed);
	}
}

// ---- 快层：Root+0x130(Location) .. +0x248(Velocity 末尾)，1 次 IOCTL / 人 ----
void Engine::UpdateFastPositions()
{
	const size_t n = Actors.size();
	if (!n) return;

	const size_t SPAN    = 0x118;                                        // 0x130 -> 0x248
	const size_t VEL_OFF = SDK.ComponentVelocity - SDK.ComponentLocation; // 0x10C

	if (m_posVelBuf.size() < n * SPAN) m_posVelBuf.assign(n * SPAN, 0);
	m_batch.resize(n + 1);
	m_status.resize(n + 1);
	m_slotA.assign(n, SIZE_MAX);

	size_t cnt = 0;
	size_t recoilIdx = SIZE_MAX;
	Vector3 localRecoil = { 0.f, 0.f, 0.f };
	size_t skipped = 0;

	if (AcknowledgedPawn && !bIsDriving) {
		recoilIdx = cnt;
		m_batch[cnt++] = { AcknowledgedPawn + SDK.RecoilADSRotation_CP, sizeof(Vector3), &localRecoil };
	}

	for (size_t i = 0; i < n; ++i) {
		auto& e = Actors[i];
		if (!e || !e->RootComponent || !e->isCheck) { skipped++; continue; }
		// P0-2：队友（非本地 Pawn）整轮跳过，旧逻辑也是读出来再丢掉
		if (bTeamKnown && e->Class != AcknowledgedPawn && e->LastTeamNum == Local.Teamid) { skipped++; continue; }
		m_slotA[i] = cnt;
		m_batch[cnt++] = { e->RootComponent + e->RelativeLocation, SPAN, &m_posVelBuf[i * SPAN] };
	}

	if (cnt == 0) return;

	TargetProcess.BatchRead(m_batch.data(), cnt, m_status.data());

	if (recoilIdx != SIZE_MAX && m_status[recoilIdx]) Local.Recoil = localRecoil;

	for (size_t i = 0; i < n; ++i) {
		size_t s = m_slotA[i];
		if (s == SIZE_MAX || !m_status[s]) continue;

		auto& e = Actors[i];
		const uint8_t* p = &m_posVelBuf[i * SPAN];

		UEVector pos{};
		Vector3  vel{};
		memcpy(&pos, p, sizeof(UEVector));
		memcpy(&vel, p + VEL_OFF, sizeof(Vector3));

		if (pos.X != 0.0f || pos.Y != 0.0f || pos.Z != 0.0f) {
			e->UEPosition = pos;
			e->LastGoodPosition = pos;
		} else {
			e->UEPosition = e->LastGoodPosition;   // 读到 0 时保留上一帧有效坐标，避免框闪没
		}
		e->Velocity = vel;
	}

	GPerf.players.store((uint32_t)n, std::memory_order_relaxed);
	GPerf.skippedActors.store((uint32_t)skipped, std::memory_order_relaxed);
}

// ---- 中速层：Class+0x380 起 0x760（血量 + Mesh 指针），队伍单独 4B ----
void Engine::UpdateHealthTeam()
{
	const size_t n = Actors.size();
	if (!n) return;

	const size_t HP_SPAN  = 0x760;                  // Class+0x380 .. +0xAE0（已验证的布局）
	const size_t MESH_OFF = SDK.Mesh - 0x380;       // 0x250：Mesh 指针正好落在血量块内
	const bool   readTeam = (TickCounter % DivTeam) == 0;

	if (m_healthBuf.size() < n * HP_SPAN) m_healthBuf.assign(n * HP_SPAN, 0);
	if (readTeam && m_teamBuf.size() < n) m_teamBuf.assign(n, 0);

	m_batch.resize(n * 2 + 1);
	m_status.resize(n * 2 + 1);
	m_slotA.assign(n, SIZE_MAX);
	m_slotB.assign(n, SIZE_MAX);

	size_t cnt = 0;
	for (size_t i = 0; i < n; ++i) {
		auto& e = Actors[i];
		if (!e || !e->Class) continue;
		if (bTeamKnown && e->Class != AcknowledgedPawn && e->LastTeamNum == Local.Teamid) continue;
		m_slotA[i] = cnt;
		m_batch[cnt++] = { e->Class + 0x380, HP_SPAN, &m_healthBuf[i * HP_SPAN] };
	}

	// 队伍必须对所有人读（不然 Local.Teamid 永远 0，队友过滤会把所有人挡掉）
	if (readTeam) {
		for (size_t i = 0; i < n; ++i) {
			auto& e = Actors[i];
			if (!e || !e->Class) continue;
			m_slotB[i] = cnt;
			m_batch[cnt++] = { e->Class + SDK.LastTeamNum, sizeof(int), &m_teamBuf[i] };
		}
	}

	if (cnt == 0) return;

	TargetProcess.BatchRead(m_batch.data(), cnt, m_status.data());

	for (size_t i = 0; i < n; ++i) {
		auto& e = Actors[i];
		if (!e) continue;

		if (m_slotA[i] != SIZE_MAX && m_status[m_slotA[i]]) {
			e->Health = DecryptHealth(&m_healthBuf[i * HP_SPAN]);

			uint64_t mesh = 0;
			memcpy(&mesh, &m_healthBuf[i * HP_SPAN + MESH_OFF], sizeof(uint64_t));
			if (IsAddrValid(mesh)) e->Mesh = mesh;
		}

		if (m_slotB[i] != SIZE_MAX && m_status[m_slotB[i]]) {
			e->LastTeamNum = m_teamBuf[i];
			if (e->Class == AcknowledgedPawn) {
				Local.Teamid = e->LastTeamNum;
				bTeamKnown = true;
			}
		}
	}
}

// ---- 慢速层：Mesh 大块（ToWorld / LastRenderTime / BoneArray）+ 骨骼 ----
void Engine::UpdateMeshBones()
{
	const size_t n = Actors.size();
	if (!n) return;

	const size_t MESH_SPAN  = SDK.StaticMesh + sizeof(uint64_t) - SDK.ComponentToWorld;  // 0x120..0x8E0 = 0x7C0
	const size_t RENDER_OFF = SDK.LastRenderTimeOnScreen - SDK.ComponentToWorld;        // 0x428
	const size_t BONEARR_OFF = SDK.StaticMesh - SDK.ComponentToWorld;                   // 0x7B8
	const size_t BONE_STRIDE = 190 * sizeof(FTransform);                                // 女性 190 根为上限
	const size_t MAX_MESH  = 24;
	const size_t MAX_BONES = 15;

	Vector3 cam(CameraEntry.POV.Location.X, CameraEntry.POV.Location.Y, CameraEntry.POV.Location.Z);
	const float maxDistUU = (float)Configs.Survivor.MaxDistance * 100.0f;

	m_dist.clear();
	m_dist.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		auto& e = Actors[i];
		if (!e || !e->isCheck || !e->Mesh) continue;
		if (bTeamKnown && e->Class != AcknowledgedPawn && e->LastTeamNum == Local.Teamid) continue;

		float d = Vector3::Distance(cam, e->GetPosition());
		if (e->Class == AcknowledgedPawn) {
			d = -1.0f;                                  // 本地 Pawn 永远排第一（可见性参考时间）
		} else if (e->PlayerType != 0 && d > maxDistUU) {
			continue;                                   // 超距目标不读大块
		}
		m_dist.push_back({ d, i });
	}
	if (m_dist.empty()) return;

	std::sort(m_dist.begin(), m_dist.end(),
		[](const std::pair<float, size_t>& a, const std::pair<float, size_t>& b) { return a.first < b.first; });

	const size_t k = std::min(m_dist.size(), MAX_MESH);
	if (m_meshBuf.size() < k * MESH_SPAN) m_meshBuf.assign(k * MESH_SPAN, 0);
	m_batch.resize(k);
	m_status.resize(k);

	for (size_t j = 0; j < k; ++j) {
		auto& e = Actors[m_dist[j].second];
		m_batch[j] = { e->Mesh + SDK.ComponentToWorld, MESH_SPAN, &m_meshBuf[j * MESH_SPAN] };
	}
	TargetProcess.BatchRead(m_batch.data(), k, m_status.data());

	float localRenderTime = 0.0f;
	for (size_t j = 0; j < k; ++j) {
		if (!m_status[j]) continue;
		auto& e = Actors[m_dist[j].second];
		const uint8_t* p = &m_meshBuf[j * MESH_SPAN];

		memcpy(&e->ToWorld, p + 0, sizeof(FTransform));
		memcpy(&e->BoneArray, p + BONEARR_OFF, sizeof(uint64_t));
		memcpy(&e->LastRenderTime, p + RENDER_OFF, sizeof(float));

		if (e->Class == AcknowledgedPawn) localRenderTime = e->LastRenderTime;
	}
	if (localRenderTime > 0.0f) {
		for (size_t j = 0; j < k; ++j) {
			if (!m_status[j]) continue;
			auto& e = Actors[m_dist[j].second];
			if (e->Class == AcknowledgedPawn) continue;
			e->IsVisible = (e->LastRenderTime + 0.05f >= localRenderTime);
		}
	}

	if (!Configs.Survivor.Skeleton) return;

	m_slotB.clear();
	for (size_t j = 0; j < k && m_slotB.size() < MAX_BONES; ++j) {
		if (!m_status[j]) continue;
		auto& e = Actors[m_dist[j].second];
		if (e->Class == AcknowledgedPawn || e->PlayerType == 0) continue;
		if (e->BoneArray <= 0x1000000) continue;
		m_slotB.push_back(j);
	}
	if (m_slotB.empty()) return;

	const size_t bk = m_slotB.size();
	if (m_boneBuf.size() < bk * BONE_STRIDE) m_boneBuf.assign(bk * BONE_STRIDE, 0);
	m_batch.resize(bk);
	m_status.resize(bk);

	static bool boneCountLogged = false;
	for (size_t q = 0; q < bk; ++q) {
		auto& e = Actors[m_dist[m_slotB[q]].second];
		const size_t boneCount = (e->objName.find("Female") != std::string::npos) ? 190 : 183;
		m_batch[q] = { e->BoneArray + sizeof(FTransform), boneCount * sizeof(FTransform), &m_boneBuf[q * BONE_STRIDE] };
		if (!boneCountLogged) {
			LOG("[PERF] 骨骼块: %zu 根 x %zu B = %zu B/人\n", boneCount, sizeof(FTransform), boneCount * sizeof(FTransform));
			boneCountLogged = true;
		}
	}
	TargetProcess.BatchRead(m_batch.data(), bk, m_status.data());

	for (size_t q = 0; q < bk; ++q) {
		if (!m_status[q]) continue;
		auto& e = Actors[m_dist[m_slotB[q]].second];
		const uint8_t* base = &m_boneBuf[q * BONE_STRIDE];

		auto GetBone = [&](int idx) -> FTransform {
			FTransform t{};
			if (idx >= 1 && idx <= 189)
				memcpy(&t, base + (size_t)(idx - 1) * sizeof(FTransform), sizeof(FTransform));
			return t;
		};

		e->Head      = GetBone(e->index.Head);
		e->neck      = GetBone(e->index.neck);
		e->pelvis    = GetBone(e->index.pelvis);
		e->Lshoulder = GetBone(e->index.Lshoulder);
		e->Lelbow    = GetBone(e->index.Lelbow);
		e->Lhand     = GetBone(e->index.Lhand);
		e->Rshoulder = GetBone(e->index.Rshoulder);
		e->Relbow    = GetBone(e->index.Relbow);
		e->Rhand     = GetBone(e->index.Rhand);
		e->Lbuttock  = GetBone(e->index.Lbuttock);
		e->Lknee     = GetBone(e->index.Lknee);
		e->Lfoot     = GetBone(e->index.Lfoot);
		e->Lball     = GetBone(e->index.Lball);
		e->Rbuttock  = GetBone(e->index.Rbuttock);
		e->Rknee     = GetBone(e->index.Rknee);
		e->Rfoot     = GetBone(e->index.Rfoot);
		e->Rball     = GetBone(e->index.Rball);

		e->SetUp3();
		e->bHasBones = true;
	}
}


void Engine::RefreshViewMatrix()
{
	if (!PlayerCameraManager) return; 

	// P0-1：相机三件套（Pos 0x1068 / Rot 0x1608 / Fov 0x1618）在同一个对象里，
	// 一次 0x5B4 的连续读代替原来 3 次 IOCTL（省 2 次 attach）。
	const size_t CAM_SPAN = 0x5B4;    // 0x1068 .. 0x161C
	uint8_t buf[CAM_SPAN] = { 0 };

	if (TargetProcess.Read(PlayerCameraManager + SDK.CameraPos, buf, CAM_SPAN, "CameraBulk")) {
		memcpy(&CameraEntry.POV.Location, buf, sizeof(UEVector));
		memcpy(&CameraEntry.POV.Rotation, buf + (SDK.CameraRot - SDK.CameraPos), sizeof(UERotator));
		memcpy(&CameraEntry.POV.FOV, buf + (SDK.CameraFov - SDK.CameraPos), sizeof(float));
		CameraViewInfo = CameraEntry.POV;
	}
}

CameraCacheEntry Engine::GetCameraCache()
{
	return CameraEntry;
}

std::vector<std::shared_ptr<ActorEntity>> Engine::GetActors()
{
	return Actors;
}

uint64_t Engine::GetActorSize()
{
	return MaxPacket;
}

