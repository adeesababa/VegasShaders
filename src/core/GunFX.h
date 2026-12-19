#pragma once

// UNOFFICIAL 2026-11-28 GunFX: Unified G-Buffer + Pre-Tonemap HDR Vulkan Compute Gun Effects:
//   - Compute\GunSurface.spv : Deferred G-buffer PBR barrel blackbody heat glow + per-shot muzzle flash bounce (World & First-Person)
//   - Compute\GunVolume.spv  : Pre-Tonemap HDR depth-tested volumetric gunsmoke (muzzle puff, ejection port puff, hot barrel wisp,
//                              cigarette after-fire trail), lingering room haze + ragged bullet tunnels, ballistic powder sparks,
//                              and depth-aware convective barrel heat haze + muzzle blast shockwave.

#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>
#include "GpuProfiler.h"
#include "FailOnce.h"
#include "CapturedNormals.h"
#include "LinearScene.h"
#include "DeferredDepth.h"
#include "DeferredFirstPerson.h"
#include "DeferredRenderer.h"
#include "DxvkCompute.h"
#include "LinearScene.h"
#include "RenderRect.h"
#include "RtLightUnits.h"
#include "WeaponMask.h"
#include "GunShape.h"
#include "GunFXStrand.h"

namespace GunFX {

	inline constexpr int kMaxSmokeSegs = 192;
	inline constexpr int kMaxHazeBlobs = 32;
	inline constexpr int kMaxBullets   = 16;
	inline constexpr int kMaxSparks    = 32;
	inline constexpr float kGravityZ   = -386.0f;

	// ---- Compute UBOs matching GunSurface.comp & GunVolume.comp std140 1:1 ----
	struct SurfacePush {
		UINT pointSampler;
		UINT noiseSampler;
		UINT pad0;
		UINT pad1;
	};

	struct SurfaceConstants {
		int   viewport[4];
		int   flags[4];        // isFirstPerson, hasWeaponMask, hasGBuffer, debugView
		float cam[6][4];
		float eyeDepth[4];     // eye.xyz, depthMode (0=normals.b, 1=linear, 2=raw INTZ)
		float gamma[4];        // gamma, 1/gamma, isLinear, timeSec
		float barrelMuzzle[4]; // muzzle.xyz, heat01
		float barrelAxis[4];   // rearAxis.xyz, hotLength
		float barrelShape[4];  // radius, forwardReach, glowStrength, metalGate
		float flashPosInt[4];  // flashPos.xyz, intensity
		float flashColRad[4];  // r, g, b, radius
	};
	static_assert(sizeof(SurfaceConstants) == 240, "GunFX::SurfaceConstants std140 mismatch");

	struct VolumePush {
		UINT pointSampler;
		UINT linearSampler;
		UINT noiseSampler;
		UINT pad0;
	};

	struct GpuSmokeSeg {
		float pA_rA[4];
		float pB_rB[4];
		float dA_dB_age_flags[4];
		float texA_texB_ageA_ageB[4];
	};
	static_assert(sizeof(GpuSmokeSeg) == 64, "GpuSmokeSeg std140 mismatch");

	struct GpuHazeBlob {
		float posRad[4];
		float densAgeSeed[4];
	};
	static_assert(sizeof(GpuHazeBlob) == 32, "GpuHazeBlob std140 mismatch");

	struct GpuBullet {
		float originSince[4];
		float dirStr[4];
	};
	static_assert(sizeof(GpuBullet) == 32, "GpuBullet std140 mismatch");

	struct GpuSpark {
		float pA_rad[4];
		float pB_life[4];
	};
	static_assert(sizeof(GpuSpark) == 32, "GpuSpark std140 mismatch");

	struct VolumeConstants {
		int   viewport[4];
		int   counts[4];     // smokeCount, hazeCount, bulletCount, sparkCount
		int   flags[4];      // hasVmDepth, hasWeaponMask, hasDistortCopy, debugView
		float cam[6][4];
		float eyeDepth[4];   // eye.xyz, farZ
		float params[4];     // smokeBrightness, smokeOpacity, timeSec, bulletLife
		float sunDir[4];     // toSun.xyz, isExterior (0/1)
		float sunColor[4];   // sunCol.rgb, playerMoveFactor (0..1)
		float gamma[4];      // gamma, 1/gamma, isLinear, noiseAmount
		float ambient[4];    // flat ambient.rgb, skyScale
		float skySH[9][4];
		float flashPosInt[4];
		float flashColRad[4];
		float hazeLine[4];
		float hazeParams[4]; // heatHazePx, barrelViewDepth, blastPx, blastRadiusPx
		float smokeLook[4];  // tint, depthRelief, selfShadow, gunInFront
		float vmRect[4];     // vmUvScale.xy, vmUvOffset.xy
		GpuSmokeSeg smoke[kMaxSmokeSegs];
		GpuHazeBlob haze[kMaxHazeBlobs];
		GpuBullet   bullets[kMaxBullets];
		GpuSpark    sparks[kMaxSparks];
	};
	static_assert(sizeof(VolumeConstants) == 15328, "GunFX::VolumeConstants std140 mismatch");

	// ---- Simulation State ----
	struct PendingEvent {
		void* actor;
		void* weapon;
		bool  eject;
		bool  ejectFromAnim;
	};

	// (2026-12-12) the smoke chains (SmokeNode / SmokeChain / HazeState) are GunFXStrand's again (November's strand).

	struct SparkState {
		float  pos[3] = {};
		float  vel[3] = {};
		float  prevPos[3] = {};
		float  radius = 0.48f;
		double bornAt = 0.0;
		double life = 0.25;
	};

	// Hook addresses targeting FalloutNV.exe 1.4.0.525
	typedef void(__thiscall* WeaponFn)(void* weapon, void* actor);
	inline WeaponFn OriginalFire[3] = {};
	inline WeaponFn OriginalEject[2] = {};
	inline constexpr UInt32 kFireSites[3] = { 0x008BADE9, 0x0087BA71, 0x005DA5F8 };
	inline constexpr UInt32 kEjectSites[2] = { 0x00524A93, 0x008BB4C5 };

	inline CRITICAL_SECTION EventLock = {};
	inline bool LockReady = false;
	inline PendingEvent EventQueue[64] = {};
	inline int EventCount = 0;
	inline bool HooksInstalled = false;

	// GPU compute resources
	inline IDirect3DDevice9* CreatedDevice = nullptr;
	inline ID3D9NvrExtPipeline* SurfacePipe = nullptr;
	inline ID3D9NvrExtPipeline* SmokeHalfPipe = nullptr;
	inline ID3D9NvrExtPipeline* VolumePipe = nullptr;
	inline ID3D9NvrExtBuffer* SurfaceUbo = nullptr;
	inline ID3D9NvrExtBuffer* VolumeUbo = nullptr;
	inline IDirect3DTexture9* SceneCopyTex = nullptr;
	inline IDirect3DSurface9* SceneCopySurf = nullptr;
	inline D3DSURFACE_DESC SceneCopyDesc = {};
	inline IDirect3DTexture9* SmokeHalfTex = nullptr;
	inline IDirect3DSurface9* SmokeHalfSurf = nullptr;
	inline IDirect3DTexture9* SmokeHazeTex = nullptr;
	inline IDirect3DSurface9* SmokeHazeSurf = nullptr;
	inline UINT SmokeHalfW = 0;
	inline UINT SmokeHalfH = 0;
	inline IDirect3DTexture9* DummyRtTex = nullptr;
	inline IDirect3DSurface9* DummyRtSurf = nullptr;
	inline bool InitTried = false;
	inline bool InitFailed = false;
	inline FailOnce::Latch AllocFail{"GunFX"};	// (2026-12-09 audit) an allocation failure is tried again after a cell change (RetryFailedEffects)

	// Clock, per-weapon heat & active world simulation state
	inline double SimClock = 0.0;
	inline double LastRealClock = -1.0;
	inline UInt32 LastSpaceKey = 0;
	inline bool   HasSpaceKey = false;
	inline float  LastCamPos[3] = {};
	inline bool   HasLastCam = false;
	inline float  PlayerMoveFactor = 0.0f;

	inline std::unordered_map<UInt32, float> WeaponHeats;
	inline UInt32 ActiveWeaponId = 0;
	inline float  CurHeat = 0.0f;
	inline float  VisualHeat = 0.0f;
	inline float  VisualHaze = 0.0f;
	inline float  AvgShotInterval = 0.35f;
	inline double LastShotSim = -1e9;
	inline double LastFlashSim = -1e9;
	inline float  LastFlashPos[3] = {};
	inline float  LastFlashCol[3] = { 1.0f, 0.54f, 0.18f };
	inline double LastBlastSim = -1e9;

	inline float  WorldMuzzle[3] = { 0.0f, 0.0f, -100000.0f };
	inline float  WorldRearAxis[3] = { 0.0f, -1.0f, 0.0f };
	inline float  GunVel[3] = {};
	inline bool   HaveWorldMuzzle = false;
	// (2026-12-12) the smoke's anchor this frame: the muzzle node + [Muzzle] offset (1, 2, 0) in its own axes (November's), world
	inline float  StrandAnchor[3] = {};

	// First-person camera barrel overlay snapshot for PreTonemap GunVolume
	inline bool   HaveFpHazeLine = false;
	inline float  FpHazeLine[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
	inline float  FpHazeDepth = 20.0f;

	inline std::vector<SparkState> Sparks;
	inline bool ResetPending = false;
	inline int LoggedFpGlow = 0;

	// Background weapon-mesh SDF (GunShape) for realistic smoke collision & flow around scopes/rails/receivers
	struct ShapeJob {
		std::vector<float> tris;
		NiAVObject* root = nullptr;
		UInt32 weaponId = 0;
		LONG gen = 0;
		GunShape* result = nullptr;
		int parts = 0, skipped = 0, triangles = 0;
		double ms = 0.0;
	};
	inline constexpr size_t kShapeMaxTriangles = 300000;
	inline GunShape* Shape = nullptr;
	inline NiAVObject* ShapeRoot = nullptr;
	inline UInt32 ShapeWeaponId = 0;
	inline bool ShapeBuilding = false;
	inline ShapeJob* volatile ShapeDone = nullptr;
	inline HANDLE ShapeThread = nullptr;
	inline volatile LONG ShapeStop = 0;
	inline volatile LONG ShapeGen = 0;
	inline bool ShapeOn = false;
	inline bool ShapeAlongX = false;
	inline float ShapeRot[9] = {};
	inline float ShapePos[3] = {};
	inline float ShapeScale = 1.0f;
	inline int ShapeTries = 0;
	inline ULONGLONG ShapeTriedAt = 0;
	inline float LastFpShift[3] = {};

	inline float Hash01(UInt32 x) {
		x ^= x >> 16; x *= 0x7feb352du;
		x ^= x >> 15; x *= 0x846ca68bu;
		x ^= x >> 16;
		return (float)(x & 0xFFFFFFu) / 16777216.0f;
	}

	inline void NoteEvent(void* weapon, void* actor, bool eject, bool ejectFromAnim) {
		if (!weapon || !actor || !LockReady) return;
		EnterCriticalSection(&EventLock);
		if (EventCount < 64) EventQueue[EventCount++] = { actor, weapon, eject, ejectFromAnim };
		LeaveCriticalSection(&EventLock);
	}

	inline void __fastcall FireHook0(void* weapon, void*, void* actor) { OriginalFire[0](weapon, actor); NoteEvent(weapon, actor, false, false); }
	inline void __fastcall FireHook1(void* weapon, void*, void* actor) { OriginalFire[1](weapon, actor); NoteEvent(weapon, actor, false, false); }
	inline void __fastcall FireHook2(void* weapon, void*, void* actor) { OriginalFire[2](weapon, actor); NoteEvent(weapon, actor, false, false); }
	inline void __fastcall EjectHook0(void* weapon, void*, void* actor) { OriginalEject[0](weapon, actor); NoteEvent(weapon, actor, true, false); }
	inline void __fastcall EjectHook1(void* weapon, void*, void* actor) { OriginalEject[1](weapon, actor); NoteEvent(weapon, actor, true, true); }

	inline bool PatchCallSite(UInt32 site, void* hook, WeaponFn* original) {
		UInt8* p = (UInt8*)site;
		if (p[0] != 0xE8) {
			Logger::Log("UNOFFICIAL GunFX: call site %08X is not CALL (byte %02X); skipped", site, p[0]);
			return false;
		}
		*original = (WeaponFn)(site + 5 + *(int*)(p + 1));
		DWORD old = 0;
		VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
		*(int*)(p + 1) = (int)((UInt32)hook - (site + 5));
		VirtualProtect(p, 5, old, &old);
		return true;
	}

	inline void DisableLegacyPlugin() {
		HMODULE self = nullptr;
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&DisableLegacyPlugin, &self);
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
		if (snap == INVALID_HANDLE_VALUE) return;
		MODULEENTRY32W entry = {};
		entry.dwSize = sizeof(entry);
		for (BOOL more = Module32FirstW(snap, &entry); more; more = Module32NextW(snap, &entry)) {
			if (entry.hModule == self) continue;
			typedef void(__cdecl* SetFn)(UInt32);
			if (SetFn set = (SetFn)GetProcAddress(entry.hModule, "GunFX_SetSwitches")) {
				set(0);
				Logger::Log("UNOFFICIAL GunFX: disabled leftover external %ls (built-in G-buffer GunFX replaces it)", entry.szModule);
			}
		}
		CloseHandle(snap);
	}

	inline void ResetState() {
		if (LockReady) {
			EnterCriticalSection(&EventLock);
			EventCount = 0;
			LeaveCriticalSection(&EventLock);
		}
		InterlockedIncrement(&ShapeGen);
		ShapeRoot = nullptr;
		ShapeWeaponId = 0;
		ShapeOn = false;
		ResetPending = true;
	}

	inline void ClearTransientFx() {
		GunFXStrand::Reset();
		Sparks.clear();
		LastFlashSim = -1e9;
		LastBlastSim = -1e9;
		HaveFpHazeLine = false;
	}

	inline void ClearGunShape() {
		InterlockedIncrement(&ShapeGen);
		if (ShapeJob* done = (ShapeJob*)InterlockedExchangePointer((PVOID volatile*)&ShapeDone, nullptr)) {
			ShapeBuilding = false;
			delete done->result;
			delete done;
		}
		delete Shape;
		Shape = nullptr;
		ShapeRoot = nullptr;
		ShapeWeaponId = 0;
		ShapeOn = false;
		ShapeAlongX = false;
		ShapeTries = 0;
		ShapeTriedAt = 0;
	}

	inline void ShutdownShapeWorker() {
		InterlockedExchange(&ShapeStop, 1);
		InterlockedIncrement(&ShapeGen);
		if (ShapeThread) {
			WaitForSingleObject(ShapeThread, 2000);
			CloseHandle(ShapeThread);
			ShapeThread = nullptr;
		}
		ShapeBuilding = false;
		ClearGunShape();
		InterlockedExchange(&ShapeStop, 0);
	}

	inline void Shutdown() { ShutdownShapeWorker(); }

	inline void PerformReset() {
		ClearTransientFx();
		ClearGunShape();
		WeaponHeats.clear();
		ActiveWeaponId = 0;
		CurHeat = VisualHeat = VisualHaze = 0.0f;
		AvgShotInterval = 0.35f;
		LastShotSim = -1e9;
		HaveWorldMuzzle = false;
		GunVel[0] = GunVel[1] = GunVel[2] = 0.0f;
		ResetPending = false;
	}

	inline void InstallHooks(UInt32 runtimeVersion) {
		if (HooksInstalled) return;
		if (runtimeVersion != 0x040020D0) {
			Logger::Log("UNOFFICIAL GunFX: unsupported runtime %08X; hooks skipped", runtimeVersion);
			return;
		}
		InitializeCriticalSection(&EventLock);
		LockReady = true;
		PatchCallSite(kFireSites[0], (void*)FireHook0, &OriginalFire[0]);
		PatchCallSite(kFireSites[1], (void*)FireHook1, &OriginalFire[1]);
		PatchCallSite(kFireSites[2], (void*)FireHook2, &OriginalFire[2]);
		PatchCallSite(kEjectSites[0], (void*)EjectHook0, &OriginalEject[0]);
		PatchCallSite(kEjectSites[1], (void*)EjectHook1, &OriginalEject[1]);
		HooksInstalled = true;
		DisableLegacyPlugin();
		Logger::Log("UNOFFICIAL GunFX: G-buffer PBR weapon glow, flash bounce, volumetric smoke & heat haze initialized");
	}

	inline bool IsEnabled() {
		return TheSettingManager && TheSettingManager->GetSettingI("Shaders.GunFX.Status", "Enabled") != 0;
	}

	inline bool IsMenuOpen() {
		return (InterfaceManager && InterfaceManager->IsPipBoyOpen()) ||
			(TheShaderManager && (TheShaderManager->GameState.PipBoyIsOn || TheShaderManager->GameState.VATSIsOn));
	}

	inline bool IsPlayerWeaponDrawn() {
		return Player && ((ThisCall(0x008A16D0, (void*)Player) & 0xFF) != 0);
	}

	inline bool IsEnergyWeapon(void* weapon) {
		if (!weapon) return false;
		const UInt8 type = *((UInt8*)weapon + 0xF4);
		return *(UInt32*)((UInt8*)weapon + 0x15C) == 34 || type == 4 || type == 7;
	}

	inline bool GunAllowed(void* weapon) {
		if (!weapon || !TheSettingManager) return false;
		const UInt8 type = *((UInt8*)weapon + 0xF4);
		if (type < 3 || type > 9) return false;
		return !IsEnergyWeapon(weapon) || TheSettingManager->GetSettingI("Shaders.GunFX.Main", "EnergyWeapons") != 0;
	}

	inline bool NeedsWeaponMask() {
		if (!IsEnabled()) return false;
		return TheSettingManager->GetSettingI("Shaders.GunFX.Main", "BarrelGlow") != 0 ||
			TheSettingManager->GetSettingI("Shaders.GunFX.Main", "HeatHaze") != 0 ||
			TheSettingManager->GetSettingI("Shaders.GunFX.Main", "MuzzleBlast") != 0;
	}

	inline NiPoint3 GetFirstPersonOffset() {
		const ShadowSceneNode* node = BSShaderManager::GetShadowSceneNode(0);
		return node ? *(const NiPoint3*)((const char*)node + 0x1E4) : NiPoint3{ 0.0f, 0.0f, 0.0f };
	}

	// Aligns a first-person or world NiAVObject position cleanly to the active reference eye,
	// handling player-relative (~0,0,0), world-space, and offset (fpEye - worldEye / kLightingOffset) first-person frames.
	inline void AlignPointToEye(const float raw[3], const float targetEye[3], const NiPoint3& fpOff, const float* playerPos, float out[3], const NiPoint3* extraOff = nullptr) {
		float cands[8][3];
		int count = 0;
		auto add = [&](float x, float y, float z) {
			if (count >= 8) return;
			cands[count][0] = x; cands[count][1] = y; cands[count][2] = z;
			count++;
		};
		add(raw[0], raw[1], raw[2]);
		add(raw[0] + fpOff.x, raw[1] + fpOff.y, raw[2] + fpOff.z);
		add(raw[0] - fpOff.x, raw[1] - fpOff.y, raw[2] - fpOff.z);
		if (playerPos) {
			add(raw[0] + playerPos[0], raw[1] + playerPos[1], raw[2] + playerPos[2]);
			add(raw[0] + playerPos[0] + fpOff.x, raw[1] + playerPos[1] + fpOff.y, raw[2] + playerPos[2] + fpOff.z);
		}
		if (extraOff) {
			add(raw[0] + extraOff->x, raw[1] + extraOff->y, raw[2] + extraOff->z);
			add(raw[0] - extraOff->x, raw[1] - extraOff->y, raw[2] - extraOff->z);
			if (playerPos) {
				add(raw[0] + playerPos[0] + extraOff->x, raw[1] + playerPos[1] + extraOff->y, raw[2] + playerPos[2] + extraOff->z);
			}
		}
		int best = 0;
		float bestD2 = 1e30f;
		for (int i = 0; i < count; i++) {
			const float dx = cands[i][0] - targetEye[0], dy = cands[i][1] - targetEye[1], dz = cands[i][2] - targetEye[2];
			const float d2 = dx * dx + dy * dy + dz * dz;
			if (_finite(d2) && d2 < bestD2) {
				bestD2 = d2;
				best = i;
			}
		}
		out[0] = cands[best][0];
		out[1] = cands[best][1];
		out[2] = cands[best][2];
	}

	inline void ToWorldPoint(NiAVObject* node, float outWorld[3]) {
		if (!node) return;
		const float raw[3] = { node->m_worldTransform.pos.x, node->m_worldTransform.pos.y, node->m_worldTransform.pos.z };
		const float eye[3] = {
			TheRenderManager ? TheRenderManager->CameraPosition.x : raw[0],
			TheRenderManager ? TheRenderManager->CameraPosition.y : raw[1],
			TheRenderManager ? TheRenderManager->CameraPosition.z : raw[2]
		};
		const float* p = Player ? (const float*)((const UInt8*)Player + 0x30) : nullptr;
		AlignPointToEye(raw, eye, GetFirstPersonOffset(), p, outWorld);
	}

	inline void CollectShape(UInt8* object, UInt8* root, ShapeJob& job, int depth) {
		if (!object || depth > 24) return;
		if (*(UInt32*)(object + 0x30) & 1) return; // hidden bit
		void** vtable = *(void***)object;
		typedef void* (__thiscall* IsFn)(void*);
		const bool strips = ((IsFn)vtable[8])(object) != nullptr;
		const bool shape = ((IsFn)vtable[9])(object) != nullptr;
		if (strips || shape) {
			UInt8* data = *(UInt8**)(object + 0xB8);
			const unsigned short nv = data ? *(unsigned short*)(data + 0x08) : 0;
			const NiPoint3* pos = data ? *(NiPoint3**)(data + 0x20) : nullptr;
			if (!pos || !nv || *(UInt8**)(object + 0xBC)) { job.skipped++; return; } // skip skinned/dynamic or empty meshes
			const float* r = (const float*)(object + 0x68);
			const NiPoint3 t = *(NiPoint3*)(object + 0x8C);
			const float s = *(float*)(object + 0x98);
			const float* R = (const float*)(root + 0x68);
			const NiPoint3 T = *(NiPoint3*)(root + 0x8C);
			const float S = *(float*)(root + 0x98) > 0.0001f ? *(float*)(root + 0x98) : 1.0f;
			float M[9];
			for (int i = 0; i < 3; i++)
				for (int j = 0; j < 3; j++)
					M[i * 3 + j] = (R[i] * r[j] + R[3 + i] * r[3 + j] + R[6 + i] * r[6 + j]) * s / S;
			const NiPoint3 dt = { t.x - T.x, t.y - T.y, t.z - T.z };
			const float o[3] = {
				(R[0] * dt.x + R[3] * dt.y + R[6] * dt.z) / S,
				(R[1] * dt.x + R[4] * dt.y + R[7] * dt.z) / S,
				(R[2] * dt.x + R[5] * dt.y + R[8] * dt.z) / S
			};
			auto put = [&](unsigned short a) {
				const NiPoint3& q = pos[a];
				job.tris.push_back(M[0] * q.x + M[1] * q.y + M[2] * q.z + o[0]);
				job.tris.push_back(M[3] * q.x + M[4] * q.y + M[5] * q.z + o[1]);
				job.tris.push_back(M[6] * q.x + M[7] * q.y + M[8] * q.z + o[2]);
			};
			if (shape) {
				const unsigned short count = *(unsigned short*)(data + 0x40);
				const UInt32 len = *(UInt32*)(data + 0x44);
				const unsigned short* idx = *(unsigned short**)(data + 0x48);
				if (!idx || len != 3u * count || job.tris.size() / 9 + count > kShapeMaxTriangles) { job.skipped++; return; }
				for (UInt32 k = 0; k < len; k++) if (idx[k] >= nv) { job.skipped++; return; }
				for (UInt32 k = 0; k < len; k++) put(idx[k]);
			} else {
				const unsigned short ns = *(unsigned short*)(data + 0x44);
				const unsigned short* lens = *(unsigned short**)(data + 0x48);
				const unsigned short* idx = *(unsigned short**)(data + 0x4C);
				if (!lens || !idx) { job.skipped++; return; }
				UInt32 total = 0;
				for (unsigned short k = 0; k < ns; k++) total += lens[k];
				if (job.tris.size() / 9 + total > kShapeMaxTriangles) { job.skipped++; return; }
				for (UInt32 k = 0; k < total; k++) if (idx[k] >= nv) { job.skipped++; return; }
				const unsigned short* q = idx;
				for (unsigned short k = 0; k < ns; k++) {
					const int L = lens[k];
					for (int j = 0; j + 2 < L; j++) {
						const unsigned short a = q[j], b = q[j + 1], c = q[j + 2];
						if (a == b || b == c || a == c) continue;
						put(a); put(b); put(c);
					}
					q += L;
				}
			}
			job.parts++;
			return;
		}
		if (!((IsFn)vtable[3])(object)) return;
		UInt8** children = *(UInt8***)(object + 0xA0);
		const unsigned short count = *(unsigned short*)(object + 0xA6);
		for (unsigned short i = 0; children && i < count; ++i) CollectShape(children[i], root, job, depth + 1);
	}

	inline bool CollectShapeSafe(UInt8* root, ShapeJob& job, NiAVObject* muz, float outLocalMuzzle[3]) {
		__try {
			CollectShape(root, root, job, 0);
			if (muz) {
				const float* R = (const float*)(root + 0x68);
				const NiPoint3& T = *(const NiPoint3*)(root + 0x8C);
				const float S = *(const float*)(root + 0x98) > 0.0001f ? *(const float*)(root + 0x98) : 1.0f;
				const NiPoint3& mq = muz->m_worldTransform.pos;
				const float dx = mq.x - T.x, dy = mq.y - T.y, dz = mq.z - T.z;
				outLocalMuzzle[0] = (R[0] * dx + R[3] * dy + R[6] * dz) / S;
				outLocalMuzzle[1] = (R[1] * dx + R[4] * dy + R[7] * dz) / S;
				outLocalMuzzle[2] = (R[2] * dx + R[5] * dy + R[8] * dz) / S;
			}
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	inline DWORD WINAPI ShapeWorker(LPVOID arg) {
		ShapeJob* job = (ShapeJob*)arg;
		if (InterlockedCompareExchange(&ShapeStop, 0, 0) != 0) {
			delete job;
			return 0;
		}
		LARGE_INTEGER f, a, b;
		QueryPerformanceFrequency(&f);
		QueryPerformanceCounter(&a);
		try {
			GunShape* shape = new GunShape();
			if (shape->Build(job->tris.data(), job->triangles, 0.55f, 4.5f, 0.35f, 1200000)) job->result = shape;
			else delete shape;
		} catch (...) {
			job->result = nullptr;
		}
		QueryPerformanceCounter(&b);
		job->ms = f.QuadPart ? (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart : 0.0;
		std::vector<float>().swap(job->tris);
		if (InterlockedCompareExchange(&ShapeStop, 0, 0) != 0) {
			delete job->result;
			delete job;
			return 0;
		}
		if (ShapeJob* prev = (ShapeJob*)InterlockedExchangePointer((PVOID volatile*)&ShapeDone, job)) {
			delete prev->result;
			delete prev;
		}
		return 0;
	}

	inline void UpdateGunShape(NiAVObject* gunRoot, NiAVObject* muzzleNode, UInt32 weaponId) {
		if (ShapeJob* done = (ShapeJob*)InterlockedExchangePointer((PVOID volatile*)&ShapeDone, nullptr)) {
			ShapeBuilding = false;
			if (ShapeThread && WaitForSingleObject(ShapeThread, 0) == WAIT_OBJECT_0) {
				CloseHandle(ShapeThread);
				ShapeThread = nullptr;
			}
			const LONG curGen = InterlockedCompareExchange(&ShapeGen, 0, 0);
			if (done->result && done->gen == curGen && done->root == gunRoot && done->root == ShapeRoot && done->weaponId == weaponId) {
				delete Shape;
				Shape = done->result;
				done->result = nullptr;
				Logger::Log("UNOFFICIAL GunFX: gun shape ready - %d part(s) (%d skipped), %d tris -> %dx%dx%d at %.2f u in %.0f ms (alongX=%s)",
					done->parts, done->skipped, done->triangles, Shape->nx, Shape->ny, Shape->nz,
					Shape->voxel, done->ms, ShapeAlongX ? "yes" : "no");
			}
			delete done->result;
			delete done;
		}
		if (!gunRoot || !muzzleNode || ShapeBuilding) return;
		if (ShapeThread) {
			if (WaitForSingleObject(ShapeThread, 0) != WAIT_OBJECT_0) return;
			CloseHandle(ShapeThread);
			ShapeThread = nullptr;
		}

		const ULONGLONG nowMs = (ULONGLONG)GetTickCount();
		if (gunRoot == ShapeRoot && weaponId == ShapeWeaponId) {
			if (Shape || ShapeTries >= 3 || (nowMs - ShapeTriedAt) < 3000) return;
		} else {
			ShapeTries = 0;
		}
		ShapeTries++;
		ShapeTriedAt = nowMs;
		delete Shape;
		Shape = nullptr;
		ShapeRoot = gunRoot;
		ShapeWeaponId = weaponId;
		ShapeOn = false;
		ShapeAlongX = false;

		ShapeJob* job = new ShapeJob();
		job->root = gunRoot;
		job->weaponId = weaponId;
		job->gen = InterlockedCompareExchange(&ShapeGen, 0, 0);
		float shapeMuz[3] = {};
		const bool read = CollectShapeSafe((UInt8*)gunRoot, *job, muzzleNode, shapeMuz);
		job->triangles = (int)(job->tris.size() / 9);
		if (!read || job->triangles <= 0) {
			delete job;
			return;
		}
		float farX = -1e9f;
		for (size_t i = 0; i < job->tris.size(); i += 3) farX = job->tris[i] > farX ? job->tris[i] : farX;
		ShapeAlongX = shapeMuz[0] > 0.0f && shapeMuz[0] > 0.85f * farX &&
			fabsf(shapeMuz[1]) < 0.3f * shapeMuz[0] && fabsf(shapeMuz[2]) < 0.3f * shapeMuz[0];
		ShapeBuilding = true;
		ShapeThread = CreateThread(nullptr, 0, ShapeWorker, job, 0, nullptr);
		if (!ShapeThread) { ShapeBuilding = false; delete job; }
	}

	inline float SampleGunSurface(const float p[3], float outN[3]) {
		outN[0] = outN[1] = outN[2] = 0.0f;
		if (!ShapeOn || !Shape) return 1e3f;
		const float* R = ShapeRot;
		const float S = ShapeScale > 1.0e-4f ? ShapeScale : 1.0f;
		const float dx = p[0] - ShapePos[0], dy = p[1] - ShapePos[1], dz = p[2] - ShapePos[2];
		const float l[3] = {
			(R[0] * dx + R[3] * dy + R[6] * dz) / S,
			(R[1] * dx + R[4] * dy + R[7] * dz) / S,
			(R[2] * dx + R[5] * dy + R[8] * dz) / S
		};
		float ln[3] = {};
		const float dist = Shape->Sample(l, ln);
		outN[0] = R[0] * ln[0] + R[1] * ln[1] + R[2] * ln[2];
		outN[1] = R[3] * ln[0] + R[4] * ln[1] + R[5] * ln[2];
		outN[2] = R[6] * ln[0] + R[7] * ln[1] + R[8] * ln[2];
		return dist * S;
	}

	// Analytical barrel+receiver capsule fallback used until the background voxel SDF finishes
	inline float SampleFallbackGun(const float p[3], float outN[3]) {
		outN[0] = outN[1] = outN[2] = 0.0f;
		if (!HaveWorldMuzzle) return 1e3f;
		const float len = 34.0f;
		const float capRad = 2.6f;
		const float rx = p[0] - WorldMuzzle[0], ry = p[1] - WorldMuzzle[1], rz = p[2] - WorldMuzzle[2];
		const float t = std::clamp(rx * WorldRearAxis[0] + ry * WorldRearAxis[1] + rz * WorldRearAxis[2], 0.0f, len);
		const float cx = WorldMuzzle[0] + WorldRearAxis[0] * t;
		const float cy = WorldMuzzle[1] + WorldRearAxis[1] * t;
		const float cz = WorldMuzzle[2] + WorldRearAxis[2] * t;
		const float ox = p[0] - cx, oy = p[1] - cy, oz = p[2] - cz;
		const float d = sqrtf(ox * ox + oy * oy + oz * oz);
		if (d > 1.0e-5f) {
			outN[0] = ox / d; outN[1] = oy / d; outN[2] = oz / d;
		} else {
			outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f;
		}
		return d - capRad;
	}

	// (2026-12-12, restored from 1.1.7; owner: "the ejection port smoke seems to draw over the viewmodel at points, whereas prior to the
	// rework it did not") the way the ejection smoke leaves the port: the gun surface's normal there (the voxel shape), else away from the
	// barrel axis, else the gun's right side; tilted up. A port inside the shape is moved out to 0.75 units above it.
	inline void ComputeEjectOutward(float portPos[3], float outDir[3]) {
		outDir[0] = 0.0f; outDir[1] = 0.0f; outDir[2] = 0.35f;
		float surfN[3] = {};
		float dPort = 10.0f;
		bool haveSurf = false;
		if (ShapeOn) {
			dPort = SampleGunSurface(portPos, surfN);
			const float nLen = sqrtf(surfN[0] * surfN[0] + surfN[1] * surfN[1] + surfN[2] * surfN[2]);
			if (nLen > 0.2f && surfN[2] >= -0.55f) {
				outDir[0] = surfN[0] / nLen;
				outDir[1] = surfN[1] / nLen;
				outDir[2] = surfN[2] / nLen;
				haveSurf = true;
				if (dPort < 0.75f) {
					const float push = (std::min)(3.5f, 0.75f - dPort);
					portPos[0] += outDir[0] * push;
					portPos[1] += outDir[1] * push;
					portPos[2] += outDir[2] * push;
				}
			}
		}
		if (!haveSurf && HaveWorldMuzzle) {
			const float dx = portPos[0] - WorldMuzzle[0], dy = portPos[1] - WorldMuzzle[1], dz = portPos[2] - WorldMuzzle[2];
			const float proj = dx * WorldRearAxis[0] + dy * WorldRearAxis[1] + dz * WorldRearAxis[2];
			const float px = dx - WorldRearAxis[0] * proj, py = dy - WorldRearAxis[1] * proj, pz = dz - WorldRearAxis[2] * proj;
			const float pLen = sqrtf(px * px + py * py + pz * pz);
			if (pLen > 0.25f) {
				outDir[0] = px / pLen; outDir[1] = py / pLen; outDir[2] = pz / pLen;
				haveSurf = true;
			}
		}
		if (!haveSurf) {
			const float fwd[3] = { -WorldRearAxis[0], -WorldRearAxis[1], -WorldRearAxis[2] };
			// cross(fwd, up) -> right side of firearm (typical ejection port side)
			const float rx = fwd[1], ry = -fwd[0];
			const float rLen = sqrtf(rx * rx + ry * ry);
			if (rLen > 0.05f) { outDir[0] = rx / rLen; outDir[1] = ry / rLen; outDir[2] = 0.0f; }
			else { outDir[0] = 1.0f; outDir[1] = 0.0f; outDir[2] = 0.0f; }
		}
		outDir[2] = std::clamp(outDir[2] + 0.25f, 0.10f, 0.85f);
		const float len = sqrtf(outDir[0] * outDir[0] + outDir[1] * outDir[1] + outDir[2] * outDir[2] + 1.0e-6f);
		outDir[0] /= len; outDir[1] /= len; outDir[2] /= len;
	}
	// Legacy GlowDirection: parent->muzzle vector first, fallback to node local -Y axis
	inline void ExtractGlowRearAxis(NiAVObject* muzzle, float outAxis[3]) {
		outAxis[0] = 0.0f; outAxis[1] = -1.0f; outAxis[2] = 0.0f;
		if (!muzzle) return;
		if (NiNode* parent = muzzle->m_parent) {
			const float ax = parent->m_worldTransform.pos.x - muzzle->m_worldTransform.pos.x;
			const float ay = parent->m_worldTransform.pos.y - muzzle->m_worldTransform.pos.y;
			const float az = parent->m_worldTransform.pos.z - muzzle->m_worldTransform.pos.z;
			const float len = sqrtf(ax * ax + ay * ay + az * az);
			if (len >= 2.0f && len <= 100.0f) {
				outAxis[0] = ax / len; outAxis[1] = ay / len; outAxis[2] = az / len;
				return;
			}
		}
		const NiMatrix33& r = muzzle->m_worldTransform.rot;
		const float ax = -r.data[0][1], ay = -r.data[1][1], az = -r.data[2][1];
		const float len = sqrtf(ax * ax + ay * ay + az * az);
		if (len > 0.25f) {
			outAxis[0] = ax / len; outAxis[1] = ay / len; outAxis[2] = az / len;
		}
	}

	// Legacy BarrelBack: prefers local -Y axis if within 45 degrees of GlowDirection, else parent->muzzle
	inline void ExtractBarrelRearAxis(NiAVObject* muzzle, float outAxis[3]) {
		float toParent[3];
		ExtractGlowRearAxis(muzzle, toParent);
		outAxis[0] = toParent[0]; outAxis[1] = toParent[1]; outAxis[2] = toParent[2];
		if (!muzzle) return;
		const NiMatrix33& r = muzzle->m_worldTransform.rot;
		const float ax = -r.data[0][1], ay = -r.data[1][1], az = -r.data[2][1];
		const float len = sqrtf(ax * ax + ay * ay + az * az);
		if (len > 0.5f && len < 2.0f) {
			const float nx = ax / len, ny = ay / len, nz = az / len;
			const float c = nx * toParent[0] + ny * toParent[1] + nz * toParent[2];
			if (c > 0.7071f) {
				outAxis[0] = nx; outAxis[1] = ny; outAxis[2] = nz;
			}
		}
	}

	inline NiAVObject* FindNamedNodeRecursive(NiAVObject* obj, const char* target, int depth = 0) {
		if (!obj || depth > 24) return nullptr;
		if (obj->m_pcName && !_stricmp(obj->m_pcName, target)) return obj;
		if (NiNode* n = obj->IsNiNode()) {
			for (int i = 0; i < (int)n->m_children.end; i++) {
				if (NiAVObject* hit = FindNamedNodeRecursive(n->m_children.data[i], target, depth + 1)) return hit;
			}
		}
		return nullptr;
	}

	inline NiNode* VisibleRoot() {
		if (!Player) return nullptr;
		if (Player->IsDrawnFirstPerson() && Player->firstPersonNiNode) return Player->firstPersonNiNode;
		return Player->GetNode();
	}

	inline NiAVObject* FindShellCasingNode() {
		NiNode* root = VisibleRoot();
		NiAVObject* n = root ? CdeclCall<NiAVObject*>(0x004AAE30, root, (const char*)0x0102CB00) : nullptr;
		if (!n && root) n = CdeclCall<NiAVObject*>(0x004AAE30, root, "##ShellCasingNode");
		if (!n && root) n = FindNamedNodeRecursive(root, "ShellCasingNode");
		if (!n && Player) {
			if (NiNode* cur = (NiNode*)ThisCall(0x00950BE0, (void*)Player)) {
				if (cur != root) {
					n = CdeclCall<NiAVObject*>(0x004AAE30, cur, (const char*)0x0102CB00);
					if (!n) n = FindNamedNodeRecursive(cur, "##ShellCasingNode");
					if (!n) n = FindNamedNodeRecursive(cur, "ShellCasingNode");
				}
			}
		}
		return n;
	}

	inline NiAVObject* ResolveVisibleFireNode(void* weapon, bool& outIsFp) {
		outIsFp = false;
		if (!Player || !weapon) return nullptr;
		if (Player->IsDrawnFirstPerson() && Player->firstPersonNiNode) {
			outIsFp = true;
			return (NiAVObject*)ThisCall(0x00525700, weapon, Player->firstPersonNiNode);
		}
		if (NiNode* tpRoot = Player->GetNode()) {
			return (NiAVObject*)ThisCall(0x00525700, weapon, tpRoot);
		}
		return nullptr;
	}

	// The smoke's anchor at a muzzle node: November's [Muzzle] offset (1, 2, 0) in the node's own axes, from its world point.
	inline void StrandAnchorAt(NiAVObject* muzzle, const float muzzleWorld[3], float out[3]) {
		const NiMatrix33& r = muzzle->m_worldTransform.rot;
		const float sc = muzzle->m_worldTransform.scale > 1.0e-4f ? muzzle->m_worldTransform.scale : 1.0f;
		const float ox = 1.0f, oy = 2.0f, oz = 0.0f;
		out[0] = muzzleWorld[0] + sc * (r.data[0][0] * ox + r.data[0][1] * oy + r.data[0][2] * oz);
		out[1] = muzzleWorld[1] + sc * (r.data[1][0] * ox + r.data[1][1] * oy + r.data[1][2] * oz);
		out[2] = muzzleWorld[2] + sc * (r.data[2][0] * ox + r.data[2][1] * oy + r.data[2][2] * oz);
	}

	inline void MainGameLoop() {
		if (!HooksInstalled || !LockReady) return;
		if (ResetPending) PerformReset();

		PendingEvent events[64];
		int count = 0;
		EnterCriticalSection(&EventLock);
		count = EventCount;
		if (count > 0) memcpy(events, EventQueue, (size_t)count * sizeof(PendingEvent));
		EventCount = 0;
		LeaveCriticalSection(&EventLock);

		if (!IsEnabled() || !Player || !count) return;

		const double now = SimClock;
		auto* sm = TheSettingManager;
		const float heatPerShot = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "HeatPerShot"), 0.0f, 3.0f);
		const float smokeDensScale = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "SmokeDensity"), 0.0f, 3.0f);
		const bool ejectOn = sm->GetSettingI("Shaders.GunFX.Main", "EjectionSmoke") != 0;
		const bool volOn = sm->GetSettingI("Shaders.GunFX.Main", "VolumetricSmoke") != 0;
		const bool flashOn = sm->GetSettingI("Shaders.GunFX.Main", "FlashBounce") != 0;
		const bool blastOn = sm->GetSettingI("Shaders.GunFX.Main", "MuzzleBlast") != 0;
		const bool sparksOn = sm->GetSettingI("Shaders.GunFX.Main", "Sparks") != 0;
		const bool isExterior = !TheShaderManager || TheShaderManager->GameState.isExterior;

		__try {
			for (int i = 0; i < count; i++) {
				const PendingEvent& ev = events[i];
				if ((TESObjectREFR*)ev.actor != (TESObjectREFR*)Player) continue;
				if (!GunAllowed(ev.weapon)) continue;

				TESForm* weapForm = (TESForm*)ev.weapon;
				const UInt32 wId = weapForm->refID;
				const bool energy = IsEnergyWeapon(ev.weapon);

				// Shell casing ejection (triggered both at shot for automatics & at bolt/pump animation eject frame)
				if (ev.eject) {
					if (!volOn || !ejectOn || smokeDensScale <= 0.01f) continue;
					// (2026-12-12) November's ejection smoke: a burst from the shell casing node while it lasts (GunFXStrand, from
					// StepSimulation, which follows the node), bigger the hotter the barrel.
					GunFXStrand::OnEject();
					continue;
				}

				// Weapon fire event
				const double rawShotDt = (ActiveWeaponId == wId && LastShotSim > 0.0) ? (now - LastShotSim) : 1.0;
				if (ActiveWeaponId != wId || rawShotDt > 0.65) {
					AvgShotInterval = 0.35f;
				} else {
					const float clampedDt = std::clamp((float)rawShotDt, 0.025f, 0.65f);
					AvgShotInterval = AvgShotInterval * 0.65f + clampedDt * 0.35f;
				}
				ActiveWeaponId = wId;
				float& h = WeaponHeats[wId];
				// Rapid automatic barrels have higher thermal mass & lower per-round impulse than heavy single shots:
				// ~30 rps minigun -> 0.20, ~15 rps carbine -> 0.37, ~10 rps AR -> 0.55, <=5 rps semi-auto -> 1.0
				const float cadenceScale = std::clamp(AvgShotInterval / 0.18f, 0.20f, 1.0f);
				const float thermalGain = 1.0f / (1.0f + 0.06f * h);
				h = (std::min)(15.0f, h + heatPerShot * 0.14f * cadenceScale * thermalGain);
				CurHeat = h;
				LastShotSim = now;

				bool isFp = false;
				NiAVObject* muzzle = ResolveVisibleFireNode(ev.weapon, isFp);
				if (!muzzle) continue;

				float mW[3];
				ToWorldPoint(muzzle, mW);
				float rear[3];
				ExtractBarrelRearAxis(muzzle, rear);
				const float fwd[3] = { -rear[0], -rear[1], -rear[2] };

				memcpy(WorldMuzzle, mW, sizeof(WorldMuzzle));
				memcpy(WorldRearAxis, rear, sizeof(WorldRearAxis));
				HaveWorldMuzzle = true;

				if (flashOn) {
					LastFlashSim = now;
					memcpy(LastFlashPos, mW, sizeof(LastFlashPos));
					if (energy) {
						LastFlashCol[0] = 1.0f; LastFlashCol[1] = 0.28f; LastFlashCol[2] = 0.14f;
					} else {
						LastFlashCol[0] = 1.0f; LastFlashCol[1] = 0.54f; LastFlashCol[2] = 0.18f;
					}
				}
				if (blastOn) LastBlastSim = now;

				// (2026-12-12) November's smoke: the shot heats the barrel (the heat smoke while firing, then the after-fire trail),
				// its bullet punches through the smoke, and the muzzle puff (an automatic at most one every 0.1 s) leaves some room
				// haze where it dies out. GunFXStrand; the menu switches reach it through StepSimulation (GunFXStrand::In).
				if (volOn && smokeDensScale > 0.01f) {
					float anchor[3];
					StrandAnchorAt(muzzle, mW, anchor);
					const bool automatic = ev.weapon && (*((const UInt8*)ev.weapon + 0x100) & 0x2) != 0;
					const D3DXVECTOR4& ce = TheRenderManager ? TheRenderManager->CameraPosition : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
					const D3DXVECTOR4& cf = TheRenderManager ? TheRenderManager->CameraForward : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
					const bool view = TheRenderManager && _finite(ce.x) && _finite(cf.x) && (cf.x * cf.x + cf.y * cf.y + cf.z * cf.z) > 0.25f;
					GunFXStrand::OnShot(GunFXStrand::V3{ anchor[0], anchor[1], anchor[2] }, automatic, view,
						GunFXStrand::V3{ ce.x, ce.y, ce.z }, GunFXStrand::V3{ cf.x, cf.y, cf.z }, heatPerShot / 0.85f);
					// The first shots: where the smoke starts against the gun's shape (about 0 or a little outside at the
					// anchor, inside the gun 10 units back along the barrel), so a log shows the two line up in game.
					static int loggedShots = 0;
					if (loggedShots < 3) {
						loggedShots++;
						float n[3];
						const float dAt = SampleGunSurface(anchor, n);
						const float back[3] = { anchor[0] + WorldRearAxis[0] * 10.0f, anchor[1] + WorldRearAxis[1] * 10.0f, anchor[2] + WorldRearAxis[2] * 10.0f };
						const float dBack = SampleGunSurface(back, n);
						Logger::Log("UNOFFICIAL GunFX smoke: shot %d, shape %s, gun surface at the smoke's start %.1f u, 10 u back %.1f u, heat %.1f, automatic %d",
							loggedShots, ShapeOn ? "on" : "off", dAt, dBack, GunFXStrand::Heat, automatic ? 1 : 0);
					}
				}

				if (sparksOn && !energy) {
					const int nSparks = (cadenceScale < 0.50f) ? 3 : 5;
					for (int s = 0; s < nSparks; s++) {
						const UInt32 hSeed = wId * 97u + (UInt32)s * 31u + (UInt32)(now * 120.0);
						const float jx = (Hash01(hSeed + 1u) - 0.5f) * 0.55f;
						const float jy = (Hash01(hSeed + 2u) - 0.5f) * 0.55f;
						const float jz = (Hash01(hSeed + 3u) - 0.35f) * 0.55f;
						const float spd = 190.0f + 180.0f * Hash01(hSeed + 4u);
						SparkState sp = {};
						sp.bornAt = now;
						sp.life = 0.16 + 0.18 * Hash01(hSeed + 5u);
						sp.pos[0] = mW[0]; sp.pos[1] = mW[1]; sp.pos[2] = mW[2];
						sp.prevPos[0] = mW[0]; sp.prevPos[1] = mW[1]; sp.prevPos[2] = mW[2];
						sp.vel[0] = (fwd[0] + jx) * spd;
						sp.vel[1] = (fwd[1] + jy) * spd;
						sp.vel[2] = (fwd[2] + jz) * spd;
						sp.radius = 0.42f + 0.25f * Hash01(hSeed + 6u);
						Sparks.push_back(sp);
						if (Sparks.size() > (size_t)kMaxSparks) Sparks.erase(Sparks.begin());
					}
				}
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
	}

	inline UInt32 ReadSpaceKey(bool isExterior) {
		__try {
			if (Player && Player->parentCell) {
				if (Player->parentCell->IsInterior()) return Player->parentCell->refID;
				return Player->parentCell->worldSpace ? Player->parentCell->worldSpace->refID : 0x0000003Cu;
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}
		return isExterior ? 0x0000003Cu : 0xFFFFFFFFu;
	}

	inline void ReleaseResources() {
		DxvkCompute::Drop(SurfacePipe);
		DxvkCompute::Drop(SmokeHalfPipe);
		DxvkCompute::Drop(VolumePipe);
		DxvkCompute::Drop(SurfaceUbo);
		DxvkCompute::Drop(VolumeUbo);
		if (SceneCopySurf) { SceneCopySurf->Release(); SceneCopySurf = nullptr; }
		if (SceneCopyTex) { SceneCopyTex->Release(); SceneCopyTex = nullptr; }
		SceneCopyDesc = {};
		if (SmokeHalfSurf) { SmokeHalfSurf->Release(); SmokeHalfSurf = nullptr; }
		if (SmokeHalfTex) { SmokeHalfTex->Release(); SmokeHalfTex = nullptr; }
		if (SmokeHazeSurf) { SmokeHazeSurf->Release(); SmokeHazeSurf = nullptr; }
		if (SmokeHazeTex) { SmokeHazeTex->Release(); SmokeHazeTex = nullptr; }
		SmokeHalfW = 0; SmokeHalfH = 0;
		if (DummyRtSurf) { DummyRtSurf->Release(); DummyRtSurf = nullptr; }
		if (DummyRtTex) { DummyRtTex->Release(); DummyRtTex = nullptr; }
		CreatedDevice = nullptr;
	}

	inline bool EnsureResources(IDirect3DDevice9* d) {
		if (InitFailed || AllocFail.Blocked()) return false;
		if (CreatedDevice && CreatedDevice != d) {
			ReleaseResources();
			InitTried = false;
		}
		if (!DxvkCompute::PassesOnRect() || !DxvkCompute::Available()) return false;

		if (!SurfacePipe) {
			if (InitTried) return false;
			InitTried = true;

			if (!DxvkCompute::HasSpirv("GunSurface") || !DxvkCompute::HasSpirv("GunSmokeHalf") || !DxvkCompute::HasSpirv("GunVolume")) {
				InitFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL GunFX: missing Compute\\GunSurface.spv, GunSmokeHalf.spv or GunVolume.spv; disabled");
				return false;
			}

			static const NVR_EXT_BINDING_DESC kSurfBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_normals
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_albedo
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_material
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_weaponMask
				{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_noise
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // SurfaceUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // noiseSampler
			};

			static const NVR_EXT_BINDING_DESC kSmokeHalfBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_noise
				{ 1, 2, NVR_EXT_BIND_STORAGE_IMAGE,  2, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_smokeHalf
				{ 1, 3, NVR_EXT_BIND_STORAGE_IMAGE,  3, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_hazeHalf
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // VolumeUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // linearSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // noiseSampler
			};

			static const NVR_EXT_BINDING_DESC kVolBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_depth (CombinedDepth)
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_vmDepth (DepthTextureViewModel)
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_weaponMask
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_3D, FALSE, 0 }, // t_noise
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_sceneCopy
				{ 1, 5, NVR_EXT_BIND_STORAGE_IMAGE,  5, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 6, NVR_EXT_BIND_SAMPLED_IMAGE,  6, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_smokeHalf
				{ 1, 7, NVR_EXT_BIND_SAMPLED_IMAGE,  7, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_hazeHalf
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // VolumeUBO
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        1, NVR_EXT_VIEW_2D, FALSE, 4 }, // linearSampler
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        2, NVR_EXT_VIEW_2D, FALSE, 8 }, // noiseSampler
			};

			SurfacePipe   = DxvkCompute::CreatePipeline("GunSurface",   kSurfBindings,      _countof(kSurfBindings),      sizeof(SurfacePush), true);
			SmokeHalfPipe = DxvkCompute::CreatePipeline("GunSmokeHalf", kSmokeHalfBindings, _countof(kSmokeHalfBindings), sizeof(VolumePush),  true);
			VolumePipe    = DxvkCompute::CreatePipeline("GunVolume",    kVolBindings,       _countof(kVolBindings),       sizeof(VolumePush),  true);
			SurfaceUbo    = DxvkCompute::CreateBuffer(sizeof(SurfaceConstants), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "GunFX Surface UBO");
			VolumeUbo     = DxvkCompute::CreateBuffer(sizeof(VolumeConstants),  NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "GunFX Volume UBO");

			if (FAILED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &DummyRtTex, nullptr)) ||
				FAILED(DummyRtTex->GetSurfaceLevel(0, &DummyRtSurf))) {
				DummyRtTex = nullptr; DummyRtSurf = nullptr;
			}
			if (!SurfacePipe || !SmokeHalfPipe || !VolumePipe || !SurfaceUbo || !VolumeUbo || !DummyRtSurf) {
				ReleaseResources();
				AllocFail.Set("Vulkan compute resources could not be allocated");
				InitTried = false;
				return false;
			}
			CreatedDevice = d;
		}
		return true;
	}

	inline bool EnsureSmokeHalf(IDirect3DDevice9* d, UINT w, UINT h) {
		if (SmokeHalfTex && SmokeHazeTex && SmokeHalfW == w && SmokeHalfH == h) return true;
		if (SmokeHalfSurf) { SmokeHalfSurf->Release(); SmokeHalfSurf = nullptr; }
		if (SmokeHalfTex) { SmokeHalfTex->Release(); SmokeHalfTex = nullptr; }
		if (SmokeHazeSurf) { SmokeHazeSurf->Release(); SmokeHazeSurf = nullptr; }
		if (SmokeHazeTex) { SmokeHazeTex->Release(); SmokeHazeTex = nullptr; }
		if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &SmokeHalfTex, nullptr)) ||
			FAILED(SmokeHalfTex->GetSurfaceLevel(0, &SmokeHalfSurf)) ||
			FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &SmokeHazeTex, nullptr)) ||
			FAILED(SmokeHazeTex->GetSurfaceLevel(0, &SmokeHazeSurf))) {
			if (SmokeHalfSurf) { SmokeHalfSurf->Release(); SmokeHalfSurf = nullptr; }
			if (SmokeHalfTex) { SmokeHalfTex->Release(); SmokeHalfTex = nullptr; }
			if (SmokeHazeSurf) { SmokeHazeSurf->Release(); SmokeHazeSurf = nullptr; }
			if (SmokeHazeTex) { SmokeHazeTex->Release(); SmokeHazeTex = nullptr; }
			SmokeHalfW = 0; SmokeHalfH = 0;
			return false;
		}
		SmokeHalfW = w; SmokeHalfH = h;
		return true;
	}

	inline bool EnsureSceneCopy(IDirect3DDevice9* d, UINT w, UINT h, D3DFORMAT fmt) {
		if (SceneCopyTex && SceneCopyDesc.Width == w && SceneCopyDesc.Height == h && SceneCopyDesc.Format == fmt) return true;
		if (SceneCopySurf) { SceneCopySurf->Release(); SceneCopySurf = nullptr; }
		if (SceneCopyTex) { SceneCopyTex->Release(); SceneCopyTex = nullptr; }
		if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &SceneCopyTex, nullptr)) ||
			FAILED(SceneCopyTex->GetSurfaceLevel(0, &SceneCopySurf))) {
			if (SceneCopyTex) { SceneCopyTex->Release(); SceneCopyTex = nullptr; }
			SceneCopyDesc = {};
			return false;
		}
		SceneCopyDesc.Width = w; SceneCopyDesc.Height = h; SceneCopyDesc.Format = fmt;
		return true;
	}

	inline void StepSimulation(double now, float dt, const float* camPos, bool isExterior) {
		const UInt32 curSpace = ReadSpaceKey(isExterior);
		float camSpeed = 0.0f;
		if (HasLastCam) {
			const float dx = camPos[0] - LastCamPos[0], dy = camPos[1] - LastCamPos[1], dz = camPos[2] - LastCamPos[2];
			const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
			if ((HasSpaceKey && curSpace != LastSpaceKey) || dist > 2500.0f) {
				ClearTransientFx();
			} else if (dt > 0.001f) {
				camSpeed = dist / dt;
			}
		}
		PlayerMoveFactor = std::clamp((camSpeed - 25.0f) / 140.0f, 0.0f, 1.0f);
		LastSpaceKey = curSpace;
		HasSpaceKey = true;
		LastCamPos[0] = camPos[0]; LastCamPos[1] = camPos[1]; LastCamPos[2] = camPos[2];
		HasLastCam = true;

		// Track currently drawn weapon, live world muzzle anchor & live GunShape SDF transform
		void* drawnWeap = nullptr;
		__try {
			if (IsPlayerWeaponDrawn()) {
				drawnWeap = (void*)ThisCall(0x008A1710, (void*)Player);
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}

		float prevMuzzle[3] = { WorldMuzzle[0], WorldMuzzle[1], WorldMuzzle[2] };
		const bool hadPrevMuzzle = HaveWorldMuzzle;

		if (drawnWeap) {
			TESForm* wf = (TESForm*)drawnWeap;
			if (wf->refID != ActiveWeaponId) {
				ActiveWeaponId = wf->refID;
				auto it = WeaponHeats.find(ActiveWeaponId);
				CurHeat = (it != WeaponHeats.end()) ? it->second : 0.0f;
			}
			bool isFp = false;
			if (NiAVObject* muz = ResolveVisibleFireNode(drawnWeap, isFp)) {
				NiAVObject* gunRoot = muz->m_parent;
				UpdateGunShape(gunRoot, muz, ActiveWeaponId);
				ShapeOn = (Shape && gunRoot && gunRoot == ShapeRoot);
				if (ShapeOn) {
					__try {
						memcpy(ShapeRot, &gunRoot->m_worldTransform.rot, sizeof(ShapeRot));
						ToWorldPoint(gunRoot, ShapePos);
						const float sc = gunRoot->m_worldTransform.scale;
						ShapeScale = sc > 1.0e-4f ? sc : 1.0f;
					} __except (EXCEPTION_EXECUTE_HANDLER) {
						ShapeOn = false;
					}
				}
				ToWorldPoint(muz, WorldMuzzle);
				StrandAnchorAt(muz, WorldMuzzle, StrandAnchor);
				ExtractBarrelRearAxis(muz, WorldRearAxis);
				if (ShapeOn && ShapeAlongX) {
					const float ax = -ShapeRot[0], ay = -ShapeRot[3], az = -ShapeRot[6];
					const float aLen = sqrtf(ax * ax + ay * ay + az * az);
					if (aLen > 0.25f) {
						const float nx = ax / aLen, ny = ay / aLen, nz = az / aLen;
						if (nx * WorldRearAxis[0] + ny * WorldRearAxis[1] + nz * WorldRearAxis[2] > 0.5f) {
							WorldRearAxis[0] = nx; WorldRearAxis[1] = ny; WorldRearAxis[2] = nz;
						}
					}
				}
				HaveWorldMuzzle = true;
				if (hadPrevMuzzle && dt > 0.001f) {
					const float vx = std::clamp((WorldMuzzle[0] - prevMuzzle[0]) / dt, -220.0f, 220.0f);
					const float vy = std::clamp((WorldMuzzle[1] - prevMuzzle[1]) / dt, -220.0f, 220.0f);
					const float vz = std::clamp((WorldMuzzle[2] - prevMuzzle[2]) / dt, -220.0f, 220.0f);
					const float a = 1.0f - expf(-8.0f * dt);
					GunVel[0] += (vx - GunVel[0]) * a;
					GunVel[1] += (vy - GunVel[1]) * a;
					GunVel[2] += (vz - GunVel[2]) * a;
				}
			}
		} else {
			CurHeat = 0.0f;
			HaveWorldMuzzle = false;
			ShapeOn = false;
			GunVel[0] = GunVel[1] = GunVel[2] = 0.0f;
		}

		auto* sm = TheSettingManager;
		const float coolRate = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "CoolRate"), 0.1f, 4.0f);
		const float timeSinceShot = (float)(now - LastShotSim);
		if (dt > 0.0f) {
			const float activeFactor = std::clamp((timeSinceShot - 0.15f) / 0.75f, 0.35f, 1.0f);
			for (auto& kv : WeaponHeats) {
				if (kv.second <= 0.0f) continue;
				const float coolMult = (kv.first == ActiveWeaponId) ? activeFactor : 1.0f;
				const float loss = (0.14f + 0.095f * kv.second + 0.006f * kv.second * kv.second) * coolRate * coolMult;
				kv.second = (std::max)(0.0f, kv.second - loss * dt);
			}
			CurHeat = (ActiveWeaponId != 0 && WeaponHeats.count(ActiveWeaponId)) ? WeaponHeats[ActiveWeaponId] : 0.0f;
			const float rawHeat01 = std::clamp((CurHeat - 2.6f) / 9.5f, 0.0f, 1.15f);
			const float targetHeat = powf(rawHeat01, 1.35f);
			const float targetHaze = std::clamp((CurHeat - 0.65f) / 7.5f, 0.0f, 1.0f);
			VisualHeat += (targetHeat - VisualHeat) * (1.0f - expf(-3.5f * dt));
			VisualHaze += (targetHaze - VisualHaze) * (1.0f - expf(-2.8f * dt));
		}

		const bool volOn = sm->GetSettingI("Shaders.GunFX.Main", "VolumetricSmoke") != 0;
		const bool heatSmokeOn = sm->GetSettingI("Shaders.GunFX.Main", "HeatSmoke") != 0;
		const bool trailOn = sm->GetSettingI("Shaders.GunFX.Main", "AfterFireTrail") != 0;
		const float smokeDens = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "SmokeDensity"), 0.0f, 3.0f);

		// (2026-12-12) The smoke: November's strand (GunFXStrand), one step a frame, fed from here: the muzzle and barrel of the
		// model you see, the gun's shape, the weather's wind, where you stand and the menu's switches. The smoke stays where it
		// is while no gun is drawn (it drifts off and fades); new smoke needs a drawn, allowed gun.
		{
			GunFXStrand::FrameIn& in = GunFXStrand::In;
			const bool gunOk = drawnWeap && GunAllowed(drawnWeap) && HaveWorldMuzzle;
			const bool smokeOk = volOn && smokeDens > 0.01f;
			in.dt = dt;
			in.gunOn = gunOk;
			in.muzzle = GunFXStrand::V3{ StrandAnchor[0], StrandAnchor[1], StrandAnchor[2] };
			in.back = GunFXStrand::V3{ WorldRearAxis[0], WorldRearAxis[1], WorldRearAxis[2] };
			in.indoors = !isExterior;
			in.windSpeed = 0.0f;
			in.windAngle = 0.0f;
			if (isExterior) {
				__try {
					if (Sky* sky = Sky::Get()) { in.windSpeed = sky->windSpeed; in.windAngle = sky->windDirection; }
				} __except (EXCEPTION_EXECUTE_HANDLER) { in.windSpeed = 0.0f; in.windAngle = 0.0f; }
			}
			in.playerOn = Player != nullptr;
			if (Player) {
				const float* pp = (const float*)((const UInt8*)Player + 0x30);
				in.feet = GunFXStrand::V3{ pp[0], pp[1], pp[2] };
			}
			in.heatOn = smokeOk && heatSmokeOn;
			in.trailOn = smokeOk && trailOn;
			in.puffOn = smokeOk && sm->GetSettingI("Shaders.GunFX.Main", "MuzzlePuff") != 0;
			in.ejectOn = smokeOk && sm->GetSettingI("Shaders.GunFX.Main", "EjectionSmoke") != 0;
			in.hazeOn = smokeOk && sm->GetSettingI("Shaders.GunFX.Main", "RoomHaze") != 0;
			in.coolScale = coolRate;
			in.havePort = false;
			if (gunOk) {
				if (NiAVObject* port = FindShellCasingNode()) {
					float pW[3];
					ToWorldPoint(port, pW);
					float outDir[3];
					ComputeEjectOutward(pW, outDir);	// (2026-12-12) moves pW out of the gun if it is inside
					in.port = GunFXStrand::V3{ pW[0], pW[1], pW[2] };
					in.portOut = GunFXStrand::V3{ outDir[0], outDir[1], outDir[2] };
					in.havePort = true;
				}
			}
			GunFXStrand::ShapeOn = ShapeOn;
			GunFXStrand::ShapeSample = &SampleGunSurface;
			GunFXStrand::Step();
		}

		if (dt > 0.0f) {
			for (auto it = Sparks.begin(); it != Sparks.end();) {
				const float age = (float)(now - it->bornAt);
				if (age < 0.0f || age >= it->life) { it = Sparks.erase(it); continue; }
				it->prevPos[0] = it->pos[0]; it->prevPos[1] = it->pos[1]; it->prevPos[2] = it->pos[2];
				it->vel[0] *= expf(-2.5f * dt);
				it->vel[1] *= expf(-2.5f * dt);
				it->vel[2] = it->vel[2] * expf(-2.5f * dt) + kGravityZ * 0.65f * dt;
				it->pos[0] += it->vel[0] * dt;
				it->pos[1] += it->vel[1] * dt;
				it->pos[2] += it->vel[2] * dt;
				++it;
			}
		}
	}

	// (2026-12-12) The smoke capsules and the room haze: November's strand as the renderer's capsules and blobs (GunFXStrand::Build).
	static_assert(sizeof(GunFXStrand::Seg) == sizeof(GpuSmokeSeg), "GunFXStrand::Seg must match GpuSmokeSeg");
	static_assert(sizeof(GunFXStrand::Blob) == sizeof(GpuHazeBlob), "GunFXStrand::Blob must match GpuHazeBlob");
	static_assert(sizeof(GunFXStrand::BulletRec) == sizeof(GpuBullet), "GunFXStrand::BulletRec must match GpuBullet");
	inline void FillSmokeRecords(VolumeConstants& cb, double) {
		int segs = 0, blobs = 0;
		GunFXStrand::Build(reinterpret_cast<GunFXStrand::Seg*>(cb.smoke), kMaxSmokeSegs, segs,
			reinterpret_cast<GunFXStrand::Blob*>(cb.haze), kMaxHazeBlobs, blobs);
		cb.counts[0] = segs;
		cb.counts[1] = blobs;
	}

	inline void FillHazeBulletsSparks(VolumeConstants& cb, double now) {
		int bullets = 0;
		const bool tunnelsOn = !TheSettingManager || TheSettingManager->GetSettingI("Shaders.GunFX.Main", "BulletTunnels") != 0;
		if (tunnelsOn) {
			GunFXStrand::BuildBullets(reinterpret_cast<GunFXStrand::BulletRec*>(cb.bullets), kMaxBullets, bullets, 1.2f);
		}
		cb.counts[2] = bullets;

		int sc = 0;
		for (const SparkState& sp : Sparks) {
			if (sc >= kMaxSparks) break;
			const float rem = std::clamp(1.0f - (float)((now - sp.bornAt) / sp.life), 0.0f, 1.0f);
			if (rem <= 0.01f) continue;
			GpuSpark& gs = cb.sparks[sc++];
			gs.pA_rad[0] = sp.prevPos[0]; gs.pA_rad[1] = sp.prevPos[1]; gs.pA_rad[2] = sp.prevPos[2]; gs.pA_rad[3] = sp.radius;
			gs.pB_life[0] = sp.pos[0]; gs.pB_life[1] = sp.pos[1]; gs.pB_life[2] = sp.pos[2]; gs.pB_life[3] = rem;
		}
		cb.counts[3] = sc;
	}

	inline bool ProjectCameraPoint(const float camFrame[6][4], const float* eye, const float* p, float& outU, float& outV, float& outViewZ) {
		const float px = p[0] - eye[0], py = p[1] - eye[1], pz = p[2] - eye[2];
		outViewZ = px * camFrame[2][0] + py * camFrame[2][1] + pz * camFrame[2][2];
		if (outViewZ <= 0.5f) return false;
		const float ndcX = (px * camFrame[0][0] + py * camFrame[0][1] + pz * camFrame[0][2]) / (outViewZ * camFrame[0][3]) + camFrame[5][0];
		const float ndcY = (px * camFrame[1][0] + py * camFrame[1][1] + pz * camFrame[1][2]) / (outViewZ * camFrame[1][3]) + camFrame[5][1];
		outU = ndcX * 0.5f + 0.5f;
		outV = 0.5f - ndcY * 0.5f;
		return isfinite(outU) && isfinite(outV);
	}

	inline void FillLighting(VolumeConstants& cb, bool isExterior) {
		cb.sunDir[3] = isExterior ? 1.0f : 0.0f;
		if (isExterior && TheShaderManager) {
			const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
			cb.sunDir[0] = sd.x; cb.sunDir[1] = sd.y; cb.sunDir[2] = sd.z;
			const D3DXVECTOR4& sc = TheShaderManager->ShaderConst.sunColor;
			const D3DXVECTOR3 sl = RtLightUnits::DecodeColor(sc.x, sc.y, sc.z, RtLightUnits::LightScale());	// (owner 12-12: "match it") the world's sun scale, as the ambient below; was 1.0, about 0.74x the lit world by day
			cb.sunColor[0] = sl.x; cb.sunColor[1] = sl.y; cb.sunColor[2] = sl.z;
			const D3DXVECTOR4& sa = TheShaderManager->ShaderConst.sunAmbient;
			const D3DXVECTOR3 fl = RtLightUnits::DecodeColor(sa.x, sa.y, sa.z, RtLightUnits::AmbientScale());
			cb.ambient[0] = fl.x; cb.ambient[1] = fl.y; cb.ambient[2] = fl.z; cb.ambient[3] = RtLightUnits::SkyScale();
			auto found = TheShaderManager->FindConstant("TESR_SkyIrradianceObjects");
			if (found != TheShaderManager->ConstantsTable.end() && found->second) memcpy(cb.skySH, found->second, sizeof(cb.skySH));
		} else {
			cb.sunDir[0] = 0.0f; cb.sunDir[1] = 0.0f; cb.sunDir[2] = 1.0f;
			if (TheShaderManager) {
				const D3DXVECTOR4& amb = TheShaderManager->ShaderConst.sunAmbient;
				const D3DXVECTOR3 al = RtLightUnits::DecodeColor(amb.x, amb.y, amb.z, RtLightUnits::AmbientScale());
				cb.ambient[0] = al.x; cb.ambient[1] = al.y; cb.ambient[2] = al.z;
			}
		}
		cb.sunColor[3] = PlayerMoveFactor;
	}

	inline void DispatchSurfacePass(IDirect3DDevice9* d, IDirect3DSurface9* target, UINT texW, UINT texH, const RECT& box,
		const D3DXVECTOR4 camFrame[6], const float* eye, IDirect3DBaseTexture9* depthBind, float depthMode,
		bool isFp, bool hasGBuffer, IDirect3DBaseTexture9* weaponMaskTex, const float* flashLocal,
		const float* muzzleLocal, const float* rearLocal, bool haveMuzzleLocal) {

		const double now = SimClock;
		auto* sm = TheSettingManager;
		const int dbg = sm->GetSettingI("Shaders.GunFX.Main", "DebugView");
		const bool glowOn = sm->GetSettingI("Shaders.GunFX.Main", "BarrelGlow") != 0;
		const float glowStr = glowOn ? std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "GlowStrength"), 0.0f, 3.0f) : 0.0f;
		const bool metalOnly = sm->GetSettingI("Shaders.GunFX.Main", "GlowMetalOnly") != 0;
		const bool flashOn = sm->GetSettingI("Shaders.GunFX.Main", "FlashBounce") != 0;
		const float flashStr = flashOn ? std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "FlashStrength"), 0.0f, 3.0f) : 0.0f;

		const float flashSince = (float)(now - LastFlashSim);
		const float flashInt = (flashStr > 0.01f && flashSince >= 0.0f && flashSince < 0.16f)
			? (2.6f * flashStr * expf(-flashSince / 0.032f)) : 0.0f;

		const bool tpModel = Player && Player->IsDrawnThirdPerson();
		const float effectiveHeat = (glowOn && haveMuzzleLocal && (isFp || tpModel)) ? VisualHeat : 0.0f;
		const bool needSurface = (effectiveHeat > 0.005f && glowStr > 0.01f) || flashInt > 0.005f || (dbg == 1);
		if (!needSurface || !EnsureResources(d)) return;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* noiseSamp = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_WRAP);
		if (!noiseSamp) noiseSamp = DxvkCompute::LinearWrap();
		IDirect3DBaseTexture9* noiseVol = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\NoiseVolume.dds", TextureRecord::TextureRecordType::VolumeBuffer)
			: nullptr;
		if (!ext || !pointSamp || !noiseSamp || !noiseVol) return;

		D3DVIEWPORT9 vp = {}; d->GetViewport(&vp);
		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		const float isLinear = LinearScene::Linear ? 1.0f : 0.0f;
		const float timeSec = (float)fmod(now, 10000.0);
		IDirect3DBaseTexture9* gbufNorm = CapturedNormals::Texture ? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::Texture) : depthBind;
		IDirect3DBaseTexture9* gbufAlb  = CapturedNormals::AlbedoTexture ? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::AlbedoTexture) : depthBind;
		IDirect3DBaseTexture9* gbufMat  = CapturedNormals::MaterialTexture ? static_cast<IDirect3DBaseTexture9*>(CapturedNormals::MaterialTexture) : depthBind;
		IDirect3DBaseTexture9* maskTex  = weaponMaskTex ? weaponMaskTex : depthBind;

		RECT surfBox = box;
		const float hotLen = 4.0f + 12.0f * std::clamp(CurHeat / 8.0f, 0.0f, 1.0f);
		if (flashInt <= 0.005f && dbg != 1 && haveMuzzleLocal) {
			float camF[6][4];
			memcpy(camF, camFrame, sizeof(camF));
			const float rearPt[3] = {
				muzzleLocal[0] + rearLocal[0] * hotLen,
				muzzleLocal[1] + rearLocal[1] * hotLen,
				muzzleLocal[2] + rearLocal[2] * hotLen
			};
			float u0, v0, vz0, u1, v1, vz1;
			if (ProjectCameraPoint(camF, eye, muzzleLocal, u0, v0, vz0) && ProjectCameraPoint(camF, eye, rearPt, u1, v1, vz1) && vz0 > 1.5f && vz1 > 1.5f) {
				const float vpW = (float)(box.right - box.left);
				const float vpH = (float)(box.bottom - box.top);
				const float rPad = 10.0f;
				const float rx0 = (rPad / (std::max)(vz0 * fabsf(camF[0][3]), 0.1f)) * (0.5f * vpW) + 18.0f;
				const float ry0 = (rPad / (std::max)(vz0 * fabsf(camF[1][3]), 0.1f)) * (0.5f * vpH) + 18.0f;
				const float rx1 = (rPad / (std::max)(vz1 * fabsf(camF[0][3]), 0.1f)) * (0.5f * vpW) + 18.0f;
				const float ry1 = (rPad / (std::max)(vz1 * fabsf(camF[1][3]), 0.1f)) * (0.5f * vpH) + 18.0f;
				const float cx0 = (float)box.left + u0 * vpW, cy0 = (float)box.top + v0 * vpH;
				const float cx1 = (float)box.left + u1 * vpW, cy1 = (float)box.top + v1 * vpH;
				surfBox.left   = (std::max)(box.left,   (LONG)floorf((std::min)(cx0 - rx0, cx1 - rx1)));
				surfBox.top    = (std::max)(box.top,    (LONG)floorf((std::min)(cy0 - ry0, cy1 - ry1)));
				surfBox.right  = (std::min)(box.right,  (LONG)ceilf((std::max)(cx0 + rx0, cx1 + rx1)));
				surfBox.bottom = (std::min)(box.bottom, (LONG)ceilf((std::max)(cy0 + ry0, cy1 + ry1)));
				if (surfBox.right <= surfBox.left || surfBox.bottom <= surfBox.top) return;
			}
		}

		SurfaceConstants sCb = {};
		sCb.viewport[0] = (int)surfBox.left; sCb.viewport[1] = (int)surfBox.top;
		sCb.viewport[2] = (int)(surfBox.right - surfBox.left); sCb.viewport[3] = (int)(surfBox.bottom - surfBox.top);
		sCb.flags[0] = isFp ? 1 : 0;
		sCb.flags[1] = weaponMaskTex ? 1 : 0;
		sCb.flags[2] = (hasGBuffer && CapturedNormals::Texture && CapturedNormals::AlbedoTexture && CapturedNormals::MaterialTexture) ? 1 : 0;
		sCb.flags[3] = dbg;
		memcpy(sCb.cam, camFrame, sizeof(sCb.cam));
		sCb.eyeDepth[0] = eye[0]; sCb.eyeDepth[1] = eye[1]; sCb.eyeDepth[2] = eye[2]; sCb.eyeDepth[3] = depthMode;
		sCb.gamma[0] = gamma; sCb.gamma[1] = 1.0f / gamma; sCb.gamma[2] = isLinear; sCb.gamma[3] = timeSec;
		sCb.barrelMuzzle[0] = muzzleLocal[0]; sCb.barrelMuzzle[1] = muzzleLocal[1]; sCb.barrelMuzzle[2] = muzzleLocal[2];
		sCb.barrelMuzzle[3] = effectiveHeat;
		sCb.barrelAxis[0] = rearLocal[0]; sCb.barrelAxis[1] = rearLocal[1]; sCb.barrelAxis[2] = rearLocal[2];
		sCb.barrelAxis[3] = hotLen;
		sCb.barrelShape[0] = isFp ? 5.0f : 5.5f;
		sCb.barrelShape[1] = 7.5f;
		sCb.barrelShape[2] = glowStr;
		sCb.barrelShape[3] = metalOnly ? 1.0f : 0.0f;
		sCb.flashPosInt[0] = flashLocal[0]; sCb.flashPosInt[1] = flashLocal[1]; sCb.flashPosInt[2] = flashLocal[2];
		sCb.flashPosInt[3] = flashInt;
		sCb.flashColRad[0] = LastFlashCol[0]; sCb.flashColRad[1] = LastFlashCol[1]; sCb.flashColRad[2] = LastFlashCol[2];
		sCb.flashColRad[3] = isFp ? 160.0f : 260.0f;

		if (isFp && effectiveHeat > 0.10f && LoggedFpGlow < 4) {
			LoggedFpGlow++;
			const float dx = muzzleLocal[0] - eye[0], dy = muzzleLocal[1] - eye[1], dz = muzzleLocal[2] - eye[2];
			Logger::Log("UNOFFICIAL GunFX: FP glow pass %d: heat %.2f, muz (%.1f %.1f %.1f), eye (%.1f %.1f %.1f), dist %.1f, axis (%.2f %.2f %.2f), gbuf=%d mask=%d depthMode=%.0f box %ld,%ld-%ld,%ld",
				LoggedFpGlow, effectiveHeat, muzzleLocal[0], muzzleLocal[1], muzzleLocal[2], eye[0], eye[1], eye[2],
				sqrtf(dx * dx + dy * dy + dz * dz), rearLocal[0], rearLocal[1], rearLocal[2],
				sCb.flags[2], sCb.flags[1], depthMode, box.left, box.top, box.right, box.bottom);
		}

		if (SUCCEEDED(ext->UpdateBuffer(SurfaceUbo, 0, sizeof(sCb), &sCb))) {
			static GpuTimer surfTimer("GunFX surface");
			GpuProfileScope gpu(surfTimer, d);
			d->SetRenderTarget(0, DummyRtSurf);
			NVR_EXT_RESOURCE_BINDING bindings[] = {
				{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  gbufNorm, 0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  depthBind, 0, 0, 0, FALSE },
				{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  gbufAlb,  0, 0, 0, FALSE },
				{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  gbufMat,  0, 0, 0, FALSE },
				{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  maskTex,  0, 0, 0, FALSE },
				{ 5, NVR_EXT_BIND_SAMPLED_IMAGE,  noiseVol, 0, 0, 0, FALSE },
				{ 6, NVR_EXT_BIND_STORAGE_IMAGE,  target,   0, 0, 0, FALSE },
				{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, SurfaceUbo, 0, 0, sizeof(sCb), FALSE },
				{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp, 0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLER,        noiseSamp, 0, 0, 0, FALSE },
			};
			SurfacePush push = {};
			NVR_EXT_DISPATCH_DESC disp = {};
			disp.pPipeline = SurfacePipe;
			disp.BindingCount = _countof(bindings);
			disp.pBindings = bindings;
			disp.pPushData = &push;
			disp.PushDataSize = sizeof(push);
			disp.GroupsX = ((UINT)(surfBox.right - surfBox.left) + 7u) / 8u;
			disp.GroupsY = ((UINT)(surfBox.bottom - surfBox.top) + 7u) / 8u;
			disp.GroupsZ = 1u;
			DxvkCompute::PreLoad(bindings, _countof(bindings));
			ext->Dispatch(&disp);
		}

		d->SetRenderTarget(0, target);
		d->SetViewport(&vp);
	}

	inline void ApplyWorldSurface(IDirect3DDevice9* d) {
		HaveFpHazeLine = false;
		// (2026-12-09 audit) switched off: forget the heat, haze and smoke. The clock below stops while off, so they came back with no
		// shot when the effect was ticked again; ResetState hands the clearing to the main thread (PerformReset).
		if (!IsEnabled()) { if (LastRealClock >= 0.0) { ResetState(); LastRealClock = -1.0; } return; }
		if (!d || !TheShaderManager || !TheRenderManager || !TheFrameRateManager) return;

		const double realNow = TheFrameRateManager->Time;
		float dt = 0.0f;
		if (LastRealClock >= 0.0) {
			const double delta = realNow - LastRealClock;
			if (delta < -0.5) {
				PerformReset();
				SimClock = 0.0;
			} else if (delta > 0.0 && delta <= 0.5) {
				dt = (float)delta;
				SimClock += delta;
			}
		}
		LastRealClock = realNow;

		const D3DXVECTOR4& camVec = TheRenderManager->CameraPosition;
		const float camPos[3] = {
			_finite(camVec.x) ? camVec.x : 0.0f,
			_finite(camVec.y) ? camVec.y : 0.0f,
			_finite(camVec.z) ? camVec.z : 0.0f
		};
		StepSimulation(SimClock, dt, camPos, TheShaderManager->GameState.isExterior);

		if (!DeferredRenderer::Live || !CapturedNormals::V2Compiled || !CapturedNormals::Drawn) return;

		IDirect3DSurface9* target = nullptr;
		if (FAILED(d->GetRenderTarget(0, &target)) || !target) return;
		D3DSURFACE_DESC t = {};
		if (FAILED(target->GetDesc(&t)) || t.Format != D3DFMT_A16B16G16R16F) { target->Release(); return; }

		const bool linearDepth = DeferredDepth::EnsureLinear(d);
		const bool rawDepth = !linearDepth && DeferredDepth::Ready() && DeferredDepth::Texture != nullptr;
		if (!DeferredDepth::Ready() && !linearDepth) DeferredDepth::FillFrame(d);

		IDirect3DBaseTexture9* depthBind = nullptr;
		float depthMode = 0.0f;
		D3DXVECTOR4 camFrame[6] = {};
		memcpy(camFrame, DeferredDepth::Frame, sizeof(camFrame));
		if (linearDepth && DeferredDepth::LinearTexture) {
			depthBind = DeferredDepth::LinearTexture; depthMode = 1.0f;
		} else if (rawDepth) {
			depthBind = DeferredDepth::Texture; depthMode = 2.0f;
		} else if (CapturedNormals::Texture) {
			depthBind = CapturedNormals::Texture; depthMode = 0.0f;
		}
		if (!depthBind) { target->Release(); return; }
		if (camFrame[5].z <= 0.0f || camFrame[5].w <= 0.0f) {
			camFrame[5].z = 1.0f / (float)t.Width; camFrame[5].w = 1.0f / (float)t.Height;
		}

		D3DVIEWPORT9 vp = {}; RenderRect::ResolveSceneViewport(d, false, false, vp);
		if (vp.Width > 0 && vp.Height > 0) {
			camFrame[3] = D3DXVECTOR4(1.0f / (float)vp.Width, 1.0f / (float)vp.Height, (float)vp.X, (float)vp.Y);
		}
		RECT box = {
			(std::max)(0L, (LONG)vp.X),
			(std::max)(0L, (LONG)vp.Y),
			(std::min)((LONG)t.Width, (LONG)(vp.X + vp.Width)),
			(std::min)((LONG)t.Height, (LONG)(vp.Y + vp.Height))
		};
		if (box.right > box.left && box.bottom > box.top) {
			DispatchSurfacePass(d, target, t.Width, t.Height, box, camFrame, camPos, depthBind, depthMode,
				false, true, nullptr, LastFlashPos, WorldMuzzle, WorldRearAxis, HaveWorldMuzzle);
		}
		target->Release();
	}

	inline void CaptureFirstPersonRig(IDirect3DDevice9* dev, NiCamera* cam, bool nativeLayer) {
		(void)dev; (void)cam; (void)nativeLayer;
	}

	inline void ApplyFirstPersonSurface(IDirect3DDevice9* d, NiCamera* fpCamera, bool fpDeferred) {
		if (!IsEnabled() || !d || !fpCamera || !TheRenderManager || IsMenuOpen()) return;
		if (!Player || !Player->IsDrawnFirstPerson() || !Player->firstPersonNiNode) return;

		auto* sm = TheSettingManager;
		const double now = SimClock;
		const int dbg = sm->GetSettingI("Shaders.GunFX.Main", "DebugView");
		const bool glowOn = sm->GetSettingI("Shaders.GunFX.Main", "BarrelGlow") != 0;
		const float glowStr = glowOn ? std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "GlowStrength"), 0.0f, 3.0f) : 0.0f;
		const bool flashOn = sm->GetSettingI("Shaders.GunFX.Main", "FlashBounce") != 0;
		const float flashStr = flashOn ? std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "FlashStrength"), 0.0f, 3.0f) : 0.0f;
		const float flashSince = (float)(now - LastFlashSim);
		const float flashInt = (flashStr > 0.01f && flashSince >= 0.0f && flashSince < 0.16f)
			? (2.6f * flashStr * expf(-flashSince / 0.032f)) : 0.0f;
		const bool glowActive = glowOn && glowStr > 0.01f && VisualHeat > 0.005f;
		const bool flashActive = flashInt > 0.005f;
		const bool hazeActive = sm->GetSettingI("Shaders.GunFX.Main", "HeatHaze") != 0 && VisualHaze > 0.01f;
		const float blastSince = (float)(now - LastBlastSim);
		const float hazeScale = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "HazeStrength"), 0.0f, 3.0f);
		const bool blastActive = sm->GetSettingI("Shaders.GunFX.Main", "MuzzleBlast") != 0 && hazeScale > 0.01f && blastSince >= 0.0f && blastSince < 0.22f;
		if (!glowActive && !flashActive && !hazeActive && !blastActive && dbg != 1) return;

		float fpMuzzleRaw[3] = {}, fpGlowRear[3] = { 0.0f, -1.0f, 0.0f };
		bool haveFpMuzzle = false;
		NiAVObject* fpMuz = nullptr;
		__try {
			if (IsPlayerWeaponDrawn()) {
				if (void* weap = (void*)ThisCall(0x008A1710, (void*)Player)) {
					if (NiAVObject* muz = (NiAVObject*)ThisCall(0x00525700, weap, Player->firstPersonNiNode)) {
						fpMuz = muz;
						fpMuzzleRaw[0] = muz->m_worldTransform.pos.x;
						fpMuzzleRaw[1] = muz->m_worldTransform.pos.y;
						fpMuzzleRaw[2] = muz->m_worldTransform.pos.z;
						ExtractGlowRearAxis(muz, fpGlowRear);
						if (ShapeOn && ShapeAlongX && muz->m_parent) {
							const NiMatrix33& mr = muz->m_parent->m_worldTransform.rot;
							const float ax = -mr.data[0][0], ay = -mr.data[1][0], az = -mr.data[2][0];
							const float aLen = sqrtf(ax * ax + ay * ay + az * az);
							if (aLen > 0.25f) {
								const float nx = ax / aLen, ny = ay / aLen, nz = az / aLen;
								if (nx * fpGlowRear[0] + ny * fpGlowRear[1] + nz * fpGlowRear[2] > 0.5f) {
									fpGlowRear[0] = nx; fpGlowRear[1] = ny; fpGlowRear[2] = nz;
								}
							}
						}
						haveFpMuzzle = true;
					}
				}
			}
		} __except (EXCEPTION_EXECUTE_HANDLER) {}

		IDirect3DSurface9* target = nullptr;
		if (FAILED(d->GetRenderTarget(0, &target)) || !target) return;
		D3DSURFACE_DESC t = {};
		if (FAILED(target->GetDesc(&t)) || t.Format != D3DFMT_A16B16G16R16F || t.MultiSampleType != D3DMULTISAMPLE_NONE) {
			target->Release();
			return;
		}

		D3DXVECTOR4 camFrame[6];
		float fpEye[3] = {};
		const NiFrustum& f = fpCamera->Frustum;
		const float w = f.Right - f.Left, h = f.Top - f.Bottom;
		if (f.Ortho || w <= 1.0e-5f || h <= 1.0e-5f || f.Near <= 0.0f || f.Far <= f.Near) {
			target->Release();
			return;
		}

		D3DVIEWPORT9 vp = {}; RenderRect::ResolveSceneViewport(d, true, false, vp);
		RECT box = {
			(std::max)(0L, (LONG)vp.X),
			(std::max)(0L, (LONG)vp.Y),
			(std::min)((LONG)t.Width, (LONG)(vp.X + vp.Width)),
			(std::min)((LONG)t.Height, (LONG)(vp.Y + vp.Height))
		};
		if (box.right <= box.left || box.bottom <= box.top) { target->Release(); return; }

		const UInt32 curFrame = TheFrameRateManager ? (UInt32)TheFrameRateManager->FrameNumber : 0u;
		const bool useDefFrame = fpDeferred && DeferredFirstPerson::FrameValidFrame == curFrame && DeferredFirstPerson::Frame[0].w > 0.0f;
		if (useDefFrame) {
			memcpy(camFrame, DeferredFirstPerson::Frame, sizeof(camFrame));
			fpEye[0] = DeferredFirstPerson::Eye.x;
			fpEye[1] = DeferredFirstPerson::Eye.y;
			fpEye[2] = DeferredFirstPerson::Eye.z;
		} else {
			const bool reversed = NiDX9Renderer::GetSingleton()->m_fZClear < 1.0f;
			const float step = 1.0f / (f.Far - f.Near);
			const float proj0 = reversed ? -(f.Near * step) : f.Far * step;
			const float proj1 = reversed ? (f.Near * f.Far * step) : -(f.Near * f.Far * step);
			const NiMatrix33& r = fpCamera->m_worldTransform.rot;
			fpEye[0] = fpCamera->m_worldTransform.pos.x;
			fpEye[1] = fpCamera->m_worldTransform.pos.y;
			fpEye[2] = fpCamera->m_worldTransform.pos.z;
			camFrame[0] = D3DXVECTOR4(r.data[0][2], r.data[1][2], r.data[2][2], w * 0.5f);
			camFrame[1] = D3DXVECTOR4(r.data[0][1], r.data[1][1], r.data[2][1], h * 0.5f);
			camFrame[2] = D3DXVECTOR4(r.data[0][0], r.data[1][0], r.data[2][0], proj0);
			camFrame[3] = D3DXVECTOR4(vp.Width ? 1.0f / (float)vp.Width : 0.0f, vp.Height ? 1.0f / (float)vp.Height : 0.0f, (float)vp.X, (float)vp.Y);
			camFrame[4] = D3DXVECTOR4(fpEye[0], fpEye[1], fpEye[2], proj1);
			camFrame[5] = D3DXVECTOR4(-(f.Right + f.Left) / w, -(f.Top + f.Bottom) / h, 1.0f / (float)t.Width, 1.0f / (float)t.Height);
		}

		// Align fpMuzzle into fpEye coordinate frame via live (fpEye - worldEye) shift + DeferredFirstPerson::Offset
		// (ShadowSceneNode + 0x1E4 is cleared after RenderFirstPerson, so fpEye - worldEye recovers the active offset)
		float fpMuzzle[3] = { fpMuzzleRaw[0], fpMuzzleRaw[1], fpMuzzleRaw[2] };
		if (haveFpMuzzle) {
			const D3DXVECTOR4& worldEye = TheRenderManager->CameraPosition;
			const NiPoint3 fpShift = { fpEye[0] - worldEye.x, fpEye[1] - worldEye.y, fpEye[2] - worldEye.z };
			const NiPoint3 defOff = { DeferredFirstPerson::Offset.x, DeferredFirstPerson::Offset.y, DeferredFirstPerson::Offset.z };
			const float* p = Player ? (const float*)((const UInt8*)Player + 0x30) : nullptr;
			AlignPointToEye(fpMuzzleRaw, fpEye, fpShift, p, fpMuzzle, fpDeferred ? &defOff : nullptr);
			(void)fpMuz;
		}

		// Snapshot projected 1st-person barrel haze line in normalized viewport UVs
		if (haveFpMuzzle) {
			float camF[6][4];
			memcpy(camF, camFrame, sizeof(camF));
			const float rearPt[3] = { fpMuzzle[0] + fpGlowRear[0] * 18.0f, fpMuzzle[1] + fpGlowRear[1] * 18.0f, fpMuzzle[2] + fpGlowRear[2] * 18.0f };
			float mzU, mzV, rrU, rrV, mzD, rrD;
			if (ProjectCameraPoint(camF, fpEye, fpMuzzle, mzU, mzV, mzD) && ProjectCameraPoint(camF, fpEye, rearPt, rrU, rrV, rrD)) {
				FpHazeLine[0] = mzU; FpHazeLine[1] = mzV; FpHazeLine[2] = rrU; FpHazeLine[3] = rrV;
				FpHazeDepth = mzD;
				HaveFpHazeLine = true;
			}
		}

		const bool needSurface = (glowActive && haveFpMuzzle) || flashActive || (dbg == 1);
		if (!needSurface) { target->Release(); return; }

		IDirect3DBaseTexture9* depthBind = nullptr;
		float depthMode = 0.0f;
		if (DxvkCompute::Available() && TheTextureManager && TheTextureManager->DepthTextureViewModel) {
			D3DSURFACE_DESC zDesc = {};
			if (SUCCEEDED(TheTextureManager->DepthTextureViewModel->GetLevelDesc(0, &zDesc)) &&
				zDesc.Width == t.Width && zDesc.Height == t.Height) {
				if (!fpDeferred || !DeferredFirstPerson::Open) TheRenderManager->ResolveDepthBuffer(TheTextureManager->DepthTextureViewModel);
				depthBind = TheTextureManager->DepthTextureViewModel;
				depthMode = 2.0f;
			}
		}
		if (!depthBind && fpDeferred && CapturedNormals::Texture) {
			depthBind = CapturedNormals::Texture;
			depthMode = 0.0f;
		}
		if (!depthBind) { target->Release(); return; }

		float fpFlash[3] = { LastFlashPos[0], LastFlashPos[1], LastFlashPos[2] };
		if (haveFpMuzzle) {
			fpFlash[0] = fpMuzzle[0]; fpFlash[1] = fpMuzzle[1]; fpFlash[2] = fpMuzzle[2];
		}

		IDirect3DBaseTexture9* maskTex = WeaponMask::ReadyThisFrame() ? static_cast<IDirect3DBaseTexture9*>(WeaponMask::Texture) : nullptr;
		DispatchSurfacePass(d, target, t.Width, t.Height, box, camFrame, fpEye, depthBind, depthMode,
			true, fpDeferred, maskTex, fpFlash, fpMuzzle, fpGlowRear, haveFpMuzzle);

		target->Release();
	}

	inline void ApplyPreTonemapVolume(IDirect3DDevice9* d, IDirect3DSurface9* hdrTarget, IDirect3DBaseTexture9* combinedDepthTex) {
		if (!IsEnabled() || !d || !hdrTarget || !combinedDepthTex || !TheRenderManager) return;

		const double now = SimClock;
		auto* sm = TheSettingManager;
		const int dbg = sm->GetSettingI("Shaders.GunFX.Main", "DebugView");
		const bool hazeOn = sm->GetSettingI("Shaders.GunFX.Main", "HeatHaze") != 0;
		const float hazeScale = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "HazeStrength"), 0.0f, 3.0f);
		const bool blastOn = sm->GetSettingI("Shaders.GunFX.Main", "MuzzleBlast") != 0;
		const bool flashOn = sm->GetSettingI("Shaders.GunFX.Main", "FlashBounce") != 0;
		const float flashStr = flashOn ? std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "FlashStrength"), 0.0f, 3.0f) : 0.0f;

		const float flashSince = (float)(now - LastFlashSim);
		const float flashInt = (flashStr > 0.01f && flashSince >= 0.0f && flashSince < 0.16f)
			? (2.2f * flashStr * expf(-flashSince / 0.032f)) : 0.0f;

		const float blastSince = (float)(now - LastBlastSim);
		const float blastPx = (blastOn && hazeScale > 0.01f && blastSince >= 0.0f && blastSince < 0.22f)
			? (10.5f * hazeScale * expf(-blastSince / 0.055f)) : 0.0f;

		const float hazePx = (hazeOn && VisualHaze > 0.01f && (HaveWorldMuzzle || HaveFpHazeLine)) ? (3.2f * VisualHaze * hazeScale) : 0.0f;

		VolumeConstants volCb = {};
		FillSmokeRecords(volCb, now);
		FillHazeBulletsSparks(volCb, now);

		const D3DXVECTOR4& camVec = TheRenderManager->CameraPosition;
		const float camPos[3] = {
			_finite(camVec.x) ? camVec.x : 0.0f,
			_finite(camVec.y) ? camVec.y : 0.0f,
			_finite(camVec.z) ? camVec.z : 0.0f
		};

		D3DSURFACE_DESC t = {};
		if (FAILED(hdrTarget->GetDesc(&t)) || t.MultiSampleType != D3DMULTISAMPLE_NONE) return;

		D3DXVECTOR4 camFrame[6] = {};
		memcpy(camFrame, DeferredDepth::Frame, sizeof(camFrame));
		if (camFrame[3].x <= 0.0f || camFrame[3].y <= 0.0f) {
			const UINT rw = RenderRect::Width(t.Width);
			const UINT rh = RenderRect::Height(t.Height);
			camFrame[3] = D3DXVECTOR4(rw ? 1.0f / (float)rw : 0.0f, rh ? 1.0f / (float)rh : 0.0f, 0.0f, 0.0f);
		}
		if (camFrame[5].z <= 0.0f || camFrame[5].w <= 0.0f) {
			camFrame[5].z = 1.0f / (float)t.Width; camFrame[5].w = 1.0f / (float)t.Height;
		}

		const bool isFpView = Player && Player->IsDrawnFirstPerson() && !IsMenuOpen();
		const bool tpModel = Player && Player->IsDrawnThirdPerson();
		float mzU = 0.5f, mzV = 0.5f, rrU = 0.5f, rrV = 0.5f, mzDepth = 20.0f;
		bool haveHazeProj = false;
		if (hazePx > 0.02f || blastPx > 0.02f) {
			if (isFpView && HaveFpHazeLine) {
				mzU = FpHazeLine[0]; mzV = FpHazeLine[1]; rrU = FpHazeLine[2]; rrV = FpHazeLine[3];
				mzDepth = FpHazeDepth;
				haveHazeProj = true;
			} else if (tpModel && HaveWorldMuzzle) {
				float camF[6][4];
				memcpy(camF, camFrame, sizeof(camF));
				const float rearPt[3] = { WorldMuzzle[0] + WorldRearAxis[0] * 18.0f, WorldMuzzle[1] + WorldRearAxis[1] * 18.0f, WorldMuzzle[2] + WorldRearAxis[2] * 18.0f };
				float rrD;
				haveHazeProj = ProjectCameraPoint(camF, camPos, WorldMuzzle, mzU, mzV, mzDepth) &&
					ProjectCameraPoint(camF, camPos, rearPt, rrU, rrV, rrD);
			}
		}

		const bool needDistort = (isFpView || tpModel) && haveHazeProj && (hazePx > 0.02f || blastPx > 0.02f);
		const bool needVolume = needDistort || volCb.counts[0] > 0 || volCb.counts[1] > 0 || volCb.counts[3] > 0 || (dbg == 2);
		if (!needVolume || !EnsureResources(d)) return;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		ID3D9NvrExtSampler* linearSamp = DxvkCompute::LinearClamp();
		ID3D9NvrExtSampler* noiseSamp = DxvkCompute::MipSampler(false, NVR_EXT_ADDRESS_WRAP);
		if (!noiseSamp) noiseSamp = DxvkCompute::LinearWrap();
		IDirect3DBaseTexture9* noiseVol = TheTextureManager
			? TheTextureManager->GetFileTexture("Data\\Textures\\Effects\\NoiseVolume.dds", TextureRecord::TextureRecordType::VolumeBuffer)
			: nullptr;
		if (!ext || !pointSamp || !linearSamp || !noiseSamp || !noiseVol) return;

		D3DVIEWPORT9 prevVp = {}; d->GetViewport(&prevVp);
		const LONG vpW = camFrame[3].x > 0.0f ? (LONG)(1.0f / camFrame[3].x + 0.5f) : (LONG)RenderRect::Width(t.Width);
		const LONG vpH = camFrame[3].y > 0.0f ? (LONG)(1.0f / camFrame[3].y + 0.5f) : (LONG)RenderRect::Height(t.Height);
		const LONG vpX = (LONG)(camFrame[3].z + 0.5f);
		const LONG vpY = (LONG)(camFrame[3].w + 0.5f);
		RECT box = {
			(std::max)(0L, vpX),
			(std::max)(0L, vpY),
			(std::min)((LONG)t.Width, vpX + vpW),
			(std::min)((LONG)t.Height, vpY + vpH)
		};
		if (box.right <= box.left || box.bottom <= box.top) return;

		bool haveCopy = false;
		if (needDistort && EnsureSceneCopy(d, t.Width, t.Height, t.Format)) {
			haveCopy = SUCCEEDED(d->StretchRect(hdrTarget, nullptr, SceneCopySurf, nullptr, D3DTEXF_NONE));
		}

		IDirect3DBaseTexture9* vmDepthBind = combinedDepthTex;
		bool hasVmDepth = false;
		float vmUvScaleX = 1.0f, vmUvScaleY = 1.0f, vmUvOffX = 0.0f, vmUvOffY = 0.0f;
		if (isFpView && TheTextureManager && TheTextureManager->DepthTextureViewModel) {
			D3DSURFACE_DESC zDesc = {};
			if (SUCCEEDED(TheTextureManager->DepthTextureViewModel->GetLevelDesc(0, &zDesc)) && zDesc.Width > 0 && zDesc.Height > 0) {
				vmDepthBind = TheTextureManager->DepthTextureViewModel;
				hasVmDepth = true;
				if (zDesc.Width == t.Width && zDesc.Height == t.Height) {
					vmUvScaleX = (float)(box.right - box.left) / (float)t.Width;
					vmUvScaleY = (float)(box.bottom - box.top) / (float)t.Height;
					vmUvOffX   = (float)box.left / (float)t.Width;
					vmUvOffY   = (float)box.top  / (float)t.Height;
				}
			}
		}
		IDirect3DBaseTexture9* maskTex = (isFpView && WeaponMask::ReadyThisFrame())
			? static_cast<IDirect3DBaseTexture9*>(WeaponMask::Texture)
			: combinedDepthTex;

		const float farZ = TheRenderManager->CameraData.y > 100.0f ? TheRenderManager->CameraData.y : 28000.0f;
		const float timeSec = (float)fmod(now, 10000.0);

		volCb.viewport[0] = (int)box.left; volCb.viewport[1] = (int)box.top;
		volCb.viewport[2] = (int)(box.right - box.left); volCb.viewport[3] = (int)(box.bottom - box.top);
		volCb.flags[0] = hasVmDepth ? 1 : 0;
		volCb.flags[1] = (isFpView && WeaponMask::ReadyThisFrame()) ? 1 : 0;
		volCb.flags[2] = (needDistort && haveCopy) ? 1 : 0;
		volCb.flags[3] = dbg;
		memcpy(volCb.cam, camFrame, sizeof(volCb.cam));
		volCb.eyeDepth[0] = camPos[0]; volCb.eyeDepth[1] = camPos[1]; volCb.eyeDepth[2] = camPos[2]; volCb.eyeDepth[3] = farZ;
		volCb.params[0] = GunFXStrand::Settings.volumeBrightness;
		volCb.params[1] = std::clamp(sm->GetSettingF("Shaders.GunFX.Main", "SmokeDensity"), 0.0f, 3.0f);
		volCb.params[2] = timeSec;
		volCb.params[3] = 1.2f; // bullet tunnel lifetime (s)
		FillLighting(volCb, !TheShaderManager || TheShaderManager->GameState.isExterior);
		// UNOFFICIAL 2026-12-09 (audit, owner approved the fix): the pre-tonemap frame here is display-encoded (LinearScene leaves it
		// encoded after the main list; the flashlight beam drawn one call earlier decodes it the same way), so the smoke, sparks and
		// haze are composited in linear light after decoding, not on the encoded values (which drew them darker and greyer). Only
		// if the frame is still linear (inside LinearScene's span) is it taken as is.
		{
			const float sceneGamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
			volCb.gamma[0] = sceneGamma; volCb.gamma[1] = 1.0f / sceneGamma; volCb.gamma[2] = LinearScene::Linear ? 1.0f : 0.0f;
			volCb.gamma[3] = GunFXStrand::Settings.volumeNoise;
		}
		volCb.flashPosInt[0] = LastFlashPos[0]; volCb.flashPosInt[1] = LastFlashPos[1]; volCb.flashPosInt[2] = LastFlashPos[2];
		volCb.flashPosInt[3] = flashInt;
		volCb.flashColRad[0] = LastFlashCol[0]; volCb.flashColRad[1] = LastFlashCol[1]; volCb.flashColRad[2] = LastFlashCol[2];
		volCb.flashColRad[3] = 140.0f;
		volCb.hazeLine[0] = mzU; volCb.hazeLine[1] = mzV; volCb.hazeLine[2] = rrU; volCb.hazeLine[3] = rrV;
		volCb.hazeParams[0] = hazePx;
		volCb.hazeParams[1] = mzDepth;
		volCb.hazeParams[2] = blastPx;
		volCb.hazeParams[3] = 135.0f * (isFpView ? 1.0f : std::clamp(220.0f / (std::max)(mzDepth, 40.0f), 0.2f, 1.0f));
		volCb.smokeLook[0] = GunFXStrand::Settings.volumeTint;
		volCb.smokeLook[1] = GunFXStrand::Settings.volumeDepth;
		volCb.smokeLook[2] = GunFXStrand::Settings.volumeShade;
		volCb.smokeLook[3] = (isFpView && GunFXStrand::Settings.volumeGunInFront) ? 1.0f : 0.0f;
		volCb.vmRect[0] = vmUvScaleX;
		volCb.vmRect[1] = vmUvScaleY;
		volCb.vmRect[2] = vmUvOffX;
		volCb.vmRect[3] = vmUvOffY;

		if (SUCCEEDED(ext->UpdateBuffer(VolumeUbo, 0, sizeof(volCb), &volCb))) {
			static GpuTimer volTimer("GunFX volume & haze");
			GpuProfileScope gpu(volTimer, d);
			d->SetRenderTarget(0, DummyRtSurf);

			const bool hasSmoke = (volCb.counts[0] > 0 || volCb.counts[1] > 0);
			const UINT halfW = ((UINT)(box.right - box.left) + 1u) / 2u;
			const UINT halfH = ((UINT)(box.bottom - box.top) + 1u) / 2u;
			const bool haveHalf = hasSmoke && EnsureSmokeHalf(d, halfW, halfH);
			if (haveHalf) {
				NVR_EXT_RESOURCE_BINDING halfBindings[] = {
					{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex, 0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  noiseVol,         0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_STORAGE_IMAGE,  SmokeHalfTex,     0, 0, 0, FALSE },
					{ 3, NVR_EXT_BIND_STORAGE_IMAGE,  SmokeHazeTex,     0, 0, 0, FALSE },
					{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, VolumeUbo,        0, 0, sizeof(volCb), FALSE },
					{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,        0, 0, 0, FALSE },
					{ 1, NVR_EXT_BIND_SAMPLER,        linearSamp,       0, 0, 0, FALSE },
					{ 2, NVR_EXT_BIND_SAMPLER,        noiseSamp,        0, 0, 0, FALSE },
				};
				VolumePush pushH = {};
				NVR_EXT_DISPATCH_DESC dispH = {};
				dispH.pPipeline = SmokeHalfPipe;
				dispH.BindingCount = _countof(halfBindings);
				dispH.pBindings = halfBindings;
				dispH.pPushData = &pushH;
				dispH.PushDataSize = sizeof(pushH);
				dispH.GroupsX = (halfW + 15u) / 16u;
				dispH.GroupsY = (halfH + 15u) / 16u;
				dispH.GroupsZ = 1u;
				DxvkCompute::PreLoad(halfBindings, _countof(halfBindings));
				ext->Dispatch(&dispH);
			}

			IDirect3DBaseTexture9* copyTex = haveCopy ? static_cast<IDirect3DBaseTexture9*>(SceneCopyTex) : combinedDepthTex;
			IDirect3DBaseTexture9* halfTex = haveHalf ? static_cast<IDirect3DBaseTexture9*>(SmokeHalfTex) : combinedDepthTex;
			IDirect3DBaseTexture9* hazeTex = haveHalf ? static_cast<IDirect3DBaseTexture9*>(SmokeHazeTex) : combinedDepthTex;
			NVR_EXT_RESOURCE_BINDING bindings[] = {
				{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  combinedDepthTex, 0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  vmDepthBind,      0, 0, 0, FALSE },
				{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  maskTex,          0, 0, 0, FALSE },
				{ 3, NVR_EXT_BIND_SAMPLED_IMAGE,  noiseVol,         0, 0, 0, FALSE },
				{ 4, NVR_EXT_BIND_SAMPLED_IMAGE,  copyTex,          0, 0, 0, FALSE },
				{ 5, NVR_EXT_BIND_STORAGE_IMAGE,  hdrTarget,        0, 0, 0, FALSE },
				{ 6, NVR_EXT_BIND_SAMPLED_IMAGE,  halfTex,          0, 0, 0, FALSE },
				{ 7, NVR_EXT_BIND_SAMPLED_IMAGE,  hazeTex,          0, 0, 0, FALSE },
				{ 0, NVR_EXT_BIND_UNIFORM_BUFFER, VolumeUbo,        0, 0, sizeof(volCb), FALSE },
				{ 0, NVR_EXT_BIND_SAMPLER,        pointSamp,        0, 0, 0, FALSE },
				{ 1, NVR_EXT_BIND_SAMPLER,        linearSamp,       0, 0, 0, FALSE },
				{ 2, NVR_EXT_BIND_SAMPLER,        noiseSamp,        0, 0, 0, FALSE },
			};
			VolumePush push = {};
			NVR_EXT_DISPATCH_DESC disp = {};
			disp.pPipeline = VolumePipe;
			disp.BindingCount = _countof(bindings);
			disp.pBindings = bindings;
			disp.pPushData = &push;
			disp.PushDataSize = sizeof(push);
			disp.GroupsX = ((UINT)(box.right - box.left) + 7u) / 8u;
			disp.GroupsY = ((UINT)(box.bottom - box.top) + 7u) / 8u;
			disp.GroupsZ = 1u;
			DxvkCompute::PreLoad(bindings, _countof(bindings));
			ext->Dispatch(&disp);
		}

		d->SetRenderTarget(0, hdrTarget);
		d->SetViewport(&prevVp);
	}

}
