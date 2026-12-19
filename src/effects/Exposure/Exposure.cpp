#include "Exposure.h"
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-23 (NVR DXVK)
#include "../../core/MixCheck.h"
#include "../../core/RenderRect.h"
#include <algorithm>
#include <cmath>

void ExposureEffect::UpdateConstants() {
	TheShaderManager->avglumaRequired = true; // the screen average must be computed this frame

	bool stale = TheSettingManager->SettingsChanged || TheShaderManager->GameState.isDayTimeChanged;
	if (!stale) return;

	const ExposureSettingsStruct& s = Settings;
	ShaderManager* sm = TheShaderManager;
	Constants.Data.x = sm->GetTransitionValue(s.Main.MinBrightness, s.Night.MinBrightness, s.Interiors.MinBrightness);
	Constants.Data.y = sm->GetTransitionValue(s.Main.MaxBrightness, s.Night.MaxBrightness, s.Interiors.MaxBrightness);
	Constants.Data.z = sm->GetTransitionValue(s.Main.DarkAdaptSpeed, s.Night.DarkAdaptSpeed, s.Interiors.DarkAdaptSpeed);
	Constants.Data.w = sm->GetTransitionValue(s.Main.LightAdaptSpeed, s.Night.LightAdaptSpeed, s.Interiors.LightAdaptSpeed);
	// UNOFFICIAL GT7 adaptation (Mode 1): its own strengths, blended by the time of day like the values above.
	Constants.GT7.x = sm->GetTransitionValue(s.Main.GT7AutoExposure, s.Night.GT7AutoExposure, s.Interiors.GT7AutoExposure);
	Constants.GT7.y = sm->GetTransitionValue(s.Main.GT7WhiteBalance, s.Night.GT7WhiteBalance, s.Interiors.GT7WhiteBalance);
	Constants.GT7.z = sm->GetTransitionValue(s.Main.GT7WeatherLight, s.Night.GT7WeatherLight, s.Interiors.GT7WeatherLight);
	Constants.GT7.w = (float)s.Mode;
	Constants.Floor = D3DXVECTOR4(sm->GetTransitionValue(s.Main.MinMeteredLuma, s.Night.MinMeteredLuma, s.Interiors.MinMeteredLuma), 0.0f, 0.0f, 0.0f);
}

// Fills one brightness group from its settings section.
static void ReadExposureGroup(const char* section, ExposureEffect::ValuesStruct& out) {
	SettingManager* cfg = TheSettingManager;
	out.MinBrightness = cfg->GetSettingF(section, "MinBrightness");
	out.MaxBrightness = cfg->GetSettingF(section, "MaxBrightness");
	out.DarkAdaptSpeed = cfg->GetSettingF(section, "DarkAdaptSpeed");
	out.LightAdaptSpeed = cfg->GetSettingF(section, "LightAdaptSpeed");
	{
		SettingManager::Configuration::ConfigNode node;
		out.MinMeteredLuma = cfg->Config.FillNode(&node, section, "MinMeteredLuma") ? std::clamp(node.FloatValue, 0.0f, 0.5f) : 0.0f;
	}
	out.GT7AutoExposure = std::clamp(cfg->GetSettingF(section, "AdaptExposure"), 0.0f, 1.0f);	// UNOFFICIAL GT7 adaptation (Mode 1)
	out.GT7WhiteBalance = std::clamp(cfg->GetSettingF(section, "AdaptWhiteBalance"), 0.0f, 1.0f);
	out.GT7WeatherLight = std::clamp(cfg->GetSettingF(section, "AdaptWeatherLight"), 0.0f, 1.0f);
}

void ExposureEffect::UpdateSettings(){
	ReadExposureGroup("Shaders.Exposure.Main", Settings.Main);
	ReadExposureGroup("Shaders.Exposure.Night", Settings.Night);
	ReadExposureGroup("Shaders.Exposure.Interiors", Settings.Interiors);

	// UNOFFICIAL 2026-10-26: histogram trimming (both percentages are capped at 90)
	const char* main = "Shaders.Exposure.Main";
	Settings.Histogram = TheSettingManager->GetSettingI(main, "Histogram") != 0;
	Settings.HistogramLowPercent = std::clamp(TheSettingManager->GetSettingF(main, "HistogramLowPercent"), 0.0f, 90.0f);
	Settings.HistogramHighPercent = std::clamp(TheSettingManager->GetSettingF(main, "HistogramHighPercent"), 0.0f, 90.0f);
	Settings.Mode = std::clamp(TheSettingManager->GetSettingI(main, "Mode"), 0, 1);	// UNOFFICIAL GT7 adaptation
}

void ExposureEffect::RegisterConstants() {
	TheShaderManager->RegisterConstant("TESR_ExposureData", &Constants.Data);
	TheShaderManager->RegisterConstant("TESR_GT7AdaptData", &Constants.GT7);	// UNOFFICIAL GT7 adaptation (Effects/Includes/GT7Adaptation.hlsl)
	TheShaderManager->RegisterConstant("TESR_ExposureFloor", &Constants.Floor);
}

namespace {
	const D3DXVECTOR4* RegisteredConst(const char* name) {
		auto found = TheShaderManager->FindConstant(name);
		return found == TheShaderManager->ConstantsTable.end() ? nullptr : found->second;
	}

	D3DXVECTOR4 ComputeGT7Params(const D3DXVECTOR4& gt7) {
		const float aeStrength = std::clamp(gt7.x, 0.0f, 1.0f);
		const float wbStrength = std::clamp(gt7.y, 0.0f, 1.0f);
		const float envWeight = std::clamp(gt7.z, 0.0f, 1.0f);

		const D3DXVECTOR4* hdrData = RegisteredConst("TESR_HDRData");
		const float hdrExp = (hdrData && hdrData->y > 0.01f) ? hdrData->y : 1.0f;
		const float lightLimit = -1.68f - log2f(hdrExp);

		const D3DXVECTOR4* sunColor = RegisteredConst("TESR_SunColor");
		const D3DXVECTOR4* sunDir = RegisteredConst("TESR_SunDirection");
		const D3DXVECTOR4* skyColor = RegisteredConst("TESR_SkyColor");
		const D3DXVECTOR4* ambientColor = RegisteredConst("TESR_SunAmbient");

		auto dec = [](float v) { return powf((std::max)(v, 0.0f), 2.2f); };
		const float sunH = sunDir ? std::clamp(sunDir->z, 0.0f, 1.0f) : 0.0f;
		float sunR = sunColor ? dec(sunColor->x) * sunH : 0.0f;
		float sunG = sunColor ? dec(sunColor->y) * sunH : 0.0f;
		float sunB = sunColor ? dec(sunColor->z) * sunH : 0.0f;
		float skyR = skyColor ? dec(skyColor->x) : 0.0f;
		float skyG = skyColor ? dec(skyColor->y) : 0.0f;
		float skyB = skyColor ? dec(skyColor->z) : 0.0f;
		float ambR = ambientColor ? dec(ambientColor->x) : 0.0f;
		float ambG = ambientColor ? dec(ambientColor->y) : 0.0f;
		float ambB = ambientColor ? dec(ambientColor->z) : 0.0f;

		const float wr = (0.45f * sunR + 0.20f * skyR + 0.10f * ambR) * envWeight;
		const float wg = (0.45f * sunG + 0.20f * skyG + 0.10f * ambG) * envWeight;
		const float wb = (0.45f * sunB + 0.20f * skyB + 0.10f * ambB) * envWeight;

		const float vx = (0.31271f / 0.32902f) * 0.02f;
		const float vy = 1.0f * 0.02f;
		const float vz = ((1.0f - 0.31271f - 0.32902f) / 0.32902f) * 0.02f;

		const float tx = 0.4124564f * wr + 0.3575761f * wg + 0.1804375f * wb + vx;
		const float ty = 0.2126729f * wr + 0.7151522f * wg + 0.0721750f * wb + vy;
		const float tz = 0.0193339f * wr + 0.1191920f * wg + 0.9503041f * wb + vz;
		const float sum = (std::max)(tx + ty + tz, 1.0e-6f);
		const float xyX = (tx / sum) * 0.70f + 0.31271f * 0.30f;
		const float xyY = (ty / sum) * 0.70f + 0.32902f * 0.30f;

		const float n = (xyX - 0.3320f) / (0.1858f - xyY);
		const float T = std::clamp(((449.0f * n + 3525.0f) * n + 6823.3f) * n + 5520.33f, 2500.0f, 10000.0f);

		auto planckUV = [](float temp, float& outU, float& outV) {
			outU = (0.860117757f + 1.54118254e-4f * temp + 1.28641212e-7f * temp * temp) / (1.0f + 8.42420235e-4f * temp + 7.08145163e-7f * temp * temp);
			outV = (0.317398726f + 4.22806245e-5f * temp + 4.20481691e-8f * temp * temp) / (1.0f - 2.89741816e-5f * temp + 1.61456053e-7f * temp * temp);
		};
		float pu, pv, puHi, pvHi, puLo, pvLo;
		planckUV(T, pu, pv);
		planckUV(T * 1.01f, puHi, pvHi);
		planckUV(T * 0.99f, puLo, pvLo);
		const float txL = puHi - puLo, tyL = pvHi - pvLo;
		float nx = -tyL, ny = txL;
		const float nLen = (std::max)(sqrtf(nx * nx + ny * ny), 1.0e-12f);
		nx /= nLen; ny /= nLen;
		if (ny < 0.0f) { nx = -nx; ny = -ny; }

		const float uvDen = -2.0f * xyX + 12.0f * xyY + 3.0f;
		const float uEnv = (4.0f * xyX) / uvDen;
		const float vEnv = (6.0f * xyY) / uvDen;
		const float envDuv = std::clamp((uEnv - pu) * nx + (vEnv - pv) * ny, -0.005f, 0.005f);

		return D3DXVECTOR4(aeStrength, wbStrength, lightLimit, envDuv);
	}
}

void ExposureEffect::OnDeviceLost() {
	if (compDummySurf) { compDummySurf->Release(); compDummySurf = nullptr; }
	if (compDummyTex) { compDummyTex->Release(); compDummyTex = nullptr; }
	DxvkCompute::Drop(compPipe);
	compTried = false;
	compFailed = false;
}

// UNOFFICIAL 2026-11-15 fpnative-fix (Exposure.h): the same tests EffectRecord::Render makes before it draws.
void ExposureEffect::Render(IDirect3DDevice9* Device, IDirect3DSurface9* Target, IDirect3DSurface9* Rendered, UINT techniqueIndex, bool ClearTarget, IDirect3DSurface9* Source) {
	if (Enabled && ShouldRender() && (Effect || (!ExtFailed && DxvkCompute::PassesOnRect()))) DrawnFrame = TheFrameRateManager->FrameNumber;
	EffectRecord::Render(Device, Target, Rendered, techniqueIndex, ClearTarget, Source);
}

// UNOFFICIAL 2026-10-23 (NVR DXVK): Exposure.frag / ExposureCompute.comp (technique 0 classic + technique 1 GT7).
bool ExposureEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (techniqueIndex > 1u) return false;
	const UINT mode = (techniqueIndex == 1u) ? 1u : 0u;
	const D3DXVECTOR4 gt7Params = (mode != 0u) ? ComputeGT7Params(Constants.GT7) : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
	if (!compFailed && DxvkCompute::PassesOnRect()) {
		FrameChain& chain = TheShaderManager->Chain;
		const bool inChain = chain.Owns(RenderTarget, RenderedSurface);
		IDirect3DBaseTexture9* avgLuma = TheShaderManager->Effects.AvgLuma ? TheShaderManager->Effects.AvgLuma->Textures.AvgLumaTexture : nullptr;
		if (inChain && avgLuma) {
			const bool inPlace = (TheTextureManager->RenderedSurface == RenderTarget);
			IDirect3DSurface9* dstSurf = inPlace ? TheTextureManager->RenderedSurface : chain.Output();
			D3DSURFACE_DESC dstDesc = {};
			if (dstSurf && SUCCEEDED(dstSurf->GetDesc(&dstDesc)) &&
				dstDesc.Format == D3DFMT_A16B16G16R16F && dstDesc.MultiSampleType == D3DMULTISAMPLE_NONE) {
				if (!compTried) {
					compTried = true;
					static const NVR_EXT_BINDING_DESC kBindings[] = {
						{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE, 0, NVR_EXT_VIEW_2D, FALSE, 0 },
						{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE, 1, NVR_EXT_VIEW_2D, FALSE, 0 },
						{ 1, 2, NVR_EXT_BIND_STORAGE_IMAGE, 2, NVR_EXT_VIEW_2D, FALSE, 0 },
					};
					compPipe = DxvkCompute::CreatePipeline("ExposureCompute", kBindings, _countof(kBindings), 64, false);
					if (!compPipe) compFailed = true;
				}
				if (!compFailed && !compDummySurf) {
					if (FAILED(Device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &compDummyTex, NULL)) ||
						FAILED(compDummyTex->GetSurfaceLevel(0, &compDummySurf))) {
						if (compDummyTex) { compDummyTex->Release(); compDummyTex = nullptr; }
						compFailed = true;
					}
				}
				if (!compFailed && compPipe && compDummySurf) {
					const UINT aw = RenderRect::Active() ? RenderRect::Width(dstDesc.Width) : dstDesc.Width;
					const UINT ah = RenderRect::Active() ? RenderRect::Height(dstDesc.Height) : dstDesc.Height;
					struct CompPush {
						D3DXVECTOR4 exposureData;
						INT32 activeW, activeH;
						UINT32 inPlace;
						float minMeteredLuma;
						D3DXVECTOR4 gt7Params;
						UINT32 mode;
						UINT32 pad[3];
					} push = { Constants.Data, (INT32)aw, (INT32)ah, inPlace ? 1u : 0u, Constants.Floor.x, gt7Params, mode, { 0u, 0u, 0u } };
					static_assert(sizeof(CompPush) == 64, "ExposureCompute push mismatch");
					NVR_EXT_RESOURCE_BINDING bindings[] = {
						{ 0, NVR_EXT_BIND_SAMPLED_IMAGE, inPlace ? avgLuma : TheTextureManager->RenderedTexture, 0, 0, 0, FALSE },
						{ 1, NVR_EXT_BIND_SAMPLED_IMAGE, avgLuma, 0, 0, 0, FALSE },
						{ 2, NVR_EXT_BIND_STORAGE_IMAGE, dstSurf, 0, 0, 0, FALSE },
					};
					NVR_EXT_DISPATCH_DESC d = {};
					d.pPipeline = compPipe;
					d.BindingCount = _countof(bindings);
					d.pBindings = bindings;
					d.pPushData = &push;
					d.PushDataSize = sizeof(push);
					d.GroupsX = (aw + 7u) / 8u;
					d.GroupsY = (ah + 7u) / 8u;
					d.GroupsZ = 1u;

					MixCheck::SetPass(Name);
					DxvkCompute::PreLoad(bindings, _countof(bindings));
					Device->SetRenderTarget(0, compDummySurf);
					const HRESULT hr = DxvkCompute::Extension()->Dispatch(&d);
					Device->SetRenderTarget(0, RenderTarget);
					if (SUCCEEDED(hr)) {
						if (!inPlace) chain.Commit();
						MixCheck::NoteWrite(dstSurf, MixCheck::kVulkan);
						static bool sLogged = false;
						if (!sLogged) {
							sLogged = true;
							Logger::Log("UNOFFICIAL Exposure: runs as chain-aware Vulkan compute (in-place / direct-to-GameTarget).");
						}
						return true;
					}
					compFailed = true;
				}
			}
		}
	}
	struct Push {
		D3DXVECTOR4 exposureData;
		UInt32 samplerIndex;
		float minMeteredLuma;
		UInt32 mode;
		UInt32 pad;
		D3DXVECTOR4 gt7Params;
	} push = {};
	push.exposureData = Constants.Data;
	push.minMeteredLuma = Constants.Floor.x;
	push.mode = mode;
	push.gt7Params = gt7Params;
	static_assert(sizeof(Push) == 48, "Exposure.frag push mismatch");
	IDirect3DBaseTexture9* textures[] = { TheTextureManager->RenderedTexture, TheShaderManager->Effects.AvgLuma ? TheShaderManager->Effects.AvgLuma->Textures.AvgLumaTexture : nullptr };
	return ExtTexturePass(Device, RenderTarget, RenderedSurface, SourceBuffer, extPass, "Exposure", textures, _countof(textures), &push, sizeof(push), 16);
}
