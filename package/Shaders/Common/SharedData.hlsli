#ifndef __SHARED_DATA_DEPENDENCY_HLSL__
#define __SHARED_DATA_DEPENDENCY_HLSL__

#include "Common/FrameBuffer.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"

namespace SharedData
{
	static const uint TonemapOwnerVanilla = 0;
	static const uint TonemapOwnerPostProcessing = 1;
	static const uint TonemapOwnerEffects11 = 2;
	static const uint TonemapOwnerPostProcessingFallback = 3;

	cbuffer SharedData : register(b5)
	{
		float4 WaterData[25];
		float4 DirLightDirection;
		float4 DirLightColor;
		float4 SunDirection;
		float4 SunColor;
		float4 MasserDirection;
		float4 MasserColor;
		float4 SecundaDirection;
		float4 SecundaColor;
		float4 CameraData;
		float4 BufferDim;
		float Timer;
		uint FrameCount;
		uint FrameCountAlwaysActive;
		bool InInterior;  // If the current cell is an interior
		bool HasDirectionalShadows;
		bool InMapMenu;           // If the world/local map is open (note that the renderer is still deferred here)
		bool HideSky;             // HideSky flag in WorldSpace, e.g. Blackreach
		float MipBias;            // Offset to mip level for TAA sharpness
		float WaterSystemHeight;  // TES::GetWaterHeight in camera-relative Z; -FLT_MAX when no water body found
		uint PostWaterComposite;
		uint ResetHistory;
		uint TonemapOwner;
		float4 AmbientSHR;
		float4 AmbientSHG;
		float4 AmbientSHB;
		float4 HDRData;
		float PreExposure;
		float RcpPreExposure;
		float PreviousPreExposure;
		float PreExposureHistoryRatio;
		float3 WorldEyePosition;  // Eye of the main world view
		bool FirstPersonView;     // The first-person pass is drawing
		// SeamlessSkyrim: up to four rooms merged in behind their doors (render-merge), room 0 the
		// one the player can walk into; arrays by room. A room's doorway is in use while w of its
		// plane is 1.
		float4 SeamlessDoorPlane[4];   // xyz: unit normal through the door into the merged space, w: 1 in use
		float4 SeamlessDoorCenter[4];  // xyz: doorway centre in world coordinates, w: half width
		float4 SeamlessDoorRight[4];   // xyz: unit horizontal axis of the doorway, w: half height
		float4 SeamlessParams;         // x: 1 while any room is merged in, y: room 0 is a city gate masking the world this far beyond it, z: 1 with the camera in room 0, w: 1 with the sun's shadows on for the merged street only, 2 when it also takes the sky's IBL (SeamlessStreetIBL)
		// Lighting of each merged space (an interior hung into an exterior): its directional light
		// and directional ambient, rotated into world space. w of the colour: 1 when set.
		float4 SeamlessRemoteDirColor[4];
		float4 SeamlessRemoteDirDirection[4];  // xyz: towards the light, w: scale of the space's lights and ambient
		float4 SeamlessRemoteAmbient[12];      // per room, rows of the 3x4 directional ambient matrix
		float4 SeamlessPortalClip;          // portal pass: world plane (xyz unit normal, w offset), kept where dot(P, n) >= w; 0 = off
		// Distance fog of the merged space (the street merged into an interior): as the engine's
		// FogParam (x near / (far - near), y 1 / (far - near), z power, w most it covers) and its
		// near and far colours; w of the near colour: 1 when set.
		float4 SeamlessRemoteFogParam;
		float4 SeamlessRemoteFogNear;
		float4 SeamlessRemoteFogFar;
		// Rooms merged into the street, seen from it, by room: the street's light coming in through
		// the doorway, as the opening's radiance (rgb; 0 with the camera close to the doorway, where
		// the room looks as it does from inside).
		float4 SeamlessRoomDaylight[4];
		// The street's fog, for the air between the camera and a merged room's doorway; as
		// SeamlessRemoteFog*, w of the near colour 1 when set.
		float4 SeamlessFrontFogParam;
		float4 SeamlessFrontFogNear;
		float4 SeamlessFrontFogFar;
		// Room 0 merged into the interior the player is in: its light coming out through its doorway
		// into the player's space, as the opening's radiance (rgb). The merged room takes the player's
		// space's in through SeamlessRoomDaylight[0] the same way.
		float4 SeamlessHostDaylight;
	};

	// Camera-relative position of a pixel of the main view from its SV_Position. The depth
	// prepass (Utility.hlsl) and the lighting pass must mask exactly the same pixels, or the
	// doorway's edge z-fights; both derive the position this way, from identical inputs.
	float3 SeamlessPixelPosition(float4 svPosition)
	{
		float2 uv = svPosition.xy * BufferDim.zw * FrameBuffer::DynamicResolutionParams2.xy;
		float4 position = mul(FrameBuffer::CameraViewProjInverse, float4(2 * float2(uv.x, 1 - uv.y) - 1, svPosition.z, 1));
		return position.xyz / position.w;
	}

	// A merged space's directional ambient for a normal (like the per-geometry DirectionalAmbient).
	float3 SeamlessRemoteAmbientFor(float3 normal, uint room)
	{
		return mul(float3x4(SeamlessRemoteAmbient[room * 3], SeamlessRemoteAmbient[room * 3 + 1], SeamlessRemoteAmbient[room * 3 + 2]), float4(normal, 1.0));
	}

	// The street merged into an interior is lit with the sky's IBL, as outdoors, though IBL is off
	// for the interior itself (ImageBasedLighting::GetStreetDiffuseIBL).
	bool SeamlessStreetIBL()
	{
		return SeamlessParams.w > 1.5;
	}

	// SeamlessSkyrim: spaces drawn in one pass, each merged room moved so that its door lies on the
	// world's. A line of sight from the camera passes into another space at the first doorway it
	// goes through (from the camera's side, to a point beyond the door plane), and each pixel is
	// drawn only where it is in the space its line of sight has reached: a room only through its
	// own doorway and in front of any other doorway on the way, the world wherever no doorway
	// leads elsewhere. mergedSpace: the shape is a merged room's, room which one. Returns true if
	// the pixel must not be drawn.
	bool SeamlessDoorClips(float3 positionCameraRelative, bool mergedSpace, uint room = 0)
	{
		if (SeamlessParams.x <= 0)
			return false;
		// "Beyond the door" needs a margin: the two spaces' door frames stand in the same place, and
		// for pixels within rounding of the plane the side flips from frame to frame, which shows
		// as z-fighting between the two frames. Up to the margin a pixel stays with the camera's space.
		const float margin = 5.0;
		// Which space the camera is in comes from the plugin, not from its side of the door plane:
		// behind the plane is also the ground next to the house, where the camera is still in the
		// world (seen from there the world disappeared and the room stood in its place). A line of
		// sight only leads into the other space when it passes the doorway from the camera's side.
		// Only room 0 can hold the camera; from there only its own doorway leads anywhere (out), so
		// the other rooms are not seen at all.
		bool cameraMerged = SeamlessParams.z > 0.5;
		int reached = -1;  // the doorway the line of sight passes first, -1 none
		float reachedAt = 2.0;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			if (SeamlessDoorPlane[i].w <= 0 || (cameraMerged && i > 0))
				continue;
			float3 normal = SeamlessDoorPlane[i].xyz;
			// Made camera-relative here, with the camera of the pass being drawn: the CPU side has no
			// reliable "current camera" when the shared data is uploaded.
			float3 center = SeamlessDoorCenter[i].xyz - FrameBuffer::CameraPosAdjust.xyz;
			float sidePixel = dot(positionCameraRelative - center, normal);  // > 0: beyond the door, the merged space's side
			float sideCamera = dot(-center, normal);
			bool camera = cameraMerged && i == 0;
			// Room 0 as a city gate (SeamlessParams.y): the other worldspace is the portal pass's, and
			// through the gate the world is its own again beyond where its far gate stands (the two
			// share coordinates). In between is the world's own side of the gatehouse, which the
			// other one has in its place: Solitude's showed a wall where the sky was.
			bool passed = i == 0 && SeamlessParams.y > 0 && sidePixel > SeamlessParams.y;
			if (!passed && (camera ? (sideCamera > 0 && sidePixel < -margin) : (sideCamera < 0 && sidePixel > margin))) {
				float along = sideCamera / (sideCamera - sidePixel);
				float3 hit = positionCameraRelative * along - center;
				if (along < reachedAt && abs(dot(hit, SeamlessDoorRight[i].xyz)) < SeamlessDoorCenter[i].w && abs(hit.z) < SeamlessDoorRight[i].w) {
					reached = int(i);
					reachedAt = along;
				}
			}
		}
		// The space the line of sight is in at the pixel: the camera's own unless it passed a doorway.
		// Through room 0's doorway with the camera inside, that is the world.
		bool seenMerged = reached < 0 ? cameraMerged : !(cameraMerged && reached == 0);
		if (mergedSpace != seenMerged)
			return true;
		return mergedSpace && (reached < 0 ? 0u : uint(reached)) != room;
	}

	// SeamlessSkyrim: the merged room a line of sight from a camera outside every room passes into
	// first, and how far along the line to the pixel its doorway is (0..1); -1: none. The rule of
	// SeamlessDoorClips for that camera.
	int SeamlessDoorPassed(float3 positionCameraRelative, out float along)
	{
		along = 1;
		int reached = -1;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			if (SeamlessDoorPlane[i].w <= 0)
				continue;
			float3 normal = SeamlessDoorPlane[i].xyz;
			float3 center = SeamlessDoorCenter[i].xyz - FrameBuffer::CameraPosAdjust.xyz;
			float sidePixel = dot(positionCameraRelative - center, normal);
			float sideCamera = dot(-center, normal);
			if (sideCamera < 0 && sidePixel > 0) {
				float t = sideCamera / (sideCamera - sidePixel);
				float3 hit = positionCameraRelative * t - center;
				if (t < along && abs(dot(hit, SeamlessDoorRight[i].xyz)) < SeamlessDoorCenter[i].w && abs(hit.z) < SeamlessDoorRight[i].w) {
					reached = int(i);
					along = t;
				}
			}
		}
		return reached;
	}

	float SeamlessFogAmount(float4 param, float distance)
	{
		return min(param.w, pow(saturate(distance * param.y - param.x), param.z));
	}

	// SeamlessSkyrim: a pixel of a merged room seen from the street through its doorway is fogged
	// by the street's air up to the doorway and by the room's beyond it. Without the street's, a
	// doorway across the market stood out sharp and bright from the haze on the walls around it.
	// False for any other pixel. color, amount: the fog's colour and FogParam.w as the engine's,
	// before Color::Fog and Color::FogAlpha.
	bool SeamlessRoomFog(float3 positionCameraRelative, out float3 color, out float amount)
	{
		color = 0;
		amount = 0;
		float along;
		if (SeamlessFrontFogNear.w <= 0 || SeamlessParams.z > 0.5 || SeamlessDoorPassed(positionCameraRelative, along) < 0)
			return false;
		float distance = length(positionCameraRelative);
		float front = SeamlessFogAmount(SeamlessFrontFogParam, distance * along);
		float3 frontColor = lerp(SeamlessFrontFogNear.xyz, SeamlessFrontFogFar.xyz, front);
		float behind = SeamlessRemoteFogNear.w > 0 ? SeamlessFogAmount(SeamlessRemoteFogParam, distance * (1 - along)) : 0;
		float3 behindColor = lerp(SeamlessRemoteFogNear.xyz, SeamlessRemoteFogFar.xyz, behind);
		// The room's fog, then the street's over it, as one.
		amount = 1 - (1 - behind) * (1 - front);
		color = amount > 0 ? (behindColor * behind * (1 - front) + frontColor * front) / amount : frontColor;
		return true;
	}

	// SeamlessSkyrim: how much of a point's view of its surroundings a merged room's doorway takes
	// up, cosine-weighted (the whole hemisphere is 1): the form factor of a rectangle, exact for a
	// diffuse surface, without anything in the room standing in the way.
	float SeamlessDoorwayView(float3 positionCameraRelative, float3 normal, uint room)
	{
		float3 center = SeamlessDoorCenter[room].xyz - FrameBuffer::CameraPosAdjust.xyz - positionCameraRelative;
		float3 right = SeamlessDoorRight[room].xyz * SeamlessDoorCenter[room].w;
		float3 up = float3(0, 0, SeamlessDoorRight[room].w);
		float3 corners[4] = { normalize(center - right - up), normalize(center + right - up), normalize(center + right + up), normalize(center - right + up) };
		float3 sum = 0;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			float3 edge = cross(corners[i], corners[(i + 1) & 3]);
			sum += edge * (acos(clamp(dot(corners[i], corners[(i + 1) & 3]), -1, 1)) / max(length(edge), 1e-6));
		}
		// Wound either way round depending on the side it is seen from.
		if (dot(sum, center) < 0)
			sum = -sum;
		return saturate(dot(sum, normal) / (2 * 3.14159265));
	}

	// SeamlessSkyrim portal pass: its camera stands behind the far door, inside that building's
	// shell. Pushing the near plane up to the door only clipped what lay between them when looking
	// straight through the doorway; looking past the door's edge from close by, the back of the
	// building's doorway (a closed door, from behind) showed in the portal. The door's plane clips
	// exactly at any angle.
	bool SeamlessPortalClips(float3 positionCameraRelative)
	{
		if (!any(SeamlessPortalClip.xyz))
			return false;
		return dot(positionCameraRelative + FrameBuffer::CameraPosAdjust.xyz, SeamlessPortalClip.xyz) < SeamlessPortalClip.w;
	}

	struct GrassLightingSettings
	{
		float Glossiness;
		float SpecularStrength;
		float SubsurfaceScatteringAmount;
		bool OverrideComplexGrassSettings;

		float BasicGrassBrightness;
		float ComplexGrassThreshold;
		// Only read by the GRASS_OPTIMIZATIONS permutation, for grass drawn with an LOD mesh.
		float MidLODBrightness;
		float FarLODBrightness;
		float PBRWrappedLightingAmount;
		float SubsurfaceBalance;
		float CanopyOcclusion;
		float ClumpShading;
	};

	struct CPMSettings
	{
		bool EnableComplexMaterial;
		bool EnableParallax;
		bool EnableTerrainParallax;
		bool EnableHeightBlending;
		bool EnableShadows;
		bool EnableParallaxWarpingFix;
		bool ExtendTerrainIntoLod;
		bool EnableExtendedTerrainLodNoise;
	};

	struct CubemapCreatorSettings
	{
		uint Enabled;
		float3 pad0;

		float4 CubemapColor;
	};

	struct TerraOccSettings
	{
		bool EnableTerrainShadow;
		float3 Scale;
		float2 ZRange;
		float2 Offset;
		float ZBlur;
		float3 pad0;
	};

	struct LightLimitFixSettings
	{
		uint EnableLightsVisualisation;
		uint LightsVisualisationMode;
		float2 pad0;
		uint4 ClusterSize;
		uint EnableLocalShadows;
		uint LocalShadowSamples;
		float LocalShadowFilterRadius;
		float LocalShadowTexelSize;
	};

	struct WetnessEffectsSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		bool EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float WeatherTransitionSpeed;
		bool EnableRaindropFx;

		bool EnableSplashes;
		bool EnableRipples;
		uint EnableVanillaRipples;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float WallRainDensity;

		float WallRainDropSize;
		float WallRainSpeed;
		float WallRainLayering;
		float WallRainNormalStrength;

		float WallRainWetness;
		float WallRainDarkening;
		bool EnableWallRain;
		float WallRainTrailLength;

		float4 LoadedArea;  // xy: world centre of the loaded cells, z: half their side
	};

	struct SkylightingSettings
	{
		row_major float4x4 OcclusionViewProj;
		row_major float4x4 ZenithViewProj;
		float4 OcclusionSHBasis4Pi;  // SH basis of the occlusion direction, times 4 pi (Monte Carlo weight)

		float4 PosOffset;   // xyz: cell origin in camera model space
		uint4 ArrayOrigin;  // xyz: array origin
		int4 ValidMargin;

		float3 ZenithOffset;  // eye movement since the zenith capture
		uint ZenithValid;

		float MinDiffuseVisibility;
		float MinSpecularVisibility;
		uint AccumulateOcclusion;  // 0 on zenith frames, whose capture is not a sky visibility sample
		uint SeamlessSettle;  // SeamlessSkyrim: 1 for the frames after walking out of a doorway, see UpdateProbesCS
	};

	struct CloudShadowsSettings
	{
		float Opacity;
		float3 pad0;
	};

	struct LODBlendingSettings
	{
		float LODTerrainBrightness;
		float LODObjectBrightness;
		float LODObjectSnowBrightness;
		bool DisableTerrainVertexColors;
		float LODTerrainGamma;
		float LODObjectGamma;
		float LODObjectSnowGamma;
		float pad0;
	};

	struct HairSpecularSettings
	{
		uint Enabled;
		float HairGlossiness;
		float SpecularMult;
		float DiffuseMult;
		uint EnableTangentShift;
		float PrimaryTangentShift;
		float SecondaryTangentShift;
		float HairSaturation;
		float SpecularIndirectMult;
		float DiffuseIndirectMult;
		float BaseColorMult;
		float Transmission;
		uint EnableSelfShadow;
		float SelfShadowStrength;
		float SelfShadowExponent;
		float SelfShadowScale;
		uint HairMode;  // 0: Kajiya-Kay, 1: Marschner
		uint3 pad;
	};

	/** @brief Terrain Variation feature settings. */
	struct TerrainVariationSettings
	{
		uint enableMeshSupport;  ///< 1 = apply variation to landscape-textured meshes.
		uint3 pad;
	};

	struct IBLSettings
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
		uint DALCMode;  // 0: Luminance Ratio, 1: Color Ratio, 2: DALC + Sky, 3: DALC + Sky (Directional)
		uint EnableReflectionFallback;
		float ReflectionFallbackDistance;
		uint ENBSkyFalloff;  // Effects 11 owns IBL: darken sky irradiance from below
		float pad0;
		float pad1;
		float pad2;
	};

	struct ExtendedTranslucencySettings
	{
		uint MaterialModel;  // [0,1,2,3] The MaterialModel
		float Reduction;     // [0, 1.0] The factor to reduce the transparency to matain the average transparency [0,1]
		float Softness;      // [0, 2.0] The soft remap upper limit [0,2]
		float Strength;      // [0, 1.0] The inverse blend weight of the effect
	};

	struct LinearLightingSettings
	{
		uint isMainOrLoadingMenu;
		float diffuseGamma;
		float directionalLightMult;
		float pointLightMult;
		float ambientMult;
		float glowmapMult;
		float effectLightingMult;
		float membraneEffectMult;
		float bloodEffectMult;
		float projectedEffectMult;
		float deferredEffectMult;
		float otherEffectMult;
		float particleEffectMult;
		float lightSpriteEffectMult;
		float fireEffectMult;
		float fireEffectCurve;
		float diffuseCurve;
		float diffuseWhiteReflectance;
		float2 pad;
	};

	struct ENBSettings
	{
		uint Enable;
		float ColorPow;
		float LightSpriteIntensity;
		float FireIntensity;

		float FireCurve;
		float3 pad0;

		float CloudsCurve;
		float CloudsDesaturation;
		float CloudsEdgeIntensity;
		float CloudsEdgeMoonMultiplier;

		uint EnableProceduralSun;
		float ProceduralSunDiskCos;
		float ProceduralSunDiskRadiance;
		float ProceduralSunEdgeSoftness;

		float ProceduralSunHaloCos;
		float ProceduralSunHaloIntensity;
		uint UseProceduralGradientWeights;
		float ProceduralGradientWeightCurve;

		float LightSpriteCurve;
		float ProceduralSunHaloFalloff;
		float ProceduralSunRadianceLimit;
		float pad1;

		float ParticleIntensity;
		float ParticleLightingInfluence;
		float ParticleAmbientInfluence;
		float ParticlePointLightingInfluence;

		uint EnableVolumetricRays;
		float VolumetricRaysIntensity;
		float VolumetricRaysDensity;
		float VolumetricRaysSkyColorAmount;

		float VolumetricRaysDesaturation;
		float3 VolumetricRaysColorFilter;

		uint EnableCloudsScattering;
		float SkyScatteringIntensity;
		float SkyScatteringShadowAmount;
		float SkyScatteringAmount;

		float3 SkyScatteringColor;
		float SkyScatteringDustDarkening;

		float3 SkyScatteringDustTint;
		float SkyScatteringDustVolume;

		float3 SkyScatteringSunDirection;
		float SkyScatteringSunVisibility;

		float SkyScatteringHorizonRange;
		float SkyScatteringAtmosphereThickness;
		float SkyScatteringAirGlowIntensity;
		float SkyScatteringAirGlowRange;

		float SkyScatteringSunGlowIntensity;
		float SkyScatteringSunGlowRange;
		float SkyScatteringMoonGlowAmount;
		float SkyScatteringMoonGlowRange;

		float SkyScatteringSunIntensity;
		float CloudsLightingSunIntensity;
		float CloudsLightingMoonIntensity;
		uint EnableCloudsLightingFromMoon;

		uint CalculateCloudsEdgeFromScattering;
		float CloudsLightingDesaturation;
		float CloudsLightingForwardScattering;
		float CloudsLightingDensity;

		float3 CloudsColorFilter;
		float CloudsIntensity;

		float CloudsVertexAlphaBoost;
		float CloudsEdgeClamp;
		float CloudsEdgeFadePower;
		float SunBillboardTan;

		float MasserBillboardTan;
		float SecundaBillboardTan;
		float SkyScaleMultiplier;
		float SkyScatteringPad0;

		uint EnableWater;
		float WaterWavesAmplitude;
		float WaterMuddiness;
		float WaterSunLightingMultiplier;

		float WaterSunSpecularMultiplier;
		float WaterFresnelMin;
		float WaterFresnelMax;
		float WaterFresnelMultiplier;

		float WaterReflectionAmount;
		float WaterPad0;
		float WaterPad1;
		float WaterPad2;

		float StarsCurve;
		float StarsIntensity;
		float MoonCurve;
		uint EnableAnimatedStars;

		float StarsAnimationTime;
		float StarsAnimationDensity;
		float StarsAnimationIntensity;
		float AuroraIntensity;

		float AuroraCurve;
		uint FixBlackCrush;
		float2 NightSkyPad0;

		float3 VolumetricFogColorFilter;
		float VolumetricFogIntensity;

		float VolumetricFogCurve;
		float VolumetricFogOpacity;
		float VolumetricFogShadowAmount;
		uint VolumetricFogEnableLighting;

		float3 VolumetricRaysSkyColor;
		uint VolumetricFogEnableShadows;

		uint VolumetricRaysSampleCount;
		uint GameVolumetricRaysDisableDithering;
		float2 GameVolumetricRaysPad0;

		float3 GameVolumetricRaysLightScale;
		float GameVolumetricRaysCustomContribution;

		float3 GameVolumetricRaysCustomColor;
		float GameVolumetricRaysPad1;
	};
	struct TerrainBlendingSettings
	{
		uint Enabled;
		uint3 _padding;
	};

	struct ViewAtmosphereSettings
	{
		uint enabled;
		uint nearPixelSize;
		uint nearSlices;
		uint middlePixelSize;
		uint middleSlices;
		uint distantPixelSize;
		uint distantSlices;
		uint historyMissSamples;
		float nearRange;
		float localRange;
		float historyWeight;
		float sampleJitter;
		float shadowBias;
		float depthDistribution;
		float lookupJitter;
		float padding;
	};

	struct ExponentialHeightFogSettings
	{
		uint enabled;
		uint useDynamicCubemaps;
		float startDistance;
		float fogHeight;
		float fogHeightFalloff;
		float fogDensity;
		float fogHeight2;
		float fogHeightFalloff2;
		float fogDensity2;
		float directionalInscatteringMultiplier;
		float directionalInscatteringAnisotropy;
		uint useSkyIBL;
		float4 inscatteringTint;
		float cubemapMipLevel;
		float sunlightAttenuationAmount;
		uint respectVanillaFogFade;
		uint disableVanillaFog;
		float4 fogInscatteringColor;
		float originalFogColorAmount;
		uint volumetricFogEnabled;
		float volumetricFogStartDistance;
		float volumetricFogNearFadeInDistance;
		float4 volumetricFogAlbedo;
		float4 volumetricFogEmissive;
		float volumetricDirectionalScatteringIntensity;
		float volumetricSkyLightingIntensity;
		float volumetricFogScatteringDistribution;
		float volumetricFogExtinctionScale;
		float volumetricLocalLightScatteringIntensity;
		float volumetricFogNoiseScale;
		float volumetricFogNoiseThreshold;
		float pad3;
		float3 volumetricFogNoiseVelocity;
		float pad0;
		float4 originalFogColorOverride;
	};

	struct TruePBRSettings
	{
		float VertexAOStrength;
		uint EnableMicroShadows;
		float MicroShadowStrength;
		uint pad;
	};

	struct SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
	};

	struct ExtendedHorizonSettings
	{
		float farWaterDistance;
		float3 pad;
	};

	struct PhysSkyData
	{
		// DYNAMIC
		float2 texDim;
		float2 rcpTexDim;  //
		float2 frameDim;
		float2 rcpFrameDim;  //

		float zCameraPlanet;
		float3 sunDir;  //
		float3 sunlightColor;
		float trMix;  //
		float3 masserDir;
		float apLumMix;  //
		float3 masserColor;
		float apTrMix;  //
		float3 secundaDir;
		float sunDiskCos;  //
		float3 secundaColor;

		// GENERAL
		uint enabled;  //
		uint directionalLightEnabled;
		float vanillaMix;

		// WORLD
		float zBottom;
		float rPlanet;  //
		float rAtmosphere;
		float3 groundAlbedo;  //

		// ATMOSPHERE
		float2 cloudShadowRemapRange;

		float aerosolFalloff;
		float aerosolPhaseG;  //
		float3 aerosolScatter;
		uint halfResApShadow;  //
		float3 aerosolAbsorption;

		float rayleighFalloff;
		float3 rayleighScatter;  //

		float ozoneAltitude;  //
		float ozoneThickness;
		float3 ozoneAbsorption;  //

		// CLOUDS (VANILLA)
		uint enableVanillaClouds;
		float cloudRelightMix;
		float cloudOriginalMix;
		float silverLiningMix;  //
		float silverLiningSpread;

		// VOLUMETRIC CLOUDS
		uint enableVolumetricClouds;
		float shadowVolumeRange;
		float lowestCloudAltitude;  //
		float highestCloudAltitude;
		float3 volCloudScatter;  //
		uint volCloudUseSun;
		float3 volCloudAbsorption;  //
		float volCloudLowBottom;
		float volCloudLowThickness;

		// SETTINGS
		uint lightSkyStatics;
		float skyStaticsBrightness;  //
		float4 lightningPositionRadius;
		float4 lightningEndPosition;
		float4 lightningColorIntensity;
		float4 lightningControl;
		float4 lightningPhotometry;
		float4 lightningPlacement;
		float4 lightningChannelEmitter;
		float4 lightningPreparationPositionRadius;
		float4 lightningPreparationControl;  // base mode, history valid, active mask lane, preparing
		float4 diskAngularRadius;            // Sun, Masser, Secunda, directional light
		float3 dirLightBodyDir;
		uint dirLightDiskIndex;
		float4 dirLightDisc;
		float4 diskBillboardScale;
		float4 moonDiscRadiance[2];  // Masser, Secunda; w = 0: rgb is radiance per texture colour, 1: rgb is mean * solid angle / light Y for the glare tint, -1: vanilla
		float4 dirLightDiskSinCos;   // xy = sin/cos(diskAngularRadius.w)
	};

	struct RealRainSettings
	{
		uint Enable;
		float MotionStretch;
		float MotionTransparency;
		float FallPhase;
		float4 TextureBounds;
		float2 TextureRadiusScale;
		float RainVisibility;
		float ShellVisibility;
		float4 DropVelocity;
		float RainRate;
		float ShellDensity;
		float Storminess;
		float CurtainChance;      // Share of gust squares whose sheet is a curtain
		float4 Gust;              // xy: air drift with the wind, m; z: gust time, s; w: gust strength
		float4 Wind;              // xy: direction the wind blows towards; z: speed, m/s; w: gust at the camera
		float4 GustPush;          // xy: drop push so far, game units; zw: its velocity, game units/s
		float4 WindSwing;         // xy: mean wind direction; z: storm swing amplitude, radians; w: unused
		float4 CameraVelocity;    // xy: eased horizontal camera velocity, game units per real second; zw: unused
		float4 MotionHistory;     // x: real s since the newest history sample; y: samples per real s; z: samples filled; w: unused
		float4 SkyUpper;          // rgb: weather's upper sky colour, scene space; w: 1 when set (exteriors)
		float4 SkyHorizon;        // rgb: weather's horizon colour, scene space; w: unused
		float4 CloudColor;        // rgb: vanilla cloud layers' mean colour, scene space; w: their cover, 0-1
		uint LightCount;          // Lights in LightPosition and LightColor
		float CurtainStrength;    // Times the weather's rain a curtain's core holds
		float ShellOverlap;       // Streaks a near shell pixel tests per drop size; the far shell tests one fewer
		float RainContrast;       // Contrast between the ground and sky a near drop shows; 1 is physical
		float4 ShellClasses[3];   // Rain shells' drop size classes: x: fall speed scale; y: cross-section, m^2/m^3; z: drops per m^3; w: diameter span
		float4 ShellRain;         // x: drop size distribution slope, 1/mm; y: all shell classes' cross-section, m^2/m^3; zw: unused
		float4 LightPosition[8];  // xyz: world position, game units; w: falloff softening, game units^2
		float4 LightColor[8];     // rgb: colour, scene space; w: fade
	};

	struct ProceduralSunSettings
	{
		uint enabled;
		float sunDiskCos;
		float diskIntensity;
		float edgeSoftness;

		uint haloEnabled;
		float sunHaloCos;
		float haloIntensity;
		float haloFalloff;

		float cloudOcclusionStrength;
		float sunQuadModelRadius;
		float2 pad0;
	};

	struct ProceduralAuroraSettings
	{
		float4 FringeColor;  // xyz: lower edge color, w: lower edge amount
		float4 BodyColor;    // xyz: main curtain color, w: storm level of the current night (0..1)
		float4 CrownColor;   // xyz: top color in display space, w: height where the top color starts
		float Brightness;
		float Time;      // animation clock (speed and night strength already applied)
		float Softness;  // 0 crisp .. 1 soft and see-through
		float RayStrength;
		float Seed;
		float CoronaAmount;  // corona brightness tonight, 0 hides it
		uint Enabled;
		float pad0;
		float3 Atmosphere;        // x: vanilla aurora visibility (0..1), y: haze amount, z: nebula glow
		float CurtainSize;        // curtain width and height relative to the default
		float CurtainCount;       // curtains drawn, 1 .. 7; a fraction fades the last one in or out
		float3 BodyDisplayColor;  // main curtain color in display space
		float4 RibbonMotion[7];   // per curtain, once a frame: x sway, y breathe, z swell, w ripple angle
		float4 CoronaMotion;      // xy: drift, z: breath, w: rock angle
		float4 SkyMotion;         // x: surge, y: corona side angle, z: corona pulse
	};

	struct AtmosphericOpticsSettings
	{
		float4 Crystals;  // x: ring, y: plates, z: columns, w: parhelic band, each 0..1
		float4 Look;      // x: washout, y: plate wobble, z: strength (0 = off), w: sun halo brightness
		float Time;
		uint Enabled;
		float2 MoonLight;  // x: Masser, y: Secunda, phase and fade
		float4 Moons;      // x: droplet size in micrometres, y: corona strength, z: pillar brightness, w: moon halo brightness
	};

	cbuffer FeatureData : register(b6)
	{
		GrassLightingSettings grassLightingSettings;
		CPMSettings extendedMaterialSettings;
		CubemapCreatorSettings cubemapCreatorSettings;
		TerraOccSettings terraOccSettings;
		LightLimitFixSettings lightLimitFixSettings;
		WetnessEffectsSettings wetnessEffectsSettings;
		SkylightingSettings skylightingSettings;
		CloudShadowsSettings cloudShadowsSettings;
		LODBlendingSettings lodBlendingSettings;
		HairSpecularSettings hairSpecularSettings;
		TerrainVariationSettings terrainVariationSettings;
		IBLSettings iblSettings;
		ExtendedTranslucencySettings extendedTranslucencySettings;
		LinearLightingSettings linearLightingSettings;
		ENBSettings enbSettings;
		TerrainBlendingSettings terrainBlendingSettings;
		ExponentialHeightFogSettings exponentialHeightFogSettings;
		TruePBRSettings truePBRSettings;
		SkinData skinData;
		ExtendedHorizonSettings extendedHorizonSettings;
		PhysSkyData physSkyData;
		RealRainSettings realRainSettings;
		ViewAtmosphereSettings viewAtmosphereSettings;
		ProceduralSunSettings proceduralSunSettings;
		ProceduralAuroraSettings proceduralAuroraSettings;
		AtmosphericOpticsSettings atmosphericOpticsSettings;
	};

	Texture2D<float4> DepthTexture : register(t17);

	// Get a int3 to be used as texture sample coord. [0,1] in uv space
	int3 ConvertUVToSampleCoord(float2 uv)
	{
		uv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv);
		return int3(uv * BufferDim.xy, 0);
	}

	// Get a raw depth from the depth buffer. [0,1] in uv space
	float GetDepth(float2 uv)
	{
		return DepthTexture.Load(ConvertUVToSampleCoord(uv)).x;
	}

	float GetScreenDepth(float depth)
	{
		return (CameraData.w / (-depth * CameraData.z + CameraData.x));
	}

	float4 GetScreenDepths(float4 depths)
	{
		return (CameraData.w / (-depths * CameraData.z + CameraData.x));
	}

	float GetScreenDepth(float2 uv)
	{
		float depth = GetDepth(uv);
		return GetScreenDepth(depth);
	}

	/** @brief Offset from camera-relative to absolute positions. The first-person pass rebases CameraPosAdjust near the world origin. */
	float3 GetWorldEyePosition()
	{
		return FirstPersonView ? WorldEyePosition : FrameBuffer::CameraPosAdjust.xyz;
	}

	// Returns water data for the tile containing worldPosition (camera-relative XY).
	float4 GetWaterData(float3 worldPosition)
	{
		// floor keeps negative coordinates and cell borders exact
		float2 eyePosition = GetWorldEyePosition().xy;
		int2 cellInt = (int2)(floor((worldPosition.xy + eyePosition) / 4096.0) - floor(eyePosition / 4096.0)) + 2;  // 5x5 cell grid

		uint waterTile = (uint)clamp(cellInt.x + (cellInt.y * 5), 0, 24);  // remap xy to 0-24

		float4 waterData = float4(1.0, 1.0, 1.0, -2147483648);

		[flatten] if (cellInt.x < 5 && cellInt.x >= 0 && cellInt.y < 5 && cellInt.y >= 0)
			waterData = WaterData[waterTile];

		return waterData;
	}

	float3 GetAmbient(float3 normal)
	{
		return SphericalHarmonics::Unproject(AmbientSHR, AmbientSHG, AmbientSHB, normal);
	}
}
#endif  // __SHARED_DATA_DEPENDENCY_HLSL__
