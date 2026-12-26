#include "BuildInfo.h"
#include "Compatibility.h"
#include "Deferred.h"
#include "EngineFixes/WaterReflectionCubemapFix.h"
#include "Features/DynamicCubemaps.h"
#include "Features/IBL.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix/ShadowCasterManager.h"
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
#include "Menu.h"
#include "Menu/AdvancedSettingsRenderer.h"
#include "Menu/ThemeManager.h"
#include "NativeMenu/NativeMenu.h"
#include "OSAPI/OSPluginApi.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/EditorIDCache.h"
#include "Utils/FileSystem.h"
#include "Utils/VersionGate.h"
#include "VRAPI/CSpluginapi.h"

std::list<std::string> errors;

bool Load();

void InitializeLog([[maybe_unused]] spdlog::level::level_enum a_level = spdlog::level::info)
{
#ifndef NDEBUG
	auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
	const auto path = Util::PathHelpers::GetLogPath();
	if (path.empty()) {
		util::report_and_fail("Failed to find standard logging directory"sv);
	}

	auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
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
	logger::info("Loaded {} {}", Plugin::NAME, Plugin::VERSION.string());
	SKSE::Init(a_skse, { .log = false });
	if (Plugin::BUILD_DESCRIBE != std::format("v{}", Util::GetFormattedVersion(Plugin::VERSION)))
		logger::info("Build {}", Util::GetBuildLabel());
	SKSE::AllocTrampoline(1 << 12);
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

// SeamlessSkyrim: its exports, looked up by name (GetProcAddress).
#define DLLEXPORT __declspec(dllexport)

// SeamlessSkyrim door portals: called around a portal pass (see State::BeginPortalSharedData).
extern "C" DLLEXPORT void SeamlessPortal_BeginPass(RE::NiDirectionalLight* a_sun, bool a_interior)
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
extern "C" DLLEXPORT void SeamlessPortal_SetPortalCamera(float a_near, float a_far)
{
	if (globals::state) {
		globals::state->portalDepthRange = { a_near, a_far };
	}
}

// SeamlessSkyrim: the outdoor worldspace the portal pass draws (behind a city gate), kept until
// changed; nullptr = none. Terrain Shadows keeps its heightmap's shadows when the player's
// worldspace has none, and describes it in the portal pass.
extern "C" DLLEXPORT void SeamlessPortal_SetPortalWorldspace(RE::TESWorldSpace* a_worldspace)
{
	globals::features::terrainShadows.portalWorldspace = a_worldspace;
}

// SeamlessSkyrim: the sun's shadows for the next portal passes of an outdoor space, rendered with
// that space's own shadow light into shadow map arrays made like the engine's
// (kSHADOWMAPS_ESRAM, kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM); a_light nullptr = none.
extern "C" DLLEXPORT void SeamlessPortal_SetPortalShadows(RE::BSShadowDirectionalLight* a_light, ID3D11ShaderResourceView* a_shadowMaps, ID3D11ShaderResourceView* a_volumetricShadowMaps)
{
	if (globals::state) {
		globals::state->portalShadows = { a_light, a_shadowMaps, a_volumetricShadowMaps };
	}
}

// SeamlessSkyrim: the sun's shadows of a city gate's other side merged into the world (room 0),
// drawn before this frame's view of the world, as for SeamlessPortal_SetPortalShadows; a_light
// nullptr = none.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedSun(RE::BSShadowDirectionalLight* a_light, ID3D11ShaderResourceView* a_shadowMaps, ID3D11ShaderResourceView* a_volumetricShadowMaps)
{
	if (globals::state) {
		globals::state->mergedSun = { a_light, a_shadowMaps, a_volumetricShadowMaps };
	}
}

// The direction toward the sun outdoors at a_hour as Sky Sync turns it, from the sun's position
// vanilla gives it then (3 floats each). False: Sky Sync doesn't place the sun (off, or night).
// Indoors the sky updates no sun: the street merged into an interior is lit with this.
extern "C" DLLEXPORT bool SeamlessPortal_OutdoorSunDirection(float a_hour, const float* a_vanillaSunPosition, float* o_towardSun)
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
extern "C" DLLEXPORT void SeamlessPortal_SetStreetSky(RE::TESWorldSpace* a_worldspace, const float* a_placement)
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

static float FrameSunlightScale()
{
	return globals::game::imageSpaceManager->GetImageSpaceData().baseData.hdr.sunlightScale;
}

// The colour a light of the game's must have to light as a_light does (3 floats). The engine's
// lights carry the game's colours, which the shaders decode, but with Physical Sky the world's sun
// has a linear one they take as it is (LinearLighting::SetSunlightColor). Copied onto the portal
// scene's sun, that one would be decoded.
extern "C" DLLEXPORT void SeamlessPortal_GameLightColor(const RE::NiLight* a_light, float* o_rgb)
{
	RE::NiColor color = a_light->GetLightRuntimeData().diffuse;
	const auto& linearLighting = globals::features::linearLighting;
	if (linearLighting.IsSunlightOverridden(a_light)) {
		const float scale = FrameSunlightScale();
		color = linearLighting.LinearSunlightToGame(color * scale, scale);
	}
	o_rgb[0] = color.red;
	o_rgb[1] = color.green;
	o_rgb[2] = color.blue;
}

// The sunlight colour on the street shown in an interior (3 floats, the game's), from the weather's as
// vanilla blends it at this hour, as Sky Sync makes it outdoors; a_altitude: the street's height above
// its water level. False: Sky Sync doesn't run for the street, and io_sunlight is left as it was.
// a_sunlightScale: what the caller multiplies the colour by, the street's image space's (the frame's
// is the interior's).
extern "C" DLLEXPORT bool SeamlessPortal_StreetSunlightScaled(float a_altitude, float a_sunlightScale, float* io_sunlight)
{
	RE::NiColor sunlight{ io_sunlight[0], io_sunlight[1], io_sunlight[2] };
	bool working = false;
	if (!globals::features::skySync.SeamlessStreetSunlight(a_altitude, sunlight, working))
		return false;
	if (working) {
		const auto& linearLighting = globals::features::linearLighting;
		const auto linear = linearLighting.ToLinearSrgb({ sunlight.red, sunlight.green, sunlight.blue });
		sunlight = linearLighting.LinearSunlightToGame({ linear.x, linear.y, linear.z }, a_sunlightScale);
	}
	io_sunlight[0] = sunlight.red;
	io_sunlight[1] = sunlight.green;
	io_sunlight[2] = sunlight.blue;
	return true;
}

// For a SeamlessSkyrim from before SeamlessPortal_StreetSunlightScaled.
extern "C" DLLEXPORT bool SeamlessPortal_StreetSunlight(float a_altitude, float* io_sunlight)
{
	return SeamlessPortal_StreetSunlightScaled(a_altitude, FrameSunlightScale(), io_sunlight);
}

// Render::kShaderDataVersion of the SeamlessSkyrim release this patch belongs to, as SEAMLESS_VERSION
// in Common/Seamless.hlsli: the plugin drives no patch of another release, whose shaders would read
// SeamlessData by another layout. Bumped with them (docs/COMMUNITY-SHADERS-PATCH.md in SeamlessSkyrim).
constexpr int kSeamlessVersion = 1;

extern "C" DLLEXPORT int SeamlessPortal_Version()
{
	return kSeamlessVersion;
}

// False when Community Shaders found a DLL it can't run with and switched itself off (errors): the
// game's own shaders draw, and SeamlessSkyrim draws the doorway as without Community Shaders.
extern "C" DLLEXPORT bool SeamlessPortal_Running()
{
	return errors.empty();
}

// What SeamlessSkyrim sends for the shaders, copied into the shared data as it is (Common/Seamless.hlsli
// lays it out): a_view 0 for the world's passes, 1 for the next portal passes. a_count float4s.
extern "C" DLLEXPORT void SeamlessPortal_SetShaderData(int a_view, const float* a_data, int a_count)
{
	std::memcpy(globals::state->seamlessData[a_view], a_data, static_cast<size_t>(a_count) * sizeof(float4));
}

// The street merged into an interior can be lit with the sky's IBL it has outdoors.
extern "C" DLLEXPORT bool SeamlessPortal_StreetIBL()
{
	const auto& ibl = globals::features::ibl;
	return ibl.loaded && ibl.SeamlessStreetIBL();
}

// The street merged into an interior: the sun's light and shadows on (Interior Sun), as for an
// interior flagged for them.
extern "C" DLLEXPORT void SeamlessPortal_SetInteriorSun(bool a_on)
{
	globals::features::interiorSun.seamlessSun = a_on;
}

// SeamlessSkyrim walked the player out of a doorway: the skylighting probes around the street settle
// in the next frames at once, as they would behind a loading screen.
extern "C" DLLEXPORT void SeamlessPortal_SettleSkylighting()
{
	globals::features::skylighting.seamlessSettleFrames = 32;
}

// SeamlessSkyrim teleported the camera through a doorway this frame: frame generation starts
// afresh at its present instead of making a frame between the two places.
extern "C" DLLEXPORT void SeamlessPortal_CameraCut()
{
	FidelityFX::seamlessCameraCut = true;
}

// SeamlessSkyrim carried the player into another space without a loading screen (called after the
// teleport, before the first frame there): what a loading screen's close resets is reset, and IBL
// holds the street's on walking out of an interior.
extern "C" DLLEXPORT void SeamlessPortal_SpaceChanged()
{
	auto& cubemaps = globals::features::dynamicCubemaps;
	cubemaps.resetCapture[0] = true;
	cubemaps.resetCapture[1] = true;
	// IBL's hold waits for two captures of the new space, and IBL::Prepass runs before the capture
	// that resets the count: it read the old space's count, and let go once the reflections' faces
	// were drawn, with the room's capture still in the environment cubemap (in Community Shaders
	// 1.9.1, without the faces' condition, the first walk out of a session had no ambient at all for
	// a third of a second). The capture under way starts over, as on a jump in game time.
	cubemaps.capturesSinceReset = 0;
	cubemaps.nextTask = DynamicCubemaps::NextTask::kCaptureInferAndIrradianceA;
	globals::features::ibl.seamlessSpaceChanged = true;
	WaterReflectionCubemapFix::seamlessKeep = true;
	// The first frame had the old space's sun shadows, and none of the new one's shadow casting lights.
	ShadowCasterManager::DrainSessionReset();
	// Whether the room has sun is read after the frame's shadow maps are culled: the first ones had the
	// windows' openings shut, and no sunlight on the floor.
	if (globals::features::interiorSun.loaded)
		globals::features::interiorSun.EarlyPrepass();
}

// SeamlessSkyrim carried the player through a city gate whose other side was merged: the same sky and
// the same surroundings, so of SpaceChanged only the lights with shadows, which are other lights now,
// and IBL's hold: the reflections it is worked out of show another distant land.
extern "C" DLLEXPORT void SeamlessPortal_GateCrossed()
{
	globals::features::ibl.seamlessSpaceChanged = true;
	WaterReflectionCubemapFix::seamlessKeep = true;
	ShadowCasterManager::DrainSessionReset();
}

// Whether the first frame drawn in a new space is lit as the next ones: SeamlessSkyrim shows the one
// before the crossing in its place otherwise. Physical Sky takes its state for a frame before the
// player is carried over, and its first frame hasn't been looked at.
extern "C" DLLEXPORT bool SeamlessPortal_FirstFrameRight()
{
	const auto& sky = globals::features::physicalSky;
	return !(sky.loaded && sky.settings.enabled);
}

extern "C" DLLEXPORT void SeamlessPortal_EndPass()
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

// SKSE keeps one listener per plugin handle, so CSAP and OSAP share this callback.
void PluginApiMessageHandler(SKSE::MessagingInterface::Message* message)
{
	CSPluginAPI::ModMessageHandler(message);
	OSPluginAPI::ModMessageHandler(message);
}

void MessageHandler(SKSE::MessagingInterface::Message* message)
{
	switch (message->type) {
	case SKSE::MessagingInterface::kPostLoad:
		{
			// Null sender: consumer plugins dispatch the interface request to us by name.
			auto messaging = SKSE::GetMessagingInterface();
			if (!messaging || !messaging->RegisterListener(nullptr, PluginApiMessageHandler))
				logger::error("Failed to register Community Shaders API message listener");
			else
				logger::info("Registered Community Shaders API message listener during PostLoad");

			break;
		}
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

				globals::menu->RegisterPluginActions();
				for (auto* feature : Feature::GetFeatureList())
					feature->RegisterUxActions();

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
				RE::DebugMessageBox(std::format("{}\n{}\nAll hooks and features are disabled.", Plugin::DISPLAY_NAME, errorMessage).c_str());
			}

			if (errors.empty()) {
				globals::OnDataLoaded();
				State::RegisterSceneTransitions();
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

				if (shaderCache->HasFeatureSetChanges()) {
					shaderCache->CommitFeatureSetChange();
				} else if (shaderCache->IsDiskCacheActive()) {
					shaderCache->WriteDiskCacheInfo();
				}

				Feature::ForEachLoadedFeature("DataLoaded", [](Feature* feature) { feature->DataLoaded(); });
				globals::state->startupMenuInitializationComplete.store(true, std::memory_order_release);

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
	if (REL::Module::IsVR()) {  // Pre-ReInit check; globals::game::isVR not populated yet
		REL::IDDB::get().IsVRAddressLibraryAtLeastVersion("0.311.0", true);
	}

	auto privateProfileRedirectorVersion = Util::GetDllVersion(L"Data/SKSE/Plugins/PrivateProfileRedirector.dll");
	if (privateProfileRedirectorVersion.has_value() && privateProfileRedirectorVersion.value().compare(REL::Version(0, 6, 2)) == std::strong_ordering::less) {
		stl::report_and_fail("Old version of PrivateProfileRedirector detected, 0.6.2+ required if using it."sv);
	}

	// Frame generation is flatrim-only; the DRS reset must precede any D3D device.
	if (!REL::Module::IsVR()) {
		Streamline::EnsureDriverProfileAllowsDLSSG();

		if (Streamline::IsSmoothMotionEnabledForProfile())
			logger::warn(
				"NVIDIA Smooth Motion is enabled for this profile. It is known to crash "
				"alongside D3D11 hooking mods (including this plugin). Disable Smooth "
				"Motion for Skyrim Special Edition in the NVIDIA App if you experience "
				"crashes at startup.");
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

	for (const auto& plugin : Compatibility::GetIncompatiblePlugins()) {
		if (std::filesystem::exists(plugin.dll)) {
			auto dllName = stl::utf16_to_utf8(plugin.dll).value_or("<unicode conversion error>"s);
			auto errorMessage = plugin.reason.empty() ?
			                        std::format("Incompatible DLL {} detected. Remove it to use {}.", dllName, Plugin::DISPLAY_NAME) :
			                        std::format("Incompatible DLL {} detected ({}). Remove it to use {}.", dllName, plugin.reason, Plugin::DISPLAY_NAME);
			logger::error("{}", errorMessage);
			errors.push_back(errorMessage);
		}
	}

	for (const auto& plugin : Compatibility::GetOutdatedPlugins()) {
		if (!std::filesystem::exists(plugin.dll))
			continue;
		const auto version = Util::GetDllVersion(plugin.dll);
		if (Util::IsBelowMinimum(version, plugin.minimumVersion, plugin.blockUnreadableVersion)) {
			auto dllName = stl::utf16_to_utf8(plugin.dll).value_or("<unicode conversion error>"s);
			const auto versionString = version ? version->string(".") : "<unknown>"s;
			auto errorMessage = plugin.reason.empty() ?
			                        std::format("Incompatible version {} of {} detected ({} or newer required). Update or remove it to use {}.", versionString, dllName, plugin.minimumVersion.string("."), Plugin::DISPLAY_NAME) :
			                        std::format("Incompatible version {} of {} detected ({} or newer required; {}). Update or remove it to use {}.", versionString, dllName, plugin.minimumVersion.string("."), plugin.reason, Plugin::DISPLAY_NAME);
			logger::error("{}", errorMessage);
			errors.push_back(errorMessage);
		}
	}

	auto pushMissingDllError = [&](std::string_view dllName) {
		auto errorMessage = std::format("Required DLL {} was missing. Install it to use {}.", dllName, Plugin::DISPLAY_NAME);
		logger::error("{}", errorMessage);
		errors.push_back(errorMessage);
	};

	// Engine Fixes: VR accepts either EngineFixesVR.dll or the EngineFixes.dll NG
	if (globals::game::isVR) {
		if (!LoadLibrary(L"Data/SKSE/Plugins/EngineFixesVR.dll") && !LoadLibrary(L"Data/SKSE/Plugins/EngineFixes.dll")) {
			pushMissingDllError("EngineFixesVR.dll or EngineFixes.dll");
		}
	} else {
		if (!LoadLibrary(L"Data/SKSE/Plugins/EngineFixes.dll")) {
			pushMissingDllError(stl::utf16_to_utf8(L"Data/SKSE/Plugins/EngineFixes.dll").value_or("<unicode conversion error>"s));
		}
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
