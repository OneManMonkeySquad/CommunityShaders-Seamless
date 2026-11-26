#include "Deferred.h"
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

	*path /= "BottledShaders.log"sv;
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
	logger::info("Loaded {} {}", Plugin::NAME, Plugin::VERSION.string());
	SKSE::Init(a_skse, false);
	logger::info("{} {} | branch: {} | describe: {} | hash: {}{}",
		Plugin::DISPLAY_NAME,
		Util::GetFormattedVersion(Plugin::VERSION),
		Plugin::BUILD_BRANCH.empty() ? "(detached)" : Plugin::BUILD_BRANCH,
		Plugin::BUILD_DESCRIBE,
		Plugin::BUILD_HASH.empty() ? "unknown" : Plugin::BUILD_HASH,
		Plugin::BUILD_DIRTY ? " (dirty)" : "");
	SKSE::AllocTrampoline(1 << 11);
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

// The colour a light of the game's must have to light as a_light does (3 floats). The engine's
// lights carry the game's colours, which Linear Lighting converts and scales as they are drawn,
// but Sky Sync gives the world's sun one already converted (LinearLighting::SetSunlightColor).
// Copied onto the portal scene's sun, that one was converted a second time: the city behind
// Whiterun's gate was blown out to white wherever the sun fell.
extern "C" DLLEXPORT void SeamlessPortal_GameLightColor(const RE::NiLight* a_light, float* o_rgb)
{
	const auto& linearLighting = globals::features::linearLighting;
	RE::NiColor color = a_light->GetLightRuntimeData().diffuse;
	if (linearLighting.IsSunlightOverridden(a_light)) {
		// A light without the override gets the image space's sunlight scale on top.
		color = color * (1.0f / linearLighting.GetSunlightScale(nullptr));
		if (linearLighting.IsLinearLightingActive()) {
			if (linearLighting.IsACEScgActive())
				Util::ColorSpace::AP1GamutToSRGB(&color.red);
			Util::ColorSpace::LinearToSRGB(&color.red);
		}
	}
	o_rgb[0] = color.red;
	o_rgb[1] = color.green;
	o_rgb[2] = color.blue;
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
					logger::info("FlatMapMarkersSSE detected, world map effects are disabled while the paper map is open");

				auto shaderCache = globals::shaderCache;

				// Run feature PostPostLoad() first so features can disable themselves if needed
				Feature::ForEachLoadedFeature("PostPostLoad", [](Feature* feature) { feature->PostPostLoad(); });

				shaderCache->RemoveLegacyDiskCache();

				if (shaderCache->UseFileWatcher())
					shaderCache->StartFileWatcher();
			}

			break;
		}
	case SKSE::MessagingInterface::kDataLoaded:
		{
			for (auto it = errors.begin(); it != errors.end(); ++it) {
				auto& errorMessage = *it;
				RE::DebugMessageBox(std::format("{}\n{}, will disable all hooks and features", Plugin::DISPLAY_NAME, errorMessage).c_str());
			}

			if (errors.empty()) {
				globals::OnDataLoaded();
				State::RegisterSceneTransitions();
				UnifiedPresetCatalog::GetSingleton().ShowBaselineConflicts();
				EngineFix::InstallOnDataLoadedFixes();
				FrameAnnotations::OnDataLoaded();

				auto shaderCache = globals::shaderCache;
				shaderCache->menuLoaded = true;

				while (shaderCache->IsCompiling() && !shaderCache->backgroundCompilation && !globals::game::quitGame) {
					std::this_thread::sleep_for(100ms);
				}

				// The boot compile pass is over.
				shaderCache->SetBackgroundCompilation(true);

				if (globals::game::quitGame) {
					logger::info("Game was closed, skipping feature DataLoaded methods");
					break;
				}

				if (shaderCache->IsDiskCache()) {
					shaderCache->TrimDiskCache();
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
	state->shaderDebugInfoAtStartup = state->enableShaderDebugInfo;
	state->LoadTheme();  // Load the active theme preset

	// Initialize theme system - create default themes and discover existing ones
	globals::menu->CreateDefaultThemes();  // Creates JSON files if they don't exist
	auto themeManager = ThemeManager::GetSingleton();
	themeManager->DiscoverThemes();  // Discover all available themes

	auto log = spdlog::default_logger();
	log->set_level(state->GetLogLevel());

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
		L"Data/SKSE/Plugins/skyrim-runtime-extender/reversed_z.dll",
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
