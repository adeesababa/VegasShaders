// UNOFFICIAL 2026-12-03 GpuDrivenWorld ([Main.Main.Performance] GpuDrivenWorld, live; default false).
// Hybrid Vulkan GPU-driven static world renderer paired with DXVK fork patch 0038 (ID3D9NvrExtBindless).

#include "GpuDrivenWorld.h"
#include "DxvkCompute.h"
#include "DeferredRenderer.h"
#include "CapturedNormals.h"
#include "LinearScene.h"
#include "Occlusion.h"
#include "DeferredFog.h"
#include "PassSort.h"
#include "OnePassDepth.h"
#include "HiddenObjectCulling.h"
#include "ClothWind.h"
#include "PlantWind.h"
#include "RenderRect.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <float.h>

namespace GpuDrivenWorld {
namespace {

	// Engine vtable & default-texture constants (FNV 1.4.0.525, matching MergeCopies.cpp)
	constexpr UInt32 kVtblTriShape        = 0x0109D454u;
	constexpr UInt32 kVtblTriStrips       = 0x0109CD44u;
	constexpr UInt32 kVtblTriShapeData    = 0x0109DAC4u;
	constexpr UInt32 kVtblTriStripsData   = 0x0109D8ACu;
	constexpr UInt32 kVtblPPLighting      = 0x010AE0D0u;
	constexpr UInt32 kVtblShadowLight     = 0x010AF2F8u;
	constexpr UInt32 kDefaultNormalMap    = 0x011F9510u;
	constexpr UInt32 kDefaultNormalGloss  = 0x011F9518u;

	constexpr UInt32 kMaxVertices         = 1048576u; // 64 MiB vertex mega-buffer
	constexpr UInt32 kMaxIndices          = 8388608u; // 32 MiB index mega-buffer
	constexpr UInt32 kMaxInstances        = 16384u;
	constexpr UInt32 kMeshBudgetCount     = 32u;
	constexpr UInt32 kMeshBudgetBytes     = 2u * 1024u * 1024u;
	constexpr UINT   kUploadChunkBytes    = 65536u;
	constexpr UINT   kStatsBytes          = 64u;
	constexpr UINT   kHizLevels           = 6u;

	// GpuWorldCommon.glsl flags (must stay in sync with shaders)
	constexpr UInt32 kFlagTwoSided        = 0x0001u;
	constexpr UInt32 kFlagAlphaTest       = 0x0002u;
	constexpr UInt32 kFlagSpecular        = 0x0004u;
	constexpr UInt32 kFlagHasSun          = 0x0008u;
	constexpr UInt32 kFlagClampU          = 0x0010u;
	constexpr UInt32 kFlagClampV          = 0x0020u;
	constexpr UInt32 kFlagHasTangent      = 0x0040u;
	constexpr UInt32 kFlagNoHighlight     = 0x0080u;
	constexpr UInt32 kFlagHasVColor       = 0x1000u;
	constexpr UInt32 kFlagIsExterior      = 0x2000u;

	struct alignas(16) GpuWorldVertex {
		float  posU[4];
		float  normV[4];
		float  tanSign[4];
		UInt32 extra[4];
	};
	static_assert(sizeof(GpuWorldVertex) == 64, "GpuWorldVertex must match GpuWorldCommon.glsl (64 bytes)");

	struct alignas(16) GpuWorldInstance {
		float  row0[4];
		float  row1[4];
		float  row2[4];
		float  bmin[4];
		float  bmax[4];
		UInt32 geom[4];
		UInt32 tex[4];
		float  matParams[4];
		float  matParams2[4];
	};
	static_assert(sizeof(GpuWorldInstance) == 144, "GpuWorldInstance must match GpuWorldCommon.glsl (144 bytes)");

	struct DrawIndexedIndirectCmd {
		UInt32 indexCount;
		UInt32 instanceCount;
		UInt32 firstIndex;
		SInt32 vertexOffset;
		UInt32 firstInstance;
	};
	static_assert(sizeof(DrawIndexedIndirectCmd) == 20, "DrawIndexedIndirectCmd must be 20 bytes");

	struct alignas(16) GpuWorldFrame {
		float  vpRows[4][4];
		float  frustumPlanes[6][4];
		float  hizOrigin[4];
		float  hizSide[4];
		float  hizUp[4];
		float  hizFwd[4];
		float  hizDim[4];
		UInt32 prevHizLvl[6][4];
		UInt32 curHizLvl[6][4];
		float  ambientColor[4];
		float  fogColor[4];
		float  fogParams[4];
		float  skySH[9][4];
		float  sunDir[4];
		float  misc[4];
		float  misc2[4];
		float  viewport[4];
	};

	struct MeshKey {
		const NiGeometryBufferData* data;
		const IDirect3DVertexBuffer9* vb0;
		const IDirect3DIndexBuffer9* ib;
		UInt32 vertCount;
		UInt32 triCount;
		UInt32 baseVertexIndex;

		bool operator==(const MeshKey& o) const {
			return data == o.data && vb0 == o.vb0 && ib == o.ib &&
				vertCount == o.vertCount && triCount == o.triCount && baseVertexIndex == o.baseVertexIndex;
		}
	};
	struct MeshKeyHash {
		size_t operator()(const MeshKey& k) const {
			UInt64 h = 14695981039346656037ull;
			auto mix = [&](UInt64 v) { h = (h ^ v) * 1099511628211ull; };
			mix((uintptr_t)k.data);
			mix((uintptr_t)k.vb0);
			mix((uintptr_t)k.ib);
			mix(k.vertCount);
			mix(k.triCount);
			mix(k.baseVertexIndex);
			return (size_t)h;
		}
	};

	struct CachedMesh {
		UInt32 firstIndex = 0;
		UInt32 indexCount = 0;
		UInt32 vertexOffset = 0;
		float  bmin[3] = {};
		float  bmax[3] = {};
		bool   hasTangent = false;
	};

	struct VertElem {
		int    stream = -1;
		UINT   offset = 0;
		BYTE   type   = D3DDECLTYPE_UNUSED;
	};

	struct VertLayout {
		VertElem pos;
		VertElem norm;
		VertElem tan;
		VertElem uv;
		VertElem col;
	};

	template<typename T>
	struct ComPtr {
		T* ptr = nullptr;
		~ComPtr() { if (ptr) ptr->Release(); }
		ComPtr() = default;
		ComPtr(const ComPtr&) = delete;
		ComPtr& operator=(const ComPtr&) = delete;
	};

	// Cached settings
	UInt32 sSettingsRev = 0xFFFFFFFFu;
	bool   sWanted      = false;
	bool   sTwoPass     = true;
	int    sDebugMode   = 0;

	void RefreshSettings() {
		if (!TheSettingManager) return;
		const UInt32 rev = TheSettingManager->SettingsRevision;
		if (rev == sSettingsRev) return;
		sSettingsRev = rev;

		SettingManager::Configuration::ConfigNode node;
		sWanted = TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorld") && node.BoolValue;
		sTwoPass = !TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldTwoPass") || node.BoolValue;
		sDebugMode = TheSettingManager->Config.FillNode(&node, "Main.Main.Performance", "GpuDrivenWorldDebug") ? (int)node.IntValue : 0;
	}

	// Extension & GPU resource state
	ID3D9NvrExtBindless*         sBindless     = nullptr;
	ID3D9NvrExtReadback*         sReadback     = nullptr;
	ID3D9NvrExtBindlessPipeline* sDrawPipe     = nullptr;
	ID3D9NvrExtPipeline*         sHizBasePipe  = nullptr;
	ID3D9NvrExtPipeline*         sHizMipPipe   = nullptr;
	ID3D9NvrExtPipeline*         sCull1Pipe    = nullptr;
	ID3D9NvrExtPipeline*         sCull2Pipe    = nullptr;

	ID3D9NvrExtBuffer*           sVertexBuf    = nullptr;
	ID3D9NvrExtBuffer*           sIndexBuf     = nullptr;
	ID3D9NvrExtBuffer*           sInstanceBuf  = nullptr;
	ID3D9NvrExtBuffer*           sFrameBuf     = nullptr;
	ID3D9NvrExtBuffer*           sIndirectBuf  = nullptr;
	ID3D9NvrExtBuffer*           sCountBuf     = nullptr;
	ID3D9NvrExtBuffer*           sRejectedBuf  = nullptr;
	ID3D9NvrExtBuffer*           sMidHizBuf    = nullptr;
	ID3D9NvrExtBuffer*           sDummyHizBuf  = nullptr;
	ID3D9NvrExtBuffer*           sStatsRb[4]   = {};

	UINT                         sMidHizElems  = 0;
	bool                         sRbPending[4] = {};
	UInt32                       sFrameCounter = 0;

	bool                         sInitAttempted    = false;
	bool                         sReady            = false;
	bool                         sWarnedUnavail    = false;
	bool                         sInitedResources  = false;

	// Mega-buffer & texture pool state
	std::unordered_map<MeshKey, CachedMesh, MeshKeyHash> sMeshCache;
	UInt32                       sVertexCursor = 0;
	UInt32                       sIndexCursor  = 0;
	UInt32                       sTextureSlots = 0;
	TESObjectCELL*               sLastCell     = nullptr;

	// Scratch buffers for mesh upload
	std::vector<GpuWorldVertex>  sTmpVerts;
	std::vector<UInt32>          sTmpIndices;

	// Per-frame planned work
	std::vector<GpuWorldInstance> sInstances;
	std::unordered_set<const void*> sClaimedPasses;
	double                       sCamOrigin[3] = {};
	UInt32                       sClaimedCount  = 0;
	UInt32                       sFallbackCount = 0;

	bool UploadBufferChunked(ID3D9NvrExt* ext, ID3D9NvrExtBuffer* buf, UINT offset, const void* data, UINT bytes) {
		if (!ext || !buf || (!data && bytes)) return false;
		const UInt8* src = (const UInt8*)data;
		UINT pos = 0;
		while (pos < bytes) {
			const UINT chunk = (std::min)(bytes - pos, kUploadChunkBytes);
			if (FAILED(ext->UpdateBuffer(buf, offset + pos, chunk, src + pos)))
				return false;
			pos += chunk;
		}
		return true;
	}

	bool CreateSpirvComputePipeline(const char* name, const NVR_EXT_BINDING_DESC* bindings, UINT bindingCount, UINT pushSize, ID3D9NvrExtPipeline** out) {
		std::vector<char> words;
		if (!DxvkCompute::LoadSpirv(name, words)) return false;
		NVR_EXT_COMPUTE_PIPELINE_DESC desc = {};
		desc.pSpirv           = words.data();
		desc.SpirvSize        = (UINT)words.size();
		desc.BindingCount     = bindingCount;
		desc.pBindings        = bindings;
		desc.PushConstantSize = pushSize;
		desc.UsesSamplerHeap  = FALSE;
		desc.pDebugName       = name;
		return SUCCEEDED(DxvkCompute::Extension()->CreateComputePipeline(&desc, out));
	}

	void ResetPools() {
		sMeshCache.clear();
		sVertexCursor = 0;
		sIndexCursor = 0;
		sTextureSlots = 0;
		if (sBindless) sBindless->ResetTextures();
	}

	bool EnsureMidHizCapacity(UINT neededElems) {
		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) return false;
		if (sMidHizBuf && neededElems <= sMidHizElems) return true;
		DxvkCompute::Drop(sMidHizBuf);
		const UINT allocElems = (std::max)(neededElems, 262144u); // >= 1 MiB
		NVR_EXT_BUFFER_DESC bd = { allocElems * (UINT)sizeof(float), NVR_EXT_BUFFER_STORAGE, "GpuWorld MidHiz" };
		if (FAILED(ext->CreateBuffer(&bd, &sMidHizBuf))) {
			sMidHizBuf = nullptr;
			sMidHizElems = 0;
			return false;
		}
		sMidHizElems = allocElems;
		return true;
	}

	bool EnsureInitialized() {
		if (sInitAttempted) return sReady;
		sInitAttempted = true;

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		if (!ext) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): ID3D9NvrExt missing");
			}
			Stats.available = false;
			return false;
		}

		if (FAILED(ext->QueryInterface(__uuidof(ID3D9NvrExtBindless), (void**)&sBindless)) || !sBindless) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): ID3D9NvrExtBindless unavailable");
			}
			Stats.available = false;
			return false;
		}

		NVR_EXT_BINDLESS_INFO info = {};
		sBindless->GetBindlessInfo(&info);
		if (!info.Supported || !info.HasDrawIndirectFirstInstance) {
			if (!sWarnedUnavail) {
				sWarnedUnavail = true;
				Logger::Log("[WARNING] GpuDrivenWorld requires updated d3d9.dll (1.9-gpuworld): %s", info.Reason[0] ? info.Reason : "unsupported device features");
			}
			DxvkCompute::Drop(sBindless);
			Stats.available = false;
			return false;
		}

		ext->QueryInterface(__uuidof(ID3D9NvrExtReadback), (void**)&sReadback);

		auto createBuf = [&](UINT size, UINT flags, const char* dbg, ID3D9NvrExtBuffer** out) -> bool {
			NVR_EXT_BUFFER_DESC bd = { size, flags, dbg };
			return SUCCEEDED(ext->CreateBuffer(&bd, out));
		};

		bool ok = true;
		ok = ok && createBuf(kMaxVertices * sizeof(GpuWorldVertex), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld VertexBuf", &sVertexBuf);
		ok = ok && createBuf(kMaxIndices * sizeof(UInt32), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDEX | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld IndexBuf", &sIndexBuf);
		ok = ok && createBuf(kMaxInstances * sizeof(GpuWorldInstance), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld InstanceBuf", &sInstanceBuf);
		ok = ok && createBuf(sizeof(GpuWorldFrame), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld FrameBuf", &sFrameBuf);
		ok = ok && createBuf(4u * kMaxInstances * sizeof(DrawIndexedIndirectCmd), NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT, "GpuWorld IndirectBuf", &sIndirectBuf);
		ok = ok && createBuf(kStatsBytes, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_INDIRECT | NVR_EXT_BUFFER_TRANSFER_SRC | NVR_EXT_BUFFER_TRANSFER_DST, "GpuWorld CountBuf", &sCountBuf);
		ok = ok && createBuf(kMaxInstances * sizeof(UInt32), NVR_EXT_BUFFER_STORAGE, "GpuWorld RejectedBuf", &sRejectedBuf);
		ok = ok && createBuf(64u, NVR_EXT_BUFFER_STORAGE, "GpuWorld DummyPrevHiz", &sDummyHizBuf);
		ok = ok && EnsureMidHizCapacity(262144u);

		if (ok && sReadback) {
			for (int i = 0; i < 4; i++) {
				if (FAILED(sReadback->CreateReadbackBuffer(kStatsBytes, "GpuWorld StatsRb", &sStatsRb[i]))) {
					DxvkCompute::Drop(sStatsRb[i]);
				}
			}
		}

		// Compute pipelines
		if (ok) {
			const NVR_EXT_BINDING_DESC hizBaseB[] = {
				{ 0, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },
			};
			ok = CreateSpirvComputePipeline("GpuWorldHizBase", hizBaseB, _countof(hizBaseB), 16, &sHizBasePipe);
		}
		if (ok) {
			const NVR_EXT_BINDING_DESC hizMipB[] = {
				{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE, 0 },
			};
			ok = CreateSpirvComputePipeline("GpuWorldHizMip", hizMipB, _countof(hizMipB), 32, &sHizMipPipe);
		}
		if (ok) {
			const NVR_EXT_BINDING_DESC cullB[] = {
				{ 0, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // FrameBuf
				{ 0, 1, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, FALSE, 0 }, // InstancesBuf
				{ 0, 2, NVR_EXT_BIND_STORAGE_BUFFER, 2, NVR_EXT_VIEW_2D, FALSE, 0 }, // PrevHizBuf
				{ 0, 3, NVR_EXT_BIND_STORAGE_BUFFER, 3, NVR_EXT_VIEW_2D, FALSE, 0 }, // MidHizBuf
				{ 0, 4, NVR_EXT_BIND_STORAGE_BUFFER, 4, NVR_EXT_VIEW_2D, TRUE,  0 }, // IndirectBuf
				{ 0, 5, NVR_EXT_BIND_STORAGE_BUFFER, 5, NVR_EXT_VIEW_2D, TRUE,  0 }, // CountBuf
				{ 0, 6, NVR_EXT_BIND_STORAGE_BUFFER, 6, NVR_EXT_VIEW_2D, TRUE,  0 }, // RejectBuf
			};
			ok = CreateSpirvComputePipeline("GpuWorldCullPass1", cullB, _countof(cullB), 0, &sCull1Pipe);
			ok = ok && CreateSpirvComputePipeline("GpuWorldCullPass2", cullB, _countof(cullB), 0, &sCull2Pipe);
		}

		// Bindless graphics pipeline
		if (ok) {
			std::vector<char> vsWords, fsWords;
			ok = DxvkCompute::LoadSpirv("GpuWorld.vert", vsWords) && DxvkCompute::LoadSpirv("GpuWorld.frag", fsWords);
			if (ok) {
				NVR_EXT_BINDLESS_PIPELINE_DESC pdesc = {};
				pdesc.pVertexSpirv       = vsWords.data();
				pdesc.VertexSpirvSize    = (UINT)vsWords.size();
				pdesc.pFragmentSpirv     = fsWords.data();
				pdesc.FragmentSpirvSize  = (UINT)fsWords.size();
				pdesc.StorageBufferCount = 3u;
				pdesc.PushConstantSize   = 16u;
				pdesc.ColorTargetCount   = 4u;
				pdesc.Blend              = NVR_EXT_BLEND_NONE;
				pdesc.pDebugName         = "GpuWorld Pipeline";
				ok = SUCCEEDED(sBindless->CreateBindlessPipeline(&pdesc, &sDrawPipe)) && sDrawPipe;
			}
		}

		if (!ok) {
			Logger::Log("[ERROR] GpuDrivenWorld: failed to allocate Vulkan buffers or pipelines; staying off");
			ReleaseResources();
			sInitAttempted = true;
			Stats.available = false;
			return false;
		}

		sReady = true;
		sInitedResources = true;
		Stats.available = true;
		Logger::Log("UNOFFICIAL GpuDrivenWorld: initialized (maxTextures=%u, indirectCount=%s)",
			info.MaxTextures, info.HasDrawIndirectCount ? "yes" : "fallback");
		return true;
	}

	bool ExtractVertexLayout(const NiGeometryBufferData* data, VertLayout& out) {
		out = {};
		if (data->VertexDeclaration) {
			D3DVERTEXELEMENT9 elems[32];
			UINT count = 0;
			if (FAILED(data->VertexDeclaration->GetDeclaration(nullptr, &count)) || count == 0 || count > 32)
				return false;
			if (FAILED(data->VertexDeclaration->GetDeclaration(elems, &count)))
				return false;
			for (UINT i = 0; i < count && elems[i].Stream != 0xFF; i++) {
				const D3DVERTEXELEMENT9& e = elems[i];
				if (e.Usage == D3DDECLUSAGE_POSITION && e.UsageIndex == 0 && out.pos.stream < 0)
					out.pos = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_NORMAL && e.UsageIndex == 0 && out.norm.stream < 0)
					out.norm = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_TANGENT && e.UsageIndex == 0 && out.tan.stream < 0)
					out.tan = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_TEXCOORD && e.UsageIndex == 0 && out.uv.stream < 0)
					out.uv = { (int)e.Stream, e.Offset, e.Type };
				else if (e.Usage == D3DDECLUSAGE_COLOR && e.UsageIndex == 0 && out.col.stream < 0)
					out.col = { (int)e.Stream, e.Offset, e.Type };
			}
			return out.pos.stream >= 0;
		}

		if (data->FVF && (data->FVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZ) {
			UINT off = 12u;
			out.pos = { 0, 0, D3DDECLTYPE_FLOAT3 };
			if (data->FVF & D3DFVF_NORMAL)  { out.norm = { 0, off, D3DDECLTYPE_FLOAT3 }; off += 12u; }
			if (data->FVF & D3DFVF_DIFFUSE) { out.col  = { 0, off, D3DDECLTYPE_D3DCOLOR }; off += 4u; }
			if ((data->FVF & D3DFVF_TEXCOUNT_MASK) >= D3DFVF_TEX1) {
				out.uv = { 0, off, D3DDECLTYPE_FLOAT2 };
			}
			return true;
		}
		return false;
	}

	bool DecodeFloatN(const UInt8* ptr, BYTE type, int n, float* out) {
		switch (type) {
		case D3DDECLTYPE_FLOAT1:
		case D3DDECLTYPE_FLOAT2:
		case D3DDECLTYPE_FLOAT3:
		case D3DDECLTYPE_FLOAT4: {
			const int avail = (int)(type - D3DDECLTYPE_FLOAT1 + 1);
			if (avail < n) return false;
			memcpy(out, ptr, n * sizeof(float));
			return true;
		}
		case D3DDECLTYPE_FLOAT16_2:
			if (n > 2) return false;
			D3DXFloat16To32Array(out, (const D3DXFLOAT16*)ptr, n);
			return true;
		case D3DDECLTYPE_FLOAT16_4:
			if (n > 4) return false;
			D3DXFloat16To32Array(out, (const D3DXFLOAT16*)ptr, n);
			return true;
		case D3DDECLTYPE_UBYTE4N: {
			const UInt8* b = ptr;
			for (int i = 0; i < n; i++) out[i] = (float)b[i] / 255.0f;
			return true;
		}
		case D3DDECLTYPE_SHORT4N: {
			const SInt16* s = (const SInt16*)ptr;
			for (int i = 0; i < n; i++) out[i] = (std::max)(-1.0f, (float)s[i] / 32767.0f);
			return true;
		}
		case D3DDECLTYPE_SHORT2N: {
			if (n > 2) return false;
			const SInt16* s = (const SInt16*)ptr;
			for (int i = 0; i < n; i++) out[i] = (std::max)(-1.0f, (float)s[i] / 32767.0f);
			return true;
		}
		case D3DDECLTYPE_UDEC3: {
			const UInt32 w = *(const UInt32*)ptr;
			out[0] = (float)(w & 0x3FFu) / 1023.0f;
			out[1] = (float)((w >> 10u) & 0x3FFu) / 1023.0f;
			out[2] = (float)((w >> 20u) & 0x3FFu) / 1023.0f;
			return n <= 3;
		}
		case D3DDECLTYPE_DEC3N: {
			const UInt32 w = *(const UInt32*)ptr;
			auto s10 = [](UInt32 v) -> float {
				const SInt32 sv = (v & 0x200u) ? (SInt32)(v | ~0x3FFu) : (SInt32)(v & 0x3FFu);
				return (std::max)(-1.0f, (float)sv / 511.0f);
			};
			out[0] = s10(w);
			out[1] = s10(w >> 10u);
			out[2] = s10(w >> 20u);
			return n <= 3;
		}
		case D3DDECLTYPE_D3DCOLOR: {
			const UInt32 c = *(const UInt32*)ptr;
			out[0] = (float)((c >> 16u) & 0xFFu) / 255.0f;
			out[1] = (float)((c >> 8u)  & 0xFFu) / 255.0f;
			out[2] = (float)(c          & 0xFFu) / 255.0f;
			if (n > 3) out[3] = (float)((c >> 24u) & 0xFFu) / 255.0f;
			return true;
		}
		default:
			return false;
		}
	}

	UInt32 DecodeColor32(const UInt8* ptr, BYTE type) {
		if (type == D3DDECLTYPE_D3DCOLOR) {
			return *(const UInt32*)ptr;
		}
		float c[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		if (!DecodeFloatN(ptr, type, 4, c)) {
			if (!DecodeFloatN(ptr, type, 3, c)) return 0xFFFFFFFFu;
		}
		auto to8 = [](float x) -> UInt32 {
			return (UInt32)std::clamp((int)(x * 255.0f + 0.5f), 0, 255);
		};
		return (to8(c[3]) << 24u) | (to8(c[0]) << 16u) | (to8(c[1]) << 8u) | to8(c[2]);
	}

	const CachedMesh* GetOrUploadMesh(const NiGeometry* geo, UInt32& budgetMeshes, UInt32& budgetBytes) {
		const NiGeometryData* gd = geo->geomData;
		const NiGeometryBufferData* data = gd ? gd->m_pkBuffData : nullptr;
		if (!data || !data->VertCount || !data->TriCount || !data->IB || !data->VBChip || !data->VertexStride || !data->StreamCount)
			return nullptr;
		if (!data->VBChip[0] || !data->VBChip[0]->VB)
			return nullptr;
		if (data->PrimitiveType != D3DPT_TRIANGLELIST && data->PrimitiveType != D3DPT_TRIANGLESTRIP)
			return nullptr;

		const MeshKey key = { data, data->VBChip[0]->VB, data->IB, data->VertCount, data->TriCount, data->BaseVertexIndex };
		auto it = sMeshCache.find(key);
		if (it != sMeshCache.end())
			return &it->second;

		// Budget check before locking
		if (budgetMeshes >= kMeshBudgetCount || budgetBytes >= kMeshBudgetBytes)
			return nullptr;

		VertLayout vl;
		if (!ExtractVertexLayout(data, vl))
			return nullptr;

		auto validElem = [&](const VertElem& e) -> bool {
			return e.stream >= 0 && (UInt32)e.stream < data->StreamCount && data->VBChip[e.stream] && data->VBChip[e.stream]->VB;
		};
		if (!validElem(vl.pos)) return nullptr;

		// Lock required unique streams
		struct StreamLock {
			IDirect3DVertexBuffer9* vb = nullptr;
			const UInt8* base = nullptr;
			UInt32 stride = 0;
			bool locked = false;
			~StreamLock() { if (locked && vb) vb->Unlock(); }
		};
		StreamLock locks[4] = {};
		const UInt32 streamCap = (std::min<UInt32>)(data->StreamCount, 4u);
		auto ensureStream = [&](const VertElem& e) -> bool {
			if (e.stream < 0) return true;
			if ((UInt32)e.stream >= streamCap || !validElem(e)) return false;
			StreamLock& sl = locks[e.stream];
			if (sl.locked) return true;
			sl.vb = data->VBChip[e.stream]->VB;
			sl.stride = data->VertexStride[e.stream];
			if (!sl.stride) return false;
			D3DVERTEXBUFFER_DESC vbd = {};
			if (FAILED(sl.vb->GetDesc(&vbd))) return false;
			const UINT startByte = data->BaseVertexIndex * sl.stride;
			const UINT lockBytes = data->VertCount * sl.stride;
			if (startByte + lockBytes > vbd.Size) return false;
			void* bits = nullptr;
			if (FAILED(sl.vb->Lock(startByte, lockBytes, &bits, D3DLOCK_READONLY)) || !bits) return false;
			sl.base = (const UInt8*)bits;
			sl.locked = true;
			return true;
		};

		if (!ensureStream(vl.pos)) return nullptr;
		if (!ensureStream(vl.norm)) vl.norm.stream = -1;
		if (!ensureStream(vl.tan))  vl.tan.stream  = -1;
		if (!ensureStream(vl.uv))   vl.uv.stream   = -1;
		if (!ensureStream(vl.col))  vl.col.stream  = -1;

		// Build vertices and compute tight object-space AABB
		const UInt32 vc = data->VertCount;
		sTmpVerts.resize(vc);
		float bmin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
		float bmax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
		const bool hasNorm = vl.norm.stream >= 0;
		const bool hasTan  = vl.tan.stream >= 0;
		const bool hasUv   = vl.uv.stream >= 0;
		const bool hasCol  = vl.col.stream >= 0;

		for (UInt32 v = 0; v < vc; v++) {
			float pos[3] = {};
			const UInt8* pPtr = locks[vl.pos.stream].base + v * locks[vl.pos.stream].stride + vl.pos.offset;
			if (!DecodeFloatN(pPtr, vl.pos.type, 3, pos)) return nullptr;
			for (int k = 0; k < 3; k++) {
				bmin[k] = (std::min)(bmin[k], pos[k]);
				bmax[k] = (std::max)(bmax[k], pos[k]);
			}

			float uv[2] = { 0.0f, 0.0f };
			if (hasUv) {
				const UInt8* uPtr = locks[vl.uv.stream].base + v * locks[vl.uv.stream].stride + vl.uv.offset;
				if (!DecodeFloatN(uPtr, vl.uv.type, 2, uv)) { uv[0] = uv[1] = 0.0f; }
			}

			float nrm[3] = { 0.0f, 0.0f, 0.0f };
			if (hasNorm) {
				const UInt8* nPtr = locks[vl.norm.stream].base + v * locks[vl.norm.stream].stride + vl.norm.offset;
				if (!DecodeFloatN(nPtr, vl.norm.type, 3, nrm)) { nrm[0] = nrm[1] = nrm[2] = 0.0f; }
			}

			float tan[3] = { 0.0f, 0.0f, 0.0f };
			float tanOk = 0.0f;
			if (hasTan) {
				const UInt8* tPtr = locks[vl.tan.stream].base + v * locks[vl.tan.stream].stride + vl.tan.offset;
				if (DecodeFloatN(tPtr, vl.tan.type, 3, tan)) tanOk = 1.0f;
			}

			const UInt32 col = hasCol
				? DecodeColor32(locks[vl.col.stream].base + v * locks[vl.col.stream].stride + vl.col.offset, vl.col.type)
				: 0xFFFFFFFFu;

			GpuWorldVertex& dst = sTmpVerts[v];
			dst.posU[0]    = pos[0]; dst.posU[1]    = pos[1]; dst.posU[2]    = pos[2]; dst.posU[3]    = uv[0];
			dst.normV[0]   = nrm[0]; dst.normV[1]   = nrm[1]; dst.normV[2]   = nrm[2]; dst.normV[3]   = uv[1];
			dst.tanSign[0] = tan[0]; dst.tanSign[1] = tan[1]; dst.tanSign[2] = tan[2]; dst.tanSign[3] = tanOk;
			dst.extra[0]   = col;    dst.extra[1]   = 0;      dst.extra[2]   = 0;      dst.extra[3]   = 0;
		}

		// Extract and unwind indices
		D3DINDEXBUFFER_DESC ibd = {};
		if (FAILED(data->IB->GetDesc(&ibd))) return nullptr;
		const bool is32 = (ibd.Format == D3DFMT_INDEX32);
		const UInt32 elemSize = is32 ? 4u : 2u;

		void* ibBits = nullptr;
		if (FAILED(data->IB->Lock(0, 0, &ibBits, D3DLOCK_READONLY)) || !ibBits)
			return nullptr;

		auto readIdx = [&](UInt32 idxPos) -> UInt32 {
			return is32 ? ((const UInt32*)ibBits)[idxPos] : (UInt32)((const UInt16*)ibBits)[idxPos];
		};

		sTmpIndices.clear();
		bool rangeBad = false;
		const UInt32 maxIbElems = ibd.Size / elemSize;

		if (data->PrimitiveType == D3DPT_TRIANGLELIST) {
			const UInt32 needed = data->TriCount * 3u;
			if (needed > maxIbElems) rangeBad = true;
			else {
				sTmpIndices.reserve(needed);
				for (UInt32 i = 0; i < data->TriCount; i++) {
					const UInt32 a = readIdx(i * 3u + 0u);
					const UInt32 b = readIdx(i * 3u + 1u);
					const UInt32 c = readIdx(i * 3u + 2u);
					if (a >= vc || b >= vc || c >= vc) { rangeBad = true; break; }
					if (a == b || b == c || a == c) continue;
					sTmpIndices.push_back(a);
					sTmpIndices.push_back(b);
					sTmpIndices.push_back(c);
				}
			}
		} else {
			UInt32 start = 0;
			const UInt32 numStrips = data->NumArrays ? data->NumArrays : 1u;
			for (UInt32 s = 0; s < numStrips && !rangeBad; s++) {
				const UInt32 len = data->ArrayLengths ? data->ArrayLengths[s] : (data->TriCount + 2u);
				if (start + len > maxIbElems) { rangeBad = true; break; }
				for (UInt32 j = 0; j + 2u < len; j++) {
					UInt32 a = readIdx(start + j + 0u);
					UInt32 b = readIdx(start + j + 1u);
					UInt32 c = readIdx(start + j + 2u);
					if (a >= vc || b >= vc || c >= vc) { rangeBad = true; break; }
					if (a == b || b == c || a == c) continue;
					if (j & 1u) std::swap(b, c);
					sTmpIndices.push_back(a);
					sTmpIndices.push_back(b);
					sTmpIndices.push_back(c);
				}
				start += len;
			}
		}
		data->IB->Unlock();

		if (rangeBad || sTmpIndices.empty()) return nullptr;

		const UInt32 ic = (UInt32)sTmpIndices.size();
		if (sVertexCursor + vc > kMaxVertices || sIndexCursor + ic > kMaxIndices) {
			// Mega-buffer full: fail cleanly this frame; next cell change resets if >75% full
			return nullptr;
		}

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		const UInt32 vBytes = vc * (UINT)sizeof(GpuWorldVertex);
		const UInt32 iBytes = ic * (UINT)sizeof(UInt32);
		if (!UploadBufferChunked(ext, sVertexBuf, sVertexCursor * sizeof(GpuWorldVertex), sTmpVerts.data(), vBytes) ||
			!UploadBufferChunked(ext, sIndexBuf, sIndexCursor * sizeof(UInt32), sTmpIndices.data(), iBytes)) {
			return nullptr;
		}

		CachedMesh cm = {};
		cm.firstIndex   = sIndexCursor;
		cm.indexCount   = ic;
		cm.vertexOffset = sVertexCursor;
		cm.bmin[0] = bmin[0]; cm.bmin[1] = bmin[1]; cm.bmin[2] = bmin[2];
		cm.bmax[0] = bmax[0]; cm.bmax[1] = bmax[1]; cm.bmax[2] = bmax[2];
		cm.hasTangent   = hasTan;

		sVertexCursor += vc;
		sIndexCursor  += ic;
		budgetMeshes++;
		budgetBytes += vBytes + iBytes;

		auto inserted = sMeshCache.emplace(key, cm);
		Stats.cachedMeshes = (unsigned)sMeshCache.size();
		return &inserted.first->second;
	}

	bool HangsOnSkeleton(const NiGeometry* geometry) {
		const NiNode* node = geometry->m_parent;
		for (int depth = 0; node && depth < 32; ++depth, node = node->m_parent) {
			if (node->m_pcName && !_strnicmp(node->m_pcName, "Bip01", 5)) return true;
		}
		return false;
	}

	// Claims ONLY Opt (0xFC/0xFD), Lit (0x95..0xC2, 0xFB, 0xFE..0x12B except 0x102), and non-glow many-lamp (0xC3..0xD6).
	// NEVER claims light-only AD passes (0xD7..0xFA).
	bool IsClaimablePassId(UInt16 id) {
		if (id == 0xFCu || id == 0xFDu) return true;
		if (id >= 0xC3u && id <= 0xD6u) return true;
		if ((id >= 0x95u && id <= 0xC2u) || id == 0xFBu || (id >= 0xFEu && id <= 0x12Bu && id != 0x102u)) return true;
		return false;
	}

	bool RegisterSourceTexture(NiSourceTexture* tex, UINT& outSlot) {
		outSlot = 0;
		if (!tex) return false;
		NiDX9TextureData* rd = tex->GetDX9RendererData();
		if (!rd || !rd->dTexture) return false;
		if (FAILED(sBindless->RegisterTexture(rd->dTexture, FALSE, &outSlot)) || outSlot == 0u)
			return false;
		if (outSlot > sTextureSlots) {
			sTextureSlots = outSlot;
			Stats.textureSlots = sTextureSlots;
		}
		return true;
	}

	bool TryClaimPass(const UInt8* pass, UInt16 passId, UInt32& budgetMeshes, UInt32& budgetBytes, const bool isExterior) {
		if (!pass || !pass[7]) { sFallbackCount++; return false; } // require first-pass
		const UInt8* geometryPtr = *(const UInt8* const*)pass;
		if (!geometryPtr) { sFallbackCount++; return false; }

		const UInt32 vt = *(const UInt32*)geometryPtr;
		if (vt != kVtblTriShape && vt != kVtblTriStrips) { sFallbackCount++; return false; }

		NiGeometry* g = (NiGeometry*)geometryPtr;
		if (g->skinInstance) { sFallbackCount++; return false; }

		const NiGeometryData* gd = g->geomData;
		const UInt32 dvt = gd ? *(const UInt32*)gd : 0u;
		if (dvt != kVtblTriShapeData && dvt != kVtblTriStripsData) { sFallbackCount++; return false; }

		const UInt8* prop = (const UInt8*)g->propertyState.m_spShadeProperty;
		if (!prop || *(const UInt32*)prop != kVtblPPLighting || !g->shader || *(const UInt32*)g->shader != kVtblShadowLight) {
			sFallbackCount++; return false;
		}

		const BSShaderPPLightingProperty* pp = (const BSShaderPPLightingProperty*)prop;
		if (pp->fAlpha != 1.0f || pp->fFadeAlpha != 1.0f || pp->fDepthBias != 0.0f) { sFallbackCount++; return false; }

		const NiAlphaProperty* alpha = g->propertyState.m_spAlphaProperty;
		if (alpha && (alpha->flags & NiAlphaProperty::ALPHA_BLEND_MASK)) { sFallbackCount++; return false; }
		if (alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK)) {
			const UInt16 func = (UInt16)((alpha->flags >> 10) & 7u);
			if (func != 4u && func != 6u) { sFallbackCount++; return false; }
		}

		const UInt32 fl0 = pp->ulFlags[0];
		const UInt32 fl1 = pp->ulFlags[1];
		if ((fl0 & 0x80000000u) == 0u || (fl1 & 0x00000001u) == 0u) { sFallbackCount++; return false; } // require ZBuffer_Test & ZBuffer_Write

		constexpr UInt32 kEnvMapped = (1u << BSSP_ENVIRONMENT_MAPPING) | (1u << BSSP_EYE_ENVIRONMENT_MAPPING) | (1u << BSSP_WINDOW_ENVIRONMENT_MAPPING);
		constexpr UInt32 kSkipFlags0 = BSShaderProperty::Parallax_Shader | BSShaderProperty::Parallax_Occlusion |
			BSShaderProperty::Model_Space_Normals | BSShaderProperty::FaceGen | BSShaderProperty::Hair | BSShaderProperty::Landscape | BSShaderProperty::Tree_Billboard |
			(1u << BSSP_DECAL) | (1u << BSSP_DYNAMIC_DECAL) | 0x00000002u | 0x00000008u | 0x00000040u | 0x00080000u |
			(1u << BSSP_REFRACTION) | (1u << BSSP_FIRE_REFRACTION) | kEnvMapped;
		if (fl0 & kSkipFlags0) { sFallbackCount++; return false; }

		constexpr UInt32 kSkipFlags1 = 0x00000002u | 0x00000004u | 0x00000040u | 0x00008000u | 0x00100000u;
		if (fl1 & kSkipFlags1) { sFallbackCount++; return false; }

		// Skip glow-mapped and multi-stage textured meshes (textures slots 2..5)
		NiSourceTexture** const* tex = pp->ppTextures;
		if (!tex[0] || !*tex[0]) { sFallbackCount++; return false; }
		if ((tex[2] && *tex[2]) || (tex[3] && *tex[3]) || (tex[4] && *tex[4]) || (tex[5] && *tex[5])) { sFallbackCount++; return false; }

		NiSourceTexture* diffuseTex = *tex[0];
		if (SkipMaterialOf && SkipMaterialOf(g, diffuseTex)) { sFallbackCount++; return false; }
		if (HangsOnSkeleton(g)) { sFallbackCount++; return false; }

		if (sInstances.size() >= kMaxInstances) { sFallbackCount++; return false; }

		UINT diffSlot = 0;
		if (!RegisterSourceTexture(diffuseTex, diffSlot)) { sFallbackCount++; return false; }

		UINT normSlot = 0;
		NiSourceTexture* normTex = (tex[1] && *tex[1])
			? *tex[1]
			: *(NiSourceTexture* const*)((fl0 & 0x80u) ? kDefaultNormalGloss : kDefaultNormalMap);
		if (normTex) RegisterSourceTexture(normTex, normSlot);

		const CachedMesh* mesh = GetOrUploadMesh(g, budgetMeshes, budgetBytes);
		if (!mesh) { sFallbackCount++; return false; }

		const NiTransform& xf = g->m_worldTransform;
		const float sc = xf.scale;
		const auto& r = xf.rot.data;
		const float det =
			r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
			r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
			r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);

		const NiStencilProperty* stencil = (const NiStencilProperty*)g->propertyState.m_spStencilProperty;
		const bool drawCw = stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_CW;
		const bool flippedWinding = ((det * sc) < 0.0f) != drawCw;
		const bool twoSided = (stencil && stencil->GetDrawMode() == NiStencilProperty::DRAW_BOTH) || ((fl1 & 0x10u) != 0u) || flippedWinding;
		const bool alphaTest = alpha && (alpha->flags & NiAlphaProperty::TEST_ENABLE_MASK) != 0u;
		const float alphaRef = alphaTest ? (float)alpha->alphaTestRef / 255.0f : 0.0f;

		const bool hasSun = isExterior;
		const bool isSpecular = (fl0 & BSShaderProperty::Specular) != 0u;

		const UInt32 clampNi = *(const UInt32*)(prop + 0xD8);
		const bool clampU = (clampNi & 2u) == 0u;
		const bool clampV = (clampNi & 1u) == 0u;
		const bool hasVColor = (fl1 & BSShaderProperty::Vertex_Colors) != 0u;
		const bool noHighlight = CapturedNormals::NoHighlightFlag && CapturedNormals::PtCodesCompiled && !isSpecular;

		UInt32 flags = 0u;
		if (twoSided)    flags |= kFlagTwoSided;
		if (alphaTest)   flags |= kFlagAlphaTest;
		if (isSpecular)  flags |= kFlagSpecular;
		if (hasSun)      flags |= kFlagHasSun;
		if (clampU)      flags |= kFlagClampU;
		if (clampV)      flags |= kFlagClampV;
		if (mesh->hasTangent) flags |= kFlagHasTangent;
		if (noHighlight) flags |= kFlagNoHighlight;
		if (hasVColor)   flags |= kFlagHasVColor;
		if (isExterior)  flags |= kFlagIsExterior;
		flags |= (1u << 8u); // materialClass = 1 (world object)

		GpuWorldInstance inst = {};
		inst.row0[0] = xf.rot.data[0][0] * sc; inst.row0[1] = xf.rot.data[0][1] * sc; inst.row0[2] = xf.rot.data[0][2] * sc;
		inst.row0[3] = (float)((double)xf.pos.x - sCamOrigin[0]);
		inst.row1[0] = xf.rot.data[1][0] * sc; inst.row1[1] = xf.rot.data[1][1] * sc; inst.row1[2] = xf.rot.data[1][2] * sc;
		inst.row1[3] = (float)((double)xf.pos.y - sCamOrigin[1]);
		inst.row2[0] = xf.rot.data[2][0] * sc; inst.row2[1] = xf.rot.data[2][1] * sc; inst.row2[2] = xf.rot.data[2][2] * sc;
		inst.row2[3] = (float)((double)xf.pos.z - sCamOrigin[2]);

		inst.bmin[0] = mesh->bmin[0]; inst.bmin[1] = mesh->bmin[1]; inst.bmin[2] = mesh->bmin[2]; inst.bmin[3] = alphaRef;
		inst.bmax[0] = mesh->bmax[0]; inst.bmax[1] = mesh->bmax[1]; inst.bmax[2] = mesh->bmax[2];
		inst.bmax[3] = SpecFadeOf ? SpecFadeOf(g) : 1.0f;

		inst.geom[0] = mesh->firstIndex;
		inst.geom[1] = mesh->indexCount;
		inst.geom[2] = mesh->vertexOffset;
		inst.geom[3] = flags;

		inst.tex[0] = diffSlot;
		inst.tex[1] = normSlot;

		const NiMaterialProperty* mat = (const NiMaterialProperty*)g->propertyState.m_spMaterialProperty;
		if (mat) {
			inst.matParams[2]  = mat->emit.r * mat->fEmitMult;
			inst.matParams[3]  = mat->emit.g * mat->fEmitMult;
			inst.matParams2[0] = mat->emit.b * mat->fEmitMult;
			inst.matParams2[1] = 0.04f;
			inst.matParams2[2] = mat->fShine;
		} else {
			inst.matParams2[1] = 0.04f;
			inst.matParams2[2] = 10.0f;
		}

		// Mark claimed object in DeferredRenderer right before committing instance so no early return leaves it marked
		if (!DeferredRenderer::Marked(g, true)) { sFallbackCount++; return false; }
		if (DeferredRenderer::PlainOf)
			*DeferredRenderer::PlainOf = !isSpecular && !DeferredRenderer::SheenCompiled();

		sInstances.push_back(inst);
		sClaimedPasses.insert(pass);
		sClaimedCount++;
		(void)passId;
		return true;
	}

	void BuildCameraRelVP(const NiCamera* cam, const D3DXMATRIX& proj, D3DXMATRIX& out) {
		const NiMatrix33& axes = cam->m_worldTransform.rot;
		D3DXMATRIX view;
		D3DXMatrixIdentity(&view);
		// View columns: side, up, fwd (matching RenderManager::SetupSceneCamera, zero translation -> camera-relative input)
		for (int r = 0; r < 3; r++) {
			view.m[r][0] = axes.data[r][2]; // side
			view.m[r][1] = axes.data[r][1]; // up
			view.m[r][2] = axes.data[r][0]; // fwd
		}
		D3DXMatrixMultiply(&out, &view, &proj);
	}

	void NormalizePlane(const float in[4], float out[4]) {
		const float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
		const float inv = len > 1e-8f ? 1.0f / len : 0.0f;
		out[0] = in[0] * inv; out[1] = in[1] * inv; out[2] = in[2] * inv; out[3] = in[3] * inv;
	}

	void ComputePyramid(UINT rectW, UINT rectH, Occlusion::MipLayout out[kHizLevels], UINT& totalElems) {
		UINT w = (std::max)(1u, (rectW + 7u) / 8u);
		UINT h = (std::max)(1u, (rectH + 7u) / 8u);
		UINT off = 0u;
		for (UINT k = 0; k < kHizLevels; k++) {
			out[k] = { off, w, h };
			off += w * h;
			w = (std::max)(1u, (w + 1u) / 2u);
			h = (std::max)(1u, (h + 1u) / 2u);
		}
		totalElems = off;
	}

	void PollReadback() {
		if (!sReadback) return;
		const int oldest = (int)((sFrameCounter + 1u) & 3u);
		if (!sRbPending[oldest] || !sStatsRb[oldest]) return;

		UInt32 counts[kStatsBytes / 4] = {};
		if (sReadback->TryReadback(sStatsRb[oldest], 0, kStatsBytes, counts) == S_OK) {
			sRbPending[oldest] = false;
			Stats.pass1Back     = counts[0];
			Stats.pass1TwoSided = counts[1];
			Stats.pass2Back     = counts[3];
			Stats.pass2TwoSided = counts[4];
			Stats.frustumCulled = counts[5];
			Stats.hizOccluded   = counts[6];
		}
	}

} // namespace

void BeginFrame(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world) {
	Active = false;
	sInstances.clear();
	sClaimedPasses.clear();
	sClaimedCount = 0;
	sFallbackCount = 0;

	RefreshSettings();
	TwoPass = sTwoPass;
	DebugMode = sDebugMode;
	Stats.active = false;

	if (!sWanted || !world || first != 1u || last != 0x25Bu || group >= 0) return;
	if (!dev || !accumulator || !TheRenderManager || !TheShaderManager) return;
	if (!DeferredRenderer::Live || !DeferredRenderer::GBufferV2()) return;
	if (OnePassDepth::Mode != 0) return;
	if (!CapturedNormals::Live || !CapturedNormals::AlbedoDrawSurface() ||
		!CapturedNormals::MaterialDrawSurface() || !CapturedNormals::DrawSurface()) return;

	const bool isExterior = TheShaderManager->GameState.isExterior;
	if (isExterior && !DeferredRenderer::SunRuns()) return;
	if (!WorldSceneGraph || !WorldSceneGraph->camera) return;

	const UInt8* acc = (const UInt8*)accumulator;
	if (*(const UInt32*)(acc + 0x19C) != 0u || acc[0x164] || acc[0x165]) return;

	if (!EnsureInitialized()) return;

	// Reset mega-pools cleanly on cell transitions once capacity crosses 75%
	TESObjectCELL* cell = Player ? Player->parentCell : nullptr;
	if (cell != sLastCell) {
		sLastCell = cell;
		if (sVertexCursor > (kMaxVertices * 3u) / 4u || sIndexCursor > (kMaxIndices * 3u) / 4u || sTextureSlots > 6144u) {
			ResetPools();
		}
	}

	const NiPoint3& camPos = WorldSceneGraph->camera->m_worldTransform.pos;
	sCamOrigin[0] = camPos.x;
	sCamOrigin[1] = camPos.y;
	sCamOrigin[2] = camPos.z;

	UInt32 budgetMeshes = 0;
	UInt32 budgetBytes  = 0;

	const UInt32 count = *(const UInt32*)(acc + 0x18C);
	for (UInt32 r = 0; r < count && r < 2u; r++) {
		UInt8* renderer = *(UInt8* const*)(acc + 0x174 + 4u * r);
		if (!renderer) continue;
		PassSort::PassIdNode* list = (PassSort::PassIdNode*)(renderer + 0x2C);
		if (!list->next && !list->id) continue;
		for (PassSort::PassIdNode* p = list; p; p = p->next) {
			if (!IsClaimablePassId(p->id)) continue;
			UInt32 index = 0;
			if (!(UInt8)ThisCall(0x00853130, renderer + 0x0C, (UInt32)p->id, &index)) continue;
			UInt8* grp = *(UInt8**)(renderer + 8) + index * 0x68u;
			for (unsigned b = 0; b < 5u; b++) {
				for (UInt32* node = *(UInt32**)(grp + b * 0x14u + 4u); node; node = (UInt32*)node[0]) {
					const UInt8* pass = (const UInt8*)node[2];
					if (!pass) continue;
					TryClaimPass(pass, p->id, budgetMeshes, budgetBytes, isExterior);
				}
			}
		}
	}

	Active = !sInstances.empty();
	Stats.claimed        = sClaimedCount;
	Stats.fallbackPasses = sFallbackCount;
	Stats.cachedMeshes   = (unsigned)sMeshCache.size();
	Stats.textureSlots   = sTextureSlots;
	Stats.active         = Active;
}

void EndList() {
	Active = false;
	sClaimedPasses.clear();
}

bool ShouldSkipPass(const void* pass) {
	if (!Active || !pass) return false;
	return sClaimedPasses.count(pass) != 0;
}

void RenderWorld(IDirect3DDevice9* dev) {
	if (!Active || sInstances.empty() || !sReady || !CapturedNormals::InSpan || !dev) return;

	ComPtr<IDirect3DSurface9> rt0, ds;
	if (FAILED(dev->GetRenderTarget(0, &rt0.ptr)) || !rt0.ptr) { Active = false; sClaimedPasses.clear(); return; }
	if (FAILED(dev->GetDepthStencilSurface(&ds.ptr)) || !ds.ptr) { Active = false; sClaimedPasses.clear(); return; }

	IDirect3DSurface9* rt1 = CapturedNormals::AlbedoDrawSurface();
	IDirect3DSurface9* rt2 = CapturedNormals::MaterialDrawSurface();
	IDirect3DSurface9* rt3 = CapturedNormals::DrawSurface();
	if (!rt1 || !rt2 || !rt3) { Active = false; sClaimedPasses.clear(); return; }

	D3DSURFACE_DESC d0 = {}, d1 = {};
	if (FAILED(rt0.ptr->GetDesc(&d0)) || FAILED(rt1->GetDesc(&d1)) ||
		d0.Width != d1.Width || d0.Height != d1.Height || d0.MultiSampleType != d1.MultiSampleType) {
		Active = false;
		sClaimedPasses.clear();
		return;
	}

	D3DVIEWPORT9 sceneVp = {};
	RenderRect::ResolveSceneViewport(dev, false, false, sceneVp);
	const UINT activeX = sceneVp.X;
	const UINT activeY = sceneVp.Y;
	const UINT activeW = sceneVp.Width  ? sceneVp.Width  : d0.Width;
	const UINT activeH = sceneVp.Height ? sceneVp.Height : d0.Height;
	if (!activeW || !activeH) return;

	const bool reversed = TheRenderManager->IsReversedDepth();
	NiCamera* cam = WorldSceneGraph ? WorldSceneGraph->camera : nullptr;
	if (!cam) { Active = false; sClaimedPasses.clear(); return; }

	D3DXMATRIX camRelVP;
	BuildCameraRelVP(cam, NiDX9Renderer::GetSingleton()->projMatrix, camRelVP);

	GpuWorldFrame frame = {};
	for (int c = 0; c < 4; c++) {
		frame.vpRows[c][0] = camRelVP.m[0][c];
		frame.vpRows[c][1] = camRelVP.m[1][c];
		frame.vpRows[c][2] = camRelVP.m[2][c];
		frame.vpRows[c][3] = camRelVP.m[3][c];
	}

	// Frustum planes (left, right, bottom, top, near, far)
	const float pL[4] = { frame.vpRows[3][0] + frame.vpRows[0][0], frame.vpRows[3][1] + frame.vpRows[0][1], frame.vpRows[3][2] + frame.vpRows[0][2], frame.vpRows[3][3] + frame.vpRows[0][3] };
	const float pR[4] = { frame.vpRows[3][0] - frame.vpRows[0][0], frame.vpRows[3][1] - frame.vpRows[0][1], frame.vpRows[3][2] - frame.vpRows[0][2], frame.vpRows[3][3] - frame.vpRows[0][3] };
	const float pB[4] = { frame.vpRows[3][0] + frame.vpRows[1][0], frame.vpRows[3][1] + frame.vpRows[1][1], frame.vpRows[3][2] + frame.vpRows[1][2], frame.vpRows[3][3] + frame.vpRows[1][3] };
	const float pT[4] = { frame.vpRows[3][0] - frame.vpRows[1][0], frame.vpRows[3][1] - frame.vpRows[1][1], frame.vpRows[3][2] - frame.vpRows[1][2], frame.vpRows[3][3] - frame.vpRows[1][3] };
	const float pZ0[4] = { frame.vpRows[2][0], frame.vpRows[2][1], frame.vpRows[2][2], frame.vpRows[2][3] };
	const float pZ1[4] = { frame.vpRows[3][0] - frame.vpRows[2][0], frame.vpRows[3][1] - frame.vpRows[2][1], frame.vpRows[3][2] - frame.vpRows[2][2], frame.vpRows[3][3] - frame.vpRows[2][3] };
	NormalizePlane(pL, frame.frustumPlanes[0]);
	NormalizePlane(pR, frame.frustumPlanes[1]);
	NormalizePlane(pB, frame.frustumPlanes[2]);
	NormalizePlane(pT, frame.frustumPlanes[3]);
	NormalizePlane(reversed ? pZ1 : pZ0, frame.frustumPlanes[4]); // near
	NormalizePlane(reversed ? pZ0 : pZ1, frame.frustumPlanes[5]); // far

	// Prev-frame Hi-Z reprojection (mirrors GpuGrass.cpp:610-620)
	Occlusion::GpuHizInfo prevHiz = {};
	Occlusion::GetPrevGpuHiz(sCamOrigin, prevHiz);
	if (prevHiz.active) {
		const auto& pv = prevHiz.prevView;
		const float w0 = (float)prevHiz.lvl[0].w, h0 = (float)prevHiz.lvl[0].h;
		const float fu = w0 / (pv.r - pv.l), fv = h0 / (pv.t - pv.b);
		frame.hizOrigin[0] = prevHiz.camDelta[0]; frame.hizOrigin[1] = prevHiz.camDelta[1]; frame.hizOrigin[2] = prevHiz.camDelta[2]; frame.hizOrigin[3] = 1.0f;
		frame.hizSide[0]   = pv.side[0] * fu; frame.hizSide[1] = pv.side[1] * fu; frame.hizSide[2] = pv.side[2] * fu; frame.hizSide[3] = -pv.l * fu;
		frame.hizUp[0]     = pv.up[0] * (-fv); frame.hizUp[1] = pv.up[1] * (-fv); frame.hizUp[2] = pv.up[2] * (-fv); frame.hizUp[3] = pv.t * fv;
		frame.hizFwd[0]    = pv.fwd[0]; frame.hizFwd[1] = pv.fwd[1]; frame.hizFwd[2] = pv.fwd[2]; frame.hizFwd[3] = pv.n;
		frame.hizDim[0]    = w0; frame.hizDim[1] = h0;
		for (UINT k = 0; k < kHizLevels; k++) {
			frame.prevHizLvl[k][0] = prevHiz.lvl[k].off;
			frame.prevHizLvl[k][1] = prevHiz.lvl[k].w;
			frame.prevHizLvl[k][2] = prevHiz.lvl[k].h;
		}
	} else {
		frame.hizFwd[3] = cam->Frustum.Near;
	}

	Occlusion::MipLayout curLvl[kHizLevels] = {};
	UINT midElems = 0;
	ComputePyramid(activeW, activeH, curLvl, midElems);
	if (!EnsureMidHizCapacity(midElems)) { Active = false; sClaimedPasses.clear(); return; }

	frame.hizDim[2] = (float)curLvl[0].w;
	frame.hizDim[3] = (float)curLvl[0].h;
	for (UINT k = 0; k < kHizLevels; k++) {
		frame.curHizLvl[k][0] = curLvl[k].off;
		frame.curHizLvl[k][1] = curLvl[k].w;
		frame.curHizLvl[k][2] = curLvl[k].h;
	}

	// Lighting, ambient, sky SH, and fog constants
	const PBRShaders* pbr = TheShaderManager->Shaders.PBR;
	const SkyShaders* sky = TheShaderManager->Shaders.Sky;
	const float gamma = (std::max)(LinearScene::Gamma, 1.0f);
	const float invGamma = 1.0f / gamma;

	if (pbr) {
		frame.ambientColor[0] = PBRShaders::IblAmbient.x;
		frame.ambientColor[1] = PBRShaders::IblAmbient.y;
		frame.ambientColor[2] = PBRShaders::IblAmbient.z;
	} else {
		const D3DXVECTOR4& sunAmb = TheShaderManager->ShaderConst.sunAmbient;
		frame.ambientColor[0] = (gamma > 1.0f) ? powf((std::max)(sunAmb.x, 0.0f), gamma) : sunAmb.x;
		frame.ambientColor[1] = (gamma > 1.0f) ? powf((std::max)(sunAmb.y, 0.0f), gamma) : sunAmb.y;
		frame.ambientColor[2] = (gamma > 1.0f) ? powf((std::max)(sunAmb.z, 0.0f), gamma) : sunAmb.z;
	}
	frame.ambientColor[3] = gamma;

	float fogCols[4] = {};
	const bool fogOn = DeferredFog::Params(fogCols);
	const D3DXVECTOR4& fogDist = TheShaderManager->ShaderConst.fogData;
	frame.fogColor[0] = fogCols[0]; frame.fogColor[1] = fogCols[1]; frame.fogColor[2] = fogCols[2];
	frame.fogColor[3] = fogOn ? 1.0f : 0.0f;
	frame.fogParams[0] = fogDist.x;
	frame.fogParams[1] = 1.0f / (std::max)(fogDist.y - fogDist.x, 1.0e-3f);
	frame.fogParams[2] = (std::max)(fogDist.w, 1.0e-4f);
	frame.fogParams[3] = invGamma;

	if (sky) {
		for (int i = 0; i < 9; i++) {
			frame.skySH[i][0] = sky->Constants.IrradianceObjects[i].x;
			frame.skySH[i][1] = sky->Constants.IrradianceObjects[i].y;
			frame.skySH[i][2] = sky->Constants.IrradianceObjects[i].z;
			frame.skySH[i][3] = sky->Constants.IrradianceObjects[i].w;
		}
	}

	const D3DXVECTOR4& sd = TheShaderManager->ShaderConst.SunDir;
	frame.sunDir[0] = sd.x; frame.sunDir[1] = sd.y; frame.sunDir[2] = sd.z;
	frame.sunDir[3] = pbr ? pbr->Constants.LinearScales.z : 1.0f;

	const UINT instCount = (UINT)sInstances.size();
	frame.misc[0] = (float)instCount;
	frame.misc[1] = (float)DebugMode;
	frame.misc[2] = LinearScene::Linear ? 1.0f : 0.0f;
	frame.misc[3] = DeferredRenderer::SheenCompiled() ? DeferredRenderer::SheenFloor : 0.0f;

	frame.misc2[0] = 1.0f;
	frame.misc2[1] = pbr && pbr->Constants.Data.y > 0.0f ? pbr->Constants.Data.y : 1.0f;
	const bool runTwoPass = TwoPass && reversed && TheTextureManager && TheTextureManager->DepthTexture;
	frame.misc2[2] = runTwoPass ? 1.0f : 0.0f;
	frame.misc2[3] = (float)kMaxInstances;

	frame.viewport[0] = (float)activeW;
	frame.viewport[1] = (float)activeH;
	frame.viewport[2] = (float)d0.Width;
	frame.viewport[3] = (float)d0.Height;

	ID3D9NvrExt* ext = DxvkCompute::Extension();
	const UInt32 zeros[kStatsBytes / 4] = {};
	if (!UploadBufferChunked(ext, sFrameBuf, 0, &frame, sizeof(frame)) ||
		!UploadBufferChunked(ext, sInstanceBuf, 0, sInstances.data(), instCount * sizeof(GpuWorldInstance)) ||
		!UploadBufferChunked(ext, sCountBuf, 0, zeros, kStatsBytes)) {
		Active = false;
		sClaimedPasses.clear();
		return;
	}

	ID3D9NvrExtBuffer* prevHizBuf = (prevHiz.active && prevHiz.buf) ? prevHiz.buf : sDummyHizBuf;
	const NVR_EXT_RESOURCE_BINDING cullBindings[] = {
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sFrameBuf,    0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, sInstanceBuf, 0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_STORAGE_BUFFER, prevHizBuf,   0, 0, 0, FALSE },
		{ 3, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf,   0, 0, 0, FALSE },
		{ 4, NVR_EXT_BIND_STORAGE_BUFFER, sIndirectBuf, 0, 0, 0, FALSE },
		{ 5, NVR_EXT_BIND_STORAGE_BUFFER, sCountBuf,    0, 0, 0, FALSE },
		{ 6, NVR_EXT_BIND_STORAGE_BUFFER, sRejectedBuf, 0, 0, 0, FALSE },
	};

	// Pass 1 cull
	{
		NVR_EXT_DISPATCH_DESC dd = {};
		dd.pPipeline    = sCull1Pipe;
		dd.BindingCount = _countof(cullBindings);
		dd.pBindings    = cullBindings;
		dd.GroupsX      = (instCount + 63u) / 64u;
		dd.GroupsY      = 1u;
		dd.GroupsZ      = 1u;
		ext->Dispatch(&dd);
	}

	// Common graphics draw setup
	NVR_EXT_DEPTH_STENCIL dsDesc = {};
	dsDesc.pResource        = ds.ptr;
	dsDesc.DepthTest        = TRUE;
	dsDesc.DepthWrite       = TRUE;
	dsDesc.DepthCompare     = reversed ? NVR_EXT_COMPARE_GREATER_EQUAL : NVR_EXT_COMPARE_LESS_EQUAL;
	dsDesc.StencilReadMask  = 0xFFu;
	dsDesc.StencilWriteMask = 0xFFu;

	NVR_EXT_BINDLESS_DRAW_DESC drawDesc = {};
	drawDesc.pPipeline          = sDrawPipe;
	drawDesc.TargetCount        = 4u;
	drawDesc.Targets[0]         = { rt0.ptr, 0, 0, FALSE };
	drawDesc.Targets[1]         = { rt1,     0, 0, FALSE };
	drawDesc.Targets[2]         = { rt2,     0, 0, FALSE };
	drawDesc.Targets[3]         = { rt3,     0, 0, FALSE };
	drawDesc.pDepthStencil      = &dsDesc;
	drawDesc.ViewportX          = (INT)activeX;
	drawDesc.ViewportY          = (INT)activeY;
	drawDesc.ViewportWidth      = activeW;
	drawDesc.ViewportHeight     = activeH;
	drawDesc.Multisample        = (d0.MultiSampleType != D3DMULTISAMPLE_NONE) ? TRUE : FALSE;
	drawDesc.StorageBufferCount = 3u;
	drawDesc.pStorageBuffers[0] = sFrameBuf;
	drawDesc.pStorageBuffers[1] = sInstanceBuf;
	drawDesc.pStorageBuffers[2] = sVertexBuf;
	drawDesc.pIndexBuffer       = sIndexBuf;
	drawDesc.pIndirectArgs      = sIndirectBuf;
	drawDesc.IndirectStride     = sizeof(DrawIndexedIndirectCmd);
	drawDesc.pCountBuffer       = sCountBuf;
	drawDesc.MaxDrawCount       = kMaxInstances;

	// Pass 1 draw (region 0 back-culled, region 1 two-sided)
	const UInt32 push1[4] = { 1u, 0u, 0u, 0u };
	drawDesc.pPushData    = push1;
	drawDesc.PushDataSize = sizeof(push1);

	drawDesc.CullMode       = NVR_EXT_CULL_BACK;
	drawDesc.IndirectOffset = 0u;
	drawDesc.CountOffset    = 0u;
	sBindless->DrawBindlessIndirectCount(&drawDesc);

	drawDesc.CullMode       = NVR_EXT_CULL_NONE;
	drawDesc.IndirectOffset = kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
	drawDesc.CountOffset    = 4u;
	sBindless->DrawBindlessIndirectCount(&drawDesc);

	// Pass 2: resolve current depth -> build mid-frame Hi-Z -> recover disoccluded -> draw
	if (runTwoPass) {
		IDirect3DTexture9* depthTex = TheTextureManager->DepthTexture;
		TheRenderManager->ResolveDepthBuffer(depthTex);

		const UInt32 hizBasePush[4] = { activeW, activeH, curLvl[0].w, curLvl[0].h };
		const NVR_EXT_RESOURCE_BINDING hb[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  depthTex,   0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
		};
		NVR_EXT_DISPATCH_DESC dBase = {};
		dBase.pPipeline    = sHizBasePipe;
		dBase.BindingCount = _countof(hb);
		dBase.pBindings    = hb;
		dBase.pPushData    = hizBasePush;
		dBase.PushDataSize = sizeof(hizBasePush);
		dBase.GroupsX      = curLvl[0].w;
		dBase.GroupsY      = curLvl[0].h;
		dBase.GroupsZ      = 1u;
		ext->Dispatch(&dBase);

		const NVR_EXT_RESOURCE_BINDING hm[] = {
			{ 0, NVR_EXT_BIND_STORAGE_BUFFER, sMidHizBuf, 0, 0, 0, FALSE },
		};
		for (UINT L = 1u; L < kHizLevels; L++) {
			const UInt32 mipPush[8] = {
				curLvl[L - 1u].off, curLvl[L - 1u].w, curLvl[L - 1u].h, 0u,
				curLvl[L].off,      curLvl[L].w,      curLvl[L].h,      0u
			};
			NVR_EXT_DISPATCH_DESC dMip = {};
			dMip.pPipeline    = sHizMipPipe;
			dMip.BindingCount = _countof(hm);
			dMip.pBindings    = hm;
			dMip.pPushData    = mipPush;
			dMip.PushDataSize = sizeof(mipPush);
			dMip.GroupsX      = (curLvl[L].w + 7u) / 8u;
			dMip.GroupsY      = (curLvl[L].h + 7u) / 8u;
			dMip.GroupsZ      = 1u;
			ext->Dispatch(&dMip);
		}

		// Pass 2 cull
		{
			NVR_EXT_DISPATCH_DESC dd2 = {};
			dd2.pPipeline    = sCull2Pipe;
			dd2.BindingCount = _countof(cullBindings);
			dd2.pBindings    = cullBindings;
			dd2.GroupsX      = (instCount + 63u) / 64u;
			dd2.GroupsY      = 1u;
			dd2.GroupsZ      = 1u;
			ext->Dispatch(&dd2);
		}

		// Pass 2 draw (region 2 back-culled, region 3 two-sided)
		const UInt32 push2[4] = { 2u, 0u, 0u, 0u };
		drawDesc.pPushData    = push2;
		drawDesc.PushDataSize = sizeof(push2);

		drawDesc.CullMode       = NVR_EXT_CULL_BACK;
		drawDesc.IndirectOffset = 2u * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
		drawDesc.CountOffset    = 12u;
		sBindless->DrawBindlessIndirectCount(&drawDesc);

		drawDesc.CullMode       = NVR_EXT_CULL_NONE;
		drawDesc.IndirectOffset = 3u * kMaxInstances * (UINT)sizeof(DrawIndexedIndirectCmd);
		drawDesc.CountOffset    = 16u;
		sBindless->DrawBindlessIndirectCount(&drawDesc);
	}

	// Notify CapturedNormals that all three G-buffer targets were populated cleanly
	CapturedNormals::Drawn         = true;
	CapturedNormals::MaterialDrawn = true;
	CapturedNormals::AlbedoDrawn   = true;

	// Queue non-blocking async readback of GPU cull counters
	if (sReadback) {
		PollReadback();
		const int slot = (int)(sFrameCounter & 3u);
		if (sStatsRb[slot]) {
			if (SUCCEEDED(sReadback->CopyToReadback(sStatsRb[slot], 0, sCountBuf, 0, kStatsBytes)))
				sRbPending[slot] = true;
		}
		sFrameCounter++;
	}
}

void OnFrameEnd() {
	if (sReadback) PollReadback();
	if (GpuTimer::Enabled && Stats.active) {
		static UInt32 logFrames = 0;
		if (++logFrames >= 240u) {
			logFrames = 0;
			Logger::Log("GPU DRIVEN WORLD: claimed=%u (p1Back=%u p1Two=%u p2Back=%u p2Two=%u, frustum=%u hiz=%u), meshes=%u, texSlots=%u, fallback=%u",
				Stats.claimed, Stats.pass1Back, Stats.pass1TwoSided, Stats.pass2Back, Stats.pass2TwoSided,
				Stats.frustumCulled, Stats.hizOccluded, Stats.cachedMeshes, Stats.textureSlots, Stats.fallbackPasses);
		}
	}
}

void ReleaseResources() {
	Active = false;
	sInstances.clear();
	sClaimedPasses.clear();
	sMeshCache.clear();
	sVertexCursor = 0;
	sIndexCursor  = 0;
	sTextureSlots = 0;
	sLastCell     = nullptr;

	for (int i = 0; i < 4; i++) {
		DxvkCompute::Drop(sStatsRb[i]);
		sRbPending[i] = false;
	}
	DxvkCompute::Drop(sVertexBuf);
	DxvkCompute::Drop(sIndexBuf);
	DxvkCompute::Drop(sInstanceBuf);
	DxvkCompute::Drop(sFrameBuf);
	DxvkCompute::Drop(sIndirectBuf);
	DxvkCompute::Drop(sCountBuf);
	DxvkCompute::Drop(sRejectedBuf);
	DxvkCompute::Drop(sMidHizBuf);
	sMidHizElems = 0;
	DxvkCompute::Drop(sDummyHizBuf);
	DxvkCompute::Drop(sDrawPipe);
	DxvkCompute::Drop(sHizBasePipe);
	DxvkCompute::Drop(sHizMipPipe);
	DxvkCompute::Drop(sCull1Pipe);
	DxvkCompute::Drop(sCull2Pipe);
	DxvkCompute::Drop(sReadback);
	DxvkCompute::Drop(sBindless);

	sReady            = false;
	sInitAttempted    = false;
	sInitedResources  = false;
	Stats.available   = false;
	Stats.active      = false;
}

const LiveStats& GetStats() {
	return Stats;
}

} // namespace GpuDrivenWorld
