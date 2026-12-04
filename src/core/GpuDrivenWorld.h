#pragma once

// UNOFFICIAL 2026-12-03 GpuDrivenWorld ([Main.Main.Performance] GpuDrivenWorld, live; default false).
// Hybrid Vulkan GPU-driven static world renderer paired with DXVK fork patch 0038 (ID3D9NvrExtBindless):
//   - Extracts static opaque ShadowLightShader meshes into persistent GPU Vertex/Index mega-buffers;
//   - Registers diffuse/normal textures into the DXVK UPDATE_AFTER_BIND bindless descriptor heap;
//   - Runs 2-pass GPU frustum + Hi-Z occlusion culling (Pass 1 prev-frame Occlusion::GpuHizBuf -> Pass 1 draw ->
//     mid-frame reversed-Z Hi-Z build -> Pass 2 visibility recovery -> Pass 2 draw) directly into the 4-MRT
//     GBufferV2 + reversed-Z depth buffer via vkCmdDrawIndexedIndirectCount;
//   - Skips claimed entries in RenderPassImmediatelyHook so Gamebryo's CPU setup & D3D9 draw overhead vanish.

#include <d3d9.h>
#include "RenderPass.h"

namespace GpuDrivenWorld {
	inline bool Active = false;
	inline bool TwoPass = true;
	inline int  DebugMode = 0;

	struct LiveStats {
		bool     available = false;
		bool     active = false;
		unsigned claimed = 0;
		unsigned pass1Back = 0;
		unsigned pass1TwoSided = 0;
		unsigned pass2Back = 0;
		unsigned pass2TwoSided = 0;
		unsigned frustumCulled = 0;
		unsigned hizOccluded = 0;
		unsigned cachedMeshes = 0;
		unsigned textureSlots = 0;
		unsigned fallbackPasses = 0;
	};
	inline LiveStats Stats = {};

	void BeginFrame(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world);
	void EndList();
	bool ShouldSkipPass(const void* pass);
	void RenderWorld(IDirect3DDevice9* dev);
	void OnFrameEnd();
	void ReleaseResources();
	const LiveStats& GetStats();

	// Optional callbacks populated by Render.cpp for Render-module helpers (ClothWind/PlantPass/MaterialRules/SpecFade).
	inline bool (*SkipMaterialOf)(NiGeometry* geometry, const NiSourceTexture* diffuse) = nullptr;
	inline float (*SpecFadeOf)(const void* geometry) = nullptr;

	struct ListScope {
		bool on = false;
		ListScope(IDirect3DDevice9* dev, void* accumulator, UInt32 first, UInt32 last, SInt32 group, bool world) {
			if (first == 1 && last == 0x25B && group < 0 && world) {
				on = true;
				BeginFrame(dev, accumulator, first, last, group, world);
			}
		}
		~ListScope() { if (on) EndList(); }
	};
}
