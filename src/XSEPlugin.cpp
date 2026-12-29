#include "Deferred.h"
#include "EngineFixes/ShadowCascadeCacheFix.h"
#include "EngineFixes/WaterReflectionCubemapFix.h"
#include "Features/DynamicCubemaps.h"
#include "Features/IBL.h"
#include "Features/InteriorSun.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Features/SkySync.h"
#include "Features/Skylighting.h"
#include "Features/TerrainShadows.h"
#include "Features/Upscaling.h"
#include "FrameAnnotations.h"
#include "Globals.h"
#include "Hooks.h"
#include "I18n/I18n.h"
#include "Integrity.h"
#include "Menu.h"
#include "Menu/AdvancedSettingsRenderer.h"
#include "Menu/ThemeManager.h"
#include "NativeMenu/NativeMenu.h"
#include "Presets/UnifiedPresetCatalog.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/ColorSpace.h"
#include "Utils/EditorIDCache.h"

std::list<std::string> errors;

bool Load();

void InitializeLog([[maybe_unused]] spdlog::level::level_enum a_level = spdlog::level::info)
{
#ifndef NDEBUG
	auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
	auto path = logger::log_directory();
	if (!path) {
		util::report_and_fail("Failed to find standard logging directory"sv);
	}

	*path /= std::format("{}.log"sv, Plugin::NAME);
	auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
#endif

#ifndef NDEBUG
	const auto level = spdlog::level::trace;
#else
	const auto level = a_level;
#endif

	auto log = std::make_shared<spdlog::logger>("global log"s, std::move(sink));
	log->set_level(level);
	log->flush_on(spdlog::level::info);

	spdlog::set_default_logger(std::move(log));
	spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] [%t] [%s:%#] %v");
}

SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* a_skse)
{
#ifndef NDEBUG
	while (!REX::W32::IsDebuggerPresent()) {};
#endif
	InitializeLog();
	SKSE::Init(a_skse);
	logger::info("Community Shaders {} | branch: {} | describe: {} | hash: {}{}",
		Util::GetFormattedVersion(Plugin::VERSION),
		Plugin::BUILD_BRANCH.empty() ? "(detached)" : Plugin::BUILD_BRANCH,
		Plugin::BUILD_DESCRIBE,
		Plugin::BUILD_HASH.empty() ? "unknown" : Plugin::BUILD_HASH,
		Plugin::BUILD_DIRTY ? " (dirty)" : "");
	SKSE::AllocTrampoline(1 << 10);
	return Load();
}

SKSE_PLUGIN_VERSION = []() noexcept {
	SKSE::PluginVersionData v;
	v.PluginName(Plugin::NAME.data());
	v.PluginVersion(Plugin::VERSION);
	v.UsesAddressLibrary();
	v.UsesNoStructs();
	return v;
}();

// SeamlessSkyrim door portals: called around a portal pass (see State::BeginPortalSharedData).
SKSE_EXPORT void SeamlessPortal_BeginPass(RE::NiDirectionalLight* a_sun, bool a_interior)
{
	if (globals::state && globals::state->sharedDataCB) {
		globals::state->BeginPortalSharedData(a_sun, a_interior);
	}
	// The player may walk through this door next: the other kind of space must not compile its
	// composite shader on the main thread then.
	if (globals::deferred) {
		globals::deferred->PrecompileComposites();
	}
}

// SeamlessSkyrim: the near and far distance of the camera the next portal passes draw with, for
// turning their depth into distance; a_far 0 = the world camera's.
SKSE_EXPORT void SeamlessPortal_SetPortalCamera(float a_near, float a_far)
{
	if (globals::state) {
		globals::state->portalDepthRange = { a_near, a_far };
	}
}

// SeamlessSkyrim: the outdoor worldspace the portal pass draws (behind a city gate), kept until
// changed; nullptr = none. Terrain Shadows keeps its heightmap's shadows when the player's
// worldspace has none, and describes it in the portal pass.
SKSE_EXPORT void SeamlessPortal_SetPortalWorldspace(RE::TESWorldSpace* a_worldspace)
{
	globals::features::terrainShadows.portalWorldspace = a_worldspace;
}

// SeamlessSkyrim: the sun's shadows for the next portal passes of an outdoor space, rendered with
// that space's own shadow light into shadow map arrays made like the engine's
// (kSHADOWMAPS_ESRAM, kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM); a_light nullptr = none.
SKSE_EXPORT void SeamlessPortal_SetPortalShadows(RE::BSShadowDirectionalLight* a_light, ID3D11ShaderResourceView* a_shadowMaps, ID3D11ShaderResourceView* a_volumetricShadowMaps)
{
	if (globals::state) {
		globals::state->portalShadows = { a_light, a_shadowMaps, a_volumetricShadowMaps };
	}
}

// SeamlessSkyrim: the sun's shadows of a city gate's other side merged into the world (room 0),
// drawn before this frame's view of the world, as for SeamlessPortal_SetPortalShadows; a_light
// nullptr = none.
SKSE_EXPORT void SeamlessPortal_SetMergedSun(RE::BSShadowDirectionalLight* a_light, ID3D11ShaderResourceView* a_shadowMaps, ID3D11ShaderResourceView* a_volumetricShadowMaps)
{
	if (globals::state) {
		globals::state->mergedSun = { a_light, a_shadowMaps, a_volumetricShadowMaps };
	}
}

// The shaders take the sun's sharp shadow from the engine's screen-space mask, not from the shadow maps:
// SeamlessSkyrim then shades the merged side of a city gate in that mask with its own maps.
SKSE_EXPORT bool SeamlessPortal_SunFromMask()
{
	return true;
}

// The light in the air (volumetric lighting) of the street merged into an interior is drawn, and kept
// out of the room's air (VolumetricLighting::EarlyPrepass, ISVolumetricLightingAccumulateCS.hlsl):
// SeamlessSkyrim then gives it the street's weather and sun colour.
SKSE_EXPORT bool SeamlessPortal_StreetAir()
{
	return true;
}

// The direction toward the sun outdoors at a_hour as Sky Sync turns it, from the sun's position
// vanilla gives it then (3 floats each). False: Sky Sync doesn't place the sun (off, or night).
// Indoors the sky updates no sun: the street merged into an interior is lit with this.
SKSE_EXPORT bool SeamlessPortal_OutdoorSunDirection(float a_hour, const float* a_vanillaSunPosition, float* o_towardSun)
{
	RE::NiPoint3 towardSun;
	if (!globals::features::skySync.OutdoorSunDirection(a_hour, { a_vanillaSunPosition[0], a_vanillaSunPosition[1], a_vanillaSunPosition[2] }, towardSun))
		return false;
	o_towardSun[0] = towardSun.x;
	o_towardSun[1] = towardSun.y;
	o_towardSun[2] = towardSun.z;
	return true;
}

// The street merged into the interior the player is in (with SeamlessPortal_SetInteriorSun): its
// worldspace, and how it is placed in the interior: a_placement is the rotation from the street's
// coordinates into the interior's (3x3, rows), then z scale and z offset (interior z = street z *
// scale + offset). Physical Sky draws the sky and the distance seen through the doorway as outdoors.
// nullptr: none.
SKSE_EXPORT void SeamlessPortal_SetStreetSky(RE::TESWorldSpace* a_worldspace, const float* a_placement)
{
	auto& street = globals::features::physicalSky.seamlessStreet;
	street.worldspace = a_worldspace;
	if (a_worldspace) {
		for (int row = 0; row < 3; ++row) {
			for (int column = 0; column < 3; ++column)
				street.toInterior.entry[row][column] = a_placement[row * 3 + column];
		}
		street.zScale = a_placement[9];
		street.zOffset = a_placement[10];
	}
}

// The cells of that street, a_count of them; 0: none. The engine's grid of cells is empty indoors, and the
// terrain virtual texture has to know which land the street's draws can cover.
SKSE_EXPORT void SeamlessPortal_SetStreetCells(RE::TESObjectCELL* const* a_cells, int a_count)
{
	globals::state->seamlessStreetCells.assign(a_cells, a_cells + a_count);
}

// A colour Linear Lighting's sunlight override holds (working space, no sunlight scale) as the game's.
// sunlightScale: what a light without the override gets on top.
static RE::NiColor WorkingSunlightToGame(RE::NiColor color, float sunlightScale)
{
	const auto& linearLighting = globals::features::linearLighting;
	color = color * (1.0f / sunlightScale);
	if (linearLighting.IsLinearLightingActive()) {
		if (linearLighting.IsACEScgActive())
			Util::ColorSpace::AP1GamutToSRGB(&color.red);
		Util::ColorSpace::LinearToSRGB(&color.red);
	}
	return color;
}

// The colour a light of the game's must have to light as a_light does (3 floats). The engine's
// lights carry the game's colours, which Linear Lighting converts and scales as they are drawn,
// but Sky Sync gives the world's sun one already converted (LinearLighting::SetSunlightColor).
// Copied onto the portal scene's sun, that one was converted a second time: the city behind
// Whiterun's gate was blown out to white wherever the sun fell.
SKSE_EXPORT void SeamlessPortal_GameLightColor(const RE::NiLight* a_light, float* o_rgb)
{
	RE::NiColor color = a_light->GetLightRuntimeData().diffuse;
	if (globals::features::linearLighting.IsSunlightOverridden(a_light))
		color = WorkingSunlightToGame(color, globals::features::linearLighting.GetSunlightScale(nullptr));
	o_rgb[0] = color.red;
	o_rgb[1] = color.green;
	o_rgb[2] = color.blue;
}

// The sunlight colour on the street shown in an interior (3 floats, the game's), from the weather's as
// vanilla blends it at this hour, as Sky Sync makes it outdoors. a_altitude: the street's height above
// its water level, unused (this Sky Sync has no horizon dip). False: Sky Sync doesn't run for the
// street, and io_sunlight is left as it was.
// a_sunlightScale: what the caller multiplies the colour by, the street's image space's. The frame's is
// the interior's: divided by that one, Physical Sky's sunlight came back 10000 times too bright in a
// room of Helios, whose interiors have a sunlight scale of 0.0001.
SKSE_EXPORT bool SeamlessPortal_StreetSunlightScaled(float, float a_sunlightScale, float* io_sunlight)
{
	RE::NiColor sunlight{ io_sunlight[0], io_sunlight[1], io_sunlight[2] };
	bool working = false;
	if (!globals::features::skySync.SeamlessStreetSunlight(sunlight, working))
		return false;
	if (working) {
		// Outdoors Physical Sky's colour lights as it is, but in an interior Linear Lighting takes the
		// directional light's for a legacy one, the response of a white surface, and multiplies it by pi
		// (GetCommonBufferData): the street through a doorway had three times the sun it has outside.
		const bool legacy = globals::features::linearLighting.IsLinearLightingActive() && Util::IsInterior() && !globals::features::physicalSky.settings.forceEnableAllInteriorCells;
		sunlight = WorkingSunlightToGame(sunlight, a_sunlightScale * (legacy ? RE::NI_PI : 1.0f));
	}
	io_sunlight[0] = sunlight.red;
	io_sunlight[1] = sunlight.green;
	io_sunlight[2] = sunlight.blue;
	return true;
}

// For a SeamlessSkyrim from before SeamlessPortal_StreetSunlightScaled.
SKSE_EXPORT bool SeamlessPortal_StreetSunlight(float a_altitude, float* io_sunlight)
{
	return SeamlessPortal_StreetSunlightScaled(a_altitude, globals::features::linearLighting.GetSunlightScale(nullptr), io_sunlight);
}

// Render::kShaderDataVersion of the SeamlessSkyrim release this patch belongs to, as SEAMLESS_VERSION
// in Common/Seamless.hlsli: the plugin drives no patch of another release, whose shaders would read
// SeamlessData by another layout. Bumped with them (docs/COMMUNITY-SHADERS-PATCH.md in SeamlessSkyrim).
constexpr int kSeamlessVersion = 1;

SKSE_EXPORT int SeamlessPortal_Version()
{
	return kSeamlessVersion;
}

// False when Community Shaders found a DLL it can't run with and switched itself off (errors): the
// game's own shaders draw, and SeamlessSkyrim draws the doorway as without Community Shaders.
SKSE_EXPORT bool SeamlessPortal_Running()
{
	return errors.empty();
}

// What SeamlessSkyrim sends for the shaders, copied into the shared data as it is (Common/Seamless.hlsli
// lays it out): a_view 0 for the world's passes, 1 for the next portal passes. a_count float4s.
SKSE_EXPORT void SeamlessPortal_SetShaderData(int a_view, const float* a_data, int a_count)
{
	std::memcpy(globals::state->seamlessData[a_view], a_data, static_cast<size_t>(a_count) * sizeof(float4));
}

// SeamlessSkyrim's colours are the game's; Linear Lighting converts the engine's own before the
// shaders see them, so the plugin has each of its own (3 floats) converted here, in place.
SKSE_EXPORT void SeamlessPortal_ColorToWorking(float* a_rgb)
{
	globals::features::linearLighting.SRGBToWorking(a_rgb);
}

// The street merged into an interior can be lit with the sky's IBL it has outdoors.
SKSE_EXPORT bool SeamlessPortal_StreetIBL()
{
	const auto& ibl = globals::features::ibl;
	return ibl.loaded && ibl.SeamlessStreetIBL();
}

// The street merged into an interior: the sun's light and shadows on (Interior Sun), as for an
// interior flagged for them.
SKSE_EXPORT void SeamlessPortal_SetInteriorSun(bool a_on)
{
	globals::features::interiorSun.seamlessSun = a_on;
}

// SeamlessSkyrim walked the player out of a doorway: the skylighting probes around the street settle
// in the next frames at once, as they would behind a loading screen.
SKSE_EXPORT void SeamlessPortal_SettleSkylighting()
{
	globals::features::skylighting.seamlessSettleFrames = 16;
}

// SeamlessSkyrim teleported the camera through a doorway this frame: frame generation starts
// afresh at its present instead of making a frame between the two places.
SKSE_EXPORT void SeamlessPortal_CameraCut()
{
	FidelityFX::seamlessCameraCut = true;
}

// SeamlessSkyrim carried the player into another space without a loading screen (called after the
// teleport, before the first frame there): what a loading screen's close resets is reset, and IBL
// holds the street's on walking out of an interior.
SKSE_EXPORT void SeamlessPortal_SpaceChanged()
{
	auto& cubemaps = globals::features::dynamicCubemaps;
	cubemaps.resetCapture[0] = true;
	cubemaps.resetCapture[1] = true;
	// IBL's hold waits for two captures of the new space, and IBL::Prepass runs before the capture
	// that resets the count: it read the old space's count and let go in its first frame. The street
	// was lit with the room's capture and a reflections cubemap never drawn outdoors (on the first
	// walk out of a session, no ambient at all for a third of a second). The capture under way
	// starts over, as on a jump in game time.
	cubemaps.capturesSinceReset = 0;
	cubemaps.nextTask = DynamicCubemaps::NextTask::kCaptureInferAndIrradianceA;
	globals::features::ibl.seamlessSpaceChanged = true;
	// Both sides of a city gate share coordinates: the kept cascades still covered the view, with the
	// casters of the side the player left.
	ShadowCascadeCacheFix::Invalidate();
}

// SeamlessSkyrim carried the player through a city gate whose other side was merged: the same sky and
// the same surroundings, so of SpaceChanged only the kept cascades, which hold the casters of the side
// left, and IBL's hold: the reflections it is worked out of show another distant land.
SKSE_EXPORT void SeamlessPortal_GateCrossed()
{
	globals::features::ibl.seamlessSpaceChanged = true;
	WaterReflectionCubemapFix::seamlessKeep = true;
	ShadowCascadeCacheFix::Invalidate();
}

SKSE_EXPORT void SeamlessPortal_EndPass()
{
	if (globals::state && globals::state->portalSharedDataActive) {
		globals::state->EndPortalSharedData();
	}
}

SKSE_PLUGIN_QUERY(const SKSE::QueryInterface*, SKSE::PluginInfo* pluginInfo)
{
	pluginInfo->name = SKSEPlugin_Version.pluginName;
	pluginInfo->infoVersion = SKSE::PluginInfo::kVersion;
	pluginInfo->version = SKSEPlugin_Version.pluginVersion;
	return true;
}

void MessageHandler(SKSE::MessagingInterface::Message* message)
{
	switch (message->type) {
	case SKSE::MessagingInterface::kPreLoadGame:
	case SKSE::MessagingInterface::kNewGame:
		{
			AdvancedSettingsRenderer::ResetDevelopmentConditionsState();
			if (errors.empty())
				Feature::ForEachLoadedFeature("GameReset", [](Feature* feature) { feature->GameReset(); });
			break;
		}
	case SKSE::MessagingInterface::kPostPostLoad:
		{
			if (errors.empty()) {
				Deferred::Hooks::Install();
				Hooks::Install();
				Util::EditorIDCache::Install();
				EngineFix::InstallOnPostPostLoadFixes();
				FrameAnnotations::OnPostPostLoad();

				globals::state->flatWorldMapLoaded = GetModuleHandleW(L"FlatMapMarkersSSE.dll") != nullptr;
				if (globals::state->flatWorldMapLoaded)
					logger::info("FlatMapMarkersSSE detected, treating the world map as flat art");

				auto shaderCache = globals::shaderCache;

				// Run feature PostPostLoad() first so features can disable themselves if needed
				Feature::ForEachLoadedFeature("PostPostLoad", [](Feature* feature) { feature->PostPostLoad(); });

				// Now validate disk cache after features have had a chance to modify their state
				shaderCache->ValidateDiskCache();

				if (shaderCache->UseFileWatcher())
					shaderCache->StartFileWatcher();
			}

			break;
		}
	case SKSE::MessagingInterface::kDataLoaded:
		{
			for (auto it = errors.begin(); it != errors.end(); ++it) {
				auto& errorMessage = *it;
				RE::DebugMessageBox(std::format("Community Shaders\n{}, will disable all hooks and features", errorMessage).c_str());
			}

			if (errors.empty()) {
				globals::OnDataLoaded();
				State::RegisterSceneTransitions();
				UnifiedPresetCatalog::GetSingleton().ShowStartupConflicts();
				EngineFix::InstallOnDataLoadedFixes();
				FrameAnnotations::OnDataLoaded();

				auto shaderCache = globals::shaderCache;
				shaderCache->menuLoaded = true;

				while (shaderCache->IsCompiling() && !shaderCache->backgroundCompilation && !globals::game::quitGame) {
					std::this_thread::sleep_for(100ms);
				}

				if (globals::game::quitGame) {
					logger::info("Game was closed, skipping feature DataLoaded methods");
					break;
				}

				if (shaderCache->IsDiskCache()) {
					shaderCache->WriteDiskCacheInfo();
				}

				Feature::ForEachLoadedFeature("DataLoaded", [](Feature* feature) { feature->DataLoaded(); });

				NativeMenu::Register();
			}

			break;
		}
	case SKSE::MessagingInterface::kPostLoadGame:
		{
			AdvancedSettingsRenderer::ResetDevelopmentConditionsState();
			if (errors.empty())
				Feature::ForEachLoadedFeature("GameLoaded", [](Feature* feature) { feature->GameLoaded(); });
			break;
		}
	}
}

bool Load()
{
	auto privateProfileRedirectorVersion = Util::GetDllVersion(L"Data/SKSE/Plugins/PrivateProfileRedirector.dll");
	if (privateProfileRedirectorVersion.has_value() && privateProfileRedirectorVersion.value().compare(REL::Version(0, 6, 2)) == std::strong_ordering::less) {
		stl::report_and_fail("Old version of PrivateProfileRedirector detected, 0.6.2+ required if using it."sv);
	}

	auto messaging = SKSE::GetMessagingInterface();
	messaging->RegisterListener("SKSE", MessageHandler);

	globals::OnInit();
	globals::ReInit();

	auto state = globals::state;

	// Initialize i18n system (loads English fallback and discovers available locales)
	I18n::GetSingleton()->Init();

	state->Load();
	state->LoadTheme();  // Load the active theme preset

	// Initialize theme system - create default themes and discover existing ones
	globals::menu->CreateDefaultThemes();  // Creates JSON files if they don't exist
	auto themeManager = ThemeManager::GetSingleton();
	themeManager->DiscoverThemes();  // Discover all available themes

	auto log = spdlog::default_logger();
	log->set_level(state->GetLogLevel());

	Integrity::Start();

	const std::array incompatibleDLLs = {
		L"Data/SKSE/Plugins/ShaderTools.dll",
		L"Data/SKSE/Plugins/SSEShaderTools.dll",
		L"Data/SKSE/Plugins/SkyrimUpscaler.dll",
		L"Data/SKSE/Plugins/EVLaS.dll",
		L"Data/SKSE/Plugins/AELAS.dll",
		L"Data/SKSE/Plugins/SSEReShadeHelper.dll",
		L"Data/SKSE/Plugins/TAASharpen.dll",
		L"Data/SKSE/Plugins/NVIDIA_Reflex.dll",
		L"Data/SKSE/Plugins/MARA.dll",
		L"Data/SKSE/Plugins/NativeWaterLightStabilizer.dll",
		L"Data/SKSE/Plugins/HorizonFix.dll",
		L"Data/SKSE/Plugins/DynamicWetness.dll",
		L"Data/SKSE/Plugins/NMN_DeformableTerrain.dll",
		L"Data/SKSE/Plugins/NativeMeshLightFlickerFix.dll",
		L"Data/SKSE/Plugins/DripSim.dll",
		L"Data/SKSE/Plugins/DripSimRain.dll",
		L"Data/SKSE/Plugins/FasterLighting.dll"
	};

	for (const auto dll : incompatibleDLLs) {
		if (std::filesystem::exists(dll)) {
			auto errorMessage = std::format("Incompatible DLL {} detected", stl::utf16_to_utf8(dll).value_or("<unicode conversion error>"s));
			logger::error("{}", errorMessage);
			errors.push_back(errorMessage);
		}
	}

	const auto path = std::filesystem::path("Data/SKSE/Plugins/SexLabUtil.dll");

	DWORD dummy;
	const auto size = GetFileVersionInfoSizeW(path.c_str(), &dummy);

	if (size) {
		std::vector<std::byte> data(size);

		if (GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
			VS_FIXEDFILEINFO* info = nullptr;
			UINT infoSize = 0;

			if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &infoSize) && info) {
				const auto major = HIWORD(info->dwFileVersionMS);

				if (major < 2) {
					auto errorMessage = std::format("Incompatible version of SexLabUtil.dll detected. Use SexLab P+ instead");
					logger::error("{}", errorMessage);
					errors.push_back(errorMessage);
				}
			}
		}
	}

	auto pushMissingDllError = [&](std::string_view dllName) {
		auto errorMessage = std::format("Required DLL {} was missing", dllName);
		logger::error("{}", errorMessage);
		errors.push_back(errorMessage);
	};

	if (!LoadLibrary(L"Data/SKSE/Plugins/EngineFixes.dll")) {
		pushMissingDllError(stl::utf16_to_utf8(L"Data/SKSE/Plugins/EngineFixes.dll").value_or("<unicode conversion error>"s));
	}

	// Empty RequiredDLLs array, if necessary we can add a dll here in the future without needing to modify the plugin loading logic.
	const std::array<LPCWSTR, 0> requiredDLLs{};

	for (const auto dll : requiredDLLs) {
		if (!LoadLibrary(dll)) {
			pushMissingDllError(stl::utf16_to_utf8(dll).value_or("<unicode conversion error>"s));
		}
	}

	if (errors.empty()) {
		Hooks::InstallEarlyHooks();
		logger::info("Calling feature Load methods");
		Feature::ForEachLoadedFeature("Load", [](Feature* feature) { feature->Load(); });
	}

	return true;
}
