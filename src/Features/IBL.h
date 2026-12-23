#pragma once

#include "Buffer.h"

struct IBL : Feature
{
public:
	virtual bool IsCore() const override { return true; };

	virtual inline std::string GetName() override { return "Image Based Lighting"; }
	virtual std::string GetDisplayName() override { return T("feature.ibl.name", "Image Based Lighting"); }
	virtual inline std::string GetShortName() override { return "ImageBasedLighting"; }
	virtual inline std::string_view GetShaderDefineName() override { return "IBL"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.ibl.description", "Replaces the game's ambient lighting with physically-based IBL derived from cubemap spherical harmonics."),
			{ T("feature.ibl.key_feature_1", "Projects environment and sky cubemaps into spherical harmonics (SH) for irradiance"),
				T("feature.ibl.key_feature_2", "Dual IBL sources: environment cubemap (Dynamic Cubemaps) and Skyrim's native sky reflections cubemap"),
				T("feature.ibl.key_feature_3", "DALC brightness matching to keep IBL consistent with the game's ambient light levels"),
				T("feature.ibl.key_feature_4", "Configurable per-source intensity, saturation, fog mixing, and per-weather overrides"),
				T("feature.ibl.key_feature_5", "Static IBL fallback textures for out-of-world objects (e.g. inventory items)") } };
	};

	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	Texture2D* envIBLTexture = nullptr;
	Texture2D* skyIBLTexture = nullptr;
	ID3D11ComputeShader* diffuseIBLCS = nullptr;

	virtual void RestoreDefaultSettings() override;
	/** @brief Draws the ImGui settings UI for IBL intensity, saturation, DALC, and fog options. */
	virtual void DrawSettings() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	/** @brief Registers IBL parameters as weather-interpolatable variables. */
	virtual void RegisterWeatherVariables() override;

	/** @brief Binds IBL and static fallback textures as pixel shader resources for the reflections prepass. */
	virtual void ReflectionsPrepass() override;
	/** @brief Projects environment and sky cubemaps into spherical harmonics and binds the resulting IBL textures. */
	virtual void Prepass() override;
	/** @brief Creates IBL textures, compiles the diffuse IBL compute shader, and loads static fallback cubemaps. */
	virtual void SetupResources() override;
	/** @brief Releases the cached diffuse IBL compute shader so it can be recompiled. */
	virtual void ClearShaderCache() override;

	struct Settings
	{
		uint EnableIBL = 0;
		uint PreserveFogLuminance = 0;
		uint UseStaticIBL = 1;
		float DALCAmount = 1.0f;
		float EnvIBLScale = 1.0f;
		float SkyIBLScale = 1.0f;
		float EnvIBLSaturation = 1.0f;
		float SkyIBLSaturation = 1.0f;
		float FogAmount = 0.0f;
		uint DALCMode = 2;  // 0: Luminance Ratio, 1: Color Ratio, 2: DALC + Sky, 3: DALC + Sky (Directional)
		bool DisableInInteriors = true;
		bool DisableInWorldMap = true;
		bool DisableInLoadingScreen = true;
	} settings;

	struct alignas(16) PerFrame
	{
		uint EnableIBL;
		uint PreserveFogLuminance;
		uint UseStaticIBL;
		float DALCAmount;
		float EnvIBLScale;
		float SkyIBLScale;
		float EnvIBLSaturation;
		float SkyIBLSaturation;
		float FogAmount;
		uint DALCMode;
		float pad0[2];
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);

	eastl::unique_ptr<Texture2D> staticDiffuseIBLTexture = nullptr;
	eastl::unique_ptr<Texture2D> staticSpecularIBLTexture = nullptr;

	/** @brief SeamlessSkyrim: the IBL textures were filled outdoors at least once (they keep the last
	 *  outdoor sky while the player is indoors, where the prepass doesn't run). */
	bool computedOutdoors = false;
	/** @brief SeamlessSkyrim: the player was carried into another space without a loading screen
	 *  (SeamlessPortal_SpaceChanged); consumed by the next Prepass. */
	std::atomic<bool> seamlessSpaceChanged = false;
	// SeamlessSkyrim: walked out of an interior, the street keeps the IBL it was lit with from
	// inside until the environment cubemap it is worked out from shows the outdoors.
	bool lastPrepassInterior = false;
	bool seamlessHold = false;
	/** @brief SeamlessSkyrim: the faces of the engine's reflections cubemap (BSCubeMapCamera's face
	 *  bits) drawn since the last SeamlessPortal_SpaceChanged; all six until the first. */
	std::atomic<uint32_t> seamlessReflectionFaces = 0x3F;
	uint seamlessHoldFrames = 0;
	/** @brief SeamlessSkyrim: after the hold DiffuseIBLCS blends the fresh IBL with what the street was
	 *  lit with during it: SH in texels 0-2, the held one's weight in texel 3 (y: there was no IBL). */
	Texture2D* heldEnvIBLTexture = nullptr;
	Texture2D* heldSkyIBLTexture = nullptr;
	/** @brief What is left of that fade, 1 to 0, and the weight the textures hold now. */
	float seamlessFade = 0.0f;
	float seamlessFadeWritten = 0.0f;
	/** @brief It fades in from no IBL at all (loaded indoors, never been out). */
	bool seamlessFadeFromNone = false;
	void BeginSeamlessFade();
	void UpdateSeamlessFade();
	/** @brief SeamlessSkyrim: around a portal pass, binds the IBL textures (the last outdoor sky) for an
	 *  outdoor view, or unbinds them; also used to restore the world's binding afterwards. */
	void BindForPortal(bool a_outdoors);

	/** @brief Builds the GPU constant-buffer data, forcing EnableIBL off when IsDisabledForCurrentScene(). */
	PerFrame GetCommonBufferData() const;
	/** @brief Returns true when IBL should be suppressed in the current scene per the DisableIn* toggles (loading screens, world map, interiors). */
	bool IsDisabledForCurrentScene() const;
	/** @brief SeamlessSkyrim: the street merged into an interior is lit with the sky's IBL now
	 *  (SharedData::SeamlessStreetIBL), from the textures of the last time the player was out. */
	bool SeamlessStreetIBL() const;
	/** @brief Returns the diffuse IBL spherical harmonics compute shader, compiling it on first use. */
	ID3D11ComputeShader* GetDiffuseIBLCS();
};
