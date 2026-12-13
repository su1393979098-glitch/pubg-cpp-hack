#pragma once
#include "ActorEntity.h"
#include "EngineStructs.h"
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cstdint>
#include "../driver/driver_interface_v3.h"

class Engine
{

private:
	uint64_t OwningActor;
	int MaxPacket;
	int localTempId;
	std::string oldMapName;
	CameraCacheEntry CameraEntry; // ScriptStruct Engine.CameraCacheEntry
	MinimalViewInfo CameraViewInfo; // ScriptStruct Engine.MinimalViewInfo
	
	std::chrono::steady_clock::time_point LastActorRefreshTimestamp;
	std::chrono::steady_clock::time_point LastWeaponUpdateTimestamp;
	bool bIsMapInitialized = false;
	bool bIsDriving = false;

	float CurrentBulletSpeed = 0.0f;
	float CurrentGravity = -9.8f;
	float CurrentSimulationSubstepTime = 0.016f;
	float CurrentVDragCoefficient = 1.0f;

	// ---------------- 性能改造（P0） ----------------
	// P0-3 分频：一次循环 = 1 个 fast tick，其它层按各自 Div 取模降频
	uint64_t TickCounter = 0;
	int      m_fastHz = 0;
	uint32_t DivCache = 9;     // 拓扑解析（UWorld→Level→Actors→Pawn→相机管理器）~10 Hz
	uint32_t DivHealth = 10;   // 血量 + Mesh 指针 ~9 Hz
	uint32_t DivTeam = 45;     // 队伍 ~2 Hz
	uint32_t DivMesh = 6;      // Mesh 大块（ToWorld/BoneArray/可见性）~15 Hz
	uint32_t DivBones = 5;     // 骨骼 ~18 Hz
	uint32_t DivGrenade = 6;   // 投掷物 ~15 Hz

	// 复用缓冲：以前每帧 new 一份 ~0.5 MB 的 ActorReadInfo 再 memset，纯浪费
	std::vector<uint8_t>  m_posVelBuf;   // N * 0x118
	std::vector<uint8_t>  m_healthBuf;   // N * 0x760
	std::vector<uint8_t>  m_meshBuf;     // K * 0x7C0
	std::vector<uint8_t>  m_boneBuf;     // K * 190 * sizeof(FTransform)
	std::vector<int>      m_teamBuf;     // N
	std::vector<size_t>   m_slotA, m_slotB;
	std::vector<std::pair<float, size_t>> m_dist;
	std::vector<DriverInterfaceV3::BatchReadEntry> m_batch;
	std::vector<uint8_t>  m_status;
	std::vector<uint64_t> m_newAddrs;
	std::unordered_set<uint64_t> m_present;          // 本轮 actor 数组里出现过的地址
	std::unordered_set<uint64_t> m_knownNonPlayers;  // 已确认不是玩家/投掷物，不必再读 ObjectID
	uint64_t m_lastActorsArray = 0;
	bool     bTeamKnown = false;   // 本地队伍号是否已读到（没读到之前不做队友过滤）

	void UpdateFastPositions();   // 每 tick：坐标 + 速度（1 次读/人）
	void UpdateHealthTeam();      // 降频：血量 + Mesh 指针（1 次读/人，顺带队伍）
	void UpdateMeshBones();       // 降频：Mesh 大块 + 骨骼

public:
	uintptr_t CachedBaseAddress = 0;
	uint64_t LocalCharacterPawn = 0;
	uint64_t CachedDecryptKey = 0;
	bool FrameTranslateError = false;

	// 由内存线程按当前读取频率换算各层分频系数
	void SetLoopRate(int fastHz);
	uint32_t GetDivCache() const { return DivCache; }

	template<typename T>
	T SafeRead(uintptr_t addr, const char* name) {
		if (FrameTranslateError) return T{};
		T val{};
		if (!TargetProcess.Read(addr, &val, sizeof(T), name)) {
			FrameTranslateError = true;
			return T{};
		}
		return val;
	}

	float GetCurrentBulletSpeed() { return CurrentBulletSpeed; }
	float GetCurrentGravity() { return CurrentGravity; }

	uint64_t UWorld, CurrentLevel, GameInstance, LocalPlayers, PlayerController, AcknowledgedPawn, PlayerCameraManager, GNames;
	std::vector<std::shared_ptr<ActorEntity>> Actors;
	std::vector<std::shared_ptr<ActorEntity>> GrenadeActors;  // Grenade/Molotov ESP
	std::unordered_map<uint64_t, std::shared_ptr<ActorEntity>> ActorCache;
	Engine();
	~Engine();
	inline bool InitDecrypt(uint64_t offset);
	void Cache();
	void UpdatePlayers();
	void UpdateGrenades();  // Read projectile-specific offsets for grenade ESP
	void UpdateWeaponPhysics();
	Vector3 GetPrediction(const std::shared_ptr<ActorEntity>& target, const Vector3& targetPos, float& dropPitchOffset);
	std::vector<std::shared_ptr<ActorEntity>> GetActors();
	CameraCacheEntry GetCameraCache();
	void RefreshViewMatrix();
	uint64_t GetActorSize();
	uintptr_t xe_decrypt(const uintptr_t encrypted);
	void HealthDecipher(uint8_t* a1, uint32_t a3);
	float DecryptHealth(uint8_t* buffer);
	DWORD DecryptCIndex(DWORD Encrypted);
	void GetGNames();
	int IsPlayer(std::string entity_name);
	int IsProjectile(const std::string& entity_name);  // Returns explosion radius (UU) or 0
	std::string GetNamesFromList(DWORD ID);
	std::string GetNames(DWORD ID);
};