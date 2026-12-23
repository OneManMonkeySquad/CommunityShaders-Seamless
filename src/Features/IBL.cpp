#include "IBL.h"

#include "Deferred.h"
#include "DynamicCubemaps.h"
#include "Shadercache.h"
#include "State.h"
#include "WeatherVariableRegistry.h"

#include "Effects11.h"
#include "Effects11/SettingManager.h"
#include "Globals.h"
#include "InteriorSun.h"

#include "../I18n/I18n.h"
#include <DDSTextureLoader.h>
#include <DirectXTex.h>

#define I18N_KEY_PREFIX "feature.ibl."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	IBL::Settings,
	EnableIBL,
	PreserveFogLuminance,
	UseStaticIBL,
	DALCAmount,
	EnvIBLScale,
	SkyIBLScale,
	EnvIBLSaturation,
	SkyIBLSaturation,
	FogAmount,
	DALCMode,
	DisableInInteriors,
	DisableInWorldMap,
	DisableInLoadingScreen)

void IBL::DrawSettings()
{
	if (globals::features::effects11.loaded) {
		auto& enb = globals::features::effects11;
		if (enb.enableEffect) {
			ImGui::TextColored(globals::menu->GetSettings().Theme.StatusPalette.Warning, "%s", T("common.settings_managed_by_enb", "Settings are currently managed by ENB."));
			return;
		}
	}

	Util::WeatherUI::Checkbox(T(TKEY("enable_ibl"), "Enable IBL"), this, "EnableIBL", (bool*)&settings.EnableIBL);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_ibl_tooltip"), "Toggle IBL. When enabled, ambient lighting is derived from cubemap spherical harmonics instead of the vanilla system."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("env_ibl_scale"), "Env IBL Scale"), this, "EnvIBLScale", &settings.EnvIBLScale, 0.0f, 10.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("env_ibl_scale_tooltip"), "Intensity multiplier for the environment IBL (from Dynamic Cubemaps).\nControls how strongly the surrounding environment contributes to ambient lighting."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("sky_ibl_scale"), "Sky IBL Scale"), this, "SkyIBLScale", &settings.SkyIBLScale, 0.0f, 10.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("sky_ibl_scale_tooltip"), "Intensity multiplier for the sky IBL (from the game's native reflections cubemap).\nControls how strongly the sky contributes to ambient lighting."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("env_ibl_saturation"), "Env IBL Saturation"), this, "EnvIBLSaturation", &settings.EnvIBLSaturation, 0.0f, 2.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("env_ibl_saturation_tooltip"), "Color saturation of the environment IBL.\nLower values produce more neutral ambient light; higher values produce more vivid color."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("sky_ibl_saturation"), "Sky IBL Saturation"), this, "SkyIBLSaturation", &settings.SkyIBLSaturation, 0.0f, 2.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("sky_ibl_saturation_tooltip"), "Color saturation of the sky IBL.\nLower values produce more neutral ambient light; higher values produce more vivid color."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("dalc_amount"), "DALC Amount"), this, "DALCAmount", &settings.DALCAmount, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("dalc_amount_tooltip"),
							  "Blends the IBL brightness toward the game's vanilla ambient (DALC) level.\n"
							  "0 = no matching (pure IBL brightness), 1 = fully matched to vanilla ambient."));
	}
	{
		const char* dalcModeNames[] = {
			T(TKEY("dalc_mode_luminance_ratio"), "Luminance Ratio"),
			T(TKEY("dalc_mode_color_ratio"), "Color Ratio"),
			T(TKEY("dalc_mode_dalc_plus_sky"), "DALC + Sky"),
			T(TKEY("dalc_mode_dalc_plus_sky_directional"), "DALC + Sky (Directional)")
		};
		int dalcMode = static_cast<int>(settings.DALCMode);
		if (ImGui::Combo(T(TKEY("dalc_mode"), "DALC Mode"), &dalcMode, dalcModeNames, IM_ARRAYSIZE(dalcModeNames))) {
			settings.DALCMode = static_cast<uint>(dalcMode);
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("dalc_mode_tooltip"),
								  "How the DALC-to-IBL brightness ratio is computed:\n"
								  "Luminance Ratio: Scalar ratio from overall luminance (loses DALC color tint).\n"
								  "Color Ratio: Per-channel ratio (preserves DALC color tint).\n"
								  "DALC + Sky: Uses vanilla ambient as base, sky IBL on top. Skylighting only affects sky.\n"
								  "DALC + Sky (Directional): Same, but Skylighting also dims vanilla ambient per-direction."));
		}
	}
	ImGui::Checkbox(T(TKEY("use_static_ibl"), "Use Static IBL For Out-of-World Objects"), (bool*)&settings.UseStaticIBL);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("use_static_ibl_tooltip"), "Uses pre-baked static IBL cubemap textures for objects rendered outside the game world (e.g. inventory items, loading screens)."));
	}
	Util::WeatherUI::SliderFloat(T(TKEY("fog_mix"), "Fog Mix"), this, "FogAmount", &settings.FogAmount, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("fog_mix_tooltip"), "Blends the fog color toward the IBL ambient color.\n0 = vanilla fog, 1 = fog fully tinted by IBL."));
	}
	ImGui::Checkbox(T(TKEY("preserve_fog_luminance"), "Preserve Fog Luminance"), (bool*)&settings.PreserveFogLuminance);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("preserve_fog_luminance_tooltip"), "When Fog Mix is active, rescales the IBL-tinted fog to keep the original fog brightness.\nPrevents fog from becoming too bright or too dark."));
	}
	ImGui::Checkbox(T(TKEY("disable_in_interiors"), "Disable in interiors"), &settings.DisableInInteriors);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("disable_in_interiors_tooltip"), "Disables IBL in interior cells."));
	}
	ImGui::Checkbox(T(TKEY("disable_in_world_map"), "Disable in world map"), &settings.DisableInWorldMap);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("disable_in_world_map_tooltip"), "Disables IBL while the world map is open."));
	}
	ImGui::Checkbox(T(TKEY("disable_in_loading_screen"), "Disable in loading screens"), &settings.DisableInLoadingScreen);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("disable_in_loading_screen_tooltip"), "Disables IBL during loading screens and the main menu."));
	}
}

#undef I18N_KEY_PREFIX

void IBL::LoadSettings(json& o_json)
{
	settings = o_json;
}

void IBL::SaveSettings(json& o_json)
{
	o_json = settings;
}

void IBL::RestoreDefaultSettings()
{
	settings = {};
}

void IBL::RegisterWeatherVariables()
{
	if (globals::features::effects11.loaded) {
		auto& enb = globals::features::effects11;
		if (enb.enableEffect) {
			auto& settingManager = SettingManager::GetSingleton();
			if (settingManager.GetValue<bool>("EnableImageBasedLighting", "EFFECT")) {
				return;
			}
		}
	}

	auto* registry = WeatherVariables::GlobalWeatherRegistry::GetSingleton()
	                     ->GetOrCreateFeatureRegistry(GetShortName());
	// Toggle IBL for this weather (SH-based ambient replaces vanilla)
	registry->RegisterVariable(std::make_shared<WeatherVariables::WeatherVariable<bool>>(
		"EnableIBL",
		"Enable IBL",
		"Enable or disable SH-based ambient lighting for this weather",
		(bool*)&settings.EnableIBL,
		true,
		[](const bool& from, const bool& to, float factor) {
			return factor > 0.5f ? to : from;  // Switch at transition midpoint
		}));

	// Intensity of environment IBL (from Dynamic Cubemaps)
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"EnvIBLScale",
		"Env IBL Scale",
		"Intensity of environment IBL from the Dynamic Cubemaps environment cubemap",
		&settings.EnvIBLScale,
		1.0f,
		0.0f, 10.0f));

	// Intensity of sky IBL (from the game's native reflections cubemap)
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"SkyIBLScale",
		"Sky IBL Scale",
		"Intensity of sky IBL from the game's native reflections cubemap",
		&settings.SkyIBLScale,
		1.0f,
		0.0f, 10.0f));

	// Color saturation of environment IBL
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"EnvIBLSaturation",
		"Env IBL Saturation",
		"Color saturation of the environment IBL ambient contribution",
		&settings.EnvIBLSaturation,
		1.0f,
		0.0f, 2.0f));

	// Color saturation of sky IBL
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"SkyIBLSaturation",
		"Sky IBL Saturation",
		"Color saturation of the sky IBL ambient contribution",
		&settings.SkyIBLSaturation,
		1.0f,
		0.0f, 2.0f));

	// How much IBL brightness is matched to vanilla ambient (DALC)
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"DALCAmount",
		"DALC Amount",
		"Blend factor toward vanilla ambient brightness (0 = pure IBL, 1 = fully matched to DALC)",
		&settings.DALCAmount,
		1.0f,
		0.0f, 1.0f));

	// Fog color blending toward IBL ambient color
	registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
		"FogAmount",
		"Fog Mix",
		"Blends fog color toward IBL ambient color (0 = vanilla fog, 1 = fully IBL-tinted)",
		&settings.FogAmount,
		0.0f,
		0.0f, 1.0f));
}

IBL::PerFrame IBL::GetCommonBufferData() const
{
	// SeamlessSkyrim: a portal pass draws the outdoors behind a door with the sky's IBL, as the world
	// does there (BindForPortal); off, Whiterun seen through its gate was lit by the plain ambient,
	// paler and flatter than the city walked into. None for a room, nor before the player has been
	// outdoors once (loaded a game indoors).
	const bool portalPass = globals::state && globals::state->portalSharedDataActive;
	const bool sceneDisabled = IsDisabledForCurrentScene() || (portalPass && (Util::IsInterior() || !computedOutdoors));
	PerFrame data = {
		.EnableIBL = sceneDisabled ? 0u : settings.EnableIBL,
		.PreserveFogLuminance = settings.PreserveFogLuminance,
		// The shaders take the static menu IBL outside the world pass, and a portal pass is outside it.
		.UseStaticIBL = portalPass ? 0u : settings.UseStaticIBL,
		.DALCAmount = settings.DALCAmount,
		.EnvIBLScale = settings.EnvIBLScale,
		.SkyIBLScale = settings.SkyIBLScale,
		.EnvIBLSaturation = settings.EnvIBLSaturation,
		.SkyIBLSaturation = settings.SkyIBLSaturation,
		.FogAmount = settings.FogAmount,
		.DALCMode = settings.DALCMode
	};

	if (!sceneDisabled && globals::features::effects11.loaded) {
		auto& enb = globals::features::effects11;
		if (enb.enableEffect) {
			auto& settingManager = SettingManager::GetSingleton();
			if (settingManager.GetValue<bool>("EnableImageBasedLighting", "EFFECT")) {
				data.EnableIBL = Util::IsInterior() ? 0u : 1u;
				data.EnvIBLScale = 0.0f;
				data.SkyIBLScale = settingManager.GetInterpolatedTimeOfDayValue("MultiplicativeAmount", "IMAGEBASEDLIGHTING");
				data.DALCAmount = 1.0f;
				data.EnvIBLSaturation = 1.0f;
				data.SkyIBLSaturation = 1.0f;
				data.DALCMode = 3;
				data.FogAmount = 0.0f;
			}
		}
	}

	if (seamlessHold && !computedOutdoors)
		data.EnableIBL = 0;

	return data;
}

bool IBL::IsDisabledForCurrentScene() const
{
	const auto state = globals::state;
	if (!state)
		return false;

	const bool inLoadingScreen = settings.DisableInLoadingScreen && state->IsMainOrLoadingMenuOpen();
	const bool inWorldMap = settings.DisableInWorldMap && state->isMapMenuOpen;
	const bool inInterior = settings.DisableInInteriors && Util::IsInterior();
	return inLoadingScreen || inWorldMap || inInterior;
}

bool IBL::SeamlessStreetIBL() const
{
	// SeamlessSkyrim: the street merged into an interior (Interior Sun on for it) is lit with the sky's
	// IBL as outdoors, whether or not IBL is off for the interior. Without it the street seen through
	// the doorway was darker and less blue than outside, and changed at once on walking out.
	const auto state = globals::state;
	return state && settings.EnableIBL && computedOutdoors && globals::features::interiorSun.seamlessSun && Util::IsInterior() &&
	       !(settings.DisableInLoadingScreen && state->IsMainOrLoadingMenuOpen()) && !(settings.DisableInWorldMap && state->isMapMenuOpen) &&
	       !state->portalSharedDataActive;
}

void IBL::ReflectionsPrepass()
{
	if (loaded) {
		auto context = globals::d3d::context;

		bool sceneDisabled = IsDisabledForCurrentScene() && !SeamlessStreetIBL();

		// Set PS shader resource
		{
			std::array<ID3D11ShaderResourceView*, 4> srvs = {
				sceneDisabled ? nullptr : envIBLTexture->srv.get(),
				sceneDisabled ? nullptr : skyIBLTexture->srv.get(),
				staticDiffuseIBLTexture->srv.get(),
				staticSpecularIBLTexture->srv.get()
			};
			context->PSSetShaderResources(76, 4, srvs.data());
		}
	}
}

void IBL::Prepass()
{
	// SeamlessSkyrim: on walking out of an interior the environment cubemap (and the engine's
	// reflections cubemap) still hold the interior: the street and the player's weapon were dark for
	// a few frames, and the street changed from how it looked through the doorway. It keeps the
	// light it had there until the environment cubemap has been captured outdoors twice and the
	// engine has drawn the reflections cubemap's six faces (at most 300 frames): the IBL of the last
	// time outdoors, or none after loading a game indoors (GetCommonBufferData). The engine starts
	// drawing those faces some frames after the walk out, 13 to over 60; on the first walk out of a
	// session the sky's IBL was worked out from faces never drawn, and the street under the porches
	// was black until they came.
	{
		const bool interior = Util::IsInterior();
		if (seamlessSpaceChanged.exchange(false)) {
			seamlessHold = lastPrepassInterior && !interior;
			seamlessHoldFrames = 0;
			seamlessFade = 0.0f;
		}
		lastPrepassInterior = interior;
		constexpr uint kMaxHoldFrames = 300;
		const bool caughtUp = globals::features::dynamicCubemaps.capturesSinceReset >= 2 && seamlessReflectionFaces.load() == 0x3F;
		if (seamlessHold && (++seamlessHoldFrames > kMaxHoldFrames || caughtUp)) {
			seamlessHold = false;
			BeginSeamlessFade();
		}
	}

	if (IsDisabledForCurrentScene()) {
		// SeamlessSkyrim: the merged street still reads them. Bound only in ReflectionsPrepass, which
		// runs when a reflection cubemap is drawn, they were unbound for the main view indoors.
		if (SeamlessStreetIBL()) {
			BindForPortal(true);
		}
		return;
	}

	if (seamlessHold) {
		BindForPortal(true);
		return;
	}

	UpdateSeamlessFade();

	auto context = globals::d3d::context;

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;

	auto& envTexture = dynamicCubemaps.envTexture;

	// Unset PS shader resource
	{
		ID3D11ShaderResourceView* views[2]{ nullptr, nullptr };
		context->PSSetShaderResources(76, 2, views);
	}

	std::array<ID3D11ShaderResourceView*, 1> srvs = { (dynamicCubemaps.loaded && envTexture) ? envTexture->srv.get() : nullptr };
	std::array<ID3D11UnorderedAccessView*, 1> uavs = { envIBLTexture->uav.get() };
	std::array<ID3D11SamplerState*, 1> samplers = { Deferred::GetSingleton()->linearSampler };

	ID3D11ShaderResourceView* heldSRV = heldEnvIBLTexture->srv.get();
	context->CSSetShaderResources(1, 1, &heldSRV);

	// IBL - Environment cubemap SH projection (skip for DALC-based modes that don't use EnvIBL)
	if (settings.DALCMode < 2) {
		samplers[0] = Deferred::GetSingleton()->linearSampler;

		context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(GetDiffuseIBLCS(), nullptr, 0);
		globals::profiler->BeginPass("IBL::EnvDiffuseIBL");
		context->Dispatch(1, 1, 1);
		globals::profiler->EndPass();
	} else {
		// Still need to set sampler and shader for sky IBL dispatch below
		context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
		context->CSSetShader(GetDiffuseIBLCS(), nullptr, 0);
	}

	// IBL with sky (use game's native reflections cubemap directly)
	// SeamlessSkyrim: outdoors only. The sky term is 0 in interiors, and the street merged into one
	// is lit with the sky of the last time the player was out (SeamlessStreetIBL).
	const bool interior = Util::IsInterior();
	if (!interior) {
		auto renderer = globals::game::renderer;
		auto& reflections = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
		srvs.at(0) = reflections.SRV;
		heldSRV = heldSkyIBLTexture->srv.get();
		context->CSSetShaderResources(1, 1, &heldSRV);
		uavs.at(0) = skyIBLTexture->uav.get();

		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		globals::profiler->BeginPass("IBL::SkyDiffuseIBL");
		context->Dispatch(1, 1, 1);
		globals::profiler->EndPass();
	}

	// Reset
	{
		srvs.fill(nullptr);
		uavs.fill(nullptr);
		samplers.fill(nullptr);
		heldSRV = nullptr;

		context->CSSetShaderResources(1, 1, &heldSRV);
		context->CSSetSamplers(0, (uint)samplers.size(), samplers.data());
		context->CSSetShaderResources(0, (uint)srvs.size(), srvs.data());
		context->CSSetUnorderedAccessViews(0, (uint)uavs.size(), uavs.data(), nullptr);
		context->CSSetShader(nullptr, nullptr, 0);
	}

	// Set PS shader resource
	{
		ID3D11ShaderResourceView* views[2]{ envIBLTexture->srv.get(), skyIBLTexture->srv.get() };
		context->PSSetShaderResources(76, 2, views);
	}
	if (!interior) {
		computedOutdoors = true;
	}
}

void IBL::BeginSeamlessFade()
{
	// SeamlessSkyrim: taken over in one frame, the fresh IBL was a jump in the street's light some
	// steps after the door. It fades in from what the street was lit with until now.
	auto context = globals::d3d::context;
	seamlessFade = 1.0f;
	seamlessFadeFromNone = !computedOutdoors;
	if (computedOutdoors) {
		context->CopySubresourceRegion(heldEnvIBLTexture->resource.get(), 0, 0, 0, 0, envIBLTexture->resource.get(), 0, nullptr);
		context->CopySubresourceRegion(heldSkyIBLTexture->resource.get(), 0, 0, 0, 0, skyIBLTexture->resource.get(), 0, nullptr);
		return;
	}

	// Never outdoors before, IBL was off: the weather's ambient as an environment that gives the same
	// light, and no sky. The factor undoes what GetEnvIBLColor multiplies by: EnvIBLScale and the
	// ratio, lerp(1, 1 / factor, DALCAmount). Fully matched to the ambient there is none to undo.
	const auto& ambient = globals::state->lastSharedData;
	const float matched = settings.DALCAmount;
	const float factor = matched < 1.0f && settings.EnvIBLScale * matched < 1.0f && settings.EnvIBLScale > 0.0f ?
	                         (1.0f / settings.EnvIBLScale - matched) / (1.0f - matched) :
	                         1.0f;
	// The ambient's SH are of the light received, the texture's of the light around: the cosine lobe
	// takes a third off the directional band. DiffuseIBLCS and the shaders both turn the direction
	// around, hence the sign.
	constexpr float kDirectional = -1.5f;
	std::array<DirectX::PackedVector::XMHALF4, 3> env;
	const std::array channels{ &ambient.AmbientSHR, &ambient.AmbientSHG, &ambient.AmbientSHB };
	for (size_t i = 0; i < env.size(); ++i) {
		const auto& sh = *channels[i];
		env[i] = { sh.x * factor, sh.y * factor * kDirectional, sh.z * factor * kDirectional, sh.w * factor * kDirectional };
	}
	const std::array<DirectX::PackedVector::XMHALF4, 3> sky{};
	const D3D11_BOX box{ 0, 0, 0, 3, 1, 1 };
	context->UpdateSubresource(heldEnvIBLTexture->resource.get(), 0, &box, env.data(), sizeof(env), 0);
	context->UpdateSubresource(heldSkyIBLTexture->resource.get(), 0, &box, sky.data(), sizeof(sky), 0);
}

void IBL::UpdateSeamlessFade()
{
	if (seamlessFade == 0.0f && seamlessFadeWritten == 0.0f)
		return;
	constexpr float kFadeSeconds = 2.0f;
	const float weight = seamlessFade * seamlessFade * (3.0f - 2.0f * seamlessFade);
	const DirectX::PackedVector::XMHALF4 texel{ weight, seamlessFadeFromNone ? 1.0f : 0.0f, 0.0f, 0.0f };
	const D3D11_BOX box{ 3, 0, 0, 4, 1, 1 };
	for (auto* held : { heldEnvIBLTexture, heldSkyIBLTexture })
		globals::d3d::context->UpdateSubresource(held->resource.get(), 0, &box, &texel, sizeof(texel), 0);
	seamlessFadeWritten = weight;
	seamlessFade = std::max(0.0f, seamlessFade - *globals::game::deltaTime / kFadeSeconds);
}

void IBL::BindForPortal(bool a_outdoors)
{
	// SeamlessSkyrim: the street seen through a doorway from indoors was lit without the sky's IBL
	// (the textures weren't bound indoors), so it didn't match the street seen from outside. They
	// still hold the sky of the last time the player was out, which is what the street looks like.
	ID3D11ShaderResourceView* views[2]{ nullptr, nullptr };
	if (a_outdoors && computedOutdoors && envIBLTexture && skyIBLTexture) {
		views[0] = envIBLTexture->srv.get();
		views[1] = skyIBLTexture->srv.get();
	}
	globals::d3d::context->PSSetShaderResources(76, 2, views);
}

void IBL::SetupResources()
{
	GetDiffuseIBLCS();

	{
		D3D11_TEXTURE2D_DESC texDesc{
			.Width = 4,
			.Height = 1,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = 0
		};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = texDesc.MipLevels }
		};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = 0 }
		};

		envIBLTexture = new Texture2D(texDesc);
		envIBLTexture->CreateSRV(srvDesc);
		envIBLTexture->CreateUAV(uavDesc);
		skyIBLTexture = new Texture2D(texDesc);
		skyIBLTexture->CreateSRV(srvDesc);
		skyIBLTexture->CreateUAV(uavDesc);

		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const std::array<DirectX::PackedVector::XMHALF4, 4> noFade{};
		for (auto** held : { &heldEnvIBLTexture, &heldSkyIBLTexture }) {
			*held = new Texture2D(texDesc);
			(*held)->CreateSRV(srvDesc);
			globals::d3d::context->UpdateSubresource((*held)->resource.get(), 0, nullptr, noFade.data(), sizeof(noFade), 0);
		}
	}

	auto device = globals::d3d::device;

	logger::debug("Loading static Diffuse IBL textures...");
	{
		DirectX::ScratchImage image;
		try {
			std::filesystem::path path = "Data\\Shaders\\IBL\\DiffuseIBL.dds";

			DX::ThrowIfFailed(LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, image));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		ID3D11Resource* pResource = nullptr;
		try {
			DX::ThrowIfFailed(CreateTexture(device,
				image.GetImages(), image.GetImageCount(),
				image.GetMetadata(), &pResource));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		staticDiffuseIBLTexture = eastl::make_unique<Texture2D>(reinterpret_cast<ID3D11Texture2D*>(pResource), "IBL::StaticDiffuse");

		staticDiffuseIBLTexture->desc.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = staticDiffuseIBLTexture->desc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE,
			.TextureCube = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		staticDiffuseIBLTexture->CreateSRV(srvDesc);
	}

	logger::debug("Loading static Specular IBL textures...");
	{
		DirectX::ScratchImage image;
		try {
			std::filesystem::path path = "Data\\Shaders\\IBL\\SpecIBL.dds";

			DX::ThrowIfFailed(LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, image));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		ID3D11Resource* pResource = nullptr;
		try {
			DX::ThrowIfFailed(CreateTexture(device,
				image.GetImages(), image.GetImageCount(),
				image.GetMetadata(), &pResource));
		} catch (const DX::com_exception& e) {
			logger::error("{}", e.what());
			return;
		}

		staticSpecularIBLTexture = eastl::make_unique<Texture2D>(reinterpret_cast<ID3D11Texture2D*>(pResource), "IBL::StaticSpecular");

		staticSpecularIBLTexture->desc.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = staticSpecularIBLTexture->desc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE,
			.TextureCube = {
				.MostDetailedMip = 0,
				.MipLevels = 8 }
		};
		staticSpecularIBLTexture->CreateSRV(srvDesc);
	}
}

void IBL::ClearShaderCache()
{
	if (diffuseIBLCS)
		diffuseIBLCS->Release();
	diffuseIBLCS = nullptr;
}

ID3D11ComputeShader* IBL::GetDiffuseIBLCS()
{
	std::vector<std::pair<const char*, const char*>> defines;
	if (globals::features::dynamicCubemaps.loaded)
		defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });
	if (!diffuseIBLCS)
		diffuseIBLCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\IBL\\DiffuseIBLCS.hlsl", defines, "cs_5_0"));
	return diffuseIBLCS;
}
