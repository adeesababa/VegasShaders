#pragma once
// UNOFFICIAL 2026-12-06 (1.10-assetbank): Static-only Outer-Ring LOD manager (Phase 3).
// Keeps uGridsToLoad=5 untouched while streaming outer-ring static REFR/SCOL meshes (e.g. 9x9 / 11x11)
// into 64-bit Vulkan mega-buffers + mip-capped shared VkImages via AssetBank, and computes an exact
// camera-relative clip rectangle to suppress overlapping vanilla / xLODGen Object LOD cleanly.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AssetBank.h"
#include "../NewVegas/nvse/Game.h"
#include "../NewVegas/nvse/GameNi.h"
#include "../NewVegas/Managers.h"
#include "../core/SettingManager.h"

namespace OuterRingLod {

struct OuterMatResolved {
	float   roughMin = -1.0f;
	float   roughMax = -1.0f;
	float   metal    = 0.0f;
	float   envAmount = 0.0f;
	float   envNoMask = 0.04f;
	uint8_t matClass = 1u;
	bool    hasRule  = false;
	bool    envLive  = false;
	bool    noHighlightGlobal = false;
	bool    rmaosOn = false;
	bool    rmaosMetalFromMap = true;
	float   rmaosAoStrength = 0.8f;
	bool    replaceAuthored = false;
};
using MaterialResolveFn = void(*)(const char* diffPath, uint32_t flags, float envMapScale, bool hasEnvMask, float specPower, bool isEmissive, OuterMatResolved& out);

namespace detail {

	struct TexEntry {
		bool                    requested = false;
		bool                    ready     = false;
		bool                    failed    = false;
		uint8_t                 retries   = 0;
		uint32_t                maxDim    = 1024u;
		uint64_t                reqId     = 0;
		uint64_t                submitMs  = 0;
		ID3D9NvrExtSharedImage* image     = nullptr;
		uint64_t                remoteId  = 0;
		uint64_t                vramBytes = 0;
		UINT                    slot      = 0;
		std::string             path;
	};

	struct CellInst {
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t  vertexOffset;
		uint32_t flags;
		float    pos[3];
		float    rot[3];
		float    scale;
		float    alphaRef;
		float    bmin[3];
		float    bmax[3];
		float    emit[3];
		float    specPower;
		float    envMapScale;
		int16_t  diffTexId; // -1 = none
		int16_t  normTexId; // -1 = none
		int16_t  glowTexId; // -1 = none (terrain splat: diff1)
		int16_t  extraTexId[5]; // objects: [0]=_rmaos, [1]=_m envMask; terrain: diff2, diff3, norm1, norm2, norm3
		uint32_t refFid;
		uint32_t xespParentFid;
		uint32_t xespFlags;
	};

	struct LoadedCell {
		int32_t               cellX = 0;
		int32_t               cellY = 0;
		int32_t               distFromCam = 0;
		bool                  loadFailed = false;
		uint32_t              vbSlot = NVR_OUTER_SLOT_NONE;
		uint32_t              loadedMinRadius = 0u;
		std::vector<CellInst> insts;
	};

	struct InFlightCell {
		uint64_t reqId     = 0;
		int      mode      = 0;
		int32_t  cx        = 0;
		int32_t  cy        = 0;
		uint32_t vbSlot    = NVR_OUTER_SLOT_NONE;
		uint32_t minRadius = 0u;
		uint64_t submitMs  = 0;
	};

	struct RetiredSlot {
		uint32_t slot       = NVR_OUTER_SLOT_NONE;
		uint32_t retireTick = 0;
	};

	static constexpr uint32_t kMaxInFlightCells = 8u;
	static constexpr size_t   kBulkSlotBytes    = 2u * 1024u * 1024u; // 8 * 2 MiB = 16 MiB NVR_ASSET_BULK_BYTES
	static constexpr float    kOuterFeatherWidth = 2560.0f;
	static constexpr uint64_t kReqTimeoutMs     = 30000ull;

	inline int64_t CellKey(int32_t cx, int32_t cy) {
		return ((int64_t)cx << 32) | (uint32_t)cy;
	}

	inline bool ShutdownRegistered = false;
	inline ID3D9NvrExtAsset* AssetExt = nullptr;
	inline ID3D9NvrExtBuffer* OuterVertBuf = nullptr;
	inline ID3D9NvrExtBuffer* OuterIdxBuf  = nullptr;
	inline MaterialResolveFn  MatResolver  = nullptr;

	inline TESWorldSpace* CurrentWorld = nullptr;
	inline bool           WorldScanned     = false;
	inline uint64_t       ScanReqId        = 0;
	inline uint64_t       ScanSubmitMs     = 0;
	inline uint64_t       ScanRetryAfterMs = 0;
	inline uint32_t       ScanFailCount    = 0;
	inline bool           ScanFailed       = false;
	inline InFlightCell   InFlightCells[kMaxInFlightCells] = {};

	inline bool    HasPrevGrid       = false;
	inline int32_t LastGridX = 0, LastGridY = 0, LastRIn = 2, LastROut = 4;
	inline int32_t LastROutObj = 4, LastROutTree = 4, LastROutGrass = 3;
	inline int32_t ActiveMaxObjRing = 2, ActiveMaxTerRing = 2;
	inline float   SmoothObjRadius = 0.0f;
	inline float   SmoothTerRadius = 0.0f;
	inline uint64_t LastTickMs = 0;
	inline uint32_t OuterCellGeneration = 0;

	inline std::unordered_map<int64_t, LoadedCell> Cells;
	inline std::unordered_map<int64_t, LoadedCell> TerrainCells;
	inline std::unordered_map<int64_t, LoadedCell> GrassCells;
	inline std::unordered_map<int64_t, uint64_t>   InnerReadyMs;
	inline std::unordered_map<int64_t, uint64_t>   InnerLandReadyMs;
	inline std::unordered_set<uint32_t>            OuterCoveredRefs;
	inline std::unordered_set<uint32_t>            NearRefsSeen;
	inline std::unordered_map<uint32_t, int64_t>   HandedOffRefs;
	inline bool                                    OuterCoveredDirty = true;
	inline std::unordered_map<std::string, int32_t> TexPathToId;
	inline std::vector<TexEntry>                    Textures;
	inline uint64_t                                 LiveTexVramBytes = 0;
	inline bool                                     LoggedVramBudgetCap = false;
	inline std::vector<int32_t>                     PendingTexIds;
	inline std::vector<int32_t>                     RetryTexIds;
	inline std::vector<int32_t>                     FreeTexIds;
	inline std::vector<uint32_t>                    FreeTerrainSlots;
	inline std::vector<uint32_t>                    FreeGrassSlots;
	inline std::vector<RetiredSlot>                 RetiredTerrainSlots;
	inline std::vector<RetiredSlot>                 RetiredGrassSlots;
	inline uint32_t                                 TickCounter = 0;
	inline std::unordered_map<uint64_t, OuterMatResolved> MatCache;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveOuterKeys;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveTerrainKeys;
	inline std::vector<std::pair<int64_t, int32_t>> ActiveGrassKeys;

	inline bool    LoggedFirstRender = false;
	inline bool    LoggedFirstGrass  = false;
	inline bool    LoggedFirstBush   = false;
	inline bool    LoggedFirstShadow = false;
	inline bool    LoggedFirstWater  = false;
	inline bool    LoggedVramTexCap  = false;
	inline int32_t LoggedObjRingMax  = 0;
	inline int32_t LoggedTerRingMax  = 0;

	inline void ResetSlotPools() {
		FreeTerrainSlots.clear();
		FreeTerrainSlots.reserve(NVR_OUTER_TERRAIN_SLOTS);
		for (uint32_t s = NVR_OUTER_TERRAIN_SLOTS; s > 0u; s--)
			FreeTerrainSlots.push_back(s - 1u);
		FreeGrassSlots.clear();
		FreeGrassSlots.reserve(NVR_OUTER_GRASS_SLOTS);
		for (uint32_t s = NVR_OUTER_GRASS_SLOTS; s > 0u; s--)
			FreeGrassSlots.push_back(s - 1u);
		RetiredTerrainSlots.clear();
		RetiredGrassSlots.clear();
	}

	inline void EulerXYZ(float rx, float ry, float rz, float m[3][3]) {
		const float cx = cosf(rx), sx = sinf(rx);
		const float cy = cosf(ry), sy = sinf(ry);
		const float cz = cosf(rz), sz = sinf(rz);
		m[0][0] = cy * cz;                 m[0][1] = cy * sz;                 m[0][2] = -sy;
		m[1][0] = sx * sy * cz - cx * sz;  m[1][1] = sx * sy * sz + cx * cz;  m[1][2] = sx * cy;
		m[2][0] = cx * sy * cz + sx * sz;  m[2][1] = cx * sy * sz - sx * cz;  m[2][2] = cx * cy;
	}

	inline int ReadOuterGridSetting() {
		SettingManager::Configuration::ConfigNode node;
		if (!TheSettingManager || !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterRing"))
			return 11;
		if (node.IntValue <= 0) return 0;
		return std::clamp(node.IntValue, 7, 33) | 1; // keep odd (7..33) with two-tier distance streaming
	}

	inline uint32_t ReadOuterTexMaxSetting() {
		uint32_t maxDim = 1024u;
		SettingManager::Configuration::ConfigNode node;
		if (TheSettingManager && TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterTexMax"))
			maxDim = (uint32_t)std::clamp(node.IntValue, 256, 2048);
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		if (vramMB > 0u && vramMB <= 8704u && maxDim > 512u) {
			if (!LoggedVramTexCap) {
				LoggedVramTexCap = true;
				Logger::Log("UNOFFICIAL OuterRingLod: GPU VRAM=%u MB (<=8.5 GB) - capping outer textures to 512px (config=%u) to stay within VRAM budget & 32-bit VA",
					vramMB, maxDim);
			}
			maxDim = 512u;
		}
		return maxDim;
	}

	inline int ReadOuterTerrainGridSetting() {
		const int master = ReadOuterGridSetting();
		if (master < 7) return 0;
		return (std::min)(master + 4, 37) | 1; // terrain extends +4 cells beyond statics (max 37x37)
	}

	inline uint32_t ReadOuterTerrainTexMaxSetting() {
		return ReadOuterTexMaxSetting();
	}

	inline int ReadOuterTreeGridSetting() {
		return ReadOuterGridSetting();
	}

	inline int ReadOuterGrassGridSetting() {
		SettingManager::Configuration::ConfigNode node;
		if (!TheSettingManager || !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldOuterGrassRing"))
			return 7;
		if (node.IntValue <= 0) return 0;
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		const int maxGrass = (vramMB > 0u && vramMB <= 8704u) ? 17 : 21;
		return std::clamp(node.IntValue, 5, maxGrass) | 1; // keep odd (5..17/21) for outer grass & bushes
	}

	inline bool IsCellBaseReady(const LoadedCell& lc, bool isTerrain = false) {
		if (lc.loadFailed) return false;
		if (lc.insts.empty()) return true; // empty cell / world border never blocks a ring
		uint32_t total = 0, ready = 0;
		auto checkTex = [&](int32_t tid) {
			if (tid < 0 || (size_t)tid >= Textures.size()) return;
			total++;
			const TexEntry& te = Textures[tid];
			if (te.ready || te.failed) ready++;
		};
		for (const CellInst& ci : lc.insts) {
			checkTex(ci.diffTexId);
			checkTex(ci.normTexId);
			if (isTerrain) {
				checkTex(ci.glowTexId);
				for (int e = 0; e < 5; e++) checkTex(ci.extraTexId[e]);
			} else {
				checkTex(ci.extraTexId[0]); // _rmaos when present
			}
		}
		if (isTerrain) return ready == total; // terrain: strict 100%
		return total == 0 || ready == total || (total >= 20u && (total - ready) <= 2u);
	}

	inline void ClearWorldResources(bool keepBuffers) {
		const uint64_t waitDeadline = GetTickCount64() + 2000ull;
		for (uint32_t s = 0; s < kMaxInFlightCells; s++) {
			if (InFlightCells[s].reqId) {
				const uint64_t now = GetTickCount64();
				const DWORD waitMs = (waitDeadline > now) ? (DWORD)(waitDeadline - now) : 0u;
				AssetBank::CompletionItem tmp = {};
				if (!waitMs || !AssetBank::WaitForRequest(InFlightCells[s].reqId, tmp, waitMs)) {
					AssetBank::CancelRequest(InFlightCells[s].reqId);
				} else {
					AssetBank::ReleaseCompletionItem(tmp);
				}
				InFlightCells[s] = {};
			}
		}
		if (ScanReqId) {
			AssetBank::CancelRequest(ScanReqId);
			ScanReqId = 0;
		}
		Cells.clear();
		TerrainCells.clear();
		GrassCells.clear();
		InnerReadyMs.clear();
		InnerLandReadyMs.clear();
		OuterCoveredRefs.clear();
		NearRefsSeen.clear();
		HandedOffRefs.clear();
		OuterCoveredDirty = true;
		ActiveOuterKeys.clear();
		ActiveTerrainKeys.clear();
		ActiveGrassKeys.clear();
		ActiveMaxObjRing = 2;
		ActiveMaxTerRing = 2;
		SmoothObjRadius  = 0.0f;
		SmoothTerRadius  = 0.0f;
		HasPrevGrid      = false;
		OuterCellGeneration = 0;
		WorldScanned     = false;
		ScanReqId        = 0;
		ScanSubmitMs     = 0;
		ScanRetryAfterMs = 0;
		ScanFailCount    = 0;
		ScanFailed       = false;
		LoggedFirstRender = false;
		LoggedFirstGrass  = false;
		LoggedFirstBush   = false;
		LoggedFirstShadow = false;
		LoggedFirstWater  = false;
		LoggedObjRingMax  = 0;
		LoggedTerRingMax  = 0;
		LoggedVramBudgetCap = false;
		LiveTexVramBytes  = 0;

		for (int32_t pid : PendingTexIds) {
			if (pid >= 0 && (size_t)pid < Textures.size() && Textures[pid].reqId)
				AssetBank::CancelRequest(Textures[pid].reqId);
		}
		for (TexEntry& te : Textures) {
			if (te.slot != 0u && AssetExt) AssetExt->UnregisterBindlessSlot(te.slot);
			if (te.image) te.image->Release();
			if (te.remoteId) AssetBank::ReleaseRemoteResource(te.remoteId);
		}
		Textures.clear();
		TexPathToId.clear();
		PendingTexIds.clear();
		RetryTexIds.clear();
		FreeTexIds.clear();
		MatCache.clear();
		ResetSlotPools();

		if (!keepBuffers) {
			if (OuterVertBuf) { OuterVertBuf->Release(); OuterVertBuf = nullptr; }
			if (OuterIdxBuf)  { OuterIdxBuf->Release();  OuterIdxBuf  = nullptr; }
			CurrentWorld = nullptr;
		}
	}

	inline int32_t InternTexPath(const std::string& path, uint32_t maxDim) {
		if (path.empty()) return -1;
		auto it = TexPathToId.find(path);
		if (it != TexPathToId.end()) return it->second;
		int32_t id = -1;
		if (!FreeTexIds.empty()) {
			id = FreeTexIds.back();
			FreeTexIds.pop_back();
			Textures[id] = TexEntry{};
		} else {
			id = (int32_t)Textures.size();
			Textures.emplace_back();
		}
		TexPathToId.emplace(path, id);
		Textures[id].maxDim = maxDim;
		Textures[id].path   = path;
		// Request async via AssetBank with HIGH PRIORITY ahead of TextureOffload
		NvrAssetRequest req = {};
		req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
		req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_HIGH_PRIORITY;
		req.maxDim = maxDim;
		strncpy_s(req.relPath, sizeof(req.relPath), path.c_str(), _TRUNCATE);
		const uint64_t reqId = AssetBank::SubmitRequest(req);
		if (reqId) {
			Textures[id].requested = true;
			Textures[id].reqId     = reqId;
			Textures[id].submitMs  = GetTickCount64();
			PendingTexIds.push_back(id);
		} else {
			RetryTexIds.push_back(id);
		}
		return id;
	}

	inline void DrainPendingTextures(bool* outBindlessFull = nullptr) {
		const uint64_t nowMs = GetTickCount64();
		if (AssetExt) {
			for (size_t i = 0; i < RetryTexIds.size(); ) {
				const int32_t id = RetryTexIds[i];
				TexEntry& te = Textures[id];
				NvrAssetRequest req = {};
				req.op     = NVR_ASSET_OP_LOAD_TEXTURE;
				req.flags  = NVR_ASSET_TEX_ALLOW_BSA | NVR_ASSET_TEX_PREFER_LOOSE | NVR_ASSET_TEX_HIGH_PRIORITY;
				req.maxDim = te.maxDim;
				strncpy_s(req.relPath, sizeof(req.relPath), te.path.c_str(), _TRUNCATE);
				const uint64_t reqId = AssetBank::SubmitRequest(req);
				if (!reqId) break; // ring still full; retry remaining next tick
				te.requested = true;
				te.reqId     = reqId;
				te.submitMs  = nowMs;
				PendingTexIds.push_back(id);
				RetryTexIds[i] = RetryTexIds.back();
				RetryTexIds.pop_back();
			}
		}
		for (size_t i = 0; i < PendingTexIds.size(); ) {
			const int32_t id = PendingTexIds[i];
			TexEntry& te = Textures[id];
			AssetBank::CompletionItem item = {};
			if (!AssetBank::TryTakeCompletion(te.reqId, item)) {
				if (te.submitMs && (nowMs - te.submitMs) > kReqTimeoutMs && !AssetBank::HasCompletion(te.reqId)) {
					AssetBank::CancelRequest(te.reqId);
					PendingTexIds[i] = PendingTexIds.back();
					PendingTexIds.pop_back();
					te.reqId     = 0;
					te.requested = false;
					te.submitMs  = 0;
					if (++te.retries <= 2u) {
						RetryTexIds.push_back(id);
					} else {
						te.failed = true;
					}
					continue;
				}
				i++;
				continue;
			}
			PendingTexIds[i] = PendingTexIds.back();
			PendingTexIds.pop_back();
			te.reqId    = 0;
			te.submitMs = 0;

			if (item.comp.status == 0 && item.image) {
				UINT slot = 0;
				const HRESULT hrReg = AssetExt ? AssetExt->RegisterSharedImage(item.image, FALSE, &slot) : E_FAIL;
				if (SUCCEEDED(hrReg) && slot != 0u) {
					te.image     = item.image;
					te.remoteId  = item.comp.resourceId;
					te.vramBytes = item.comp.allocationSize;
					te.slot      = slot;
					te.ready     = true;
					te.retries   = 0;
					LiveTexVramBytes += te.vramBytes;
				} else {
					item.image->Release();
					if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
					if (hrReg == D3DERR_OUTOFVIDEOMEMORY || !AssetExt) {
						if (hrReg == D3DERR_OUTOFVIDEOMEMORY && outBindlessFull) *outBindlessFull = true;
						te.requested = false;
						RetryTexIds.push_back(id);
					} else {
						te.failed = true;
					}
				}
			} else {
				if (item.image) item.image->Release();
				if (item.comp.resourceId) AssetBank::ReleaseRemoteResource(item.comp.resourceId);
				te.failed = true;
			}
		}
	}

	inline bool EnsureOuterBuffersInitialized() {
		if (OuterVertBuf && OuterIdxBuf) return true;
		if (!AssetBank::IsReady()) return false;

		NvrAssetRequest r0 = {};
		r0.op    = NVR_ASSET_OP_INIT_OUTER_BUFFERS;
		r0.extra = 0u;
		AssetBank::CompletionItem c0 = {};
		if (!AssetBank::WaitForRequest(AssetBank::SubmitRequest(r0), c0, 2000) || c0.comp.status != 0 || !c0.buffer) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: init vertex mega-buffer failed (%d: %s)", c0.comp.status, c0.comp.detail);
			return false;
		}

		NvrAssetRequest r1 = {};
		r1.op    = NVR_ASSET_OP_INIT_OUTER_BUFFERS;
		r1.extra = 1u;
		AssetBank::CompletionItem c1 = {};
		if (!AssetBank::WaitForRequest(AssetBank::SubmitRequest(r1), c1, 2000) || c1.comp.status != 0 || !c1.buffer) {
			c0.buffer->Release();
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: init index mega-buffer failed (%d: %s)", c1.comp.status, c1.comp.detail);
			return false;
		}

		OuterVertBuf = c0.buffer;
		OuterIdxBuf  = c1.buffer;
		Logger::Log("UNOFFICIAL OuterRingLod: 64-bit mega-buffers ready (VB=%.0f MB, IB=%.0f MB, 0B 32-bit VA)",
			(double)OuterVertBuf->GetSize() / (1024.0 * 1024.0),
			(double)OuterIdxBuf->GetSize() / (1024.0 * 1024.0));
		return true;
	}

	inline bool StartWorldScan(TESWorldSpace* world) {
		if (!world || !DataHandler || !AssetBank::GetBulkPtr()) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (missing world/DataHandler/BulkPtr)");
			return false;
		}
		ModInfo* const* table = nullptr;
		const UInt32 count = DataHandler->modList.SafeLoadedMods(table);
		if (!table || !count) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (empty mod list)");
			return false;
		}

		std::string pluginList;
		std::string worldFile;
		char modName[0x105] = {};
		for (UInt32 i = 0; i < count; i++) {
			if (ModList::SafeCopyName(table[i], modName, sizeof(modName))) {
				pluginList += modName;
				pluginList += '\n';
			}
		}
		const UInt32 wModIdx = world->refID >> 24;
		if (wModIdx >= count || !ModList::SafeCopyName(table[wModIdx], modName, sizeof(modName))) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (bad world modIdx=%u count=%u ref=%08X)",
				wModIdx, count, world->refID);
			return false;
		}
		worldFile = modName;

		if (pluginList.size() > AssetBank::GetBulkBytes()) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (pluginList %u > bulk %u)",
				(unsigned)pluginList.size(), (unsigned)AssetBank::GetBulkBytes());
			return false;
		}
		memcpy(AssetBank::GetBulkPtr(), pluginList.data(), pluginList.size());

		NvrAssetRequest req = {};
		req.op    = NVR_ASSET_OP_SCAN_WORLD;
		req.size  = pluginList.size();
		req.extra = world->refID & 0x00FFFFFFu;
		strncpy_s(req.relPath, sizeof(req.relPath), worldFile.c_str(), _TRUNCATE);
		ScanReqId = AssetBank::SubmitRequestBlocking(req, 2000);
		if (!ScanReqId) {
			Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: StartWorldScan failed (AssetBank reqRing busy/unavailable for %s %06X)",
				worldFile.c_str(), req.extra);
			return false;
		}
		ScanSubmitMs = GetTickCount64();
		return true;
	}

} // namespace detail

	inline void SetMaterialResolver(MaterialResolveFn fn) { detail::MatResolver = fn; }

	inline void Shutdown() {
		detail::ClearWorldResources(false);
		detail::AssetExt = nullptr;
	}

	inline void OnDisabled() {
		detail::SmoothObjRadius = 0.0f;
		detail::SmoothTerRadius = 0.0f;
	}

	inline void OnReenabled() {
		detail::ScanFailed       = false;
		detail::ScanFailCount    = 0;
		detail::ScanRetryAfterMs = 0;
		detail::LoggedObjRingMax = 0;
		detail::LoggedTerRingMax = 0;
	}

	inline void OnWorldSpaceChanging(TESWorldSpace* nextWorld) {
		if (nextWorld && detail::CurrentWorld && nextWorld != detail::CurrentWorld) {
			detail::ClearWorldResources(true);
			detail::CurrentWorld = nextWorld;
		}
	}

	// Keep in-flight completions drained while paused/disabled or indoors so AssetBank never reaps them after 60s.
	inline void PollIdle() {
		if (!AssetBank::IsReady()) return;
		const uint64_t nowMs = GetTickCount64();
		if (!detail::WorldScanned && detail::ScanReqId) {
			AssetBank::CompletionItem sc = {};
			if (AssetBank::TryTakeCompletion(detail::ScanReqId, sc)) {
				detail::ScanReqId = 0;
				detail::ScanSubmitMs = 0;
				if (sc.comp.status == 0) {
					detail::WorldScanned     = true;
					detail::ScanFailed       = false;
					detail::ScanFailCount    = 0;
					Logger::Log("UNOFFICIAL OuterRingLod: catalog scanned (%s)", sc.comp.detail);
				} else {
					detail::ScanFailed       = true;
					detail::ScanFailCount++;
					detail::ScanRetryAfterMs = nowMs + 2000ull;
				}
			} else if (detail::ScanSubmitMs && (nowMs - detail::ScanSubmitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(detail::ScanReqId)) {
				AssetBank::CancelRequest(detail::ScanReqId);
				detail::ScanReqId        = 0;
				detail::ScanSubmitMs     = 0;
				detail::ScanFailed       = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = nowMs + 2000ull;
			}
		}
		for (uint32_t slot = 0; slot < detail::kMaxInFlightCells; slot++) {
			detail::InFlightCell& slotSt = detail::InFlightCells[slot];
			if (!slotSt.reqId) continue;
			AssetBank::CompletionItem cc = {};
			const bool got = AssetBank::TryTakeCompletion(slotSt.reqId, cc);
			const bool timedOut = !got && slotSt.submitMs && (nowMs - slotSt.submitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(slotSt.reqId);
			if (!got && !timedOut) continue;
			if (got) AssetBank::ReleaseCompletionItem(cc);
			else AssetBank::CancelRequest(slotSt.reqId);
			if (slotSt.mode == 1 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
				detail::FreeTerrainSlots.push_back(slotSt.vbSlot);
			else if (slotSt.mode == 2 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
				detail::FreeGrassSlots.push_back(slotSt.vbSlot);
			slotSt = {};
		}
		if (!detail::PendingTexIds.empty()) {
			detail::DrainPendingTextures();
		}
	}

	// Called right after GpuDrivenWorld::ResetPools() clears DXVK's bindless texture table
	// (e.g. entering/leaving an interior cell) so existing 64-bit shared images get fresh slots.
	inline void OnBindlessReset() {
		if (!detail::AssetExt) return;
		for (size_t id = 0; id < detail::Textures.size(); id++) {
			detail::TexEntry& te = detail::Textures[id];
			if (te.ready && te.image) {
				UINT newSlot = 0;
				const HRESULT hr = detail::AssetExt->RegisterSharedImage(te.image, FALSE, &newSlot);
				if (SUCCEEDED(hr) && newSlot != 0u) {
					te.slot = newSlot;
				} else {
					te.slot      = 0u;
					te.ready     = false;
					te.requested = false;
					te.reqId     = 0;
					te.submitMs  = 0;
					te.image->Release();
					te.image = nullptr;
					if (te.remoteId) {
						AssetBank::ReleaseRemoteResource(te.remoteId);
						te.remoteId = 0;
					}
					detail::LiveTexVramBytes = (detail::LiveTexVramBytes >= te.vramBytes) ? (detail::LiveTexVramBytes - te.vramBytes) : 0ull;
					te.vramBytes = 0;
					if (hr == D3DERR_OUTOFVIDEOMEMORY) {
						detail::RetryTexIds.push_back((int32_t)id);
					} else {
						te.failed = true;
					}
				}
			} else {
				te.slot = 0u;
			}
		}
	}

	inline ID3D9NvrExtBuffer* GetVertexBuffer() { return detail::OuterVertBuf; }
	inline ID3D9NvrExtBuffer* GetIndexBuffer()  { return detail::OuterIdxBuf; }

	inline bool IsRefCoveredByOuter(uint32_t refFid) {
		return refFid != 0u && detail::OuterCoveredRefs.find(refFid) != detail::OuterCoveredRefs.end();
	}

	inline void NotifyNearRefDrawn(uint32_t refFid) {
		if (refFid != 0u) detail::NearRefsSeen.insert(refFid);
	}

	inline bool HasRenderableData() {
		return (detail::ReadOuterGridSetting() >= 7 || detail::ReadOuterTerrainGridSetting() >= 9 ||
		        detail::ReadOuterTreeGridSetting() >= 7 || detail::ReadOuterGrassGridSetting() >= 5)
			&& detail::OuterVertBuf && detail::OuterIdxBuf
			&& detail::WorldScanned && (!detail::Cells.empty() || !detail::TerrainCells.empty() || !detail::GrassCells.empty());
	}

	inline void Tick(IDirect3DDevice9* dev, ID3D9NvrExtAsset* asset, bool* outBindlessFull = nullptr) {
		(void)dev;
		if (asset) detail::AssetExt = asset;
		const int objGridTarget   = detail::ReadOuterGridSetting();
		const int terGridTarget   = detail::ReadOuterTerrainGridSetting();
		const int treeGridTarget  = detail::ReadOuterTreeGridSetting();
		const int grassGridTarget = detail::ReadOuterGrassGridSetting();
		if ((objGridTarget < 7 && terGridTarget < 9 && treeGridTarget < 7 && grassGridTarget < 5) || !AssetBank::IsReady() || !asset) {
			detail::SmoothObjRadius = 0.0f;
			detail::SmoothTerRadius = 0.0f;
			return;
		}
		if (!detail::ShutdownRegistered) {
			detail::ShutdownRegistered = true;
			AssetBank::RegisterShutdownCallback(Shutdown);
		}

		TESWorldSpace* world = Player ? Player->GetWorldSpace() : nullptr;
		if (!world || !Tes || !Tes->gridCellArray || Tes->gridCellArray->size < 3u) {
			detail::SmoothObjRadius = 0.0f;
			detail::SmoothTerRadius = 0.0f;
			detail::ActiveOuterKeys.clear();
			detail::ActiveTerrainKeys.clear();
			detail::ActiveGrassKeys.clear();
			return;
		}

		if (world != detail::CurrentWorld) {
			detail::ClearWorldResources(true);
			detail::CurrentWorld = world;
		}
		if (!detail::WorldScanned && !detail::ScanReqId) {
			const uint64_t nowMs = GetTickCount64();
			if (detail::ScanFailed && (nowMs < detail::ScanRetryAfterMs || detail::ScanFailCount >= 5u))
				return;
			if (!detail::EnsureOuterBuffersInitialized() || !detail::StartWorldScan(world)) {
				detail::ScanFailed = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = nowMs + 2000ull;
				Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan attempt %u failed; %s",
					detail::ScanFailCount,
					detail::ScanFailCount < 5u ? "will retry in 2s" : "giving up until world change or re-enable");
				return;
			}
			detail::ScanFailed = false;
		}

		if (!detail::WorldScanned && detail::ScanReqId) {
			AssetBank::CompletionItem sc = {};
			if (AssetBank::TryTakeCompletion(detail::ScanReqId, sc)) {
				detail::ScanReqId    = 0;
				detail::ScanSubmitMs = 0;
				if (sc.comp.status == 0) {
					detail::WorldScanned  = true;
					detail::ScanFailed    = false;
					detail::ScanFailCount = 0;
					Logger::Log("UNOFFICIAL OuterRingLod: catalog scanned (%s)", sc.comp.detail);
				} else {
					detail::ScanFailed       = true;
					detail::ScanFailCount++;
					detail::ScanRetryAfterMs = GetTickCount64() + 2000ull;
					Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan failed (%d: %s, attempt %u)",
						sc.comp.status, sc.comp.detail, detail::ScanFailCount);
				}
			} else if (detail::ScanSubmitMs && (GetTickCount64() - detail::ScanSubmitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(detail::ScanReqId)) {
				AssetBank::CancelRequest(detail::ScanReqId);
				detail::ScanReqId        = 0;
				detail::ScanSubmitMs     = 0;
				detail::ScanFailed       = true;
				detail::ScanFailCount++;
				detail::ScanRetryAfterMs = GetTickCount64() + 2000ull;
				Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: world scan timed out after 30s (attempt %u)", detail::ScanFailCount);
			}
			return;
		}
		if (!detail::WorldScanned) return;

		detail::TickCounter++;
		{
			auto drainRetired = [](std::vector<detail::RetiredSlot>& retired, std::vector<uint32_t>& freeList) {
				for (size_t i = 0; i < retired.size(); ) {
					if ((uint32_t)(detail::TickCounter - retired[i].retireTick) >= 4u) {
						freeList.push_back(retired[i].slot);
						retired[i] = retired.back();
						retired.pop_back();
					} else {
						i++;
					}
				}
			};
			drainRetired(detail::RetiredTerrainSlots, detail::FreeTerrainSlots);
			drainRetired(detail::RetiredGrassSlots,   detail::FreeGrassSlots);
		}

		detail::DrainPendingTextures(outBindlessFull);

		// Poll all 8 concurrent in-flight cell load slots
		for (uint32_t slot = 0; slot < detail::kMaxInFlightCells; slot++) {
			detail::InFlightCell& slotSt = detail::InFlightCells[slot];
			if (!slotSt.reqId) continue;
			AssetBank::CompletionItem cc = {};
			if (!AssetBank::TryTakeCompletion(slotSt.reqId, cc)) {
				const uint64_t nowMs = GetTickCount64();
				if (slotSt.submitMs && (nowMs - slotSt.submitMs) > detail::kReqTimeoutMs && !AssetBank::HasCompletion(slotSt.reqId)) {
					static uint32_t sTimeoutLogs = 0;
					if (sTimeoutLogs < 8u) {
						sTimeoutLogs++;
						Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: cell (%d,%d) mode=%d timed out after 30s; retrying",
							slotSt.cx, slotSt.cy, slotSt.mode);
					}
					AssetBank::CancelRequest(slotSt.reqId);
					if (slotSt.mode == 1 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::FreeTerrainSlots.push_back(slotSt.vbSlot);
					else if (slotSt.mode == 2 && slotSt.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::FreeGrassSlots.push_back(slotSt.vbSlot);
					slotSt = {};
				}
				continue;
			}

			const int32_t  cx     = slotSt.cx;
			const int32_t  cy     = slotSt.cy;
			const int      mode   = slotSt.mode;
			const uint32_t vbSlot = slotSt.vbSlot;
			const uint32_t minRad = slotSt.minRadius;
			slotSt = {};

			detail::LoadedCell lc;
			lc.cellX = cx;
			lc.cellY = cy;
			lc.loadedMinRadius = minRad;
			const uint32_t texMaxDim = (mode == 1) ? detail::ReadOuterTerrainTexMaxSetting() : detail::ReadOuterTexMaxSetting();
			const size_t slotOff = (size_t)slot * detail::kBulkSlotBytes;
			if (cc.comp.status == 0 && cc.comp.bufferSize >= sizeof(NvrOuterCellHeader) && AssetBank::GetBulkPtr() &&
			    slotOff + cc.comp.bufferSize <= AssetBank::GetBulkBytes()) {
				const uint8_t* bulk = AssetBank::GetBulkPtr() + slotOff;
				NvrOuterCellHeader hdr = {};
				memcpy(&hdr, bulk, sizeof(hdr));
				if (hdr.totalBytes <= cc.comp.bufferSize && hdr.texTableOffset >= sizeof(hdr)) {
					std::vector<int32_t> localTexMap(hdr.texCount, -1);
					const char* tp = (const char*)(bulk + hdr.texTableOffset);
					const char* tend = (const char*)(bulk + hdr.totalBytes);
					for (uint32_t t = 0; t < hdr.texCount && tp < tend; t++) {
						const size_t rem = (size_t)(tend - tp);
						const size_t slen = strnlen(tp, rem);
						if (slen > 0 && slen < rem) {
							localTexMap[t] = detail::InternTexPath(std::string(tp, slen), texMaxDim);
						}
						tp += slen + 1u;
					}

					lc.insts.reserve(hdr.instCount);
					const NvrOuterSubmeshInst* src = reinterpret_cast<const NvrOuterSubmeshInst*>(bulk + sizeof(NvrOuterCellHeader));
					for (uint32_t i = 0; i < hdr.instCount; i++) {
						const NvrOuterSubmeshInst& s = src[i];
						detail::CellInst ci = {};
						ci.firstIndex   = s.firstIndex;
						ci.indexCount   = s.indexCount;
						ci.vertexOffset = s.vertexOffset;
						ci.flags        = s.flags;
						memcpy(ci.pos, s.pos, 12);
						memcpy(ci.rot, s.rot, 12);
						ci.scale        = s.scale;
						ci.alphaRef     = s.alphaRef;
						memcpy(ci.bmin, s.bmin, 12);
						memcpy(ci.bmax, s.bmax, 12);
						memcpy(ci.emit, s.emit, 12);
						ci.specPower    = s.specPower;
						ci.envMapScale  = s.envMapScale;
						auto toTexId = [&](uint32_t idx) -> int16_t {
							if (idx < localTexMap.size()) {
								const int32_t tid = localTexMap[idx];
								if (tid >= 0 && tid <= 32767) return (int16_t)tid;
							}
							return -1;
						};
						ci.diffTexId    = toTexId(s.diffTexIdx);
						ci.normTexId    = toTexId(s.normTexIdx);
						ci.glowTexId    = toTexId(s.glowTexIdx);
						for (int e = 0; e < 5; e++)
							ci.extraTexId[e] = toTexId(s.extraTexIdx[e]);
						ci.refFid       = s.refFid;
						ci.xespParentFid= s.xespParentFid;
						ci.xespFlags    = s.xespFlags;
						lc.insts.push_back(ci);
					}
				}
			} else if (cc.comp.status != 0) {
				lc.loadFailed = true;
				static uint32_t sFailLogs = 0;
				if (sFailLogs < 8u) {
					sFailLogs++;
					Logger::Log("[WARNING] UNOFFICIAL OuterRingLod: cell (%d,%d) mode=%d failed (%d: %s)",
						cx, cy, mode, cc.comp.status, cc.comp.detail);
				}
			}

			const int64_t key = detail::CellKey(cx, cy);
			if (mode != 2 && !lc.loadFailed && !lc.insts.empty())
				detail::OuterCellGeneration++;
			if (mode == 1) {
				if (lc.insts.empty() || lc.loadFailed) {
					if (vbSlot != NVR_OUTER_SLOT_NONE) detail::FreeTerrainSlots.push_back(vbSlot);
					lc.vbSlot = NVR_OUTER_SLOT_NONE;
				} else {
					lc.vbSlot = vbSlot;
				}
				auto prevIt = detail::TerrainCells.find(key);
				if (prevIt != detail::TerrainCells.end() && prevIt->second.vbSlot != NVR_OUTER_SLOT_NONE) {
					detail::RetiredTerrainSlots.push_back({ prevIt->second.vbSlot, detail::TickCounter });
				}
				detail::TerrainCells[key] = std::move(lc);
			} else if (mode == 2) {
				if (lc.insts.empty() || lc.loadFailed) {
					if (vbSlot != NVR_OUTER_SLOT_NONE) detail::FreeGrassSlots.push_back(vbSlot);
					lc.vbSlot = NVR_OUTER_SLOT_NONE;
				} else {
					lc.vbSlot = vbSlot;
				}
				auto prevIt = detail::GrassCells.find(key);
				if (prevIt != detail::GrassCells.end() && prevIt->second.vbSlot != NVR_OUTER_SLOT_NONE) {
					detail::RetiredGrassSlots.push_back({ prevIt->second.vbSlot, detail::TickCounter });
				}
				detail::GrassCells[key] = std::move(lc);
			} else {
				if (lc.loadFailed && detail::Cells.find(key) != detail::Cells.end())
					continue;
				detail::Cells[key] = std::move(lc);
				detail::OuterCoveredDirty = true;
			}
		}

		const GridCellArray* grid = Tes->gridCellArray;
		const int32_t gx = grid->worldX;
		const int32_t gy = grid->worldY;
		const int32_t prevGx = detail::LastGridX;
		const int32_t prevGy = detail::LastGridY;
		const bool gridMoved = detail::HasPrevGrid && (gx != prevGx || gy != prevGy);
		const int32_t cellJump = gridMoved ? (std::max)(std::abs(gx - prevGx), std::abs(gy - prevGy)) : 0;
		detail::HasPrevGrid = true;
		if (gridMoved || !detail::OuterCoveredDirty) detail::OuterCoveredDirty = gridMoved ? true : detail::OuterCoveredDirty;
		const int32_t rIn       = (int32_t)(grid->size / 2u);
		const int32_t rOutObj   = (objGridTarget >= 7)   ? (int32_t)(objGridTarget / 2)   : rIn;
		const int32_t rOutTree  = (treeGridTarget >= 7)  ? (int32_t)(treeGridTarget / 2)  : rIn;
		const int32_t rOutTer   = (terGridTarget >= 9)   ? (int32_t)(terGridTarget / 2)   : rIn;
		const int32_t rOutGrass = (grassGridTarget >= 5) ? (int32_t)(grassGridTarget / 2) : 0;
		const int32_t rOutCell  = (std::max)(rOutObj, (std::max)(rOutTree, rOutGrass));
		detail::LastGridX = gx; detail::LastGridY = gy; detail::LastRIn = rIn;
		detail::LastROutObj = rOutObj; detail::LastROutTree = rOutTree; detail::LastROutGrass = rOutGrass;
		detail::LastROut = (std::max)(rOutCell, (std::max)(rOutTer, rOutGrass));

		if (gridMoved && !detail::HandedOffRefs.empty()) {
			for (auto it = detail::HandedOffRefs.begin(); it != detail::HandedOffRefs.end(); ) {
				const int32_t cx = (int32_t)(it->second >> 32);
				const int32_t cy = (int32_t)(uint32_t)it->second;
				if (std::abs(cx - gx) > rIn || std::abs(cy - gy) > rIn)
					it = detail::HandedOffRefs.erase(it);
				else
					++it;
			}
		}

		// Evict distant cells & retire their GPU slots / textures BEFORE scanning & submitting new candidates
		{
			bool evictedAny = false;
			const int32_t evictObj = (std::max)(rOutCell, 9);
			for (auto it = detail::Cells.begin(); it != detail::Cells.end(); ) {
				if (std::abs(it->second.cellX - gx) > evictObj || std::abs(it->second.cellY - gy) > evictObj) {
					it = detail::Cells.erase(it);
					evictedAny = true;
					detail::OuterCoveredDirty = true;
				} else
					++it;
			}
			const int32_t evictTer = (std::max)(rOutTer, 11);
			for (auto it = detail::TerrainCells.begin(); it != detail::TerrainCells.end(); ) {
				if (std::abs(it->second.cellX - gx) > evictTer || std::abs(it->second.cellY - gy) > evictTer) {
					if (it->second.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::RetiredTerrainSlots.push_back({ it->second.vbSlot, detail::TickCounter });
					it = detail::TerrainCells.erase(it);
					evictedAny = true;
				} else
					++it;
			}
			const int32_t evictGrass = (grassGridTarget >= 5 && rOutGrass >= rIn) ? rOutGrass : -1;
			for (auto it = detail::GrassCells.begin(); it != detail::GrassCells.end(); ) {
				if (evictGrass < 0 || std::abs(it->second.cellX - gx) > evictGrass || std::abs(it->second.cellY - gy) > evictGrass) {
					if (it->second.vbSlot != NVR_OUTER_SLOT_NONE)
						detail::RetiredGrassSlots.push_back({ it->second.vbSlot, detail::TickCounter });
					it = detail::GrassCells.erase(it);
					evictedAny = true;
				} else
					++it;
			}
			if (evictedAny && !detail::Textures.empty()) {
				std::vector<uint8_t> used(detail::Textures.size(), 0u);
				auto markMap = [&](const std::unordered_map<int64_t, detail::LoadedCell>& m) {
					for (const auto& kv : m) {
						for (const detail::CellInst& ci : kv.second.insts) {
							auto mark = [&](int32_t tid) { if (tid >= 0 && (size_t)tid < used.size()) used[tid] = 1u; };
							mark(ci.diffTexId); mark(ci.normTexId); mark(ci.glowTexId);
							for (int e = 0; e < 5; e++) mark(ci.extraTexId[e]);
						}
					}
				};
				markMap(detail::TerrainCells);
				markMap(detail::Cells);
				markMap(detail::GrassCells);

				for (size_t i = 0; i < detail::PendingTexIds.size(); ) {
					const int32_t pid = detail::PendingTexIds[i];
					if (pid >= 0 && (size_t)pid < used.size() && !used[pid]) {
						detail::TexEntry& te = detail::Textures[pid];
						if (te.reqId) AssetBank::CancelRequest(te.reqId);
						if (!te.path.empty()) detail::TexPathToId.erase(te.path);
						te = detail::TexEntry{};
						detail::FreeTexIds.push_back(pid);
						detail::PendingTexIds[i] = detail::PendingTexIds.back();
						detail::PendingTexIds.pop_back();
					} else {
						i++;
					}
				}
				for (size_t i = 0; i < detail::RetryTexIds.size(); ) {
					const int32_t rid = detail::RetryTexIds[i];
					if (rid >= 0 && (size_t)rid < used.size() && !used[rid]) {
						detail::TexEntry& te = detail::Textures[rid];
						if (!te.path.empty()) detail::TexPathToId.erase(te.path);
						te = detail::TexEntry{};
						detail::FreeTexIds.push_back(rid);
						detail::RetryTexIds[i] = detail::RetryTexIds.back();
						detail::RetryTexIds.pop_back();
					} else {
						i++;
					}
				}
				for (size_t ti = 0; ti < detail::Textures.size(); ti++) {
					if (used[ti]) continue;
					detail::TexEntry& te = detail::Textures[ti];
					if (!te.ready && !te.image && !te.remoteId && te.path.empty()) continue;
					if (te.slot != 0u && detail::AssetExt) detail::AssetExt->UnregisterBindlessSlot(te.slot);
					if (te.image) te.image->Release();
					if (te.remoteId) AssetBank::ReleaseRemoteResource(te.remoteId);
					detail::LiveTexVramBytes = (detail::LiveTexVramBytes >= te.vramBytes) ? (detail::LiveTexVramBytes - te.vramBytes) : 0ull;
					if (!te.path.empty()) detail::TexPathToId.erase(te.path);
					te = detail::TexEntry{};
					detail::FreeTexIds.push_back((int32_t)ti);
				}
				detail::MatCache.clear();
			}
		}

		if (detail::OuterCoveredDirty) {
			detail::OuterCoveredDirty = false;
			detail::OuterCoveredRefs.clear();
			for (int32_t dy = -(rIn + 1); dy <= (rIn + 1); dy++) {
				for (int32_t dx = -(rIn + 1); dx <= (rIn + 1); dx++) {
					auto cit = detail::Cells.find(detail::CellKey(gx + dx, gy + dy));
					if (cit == detail::Cells.end()) continue;
					for (const detail::CellInst& ci : cit->second.insts) {
						if (ci.refFid != 0u) detail::OuterCoveredRefs.insert(ci.refFid);
					}
				}
			}
		}

		constexpr uint64_t kHoldMs    = 250ull;
		constexpr uint64_t kFadeMs    = 600ull;
		constexpr uint64_t kHandoffMs = kHoldMs + kFadeMs;
		const uint64_t nowMs = GetTickCount64();
		const float dt = detail::LastTickMs ? std::clamp((float)(nowMs - detail::LastTickMs) * 0.001f, 0.0f, 0.1f) : 0.016f;
		detail::LastTickMs = nowMs;

		std::unordered_map<int64_t, uint64_t> nextInnerReady;
		std::unordered_map<int64_t, uint64_t> nextInnerLandReady;
		if (grid->gridCells && grid->size > 0 && grid->size <= 15u) {
			const uint32_t total = grid->size * grid->size;
			for (uint32_t i = 0; i < total; i++) {
				TESObjectCELL* cell = grid->gridCells[i];
				if (!cell || !cell->coords || cell->GetNode() == nullptr) continue;
				const int64_t k = detail::CellKey(cell->coords->x, cell->coords->y);
				auto prev = detail::InnerReadyMs.find(k);
				nextInnerReady.emplace(k, (prev != detail::InnerReadyMs.end()) ? prev->second : nowMs);
				if (cell->GetChildNode(TESObjectCELL::kCellNode_Land) != nullptr) {
					auto prevL = detail::InnerLandReadyMs.find(k);
					nextInnerLandReady.emplace(k, (prevL != detail::InnerLandReadyMs.end()) ? prevL->second : nowMs);
				}
			}
		}
		detail::InnerReadyMs.swap(nextInnerReady);
		detail::InnerLandReadyMs.swap(nextInnerLandReady);
		auto isInnerHandedOff = [&](int64_t k) -> bool {
			auto it = detail::InnerReadyMs.find(k);
			return it != detail::InnerReadyMs.end() && (nowMs - it->second) >= kHandoffMs;
		};
		auto isInnerLandHandedOff = [&](int64_t k) -> bool {
			auto it = detail::InnerLandReadyMs.find(k);
			return it != detail::InnerLandReadyMs.end() && (nowMs - it->second) >= kHandoffMs;
		};

		// Horizontal camera forward vector for prioritizing cells in front of the player
		float fwdX = 0.0f, fwdY = 0.0f;
		bool hasFwd = false;
		if (TheRenderManager) {
			const float fx = TheRenderManager->CameraForward.x;
			const float fy = TheRenderManager->CameraForward.y;
			const float fl = sqrtf(fx * fx + fy * fy);
			if (fl > 1.0e-4f) { fwdX = fx / fl; fwdY = fy / fl; hasFwd = true; }
		}
		auto isFwdCell = [&](int32_t dx, int32_t dy) -> bool {
			if (!hasFwd) return true;
			const float len = sqrtf((float)(dx * dx + dy * dy));
			return len < 1.0e-3f || (((float)dx * fwdX + (float)dy * fwdY) / len) >= -0.35f;
		};
		auto cellLoadPriority = [&](int32_t dx, int32_t dy) -> int32_t {
			const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
			const int32_t d2 = dx * dx + dy * dy;
			// Complete the first outer ring (ring 3) first so the Object/Terrain LOD
			// cutout boxes activate immediately instead of waiting for distant forward rings.
			if (cheb <= rIn + 1) return d2;
			const float dot = (float)dx * fwdX + (float)dy * fwdY;
			return (dot < -0.5f) ? (d2 * 4) : d2;
		};
		auto isCellInFlight = [&](int mode, int32_t cx, int32_t cy) -> bool {
			for (uint32_t s = 0; s < detail::kMaxInFlightCells; s++) {
				const detail::InFlightCell& st = detail::InFlightCells[s];
				if (st.reqId && st.mode == mode && st.cx == cx && st.cy == cy) return true;
			}
			return false;
		};

		struct CandCell { int mode; int32_t cx, cy, cheb, score; uint32_t minRadius; };
		std::vector<CandCell> cands;
		const int32_t ring3MaxD2 = (rIn + 1) * (rIn + 1) * 2;
		bool anyRing3TerOrObjMissing = false;
		const uint32_t vramMB = AssetBank::GetDeviceLocalVramMB();
		const bool is8GbGpu = (vramMB > 0u && vramMB <= 8704u);
		const int32_t kFullDetailObjRing = is8GbGpu ? 8 : 12; // 17x17 full detail on <=8.5GB GPUs (25x25 on >8.5GB); outer rings to 33x33 use 96u landmark tier
		const uint64_t outerTexBudgetBytes = is8GbGpu ? (512ull << 20) : ((vramMB <= 12800u) ? (1536ull << 20) : (3072ull << 20));

		// 1. Scan outer terrain ring
		detail::ActiveTerrainKeys.clear();
		int32_t maxTerRing = rIn;
		std::vector<int32_t> tCounts(rOutTer + 1, 0), tReady(rOutTer + 1, 0);
		std::vector<int32_t> tFwdCounts(rOutTer + 1, 0), tFwdReady(rOutTer + 1, 0);
		if (rOutTer > rIn) {
			for (int32_t dy = -rOutTer; dy <= rOutTer; dy++) {
				for (int32_t dx = -rOutTer; dx <= rOutTer; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					if (cheb <= rIn) {
						if (!isInnerLandHandedOff(k) && detail::TerrainCells.find(k) != detail::TerrainCells.end())
							detail::ActiveTerrainKeys.emplace_back(k, dx * dx + dy * dy);
						continue;
					}
					tCounts[cheb]++;
					const bool fwd = isFwdCell(dx, dy);
					if (fwd) tFwdCounts[cheb]++;
					auto it = detail::TerrainCells.find(k);
					if (it != detail::TerrainCells.end()) {
						if (detail::IsCellBaseReady(it->second, true)) {
							tReady[cheb]++;
							if (fwd) tFwdReady[cheb]++;
						}
						detail::ActiveTerrainKeys.emplace_back(k, dx * dx + dy * dy);
					} else if (!isCellInFlight(1, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						if (cheb <= rIn + 1 || prio <= ring3MaxD2) anyRing3TerOrObjMissing = true;
						cands.push_back({ 1, cx, cy, cheb, prio * 4 + 0, 0u });
					}
				}
			}
			std::sort(detail::ActiveTerrainKeys.begin(), detail::ActiveTerrainKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });

			for (int32_t r = rIn + 1; r <= rOutTer; r++) {
				if (tCounts[r] > 0 && (tReady[r] == tCounts[r] || (tFwdCounts[r] > 0 && tFwdReady[r] == tFwdCounts[r] && tReady[r] * 4 >= tCounts[r] * 3)))
					maxTerRing = r;
				else
					break;
			}
				detail::LoggedTerRingMax = (std::min)(detail::LoggedTerRingMax, maxTerRing);
			if (maxTerRing > detail::LoggedTerRingMax) {
				detail::LoggedTerRingMax = maxTerRing;
				Logger::Log("UNOFFICIAL OuterRingLod: Terrain LOD cutout active (ring radius %d->%d, grid=%dx%d, terrainCells=%u, textures=%u)",
					rIn, maxTerRing, terGridTarget, terGridTarget, (unsigned)detail::TerrainCells.size(), (unsigned)detail::Textures.size());
			}
		}
		detail::ActiveMaxTerRing = maxTerRing;

		// 2. Scan outer static object + tree/bush ring
		detail::ActiveOuterKeys.clear();
		int32_t maxObjRing = rIn;
		std::vector<int32_t> oCounts(rOutCell + 1, 0), oReady(rOutCell + 1, 0);
		std::vector<int32_t> oFwdCounts(rOutCell + 1, 0), oFwdReady(rOutCell + 1, 0);
		if (rOutCell > rIn) {
			for (int32_t dy = -rOutCell; dy <= rOutCell; dy++) {
				for (int32_t dx = -rOutCell; dx <= rOutCell; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					if (cheb <= rIn) {
						auto itIn = detail::Cells.find(k);
						if (itIn != detail::Cells.end()) {
							const bool fallbackDone = isInnerHandedOff(k);
							bool anyPending = false;
							for (const detail::CellInst& ci : itIn->second.insts) {
								if (ci.refFid == 0u) {
									if (!fallbackDone) { anyPending = true; break; }
								} else if (detail::HandedOffRefs.find(ci.refFid) == detail::HandedOffRefs.end()) {
									anyPending = true;
									break;
								}
							}
							if (anyPending)
								detail::ActiveOuterKeys.emplace_back(k, dx * dx + dy * dy);
						}
						continue;
					}
					oCounts[cheb]++;
					const bool fwd = isFwdCell(dx, dy);
					if (fwd) oFwdCounts[cheb]++;
					const uint32_t wantMinRad = (cheb <= kFullDetailObjRing) ? 0u : 96u;
					auto it = detail::Cells.find(k);
					if (it != detail::Cells.end()) {
						if (detail::IsCellBaseReady(it->second, false)) {
							oReady[cheb]++;
							if (fwd) oFwdReady[cheb]++;
						}
						detail::ActiveOuterKeys.emplace_back(k, dx * dx + dy * dy);
						if (it->second.loadedMinRadius > wantMinRad && !isCellInFlight(0, cx, cy)) {
							const int32_t prio = cellLoadPriority(dx, dy);
							cands.push_back({ 0, cx, cy, cheb, prio * 4 + 1, wantMinRad });
						}
					} else if (!isCellInFlight(0, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						if (cheb <= rIn + 1 || prio <= ring3MaxD2) anyRing3TerOrObjMissing = true;
						cands.push_back({ 0, cx, cy, cheb, prio * 4 + 1, wantMinRad });
					}
				}
			}
			std::sort(detail::ActiveOuterKeys.begin(), detail::ActiveOuterKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });

			for (int32_t r = rIn + 1; r <= rOutObj; r++) {
				if (oCounts[r] > 0 && (oReady[r] == oCounts[r] || (oFwdCounts[r] > 0 && oFwdReady[r] == oFwdCounts[r] && oReady[r] * 10 >= oCounts[r] * 7)))
					maxObjRing = r;
				else
					break;
			}
				detail::LoggedObjRingMax = (std::min)(detail::LoggedObjRingMax, maxObjRing);
			if (maxObjRing > detail::LoggedObjRingMax) {
				detail::LoggedObjRingMax = maxObjRing;
				Logger::Log("UNOFFICIAL OuterRingLod: Object LOD cutout active (ring radius %d->%d, grid=%dx%d, objectCells=%u, textures=%u)",
					rIn, maxObjRing, objGridTarget, objGridTarget, (unsigned)detail::Cells.size(), (unsigned)detail::Textures.size());
			}
		}
		detail::ActiveMaxObjRing = maxObjRing;

		// Smooth camera-centered circular horizon radius update with hysteresis (no collapse on fast flight!)
		auto updateSmoothRadius = [&](float& smoothR, int32_t maxRing, int32_t ring3FwdReady, int32_t ring3FwdTotal) {
			const float targetR = (maxRing > rIn) ? ((float)maxRing * 4096.0f - 256.0f) : 0.0f;
			if (cellJump >= 3) {
				smoothR = targetR;
			} else if (targetR <= 0.0f) {
				if (smoothR > 0.0f && ring3FwdTotal > 0 && ring3FwdReady * 2 >= ring3FwdTotal)
					smoothR = (std::max)((float)rIn * 4096.0f + 1024.0f, smoothR - 6144.0f * dt);
				else
					smoothR = 0.0f;
			} else if (smoothR <= 0.0f) {
				smoothR = (std::min)(targetR, (float)rIn * 4096.0f + 14336.0f * dt);
			} else if (targetR < smoothR) {
				smoothR = (std::max)(targetR, smoothR - 8192.0f * dt);
			} else {
				smoothR = (std::min)(targetR, smoothR + 14336.0f * dt);
			}
		};
		const int32_t ring3Idx = rIn + 1;
		updateSmoothRadius(detail::SmoothTerRadius, maxTerRing, (rOutTer > rIn) ? tFwdReady[ring3Idx] : 0, (rOutTer > rIn) ? tFwdCounts[ring3Idx] : 0);
		updateSmoothRadius(detail::SmoothObjRadius, maxObjRing, (rOutObj > rIn) ? oFwdReady[ring3Idx] : 0, (rOutObj > rIn) ? oFwdCounts[ring3Idx] : 0);

		// 3. Scan outer batched grass ring (starts at cheb >= rIn to bridge the engine grass fade cleanly)
		detail::ActiveGrassKeys.clear();
		if (grassGridTarget >= 5 && rOutGrass >= rIn) {
			const int32_t grassPenalty = anyRing3TerOrObjMissing ? 1000 : 0;
			for (int32_t dy = -rOutGrass; dy <= rOutGrass; dy++) {
				for (int32_t dx = -rOutGrass; dx <= rOutGrass; dx++) {
					const int32_t cheb = (std::max)(std::abs(dx), std::abs(dy));
					if (cheb < rIn) continue;
					const int32_t cx = gx + dx, cy = gy + dy;
					const int64_t k = detail::CellKey(cx, cy);
					auto it = detail::GrassCells.find(k);
					if (it != detail::GrassCells.end()) {
						detail::ActiveGrassKeys.emplace_back(k, dx * dx + dy * dy);
					} else if (!isCellInFlight(2, cx, cy)) {
						const int32_t prio = cellLoadPriority(dx, dy);
						cands.push_back({ 2, cx, cy, cheb, (prio + grassPenalty) * 4 + 2, 0u });
					}
				}
			}
			std::sort(detail::ActiveGrassKeys.begin(), detail::ActiveGrassKeys.end(),
				[](const auto& a, const auto& b) { return a.second < b.second; });
		}

		// Fill free concurrent bulk cell slots with ring-gated texture backpressure so Ring 3/4 finish rapidly
		std::vector<uint32_t> freeSlots;
		for (uint32_t s = 0; s < detail::kMaxInFlightCells; s++) {
			if (!detail::InFlightCells[s].reqId) freeSlots.push_back(s);
		}
		if (!freeSlots.empty() && !cands.empty()) {
			const size_t pendingTex = detail::PendingTexIds.size() + detail::RetryTexIds.size();
			const size_t liveTex = detail::Textures.size() - detail::FreeTexIds.size();
			std::sort(cands.begin(), cands.end(),
				[](const CandCell& a, const CandCell& b) { return a.score < b.score; });
			size_t slotIdx = 0;
			for (size_t i = 0; i < cands.size() && slotIdx < freeSlots.size(); i++) {
				const CandCell& c = cands[i];
				if ((liveTex > (is8GbGpu ? 2400u : 4800u) || detail::LiveTexVramBytes >= outerTexBudgetBytes) && c.cheb > kFullDetailObjRing) {
					if (!detail::LoggedVramBudgetCap && detail::LiveTexVramBytes >= outerTexBudgetBytes) {
						detail::LoggedVramBudgetCap = true;
						Logger::Log("UNOFFICIAL OuterRingLod: outer texture VRAM budget reached (%.1f/%.1f MB, liveTex=%u) - pausing far landmark rings beyond %dx%d",
							(double)detail::LiveTexVramBytes / (1024.0 * 1024.0), (double)outerTexBudgetBytes / (1024.0 * 1024.0),
							(unsigned)liveTex, kFullDetailObjRing * 2 + 1, kFullDetailObjRing * 2 + 1);
					}
					continue;
				}
				if (pendingTex > 256u && c.cheb > rIn + 1) continue;
				if (pendingTex > 96u && c.cheb > rIn + 1) {
					const int32_t maxR = (c.mode == 1) ? maxTerRing : maxObjRing;
					if (c.cheb > maxR + 1) continue;
				}
				uint32_t vbSlot = NVR_OUTER_SLOT_NONE;
				if (c.mode == 1) {
					if (detail::FreeTerrainSlots.empty()) continue;
					vbSlot = detail::FreeTerrainSlots.back();
					detail::FreeTerrainSlots.pop_back();
				} else if (c.mode == 2) {
					if (detail::FreeGrassSlots.empty()) continue;
					vbSlot = detail::FreeGrassSlots.back();
					detail::FreeGrassSlots.pop_back();
				}
				const uint32_t slot = freeSlots[slotIdx];
				NvrAssetRequest req = {};
				req.op         = (c.mode == 1) ? NVR_ASSET_OP_LOAD_OUTER_TERRAIN
				               : ((c.mode == 0) ? NVR_ASSET_OP_LOAD_OUTER_CELL : NVR_ASSET_OP_LOAD_OUTER_GRASS);
				req.flags      = (c.mode == 0) ? 0u : vbSlot;
				req.minMip     = (uint32_t)c.cx;
				req.maxDim     = (uint32_t)c.cy;
				req.resourceId = (uint64_t)slot * (uint64_t)detail::kBulkSlotBytes;
				req.size       = (uint64_t)detail::kBulkSlotBytes;
				req.extra      = (c.mode == 0) ? c.minRadius : 0u;
				const uint64_t id = AssetBank::SubmitRequest(req);
				if (!id) {
					if (c.mode == 1) detail::FreeTerrainSlots.push_back(vbSlot);
					else if (c.mode == 2) detail::FreeGrassSlots.push_back(vbSlot);
					break; // ring full
				}
				detail::InFlightCells[slot] = { id, c.mode, c.cx, c.cy, vbSlot, c.minRadius, GetTickCount64() };
				slotIdx++;
			}
		}
	}

	inline bool IsObjClipActive() {
		return detail::SmoothObjRadius > 0.0f;
	}

	inline bool IsStreamingHot() {
		return !detail::WorldScanned
			|| detail::ActiveMaxObjRing <= detail::LastRIn
			|| detail::ActiveMaxTerRing <= detail::LastRIn
			|| (detail::PendingTexIds.size() + detail::RetryTexIds.size()) > 24u;
	}

	inline bool GetActiveLodClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothObjRadius <= 0.0f) return false;
		outClip[0] = detail::SmoothObjRadius;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline bool GetActiveTreeBillboardClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothObjRadius <= 0.0f || detail::LastROutGrass < detail::LastRIn + 1) return false;
		const float bushRad = ((float)detail::LastROutGrass - 0.15f) * 4096.0f;
		const float r = (std::min)(detail::SmoothObjRadius, bushRad);
		if (r <= (float)detail::LastRIn * 4096.0f) return false;
		outClip[0] = r;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline uint32_t GetShadowGeneration() {
		return detail::OuterCellGeneration;
	}

	inline bool GetActiveTerrainClipParams(float ditherOff, float outClip[4]) {
		if (detail::SmoothTerRadius <= 0.0f) return false;
		outClip[0] = detail::SmoothTerRadius;
		outClip[1] = 1.0f / detail::kOuterFeatherWidth;
		outClip[2] = ditherOff;
		outClip[3] = 1.0f;
		return true;
	}

	inline void GetOuterGrassFade(float nearStart, float nearRange, float outFade[4]) {
		if (detail::LastROutGrass < detail::LastRIn || detail::ReadOuterGrassGridSetting() < 5) {
			outFade[0] = outFade[1] = outFade[2] = outFade[3] = 0.0f;
			return;
		}
		const float nStart = (nearStart > 100.0f) ? nearStart : 7000.0f;
		const float nRange = (nearRange > 100.0f) ? nearRange : 1500.0f;
		const float innerStart = std::clamp(nStart - 512.0f, 1024.0f, 12000.0f);
		const float innerEnd   = (std::max)(innerStart + 512.0f, nStart + nRange * 0.85f);
		const float outerEnd   = ((float)detail::LastROutGrass + 0.15f) * 4096.0f;
		outFade[0] = innerStart;
		outFade[1] = innerEnd;
		outFade[2] = (std::max)(outerEnd - 3072.0f, innerEnd + 512.0f);
		outFade[3] = outerEnd;
	}

	template <typename Vec, typename FlushFn>
	inline void BuildInstancesChunked(const double camOrigin[3], Vec& out, uint32_t chunkCap, uint32_t maxInstances, const float (*frustumPlanes)[4], FlushFn&& onFlush) {
		out.clear();
		if (!HasRenderableData() || !chunkCap || !maxInstances) return;

		constexpr uint64_t kHoldMs = 250ull;
		constexpr uint64_t kFadeMs = 600ull;
		constexpr uint64_t kHandoffMs = kHoldMs + kFadeMs;
		const uint64_t nowMs = GetTickCount64();

		auto boxOutsideCam = [&](int32_t cellX, int32_t cellY) -> bool {
			if (!frustumPlanes) return false;
			const float x0 = (float)((double)cellX * 4096.0 - camOrigin[0]) - 1024.0f;
			const float y0 = (float)((double)cellY * 4096.0 - camOrigin[1]) - 1024.0f;
			const float z0 = (float)(-32768.0 - camOrigin[2]);
			const float x1 = (float)((double)(cellX + 1) * 4096.0 - camOrigin[0]) + 1024.0f;
			const float y1 = (float)((double)(cellY + 1) * 4096.0 - camOrigin[1]) + 1024.0f;
			const float z1 = (float)(98304.0 - camOrigin[2]);
			const float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1), cz = 0.5f * (z0 + z1);
			const float ex = 0.5f * (x1 - x0), ey = 0.5f * (y1 - y0), ez = 0.5f * (z1 - z0);
			for (int p = 0; p < 6; p++) {
				const float* pl = frustumPlanes[p];
				const float d = pl[0] * cx + pl[1] * cy + pl[2] * cz + pl[3];
				const float r = fabsf(pl[0]) * ex + fabsf(pl[1]) * ey + fabsf(pl[2]) * ez;
				if (d + r < -2048.0f) return true;
			}
			return false;
		};

		double fwdX = 0.0, fwdY = 0.0, fwdZ = 0.0;
		bool hasFwd = false;
		if (TheRenderManager) {
			const double fx = TheRenderManager->CameraForward.x;
			const double fy = TheRenderManager->CameraForward.y;
			const double fz = TheRenderManager->CameraForward.z;
			const double fl = sqrt(fx * fx + fy * fy + fz * fz);
			if (fl > 1.0e-4) { fwdX = fx / fl; fwdY = fy / fl; fwdZ = fz / fl; hasFwd = true; }
		}

		uint32_t bushEmitted = 0;
		uint32_t waterEmitted = 0;
		uint32_t grassEmitted = 0;
		uint32_t totalEmitted = 0;
		auto emitCellList = [&](const std::vector<std::pair<int64_t, int32_t>>& keys, const std::unordered_map<int64_t, detail::LoadedCell>& cellMap, bool filterObjTree, bool allowBehindCull, bool outerClipReady, bool isGrassList) {
		for (const auto& kd : keys) {
			if (totalEmitted >= maxInstances) break;
			auto cit = cellMap.find(kd.first);
			if (cit == cellMap.end()) continue;
			if (boxOutsideCam(cit->second.cellX, cit->second.cellY)) continue;
			if (!frustumPlanes && allowBehindCull && hasFwd && fabs(fwdZ) < 0.70) {
				// Fallback behind-cull when frustum planes aren't passed
				const double relX = ((double)cit->second.cellX + 0.5) * 4096.0 - camOrigin[0];
				const double relY = ((double)cit->second.cellY + 0.5) * 4096.0 - camOrigin[1];
				const double hLen = sqrt(fwdX * fwdX + fwdY * fwdY);
				if (hLen > 1.0e-4 && (relX * (fwdX / hLen) + relY * (fwdY / hLen)) < -8192.0) continue;
			}
			const int32_t cellCheb = (std::max)(std::abs(cit->second.cellX - detail::LastGridX), std::abs(cit->second.cellY - detail::LastGridY));
			if (!filterObjTree && !isGrassList && cellCheb > detail::LastRIn && !outerClipReady) continue;

			float cellFade = 1.0f;
			if (!filterObjTree && !isGrassList && cellCheb <= detail::LastRIn) {
				cellFade = -1.0f; // negative sign marks handing-off outer terrain cell for Z-nudge + complementary IGN
				auto rit = detail::InnerLandReadyMs.find(kd.first);
				if (rit != detail::InnerLandReadyMs.end() && nowMs > rit->second + kHoldMs) {
					const uint64_t el = nowMs - (rit->second + kHoldMs);
					if (el >= kFadeMs) continue;
					cellFade = -std::clamp(1.0f - (float)el / (float)kFadeMs, 0.02f, 0.995f);
				}
			}

			for (const detail::CellInst& src : cit->second.insts) {
				if (totalEmitted >= maxInstances) break;
				const bool isTree = (src.xespFlags & 0x80u) != 0u;
				const bool isBush = (src.xespFlags & 0x40u) != 0u;
				const bool isSpt  = (src.xespFlags & 0x20u) != 0u;
				if (filterObjTree) {
					if (isBush) {
						if (detail::LastROutGrass < detail::LastRIn || detail::ReadOuterGrassGridSetting() < 5 || cellCheb > detail::LastROutGrass) continue;
					} else {
						if (cellCheb > detail::LastRIn && !outerClipReady) continue;
						if (isTree ? (cellCheb > detail::LastROutTree) : (cellCheb > detail::LastROutObj)) continue;
					}
				}

				float instFade = cellFade;
				TESForm* ref = src.refFid ? CdeclCall<TESForm*>(0x4839C0, src.refFid) : nullptr;
				if (ref && (ref->flags & 0x800u)) continue; // live disabled check

				if (filterObjTree && cellCheb <= detail::LastRIn) {
					if (src.refFid != 0u) {
						if (detail::HandedOffRefs.find(src.refFid) != detail::HandedOffRefs.end()) continue;
						if (detail::NearRefsSeen.find(src.refFid) != detail::NearRefsSeen.end()) {
							detail::HandedOffRefs[src.refFid] = kd.first;
							continue;
						}
						if (ref && ref->formType == 0x3Au) {
							TESObjectREFR* refr = (TESObjectREFR*)ref;
							if (!refr->baseForm || refr->baseForm->formType != TESForm::kFormType_StaticCollection) {
								const float dx = refr->pos.x - src.pos[0];
								const float dy = refr->pos.y - src.pos[1];
								const float dz = refr->pos.z - src.pos[2];
								if (dx * dx + dy * dy + dz * dz > 16384.0f) {
									detail::HandedOffRefs[src.refFid] = kd.first;
									continue;
								}
							}
							if (NiNode* rnode = refr->GetNode()) {
								auto rit = detail::InnerReadyMs.find(kd.first);
								if (!isSpt) {
									if (BSFadeNode* fn = rnode->IsFadeNode()) {
										if (fn->FadeAlpha >= 0.98f && rit != detail::InnerReadyMs.end() && nowMs > rit->second + 1500ull) {
											detail::HandedOffRefs[src.refFid] = kd.first;
											continue;
										}
									}
								}
							}
						}
					} else {
						auto rit = detail::InnerReadyMs.find(kd.first);
						if (rit != detail::InnerReadyMs.end() && nowMs > rit->second + kHandoffMs) continue;
					}
					instFade = -1.0f; // atomic zero-fade: solid until near 5x5 mesh renders
				}

				if (src.xespParentFid) {
					TESForm* par = CdeclCall<TESForm*>(0x4839C0, src.xespParentFid);
					if (par) {
						const bool parDisabled = (par->flags & 0x800u) != 0;
						const bool opposite    = (src.xespFlags & 1u) != 0;
						if (parDisabled != opposite) continue;
					}
				}

				const bool isTerrainSplat = (((src.flags >> 8u) & 0xFu) == 4u);
				const bool isOuterGrass   = (src.flags & 0x00020000u) != 0u;
				const bool isOuterWater   = (src.flags & 0x00080000u) != 0u;
				auto resolveSlot = [](int32_t tid) -> UINT {
					if (tid >= 0 && (size_t)tid < detail::Textures.size() && detail::Textures[tid].ready)
						return detail::Textures[tid].slot;
					return 0u;
				};
				UINT diffSlot = resolveSlot(src.diffTexId);
				if (!isTerrainSplat && !isOuterWater && diffSlot == 0u) continue; // wait until object diffuse is resident in 64-bit VRAM
				if (isBush) bushEmitted++;
				if (isOuterWater) waterEmitted++;

				UINT normSlot = resolveSlot(src.normTexId);
				UINT glowSlot = resolveSlot(src.glowTexId);

				float r[3][3];
				detail::EulerXYZ(src.rot[0], src.rot[1], src.rot[2], r);
				const float sc = src.scale;

				typename Vec::value_type inst = {};
				inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc;
				inst.row0[3] = (float)((double)src.pos[0] - camOrigin[0]);
				inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc;
				inst.row1[3] = (float)((double)src.pos[1] - camOrigin[1]);
				inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc;
				inst.row2[3] = (float)((double)src.pos[2] - camOrigin[2]) - ((isOuterWater && cellCheb <= detail::LastRIn) ? 2.0f : 0.0f);

				inst.bmin[0] = src.bmin[0]; inst.bmin[1] = src.bmin[1]; inst.bmin[2] = src.bmin[2];
				inst.bmin[3] = src.alphaRef;
				inst.bmax[0] = src.bmax[0]; inst.bmax[1] = src.bmax[1]; inst.bmax[2] = src.bmax[2];
				inst.bmax[3] = instFade;

				inst.geom[0] = src.firstIndex;
				inst.geom[1] = src.indexCount;
				inst.geom[2] = (UInt32)src.vertexOffset;
				uint32_t fl  = src.flags | 0x0008u | 0x2000u; // HAS_SUN | IS_EXTERIOR
				if (isBush) fl |= 0x00040000u; // GW_FLAG_OUTER_BUSH (tied to grass distance)
				if (((fl >> 8u) & 0xFu) == 0u) fl |= (1u << 8u); // default matClass=1 for non-terrain
				if (!isTerrainSplat && glowSlot == 0u) fl &= ~0x8000u;

				if (isTerrainSplat) {
					inst.geom[3] = fl;
					const UINT d0 = diffSlot;
					const UINT d1 = glowSlot;
					const UINT d2 = resolveSlot(src.extraTexId[0]);
					const UINT d3 = resolveSlot(src.extraTexId[1]);
					const UINT dFall = d0 ? d0 : (d1 ? d1 : (d2 ? d2 : d3));
					inst.tex[0] = d0 ? d0 : dFall;
					inst.tex[1] = d1 ? d1 : dFall;
					inst.tex[2] = d2 ? d2 : dFall;
					inst.tex[3] = d3 ? d3 : dFall;

					const uint32_t nSlots[4] = {
						normSlot,
						resolveSlot(src.extraTexId[2]),
						resolveSlot(src.extraTexId[3]),
						resolveSlot(src.extraTexId[4])
					};
					memcpy(inst.matParams, nSlots, sizeof(nSlots));
					inst.matParams2[0] = 0.0f;
					inst.matParams2[1] = 0.04f;
					inst.matParams2[2] = 10.0f;
					inst.matParams2[3] = -1.0f;
				} else if (isOuterWater) {
					inst.geom[3] = fl;
					inst.tex[0] = diffSlot;
					inst.tex[1] = normSlot ? normSlot : diffSlot;
					inst.tex[2] = 0u;
					inst.tex[3] = 0u;
					inst.matParams[0]  = -1.0f;
					inst.matParams[1]  = 0.0f;
					inst.matParams[2]  = src.emit[0];
					inst.matParams[3]  = src.emit[1];
					inst.matParams2[0] = src.emit[2];
					inst.matParams2[1] = 0.02f;
					inst.matParams2[2] = 10.0f;
					inst.matParams2[3] = -1.0f;
				} else {
					const UINT envMaskSlot = (!isOuterGrass && src.extraTexId[1] >= 0) ? resolveSlot(src.extraTexId[1]) : 0u;
					const bool hasEnvMask  = !isOuterGrass && (src.extraTexId[1] >= 0) && (envMaskSlot != 0u);
					const float emitLuma   = 0.2126f * src.emit[0] + 0.7152f * src.emit[1] + 0.0722f * src.emit[2];
					const bool isEmissive  = emitLuma > 0.25f;

					OuterMatResolved mr = {};
					if (!isOuterGrass && detail::MatResolver && src.diffTexId >= 0 && (size_t)src.diffTexId < detail::Textures.size()) {
						const uint64_t mkey = ((uint64_t)(uint32_t)src.diffTexId << 16)
							| (uint64_t)(fl & 0xC004u)
							| (hasEnvMask ? 1ull : 0ull)
							| (isEmissive ? 2ull : 0ull);
						auto mit = detail::MatCache.find(mkey);
						if (mit != detail::MatCache.end()) {
							mr = mit->second;
						} else {
							detail::MatResolver(detail::Textures[src.diffTexId].path.c_str(), fl, src.envMapScale, hasEnvMask, src.specPower, isEmissive, mr);
							if (detail::MatCache.size() >= 8192u) detail::MatCache.clear();
							detail::MatCache.emplace(mkey, mr);
						}
						if (mr.matClass > 0u && mr.matClass <= 15u)
							fl = (fl & ~0x0F00u) | ((uint32_t)mr.matClass << 8u);
					}
					const UINT rmaosSlot = (!isOuterGrass && mr.rmaosOn) ? resolveSlot(src.extraTexId[0]) : 0u;

					const bool isSpecular  = (fl & 0x0004u) != 0u;
					const bool isEnvMapped = (fl & 0x4000u) != 0u;
					const bool useEnvMap   = !isOuterGrass && (rmaosSlot == 0u) && isEnvMapped && mr.envLive;
					if (!useEnvMap) fl &= ~0x4000u;
					if (mr.noHighlightGlobal && !isSpecular && !useEnvMap) fl |= 0x0080u;
					inst.geom[3] = fl;

					inst.tex[0] = diffSlot;
					inst.tex[1] = normSlot;
					inst.tex[2] = glowSlot;
					inst.tex[3] = (rmaosSlot != 0u) ? rmaosSlot : (useEnvMap ? envMaskSlot : 0u);

					const float baseShine = std::clamp(src.specPower, 2.0f, 2048.0f);
					const float packedShine = mr.replaceAuthored ? -baseShine : baseShine;
					if (rmaosSlot != 0u) {
						inst.matParams[0]  = mr.roughMin;
						inst.matParams[1]  = (mr.hasRule && mr.metal <= 0.0f) ? -1.0f : 0.0f;
						inst.matParams[2]  = src.emit[0];
						inst.matParams[3]  = src.emit[1];
						inst.matParams2[0] = src.emit[2];
						inst.matParams2[1] = -(1.0f + std::clamp(mr.rmaosAoStrength, 0.0f, 4.0f) + (mr.rmaosMetalFromMap ? 8.0f : 0.0f));
						inst.matParams2[2] = packedShine;
						inst.matParams2[3] = mr.roughMax;
					} else {
						inst.matParams[0]  = mr.roughMin; // -1.0f unless a MaterialRule overrides
						inst.matParams[1]  = useEnvMap ? (std::clamp(src.envMapScale, 0.0f, 4.0f) * mr.envAmount) : mr.metal;
						inst.matParams[2]  = src.emit[0];
						inst.matParams[3]  = src.emit[1];
						inst.matParams2[0] = src.emit[2];
						inst.matParams2[1] = useEnvMap ? mr.envNoMask : 0.04f;
						inst.matParams2[2] = packedShine;
						inst.matParams2[3] = mr.roughMax;
					}
				}
				if (totalEmitted >= maxInstances) break;
				if (out.size() >= chunkCap) {
					onFlush(out);
					out.clear();
				}
				if (isOuterGrass) grassEmitted++;
				totalEmitted++;
				out.push_back(inst);
			}
		}
		};

		// Emit outer-ring terrain FIRST (never behind-culled so high-altitude downward views never show holes),
		// then static objects/trees, then outer grass chunks
		emitCellList(detail::ActiveTerrainKeys, detail::TerrainCells, false, false, detail::SmoothTerRadius > 0.0f, false);
		emitCellList(detail::ActiveOuterKeys,   detail::Cells,        true,  true,  detail::SmoothObjRadius > 0.0f, false);
		emitCellList(detail::ActiveGrassKeys,   detail::GrassCells,   false, true,  true,                           true);
		if (!out.empty() && chunkCap < maxInstances) {
			onFlush(out);
			out.clear();
		}
		detail::NearRefsSeen.clear();
		if (!detail::LoggedFirstGrass && grassEmitted > 0u) {
			detail::LoggedFirstGrass = true;
			Logger::Log("UNOFFICIAL OuterRingLod: outer grass active (%u grass batches across %u grass cells, 0B 32-bit VA)",
				grassEmitted, (unsigned)detail::ActiveGrassKeys.size());
		}

		if (!detail::LoggedFirstBush && bushEmitted > 0u) {
			detail::LoggedFirstBush = true;
			Logger::Log("UNOFFICIAL OuterRingLod: outer bushes active (%u bush instances across %u object cells)",
				bushEmitted, (unsigned)detail::ActiveOuterKeys.size());
		}

		if (!detail::LoggedFirstWater && waterEmitted > 0u) {
			detail::LoggedFirstWater = true;
			Logger::Log("UNOFFICIAL OuterRingLod: outer water active (%u water instances across %u terrain + %u object cells)",
				waterEmitted, (unsigned)detail::ActiveTerrainKeys.size(), (unsigned)detail::ActiveOuterKeys.size());
		}

		if (!detail::LoggedFirstRender && totalEmitted > 0u) {
			detail::LoggedFirstRender = true;
			Logger::Log("UNOFFICIAL OuterRingLod: first outer-ring draw (%u instances across %u terrain + %u object cells, 0B 32-bit VA)",
				totalEmitted, (unsigned)detail::ActiveTerrainKeys.size(), (unsigned)detail::ActiveOuterKeys.size());
		}
		static bool sLoggedMultiBatch = false;
		if (!sLoggedMultiBatch && totalEmitted > 65536u) {
			sLoggedMultiBatch = true;
			Logger::Log("UNOFFICIAL OuterRingLod: multi-batch outer draw active (%u instances across %u terrain + %u object cells)",
				totalEmitted, (unsigned)detail::ActiveTerrainKeys.size(), (unsigned)detail::ActiveOuterKeys.size());
		}
	}

	template <typename Vec>
	inline void BuildInstances(const double camOrigin[3], Vec& out, uint32_t maxInstances, const float (*frustumPlanes)[4] = nullptr) {
		BuildInstancesChunked(camOrigin, out, maxInstances, maxInstances, frustumPlanes, [](const Vec&) {});
	}

	template <typename ShadowInstVec, typename IndCmdVec>
	inline uint32_t BuildSunShadowInstances(
		const double camOrigin[3],
		const float vpRows[4][4],
		float minCasterRadius,
		bool twoSidedGlobal,
		float landDrop,
		uint32_t instBase,
		uint32_t maxNewInsts,
		ShadowInstVec& outInsts,
		IndCmdVec outBuckets[4],
		int sunCascadeIdx = 1)
	{
		if (!HasRenderableData() || !maxNewInsts) return 0u;
		const bool drawObjs = !detail::ActiveOuterKeys.empty();
		const bool drawTer  = !detail::ActiveTerrainKeys.empty();
		if (!drawObjs && !drawTer) return 0u;
		const uint64_t nowMs = GetTickCount64();
		constexpr uint64_t kHandoffMs = 850ull; // matches kHoldMs (250) + kFadeMs (600) in Tick/BuildInstances

		float planes[6][4];
		float planeLens[6];
		for (int c = 0; c < 4; c++) {
			planes[0][c] = vpRows[3][c] + vpRows[0][c];
			planes[1][c] = vpRows[3][c] - vpRows[0][c];
			planes[2][c] = vpRows[3][c] + vpRows[1][c];
			planes[3][c] = vpRows[3][c] - vpRows[1][c];
			planes[4][c] = vpRows[2][c];
			planes[5][c] = vpRows[3][c] - vpRows[2][c];
		}
		for (int p = 0; p < 6; p++) {
			planeLens[p] = sqrtf(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] + planes[p][2] * planes[p][2]);
		}
		auto boxOutsideLight = [&](const float b0[3], const float b1[3]) -> bool {
			const float cx = 0.5f * (b0[0] + b1[0]);
			const float cy = 0.5f * (b0[1] + b1[1]);
			const float cz = 0.5f * (b0[2] + b1[2]);
			const float ex = 0.5f * (b1[0] - b0[0]);
			const float ey = 0.5f * (b1[1] - b0[1]);
			const float ez = 0.5f * (b1[2] - b0[2]);
			for (int p = 0; p < 6; p++) {
				const float d = planes[p][0] * cx + planes[p][1] * cy + planes[p][2] * cz + planes[p][3];
				const float r = fabsf(planes[p][0]) * ex + fabsf(planes[p][1]) * ey + fabsf(planes[p][2]) * ez;
				if (d + r < -16.0f * planeLens[p]) return true;
			}
			return false;
		};

		const float minRadSq = minCasterRadius * minCasterRadius;
		const float objMaxDist = detail::SmoothObjRadius;
		uint32_t emitted = 0u;

		auto emitShadowCells = [&](const std::vector<std::pair<int64_t, int32_t>>& keys, const std::unordered_map<int64_t, detail::LoadedCell>& cellMap, bool isTerrain) {
			for (const auto& kd : keys) {
				if (emitted >= maxNewInsts) break;
				auto cit = cellMap.find(kd.first);
				if (cit == cellMap.end()) continue;
				const detail::LoadedCell& cell = cit->second;
				const int32_t cellCheb = (std::max)(std::abs(cell.cellX - detail::LastGridX), std::abs(cell.cellY - detail::LastGridY));
				if (sunCascadeIdx == 0 && cellCheb > detail::LastRIn) continue;
				if (cellCheb > detail::LastRIn) {
					if (isTerrain ? (detail::SmoothTerRadius <= 0.0f) : (detail::SmoothObjRadius <= 0.0f)) continue;
				} else if (isTerrain) {
					auto rit = detail::InnerLandReadyMs.find(kd.first);
					if (rit != detail::InnerLandReadyMs.end() && nowMs >= rit->second + kHandoffMs) continue;
				}
				auto innerReadyIt = detail::InnerReadyMs.find(kd.first);
				const bool innerFallbackDone = (cellCheb <= detail::LastRIn) &&
					(innerReadyIt != detail::InnerReadyMs.end() && nowMs >= innerReadyIt->second + kHandoffMs);

				const float cb0[3] = {
					(float)((double)cell.cellX * 4096.0 - camOrigin[0]) - 512.0f,
					(float)((double)cell.cellY * 4096.0 - camOrigin[1]) - 512.0f,
					-32768.0f
				};
				const float cb1[3] = {
					(float)((double)(cell.cellX + 1) * 4096.0 - camOrigin[0]) + 512.0f,
					(float)((double)(cell.cellY + 1) * 4096.0 - camOrigin[1]) + 512.0f,
					32768.0f
				};
				if (boxOutsideLight(cb0, cb1)) continue;

				for (const detail::CellInst& src : cell.insts) {
					if (emitted >= maxNewInsts) break;
					if ((src.flags & 0x00080000u) != 0u) continue; // water surfaces never cast opaque sun shadows
					if (!isTerrain) {
						if (sunCascadeIdx >= 3 && (src.xespFlags & 0x40u) != 0u) continue; // skip bushes only from Cascade 3
						if ((src.flags & 0x00020000u) != 0u) continue;
						const bool isTree = (src.xespFlags & 0x80u) != 0u;
						const bool isBush = (src.xespFlags & 0x40u) != 0u;
						if (isBush ? (cellCheb > detail::LastROutGrass) : (isTree ? (cellCheb > detail::LastROutTree) : (cellCheb > detail::LastROutObj))) continue;
						if (cellCheb <= detail::LastRIn) {
							if (src.refFid != 0u) {
								if (detail::HandedOffRefs.find(src.refFid) != detail::HandedOffRefs.end()) continue;
							} else if (innerFallbackDone) {
								continue;
							}
						}
					}

					TESForm* ref = src.refFid ? CdeclCall<TESForm*>(0x4839C0, src.refFid) : nullptr;
					if (ref && ((ref->flags & 0x800u) || (ref->flags & 0x200u))) continue; // disabled or NotCastShadows
					if (src.xespParentFid) {
						TESForm* par = CdeclCall<TESForm*>(0x4839C0, src.xespParentFid);
						if (par) {
							const bool parDisabled = (par->flags & 0x800u) != 0;
							const bool opposite    = (src.xespFlags & 1u) != 0;
							if (parDisabled != opposite) continue;
						}
					}

					const float rx = (float)((double)src.pos[0] - camOrigin[0]);
					const float ry = (float)((double)src.pos[1] - camOrigin[1]);
					const float rz = (float)((double)src.pos[2] - camOrigin[2]) - (isTerrain ? landDrop : 0.0f);
					if (!isTerrain && cellCheb > detail::LastRIn && (rx * rx + ry * ry) > objMaxDist * objMaxDist) continue;

					float r[3][3];
					detail::EulerXYZ(src.rot[0], src.rot[1], src.rot[2], r);
					const float sc = src.scale;

					const float dxL = src.bmax[0] - src.bmin[0];
					const float dyL = src.bmax[1] - src.bmin[1];
					const float dzL = src.bmax[2] - src.bmin[2];
					if (!isTerrain && minCasterRadius > 0.0f) {
						const float radSq = 0.25f * sc * sc * (dxL * dxL + dyL * dyL + dzL * dzL);
						if (radSq < minRadSq) continue;
					}

					float wb0[3] = { rx, ry, rz };
					float wb1[3] = { rx, ry, rz };
					for (int row = 0; row < 3; row++) {
						for (int col = 0; col < 3; col++) {
							const float m = r[row][col] * sc;
							const float a = m * src.bmin[col];
							const float b = m * src.bmax[col];
							if (a < b) { wb0[row] += a; wb1[row] += b; }
							else       { wb0[row] += b; wb1[row] += a; }
						}
					}
					if (boxOutsideLight(wb0, wb1)) continue;

					const bool wantAlpha = !isTerrain && ((src.flags & 0x0002u) != 0u);
					UINT diffSlot = 0u;
					if (wantAlpha) {
						const int32_t tid = src.diffTexId;
						if (tid < 0 || (size_t)tid >= detail::Textures.size() || !detail::Textures[tid].ready || detail::Textures[tid].slot == 0u)
							continue;
						diffSlot = detail::Textures[tid].slot;
					}

					const bool instTwoSided = twoSidedGlobal || (!isTerrain && ((src.flags & 0x0001u) != 0u));
					const int bucket = (wantAlpha ? 2 : 0) + (instTwoSided ? 1 : 0);

					typename ShadowInstVec::value_type inst = {};
					inst.row0[0] = r[0][0] * sc; inst.row0[1] = r[0][1] * sc; inst.row0[2] = r[0][2] * sc; inst.row0[3] = rx;
					inst.row1[0] = r[1][0] * sc; inst.row1[1] = r[1][1] * sc; inst.row1[2] = r[1][2] * sc; inst.row1[3] = ry;
					inst.row2[0] = r[2][0] * sc; inst.row2[1] = r[2][1] * sc; inst.row2[2] = r[2][2] * sc; inst.row2[3] = rz;
					inst.info[0] = 0u;
					inst.info[1] = diffSlot;

					const uint32_t globalInstIdx = instBase + (uint32_t)outInsts.size();
					outInsts.push_back(inst);
					outBuckets[bucket].push_back({ src.indexCount, 1u, src.firstIndex, (SInt32)src.vertexOffset, globalInstIdx });
					emitted++;
				}
			}
		};

		if (drawTer)  emitShadowCells(detail::ActiveTerrainKeys, detail::TerrainCells, true);
		if (drawObjs) emitShadowCells(detail::ActiveOuterKeys,   detail::Cells,        false);

		if (!detail::LoggedFirstShadow && emitted > 0u) {
			detail::LoggedFirstShadow = true;
			Logger::Log("UNOFFICIAL OuterRingLod: sun shadow casters active (%u instances rendered into sun cascades)", emitted);
		}
		return emitted;
	}

} // namespace OuterRingLod
