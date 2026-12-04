#pragma once

// UNOFFICIAL: Decoupled Vulkan compute Terrain Blending (Compute\TerrainBlend.spv).
// Captures pre-land COLOR0..COLOR3 snapshots at the first land draw (alongside TerrainBlendDepthTexture),
// then smoothly blends buried objects with land G-buffer targets inside DeferredSpan before WorldSurface & DeferredSun.
// Removes Terrain Blending pressure (s15 sampler, 32-temp X4505, GrassFirst conflicts) from TerrainTemplate.hlsl.

#include <algorithm>
#include <cstring>
#include "GpuProfiler.h"
#include "CapturedNormals.h"
#include "DeferredDepth.h"
#include "DeferredRenderer.h"
#include "DxvkCompute.h"
#include "LinearScene.h"
#include "RenderRect.h"

namespace DeferredTerrainBlend {

	inline IDirect3DTexture9*  PreTex[4]  = {};
	inline IDirect3DSurface9*  PreSurf[4] = {};
	inline UINT                PreW = 0, PreH = 0;
	inline D3DFORMAT           PreFmt = D3DFMT_UNKNOWN;
	inline IDirect3DDevice9*   CreatedDevice = nullptr;

	inline ID3D9NvrExtPipeline* ComputePipeline = nullptr;
	inline ID3D9NvrExtBuffer*   ComputeUbo      = nullptr;
	inline IDirect3DTexture9*   DummyRt0Tex     = nullptr;
	inline IDirect3DSurface9*   DummyRt0Surf    = nullptr;
	inline bool                 ComputeTried = false, ComputeFailed = false;
	inline bool                 CapturedThisFrame = false;
	inline RECT                 CapturedBox = {};
	inline bool                 LoggedActive = false;

	struct ComputePush {
		UINT pointSampler;
		UINT pad0;
		UINT pad1;
		UINT pad2;
	};

	struct ComputeConstants {
		int   viewport[4];    // box.left, box.top, boxW, boxH
		int   texSize[4];     // texW, texH, 0, 0
		float cam[6][4];      // DeferredDepth::Frame[0..5]
		float blendData[4];   // x: 1, y: 1 / BlendDistance, z: MaxDistance, w: DebugView
		float blendShape[4];  // x: GroundWidth, y: shapeY (HeightBlend / HeightEdge), z: SlopeBlend, w: MinPixels
		float depthMode[4];   // x: landDepthIsLinear, y: reversedZ, z: sceneIsLinear, w: gamma
	};
	static_assert(sizeof(ComputeConstants) == 11 * 16, "TerrainBlend ComputeConstants layout mismatch");

	inline bool UseComputePath() {
		return DxvkCompute::PassesOnRect() &&
			DxvkCompute::Available() &&
			DxvkCompute::HasSpirv("TerrainBlend") &&
			!DxvkCompute::KeptOnD3D9("TerrainBlend") &&
			CapturedNormals::V2CompiledIn();
	}

	inline void ReleaseSnapshots() {
		for (int i = 0; i < 4; i++) {
			if (PreSurf[i]) { PreSurf[i]->Release(); PreSurf[i] = nullptr; }
			if (PreTex[i])  { PreTex[i]->Release();  PreTex[i]  = nullptr; }
		}
		PreW = PreH = 0;
		PreFmt = D3DFMT_UNKNOWN;
		CapturedThisFrame = false;
	}

	inline void ReleaseResources() {
		ReleaseSnapshots();
		if (DummyRt0Surf) { DummyRt0Surf->Release(); DummyRt0Surf = nullptr; }
		if (DummyRt0Tex)  { DummyRt0Tex->Release();  DummyRt0Tex  = nullptr; }
		DxvkCompute::Drop(ComputePipeline);
		DxvkCompute::Drop(ComputeUbo);
		ComputeTried = false;
		ComputeFailed = false;
		CreatedDevice = nullptr;
	}

	inline bool EnsureSnapshots(IDirect3DDevice9* d, UINT w, UINT h, D3DFORMAT fmt) {
		if (!d || w == 0 || h == 0) return false;
		if (CreatedDevice && CreatedDevice != d) ReleaseResources();
		if (PreTex[0] && PreSurf[0] && PreW == w && PreH == h && PreFmt == fmt) return true;
		ReleaseSnapshots();
		CreatedDevice = d;
		for (int i = 0; i < 4; i++) {
			if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &PreTex[i], nullptr)) ||
				FAILED(PreTex[i]->GetSurfaceLevel(0, &PreSurf[i]))) {
				ReleaseSnapshots();
				Logger::Log("[WARNING] UNOFFICIAL DeferredTerrainBlend: failed to create pre-land snapshot %d (%ux%u)", i, w, h);
				return false;
			}
		}
		PreW = w; PreH = h; PreFmt = fmt;
		return true;
	}

	inline bool EnsureComputeReady(IDirect3DDevice9* d) {
		if (ComputeFailed) return false;
		if (!UseComputePath()) return false;
		if (CreatedDevice && CreatedDevice != d) ReleaseResources();
		CreatedDevice = d;
		if (!ComputePipeline) {
			if (ComputeTried) return false;
			ComputeTried = true;
			static const NVR_EXT_BINDING_DESC kBindings[] = {
				{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_preScene
				{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_preAlbedo
				{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_preMaterial
				{ 1, 3, NVR_EXT_BIND_SAMPLED_IMAGE,  3, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_preNormals
				{ 1, 4, NVR_EXT_BIND_SAMPLED_IMAGE,  4, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_preDepth
				{ 1, 5, NVR_EXT_BIND_SAMPLED_IMAGE,  5, NVR_EXT_VIEW_2D, FALSE, 0 }, // t_landDepth
				{ 1, 6, NVR_EXT_BIND_STORAGE_IMAGE,  6, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_scene
				{ 1, 7, NVR_EXT_BIND_STORAGE_IMAGE,  7, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_albedo
				{ 1, 8, NVR_EXT_BIND_STORAGE_IMAGE,  8, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_material
				{ 1, 9, NVR_EXT_BIND_STORAGE_IMAGE,  9, NVR_EXT_VIEW_2D, TRUE,  0 }, // i_normals
				{ 2, 0, NVR_EXT_BIND_UNIFORM_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 }, // Constants
				{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 0 }, // pointSampler
			};
			ComputePipeline = DxvkCompute::CreatePipeline("TerrainBlend", kBindings, _countof(kBindings), sizeof(ComputePush), true);
			if (ComputePipeline) ComputeUbo = DxvkCompute::CreateBuffer(sizeof(ComputeConstants), NVR_EXT_BUFFER_UNIFORM | NVR_EXT_BUFFER_TRANSFER_DST, "TerrainBlend UBO");
			if (!ComputePipeline || !ComputeUbo) {
				DxvkCompute::Drop(ComputePipeline);
				DxvkCompute::Drop(ComputeUbo);
				ComputeFailed = true;
				Logger::Log("[WARNING] UNOFFICIAL DeferredTerrainBlend: Compute\\TerrainBlend.spv setup failed");
				return false;
			}
		}
		if (!DummyRt0Surf) {
			if (FAILED(d->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &DummyRt0Tex, nullptr)) ||
				FAILED(DummyRt0Tex->GetSurfaceLevel(0, &DummyRt0Surf))) {
				ComputeFailed = true;
				return false;
			}
		}
		return true;
	}

	inline void BeginWorld() {
		CapturedThisFrame = false;
	}

	inline void CapturePreLand(IDirect3DDevice9* d) {
		CapturedThisFrame = false;
		if (!d || ComputeFailed || !UseComputePath() || !DeferredRenderer::Live || !CapturedNormals::InSpan) return;
		if (!CapturedNormals::AlbedoSurface || !CapturedNormals::MaterialSurface || !CapturedNormals::TextureSurface) return;

		IDirect3DSurface9* rt0 = nullptr;
		if (FAILED(d->GetRenderTarget(0, &rt0)) || !rt0) return;

		D3DSURFACE_DESC t = {}, a = {}, m = {}, n = {};
		const bool descsOk = SUCCEEDED(rt0->GetDesc(&t)) &&
			SUCCEEDED(CapturedNormals::AlbedoSurface->GetDesc(&a)) &&
			SUCCEEDED(CapturedNormals::MaterialSurface->GetDesc(&m)) &&
			SUCCEEDED(CapturedNormals::TextureSurface->GetDesc(&n));

		if (!descsOk || t.Format != D3DFMT_A16B16G16R16F || a.Format != D3DFMT_A16B16G16R16F ||
			m.Format != D3DFMT_A16B16G16R16F || n.Format != D3DFMT_A16B16G16R16F ||
			t.MultiSampleType != D3DMULTISAMPLE_NONE || a.MultiSampleType != D3DMULTISAMPLE_NONE ||
			m.MultiSampleType != D3DMULTISAMPLE_NONE || n.MultiSampleType != D3DMULTISAMPLE_NONE ||
			t.Width != a.Width || t.Height != a.Height ||
			t.Width != m.Width || t.Height != m.Height ||
			t.Width != n.Width || t.Height != n.Height) {
			rt0->Release();
			return;
		}

		if (!EnsureSnapshots(d, t.Width, t.Height, t.Format)) {
			rt0->Release();
			return;
		}

		D3DVIEWPORT9 vp = {};
		RenderRect::ResolveSceneViewport(d, false, false, vp);
		RECT box = {
			(std::max)(0L, (LONG)vp.X),
			(std::max)(0L, (LONG)vp.Y),
			(std::min)((LONG)t.Width,  (LONG)(vp.X + vp.Width)),
			(std::min)((LONG)t.Height, (LONG)(vp.Y + vp.Height))
		};
		if (box.right <= box.left || box.bottom <= box.top) {
			rt0->Release();
			return;
		}

		static GpuTimer copyTimer("Terrain blend snapshot");
		GpuProfileScope gpu(copyTimer, d);

		const bool ok =
			SUCCEEDED(d->StretchRect(rt0, &box, PreSurf[0], &box, D3DTEXF_NONE)) &&
			SUCCEEDED(d->StretchRect(CapturedNormals::AlbedoSurface,   &box, PreSurf[1], &box, D3DTEXF_NONE)) &&
			SUCCEEDED(d->StretchRect(CapturedNormals::MaterialSurface, &box, PreSurf[2], &box, D3DTEXF_NONE)) &&
			SUCCEEDED(d->StretchRect(CapturedNormals::TextureSurface,  &box, PreSurf[3], &box, D3DTEXF_NONE));

		rt0->Release();
		if (ok) {
			CapturedBox = box;
			CapturedThisFrame = true;
		}
	}

	inline void Apply(IDirect3DDevice9* d) {
		const bool captured = CapturedThisFrame;
		CapturedThisFrame = false;
		if (!captured || !d || !TheShaderManager || !TheTextureManager || !TheRenderManager) return;

		TerrainShaders* terrain = TheShaderManager->Shaders.Terrain;
		if (!terrain || !terrain->BlendingSettings.Enabled) return;
		if (!TheTextureManager->TerrainBlendDepthTexture) return;
		if (!DeferredRenderer::Live || !CapturedNormals::V2Compiled || !CapturedNormals::Drawn) return;
		if (!CapturedNormals::AlbedoSurface || !CapturedNormals::MaterialSurface || !CapturedNormals::TextureSurface) return;
		if (!EnsureComputeReady(d) || !PreTex[0] || !PreTex[1] || !PreTex[2] || !PreTex[3]) return;

		IDirect3DSurface9* target = nullptr;
		if (FAILED(d->GetRenderTarget(0, &target)) || !target) return;

		D3DSURFACE_DESC t = {};
		if (FAILED(target->GetDesc(&t)) || t.Width != PreW || t.Height != PreH || t.Format != PreFmt || t.MultiSampleType != D3DMULTISAMPLE_NONE) {
			target->Release();
			return;
		}

		const bool linearDepth = DeferredDepth::EnsureLinear(d);
		const bool rawDepth = !linearDepth && DeferredDepth::Ready() && DeferredDepth::Texture != nullptr;
		if (!DeferredDepth::Ready() && !linearDepth) DeferredDepth::FillFrame(d);

		IDirect3DTexture9* landDepthTex = nullptr;
		float landDepthIsLinear = 0.0f;
		if (linearDepth && DeferredDepth::LinearTexture) {
			landDepthTex = DeferredDepth::LinearTexture;
			landDepthIsLinear = 1.0f;
		} else if (rawDepth) {
			landDepthTex = DeferredDepth::Texture;
		} else if (TheTextureManager->DepthTexture) {
			TheRenderManager->ResolveDepthBuffer(TheTextureManager->DepthTexture);
			landDepthTex = TheTextureManager->DepthTexture;
		}
		if (!landDepthTex) {
			target->Release();
			return;
		}

		ID3D9NvrExt* ext = DxvkCompute::Extension();
		ID3D9NvrExtSampler* pointSamp = DxvkCompute::PointClamp();
		if (!ext || !pointSamp) {
			target->Release();
			return;
		}

		const LONG boxW = CapturedBox.right - CapturedBox.left;
		const LONG boxH = CapturedBox.bottom - CapturedBox.top;
		if (boxW <= 0 || boxH <= 0) {
			target->Release();
			return;
		}

		ComputeConstants cb = {};
		cb.viewport[0] = (int)CapturedBox.left;
		cb.viewport[1] = (int)CapturedBox.top;
		cb.viewport[2] = (int)boxW;
		cb.viewport[3] = (int)boxH;
		cb.texSize[0] = (int)t.Width;
		cb.texSize[1] = (int)t.Height;
		memcpy(cb.cam, DeferredDepth::Frame, sizeof(cb.cam));
		if (cb.cam[5][2] <= 0.0f || cb.cam[5][3] <= 0.0f) {
			cb.cam[5][2] = 1.0f / (float)t.Width;
			cb.cam[5][3] = 1.0f / (float)t.Height;
		}
		cb.blendData[0] = 1.0f;
		cb.blendData[1] = terrain->BlendingConstants.Data.y;
		cb.blendData[2] = terrain->BlendingConstants.Data.z;
		cb.blendData[3] = terrain->BlendingConstants.Data.w;
		cb.blendShape[0] = terrain->BlendingConstants.Shape.x;
		cb.blendShape[1] = terrain->BlendingConstants.Shape.y;
		cb.blendShape[2] = terrain->BlendingConstants.Shape.z;
		cb.blendShape[3] = terrain->BlendingConstants.Shape.w;
		const float gamma = LinearScene::Gamma > 1.0f ? LinearScene::Gamma : 2.2f;
		cb.depthMode[0] = landDepthIsLinear;
		cb.depthMode[1] = TheRenderManager->IsReversedDepth() ? 1.0f : 0.0f;
		cb.depthMode[2] = LinearScene::Linear ? 1.0f : 0.0f;
		cb.depthMode[3] = gamma;

		if (FAILED(ext->UpdateBuffer(ComputeUbo, 0, sizeof(cb), &cb))) {
			target->Release();
			return;
		}

		D3DVIEWPORT9 savedVp = {};
		d->GetViewport(&savedVp);

		static GpuTimer blendTimer("Terrain blending (compute)");
		GpuProfileScope gpu(blendTimer, d);

		NVR_EXT_RESOURCE_BINDING bindings[] = {
			{ 0,  NVR_EXT_BIND_SAMPLED_IMAGE,  PreTex[0],                                 0, 0, 0,          FALSE },
			{ 1,  NVR_EXT_BIND_SAMPLED_IMAGE,  PreTex[1],                                 0, 0, 0,          FALSE },
			{ 2,  NVR_EXT_BIND_SAMPLED_IMAGE,  PreTex[2],                                 0, 0, 0,          FALSE },
			{ 3,  NVR_EXT_BIND_SAMPLED_IMAGE,  PreTex[3],                                 0, 0, 0,          FALSE },
			{ 4,  NVR_EXT_BIND_SAMPLED_IMAGE,  TheTextureManager->TerrainBlendDepthTexture, 0, 0, 0,        FALSE },
			{ 5,  NVR_EXT_BIND_SAMPLED_IMAGE,  landDepthTex,                              0, 0, 0,          FALSE },
			{ 6,  NVR_EXT_BIND_STORAGE_IMAGE,  target,                                    0, 0, 0,          FALSE },
			{ 7,  NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::AlbedoSurface,            0, 0, 0,          FALSE },
			{ 8,  NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::MaterialSurface,          0, 0, 0,          FALSE },
			{ 9,  NVR_EXT_BIND_STORAGE_IMAGE,  CapturedNormals::TextureSurface,           0, 0, 0,          FALSE },
			{ 0,  NVR_EXT_BIND_UNIFORM_BUFFER, ComputeUbo,                                0, 0, sizeof(cb), FALSE },
			{ 0,  NVR_EXT_BIND_SAMPLER,        pointSamp,                                 0, 0, 0,          FALSE },
		};
		ComputePush push = {};
		NVR_EXT_DISPATCH_DESC dispatch = {};
		dispatch.pPipeline = ComputePipeline;
		dispatch.BindingCount = _countof(bindings);
		dispatch.pBindings = bindings;
		dispatch.pPushData = &push;
		dispatch.PushDataSize = sizeof(push);
		dispatch.GroupsX = ((UINT)boxW + 7u) / 8u;
		dispatch.GroupsY = ((UINT)boxH + 7u) / 8u;
		dispatch.GroupsZ = 1u;

		DxvkCompute::PreLoad(bindings, _countof(bindings));
		d->SetRenderTarget(0, DummyRt0Surf);
		const HRESULT hr = ext->Dispatch(&dispatch);
		d->SetRenderTarget(0, target);
		d->SetViewport(&savedVp);
		target->Release();

		if (FAILED(hr)) {
			ComputeFailed = true;
			Logger::Log("[WARNING] UNOFFICIAL DeferredTerrainBlend: compute dispatch failed (%08lX)", hr);
			return;
		}
		if (!LoggedActive) {
			LoggedActive = true;
			Logger::Log("UNOFFICIAL DeferredTerrainBlend: Vulkan compute terrain blending active (Compute\\TerrainBlend.spv)");
		}
	}

}
