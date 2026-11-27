#include "BuildInfo.h"
#include "Compatibility.h"
#include "Deferred.h"
#include "Features/InteriorSun.h"
#include "Features/SkySync.h"
#include "Features/Skylighting.h"
#include "Features/TerrainShadows.h"
#include "Features/Upscaling.h"
#include "FrameAnnotations.h"
#include "Globals.h"
#include "Hooks.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Menu/ThemeManager.h"
#include "NativeMenu/NativeMenu.h"
#include "ShaderCache.h"
#include "State.h"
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

// SeamlessSkyrim: the plane of the door the portal camera looks out through, in world
// coordinates (unit normal pointing away from the camera, offset), for the next portal passes;
// nullptr = none. Everything on the camera's side of it is not drawn in a portal pass.
extern "C" DLLEXPORT void SeamlessPortal_SetPortalClip(const float* a_plane)
{
	if (globals::state) {
		globals::state->portalClip = a_plane ? float4{ a_plane[0], a_plane[1], a_plane[2], a_plane[3] } : float4{};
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

// SeamlessSkyrim render-merge: a_door = centre(3), normal(3), right(3), half width, half height
// in world coordinates, 1 with the camera in the room (room 0 only), or nullptr when nothing is
// merged behind that door. a_room: 0..3, see State::seamlessRooms.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedRoomDoor(int a_room, const float* a_door)
{
	if (!globals::state || a_room < 0 || a_room >= State::kSeamlessRooms) {
		return;
	}
	auto& door = globals::state->seamlessRooms[a_room];
	door.enabled = a_door != nullptr;
	if (a_door) {
		door.center = { a_door[0], a_door[1], a_door[2] };
		door.normal = { a_door[3], a_door[4], a_door[5] };
		door.right = { a_door[6], a_door[7], a_door[8] };
		door.halfWidth = a_door[9];
		door.halfHeight = a_door[10];
		door.cameraInside = a_room == 0 && a_door[11] > 0.5f;
	}
}

// Room 0's: the one merged room of a SeamlessSkyrim that merges only one.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedDoor(const float* a_door)
{
	SeamlessPortal_SetMergedRoomDoor(0, a_door);
}

// The merged space's own lighting (see SharedData::SeamlessRemote*): 3 directional colour,
// 3 direction towards the light, 12 directional ambient (3x4 rows), all in world space, 1 scale for
// the space's lights and ambient; or nullptr for "lit like the world". a_room as for the door.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedRoomLighting(int a_room, const float* a_lighting)
{
	if (!globals::state || a_room < 0 || a_room >= State::kSeamlessRooms) {
		return;
	}
	auto& door = globals::state->seamlessRooms[a_room];
	door.hasLighting = a_lighting != nullptr;
	if (a_lighting) {
		std::copy_n(a_lighting, 19, door.lighting);
	}
}

extern "C" DLLEXPORT void SeamlessPortal_SetMergedLighting(const float* a_lighting)
{
	SeamlessPortal_SetMergedRoomLighting(0, a_lighting);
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

// The street merged into an interior: the sun's light and shadows on (Interior Sun), as for an
// interior flagged for them.
// Room 0's doorway is a city gate whose far gate stands a_depth beyond it in the world (the two
// worldspaces share coordinates): the world's own shapes are masked through it only that far, and
// what lies further (distant land, the sky) shows where the portal pass drew nothing. 0: not a gate.
extern "C" DLLEXPORT void SeamlessPortal_SetGatePassage(float a_depth)
{
	if (!globals::state) {
		return;
	}
	globals::state->seamlessGatePassage = a_depth;
}

extern "C" DLLEXPORT void SeamlessPortal_SetInteriorSun(bool a_on)
{
	globals::features::interiorSun.seamlessSun = a_on;
}

// The merged space's own distance fog (near, far, power, most it covers, near colour, far
// colour); nullptr = fogged like the world.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedFog(const float* a_fog)
{
	if (!globals::state) {
		return;
	}
	// Only the street merged into an interior has a fog of its own, and it is room 0.
	auto& door = globals::state->seamlessRooms[0];
	door.hasFog = a_fog != nullptr;
	if (a_fog) {
		std::copy_n(a_fog, 10, door.fog);
	}
}

// The street's fog (as SeamlessPortal_SetMergedFog) for the air in front of the doorways of rooms
// merged into it, seen from it; nullptr = none.
extern "C" DLLEXPORT void SeamlessPortal_SetFrontFog(const float* a_fog)
{
	if (!globals::state) {
		return;
	}
	globals::state->seamlessHasFrontFog = a_fog != nullptr;
	if (a_fog) {
		std::copy_n(a_fog, 10, globals::state->seamlessFrontFog);
	}
}

// A room merged into the street, seen from it: the street's light coming in through its doorway,
// the opening's radiance (rgb); nullptr = none.
extern "C" DLLEXPORT void SeamlessPortal_SetMergedRoomDaylight(int a_room, const float* a_daylight)
{
	if (!globals::state || a_room < 0 || a_room >= State::kSeamlessRooms) {
		return;
	}
	auto& door = globals::state->seamlessRooms[a_room];
	for (int i = 0; i < 3; ++i) {
		door.daylight[i] = a_daylight ? a_daylight[i] : 0.0f;
	}
}

// A room merged into the interior the player is in (room 0): its light coming out through its
// doorway into the player's space, the opening's radiance (rgb); nullptr = none.
extern "C" DLLEXPORT void SeamlessPortal_SetHostDaylight(const float* a_daylight)
{
	if (!globals::state) {
		return;
	}
	for (int i = 0; i < 3; ++i) {
		globals::state->seamlessHostDaylight[i] = a_daylight ? a_daylight[i] : 0.0f;
	}
}

// SeamlessSkyrim walked the player out of a doorway: the skylighting probes around the street settle
// in the next frames at once, as they would behind a loading screen.
extern "C" DLLEXPORT void SeamlessPortal_SettleSkylighting()
{
	globals::features::skylighting.seamlessSettleFrames = 16;
}

// SeamlessSkyrim teleported the camera through a doorway this frame: frame generation starts
// afresh at its present instead of making a frame between the two places.
extern "C" DLLEXPORT void SeamlessPortal_CameraCut()
{
	FidelityFX::seamlessCameraCut = true;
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

void MessageHandler(SKSE::MessagingInterface::Message* message)
{
	switch (message->type) {
	case SKSE::MessagingInterface::kPostLoad:
		{
			// Null sender: consumer plugins dispatch the interface request to us by name.
			auto messaging = SKSE::GetMessagingInterface();
			if (!messaging || !messaging->RegisterListener(nullptr, CSPluginAPI::ModMessageHandler))
				logger::error("Failed to register Community Shaders API message listener");
			else
				logger::info("Registered Community Shaders API message listener during PostLoad");

			break;
		}
	case SKSE::MessagingInterface::kPreLoadGame:
	case SKSE::MessagingInterface::kNewGame:
		{
			if (errors.empty())
				Feature::ForEachLoadedFeature("GameReset", [](Feature* feature) { feature->GameReset(); });
			break;
		}
	case SKSE::MessagingInterface::kPostPostLoad:
		{
			if (errors.empty()) {
				Deferred::Hooks::Install();
				Hooks::Install();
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
				RE::DebugMessageBox(std::format("{}\n{}\nAll hooks and features are disabled.", Plugin::DISPLAY_NAME, errorMessage).c_str());
			}

			if (errors.empty()) {
				globals::OnDataLoaded();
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
			if (errors.empty())
				Feature::ForEachLoadedFeature("GameLoaded", [](Feature* feature) { feature->GameLoaded(); });
			break;
		}
	}
}

bool Load()
{
	if (REL::Module::IsVR()) {  // Pre-ReInit check; globals::game::isVR not populated yet
		REL::IDDB::get().IsVRAddressLibraryAtLeastVersion("0.282.0", true);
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

	for (const auto& plugin : Compatibility::incompatiblePlugins) {
		if (std::filesystem::exists(plugin.dll)) {
			auto dllName = stl::utf16_to_utf8(plugin.dll).value_or("<unicode conversion error>"s);
			auto errorMessage = plugin.reason.empty() ?
			                        std::format("Incompatible DLL {} detected. Remove it to use {}.", dllName, Plugin::DISPLAY_NAME) :
			                        std::format("Incompatible DLL {} detected ({}). Remove it to use {}.", dllName, plugin.reason, Plugin::DISPLAY_NAME);
			logger::error("{}", errorMessage);
			errors.push_back(errorMessage);
		}
	}

	for (const auto& plugin : Compatibility::outdatedPlugins) {
		const auto version = Util::GetDllVersion(plugin.dll);
		if (Util::IsBelowMinimum(version, plugin.minimumVersion)) {
			auto dllName = stl::utf16_to_utf8(plugin.dll).value_or("<unicode conversion error>"s);
			auto errorMessage = plugin.reason.empty() ?
			                        std::format("Incompatible version {} of {} detected ({} or newer required). Update or remove it to use {}.", version->string("."), dllName, plugin.minimumVersion.string("."), Plugin::DISPLAY_NAME) :
			                        std::format("Incompatible version {} of {} detected ({} or newer required; {}). Update or remove it to use {}.", version->string("."), dllName, plugin.minimumVersion.string("."), plugin.reason, Plugin::DISPLAY_NAME);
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
