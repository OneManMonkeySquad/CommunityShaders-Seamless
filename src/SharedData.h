#pragma once

#include "Utils/ColorSpace.h"

struct alignas(16) SharedDataCB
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
	uint InInterior;
	uint HasDirectionalShadows;
	uint InMapMenu;
	uint HideSky;
	float MipBias;
	float WaterSystemHeight;  // TES::GetWaterHeight in camera-relative Z; -NI_INFINITY when no water body found
	uint PostWaterComposite;
	uint ResetHistory;
	uint TonemapOwner;
	float4 AmbientSHR;
	float4 AmbientSHG;
	float4 AmbientSHB;
	float4 HDRData;  // xyz + menu scene encoding in w — see HDRDisplay::GetSharedDataHDR
	float PreExposure = 1.0f;
	float RcpPreExposure = 1.0f;
	float PreviousPreExposure = 1.0f;
	float PreExposureHistoryRatio = 1.0f;
	float3 WorldEyePosition;  // Eye of the main world view
	uint FirstPersonView;     // The first-person pass is drawing
	// SeamlessSkyrim, by merged room, see SharedData.hlsli.
	float4 SeamlessDoorPlane[4];           // xyz: unit normal through the door into the merged space, w: 1 in use
	float4 SeamlessDoorCenter[4];          // xyz: doorway centre in world coordinates, w: half width
	float4 SeamlessDoorRight[4];           // xyz: unit horizontal axis of the doorway, w: half height
	float4 SeamlessParams;                 // x: 1 while any room is merged in, z: 1 with the camera in room 0, w: sun shadows for the merged street only
	float4 SeamlessRemoteDirColor[4];      // w: 1 when the merged space has its own lighting
	float4 SeamlessRemoteDirDirection[4];  // towards the light, w: light scale
	float4 SeamlessRemoteAmbient[12];      // per room, rows of the 3x4 directional ambient matrix
	float4 SeamlessPortalClip;             // portal pass: world plane, xyz unit normal, w offset; kept where dot(P, n) >= w; 0 = off
	float4 SeamlessRemoteFogParam;         // the merged space's fog, as the engine's FogParam
	float4 SeamlessRemoteFogNear;          // near colour, w: 1 when set
	float4 SeamlessRemoteFogFar;           // far colour
	float4 SeamlessRoomDaylight[4];        // by room: the street's light through the doorway (radiance, rgb)
	float4 SeamlessFrontFogParam;          // the street's fog in front of the merged rooms' doorways, as the engine's FogParam
	float4 SeamlessFrontFogNear;           // near colour, w: 1 when set
	float4 SeamlessFrontFogFar;            // far colour
	float4 SeamlessHostDaylight;           // room 0 merged into an interior: its light into the player's space through the doorway (radiance, rgb)
};
STATIC_ASSERT_ALIGNAS_16(SharedDataCB);

struct SharedLighting
{
	const RE::NiLight* directionalLight = nullptr;
	Util::ColorSpace::LightColor directional;
	Util::ColorSpace::LightColor sun;
	Util::ColorSpace::LightColor masser;
	Util::ColorSpace::LightColor secunda;
};
