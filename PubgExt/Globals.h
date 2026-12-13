#pragma once
#include "Engine.h"

extern std::shared_ptr<Engine> EngineInstance;
extern std::string ProcessName;

#define IsAddrValid(ptr) (EngineInstance && EngineInstance->CachedBaseAddress && (uintptr_t)(ptr) >= 0x100000 && (uintptr_t)(ptr) < EngineInstance->CachedBaseAddress)



struct _Local
{
	int Teamid;
	int SpectatedCount;
	bool reset;
	Vector3 Recoil;
	std::map<int, std::string> KV;
}inline Local;

// ---------------------------------------------------------------------------
// Offsets for build 27219588 / in-game version PC 2612.1.1 (all verified live)
// ---------------------------------------------------------------------------
struct OFFSET {
	uint64_t GNames_offset = 0x0;
	uint64_t UWorld = 0x15E83C58;
	uint64_t Decrypt = 0x14395528;
	uint64_t GNames = 0x161255B0;
	uint32_t ElementsPerChunk = 0x3FB8;

	uint32_t Offset = 0x8;
	uint64_t NameIndexXor1 = 0x661B9583;
	uint32_t NameIndexOne = 0x0001;
	uint32_t NameIndexTwo = 0x0005;
	uint64_t NameIndexXor2 = 0x76DB613C;
	uint32_t NameIsROR = 0x0001;

	uint32_t CurrentLevel = 0x810;
	uint32_t GameInstance = 0x290;
	uint32_t LocalPlayers = 0x90;
	uint32_t Actors = 0x200;
	uint32_t ObjectID = 0x8;
	uint32_t PlayerController = 0x30;
	uint32_t AcknowledgedPawn = 0x4B0;
	uint32_t PlayerCameraManager = 0x4D8;
	uint32_t RootComponent = 0xF8;
	uint32_t PlayerState = 0x440;
	uint32_t PlayerStatistics = 0x4A8;
	uint32_t Mesh = 0x5D0;
	uint32_t AnimScriptInstance = 0xB20;
	uint32_t StaticMesh = 0x8D8;
	uint32_t LastRenderTimeOnScreen = 0x548;
	uint32_t Health = 0x9C0;
	uint32_t HeaFlag = 0x388;
	uint32_t Health1 = 0x9C0;
	uint32_t Health2 = 0xA08;
	uint32_t Health3 = 0x9EC;
	uint32_t Health4 = 0x9D8;
	uint32_t Health5 = 0x9ED;
	uint32_t Health6 = 0x9E8;
	uint64_t HealthXorKey0 = 0xCEC7A58B;
	uint64_t HealthXorKey1 = 0x9B63B2D4;
	uint64_t HealthXorKey2 = 0xCA8CB0A6;
	uint64_t HealthXorKey3 = 0xD4384814;
	uint64_t HealthXorKey4 = 0x93911D0A;
	uint64_t HealthXorKey5 = 0x23DDB9F6;
	uint64_t HealthXorKey6 = 0x094514C8;
	uint64_t HealthXorKey7 = 0xA622A221;
	uint64_t HealthXorKey8 = 0x0BB97A58;
	uint64_t HealthXorKey9 = 0xB3EFD487;
	uint64_t HealthXorKey10 = 0xE275C1A2;
	uint64_t HealthXorKey11 = 0x848ADB8F;
	uint64_t HealthXorKey12 = 0xBD9311D5;
	uint64_t HealthXorKey13 = 0xD4931407;
	uint64_t HealthXorKey14 = 0x14099E38;
	uint64_t HealthXorKey15 = 0xF6C32A0E;

	uint32_t GroggyHealth = 0xFC8;
	uint32_t LastTeamNum = 0x2220;
	uint32_t CharacterName = 0x1868;
	uint32_t SpectatedCount = 0xFC0;
	uint32_t Eyes = 0x548;

	uint32_t WorldToMap = 0x800;
	uint32_t ComponentToWorld = 0x120;
	uint32_t ComponentLocation = 0x130;
	uint32_t ComponentVelocity = 0x23C;
	uint32_t CameraFov = 0x1618;
	uint32_t CameraRot = 0x1608;
	uint32_t CameraPos = 0x1068;

	uint32_t ItemID = 0x270;
	uint32_t ItemTable = 0xA8;
	uint32_t DroppedItemGroup = 0x270;
	uint32_t DroppedItemGroup_UItem = 0x6E0;

	uint32_t WeaponProcessor = 0x9F0;
	uint32_t EquippedWeapons = 0x120;
	uint32_t CurrentWeaponIndex = 0x1D1;
	uint32_t WeaponTrajectoryData = 0x11D0;
	uint32_t TrajectoryGravityZ = 0x111C;
	uint32_t TrajectoryConfig = 0x100;
	uint32_t ControlRotation_CP = 0x067C;
	uint32_t RecoilADSRotation_CP = 0x824;
	uint32_t LeanLeftAlpha_CP = 0x6C4;
	uint32_t LeanRightAlpha_CP = 0x6C8;

	uint32_t AimOffsets = 0x1A30;
	uint32_t ReplicatedMovement = 0x80;
	uint32_t VehicleRiderComponent = 0x1EF0;
	uint32_t LastVehiclePawn = 0x180;

	uint32_t TimeTillExplosion = 0x80C;
	uint32_t ExplodeState = 0x600;
}inline SDK;
