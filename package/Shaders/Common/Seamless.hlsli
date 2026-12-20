// SeamlessSkyrim's part of the shaders: what the plugin sends, and the rules that read it. The same
// file in every patched shader base. It is kept in SeamlessSkyrim's repository beside the struct
// it must match (src/Render/ShaderData.h), so a new field changes the plugin and this file, and of
// a base's DLL only the version below.
//
// Included by Common/SharedData.hlsli inside namespace SharedData, after its cbuffer, whose last
// field is `float4 SeamlessData[64];`. The base supplies:
// - Permutation::ExtraFlags::SeamlessShift: the lowest of five bits of ExtraShaderDescriptor it
//   leaves free (the shape's tag, below); or, where that has no five bits free, SEAMLESS_TAG_DESCRIPTOR
//   and SEAMLESS_TAG_SHIFT, defined before the include: the descriptor and the lowest bit there;
// - SEAMLESS_VIEW_PROJ_INVERSE and SEAMLESS_CAMERA_POS_ADJUST, defined before the include, where
//   the frame buffer keeps them per eye.

// Render::kShaderDataVersion of the plugin this file belongs to: the plugin reads this line from
// the installed file, so a patch of another release is refused rather than read by the wrong layout.
#define SEAMLESS_VERSION 1

#ifndef SEAMLESS_VIEW_PROJ_INVERSE
#	define SEAMLESS_VIEW_PROJ_INVERSE FrameBuffer::CameraViewProjInverse
#endif
#ifndef SEAMLESS_CAMERA_POS_ADJUST
#	define SEAMLESS_CAMERA_POS_ADJUST FrameBuffer::CameraPosAdjust
#endif
#ifndef SEAMLESS_TAG_DESCRIPTOR
#	define SEAMLESS_TAG_DESCRIPTOR Permutation::ExtraShaderDescriptor
#	define SEAMLESS_TAG_SHIFT Permutation::ExtraFlags::SeamlessShift
#endif

// SeamlessData, as Render::ShaderData. Up to four rooms are merged in behind their doors
// (render-merge), room 0 the one the player can walk into. Functions, not macros: the shader
// compiler's preprocessor doesn't expand a name written after SharedData::.
float4 SeamlessDoorPlane(uint room) { return SeamlessData[room]; }       // xyz: unit normal through the door into the merged space, w: 1 in use
float4 SeamlessDoorCenter(uint room) { return SeamlessData[4 + room]; }  // xyz: doorway centre in world coordinates, w: half width
float4 SeamlessDoorRight(uint room) { return SeamlessData[8 + room]; }   // xyz: unit horizontal axis of the doorway, w: half height
// x: 1 while any room is merged in, y: room 0 is a city gate masking the world this far beyond it,
// z: 1 with the camera in room 0, w: 1 when room 0 is the street merged into an interior, with the
// sun's shadows on for it only, 2 when it also takes the sky's IBL (SeamlessStreetIBL)
float4 SeamlessParams() { return SeamlessData[12]; }
// Lighting of each merged space: its directional light and directional ambient, in world space.
float4 SeamlessRemoteDirColor(uint room) { return SeamlessData[13 + room]; }      // w: 1 when set
float4 SeamlessRemoteDirDirection(uint room) { return SeamlessData[17 + room]; }  // xyz: towards the light, w: scale of the space's lights and ambient
float4 SeamlessRemoteAmbient(uint row) { return SeamlessData[21 + row]; }         // three rows of the 3x4 directional ambient matrix per room
float4 SeamlessPortalClip() { return SeamlessData[33]; }                         // portal pass: world plane (xyz unit normal, w offset), kept where dot(P, n) >= w; 0 = off
// Rooms merged into the street, seen from it: the street's light coming in through the doorway, as
// the opening's radiance (rgb; 0 with the camera close to the doorway, where the room looks as it
// does from inside).
float4 SeamlessRoomDaylight(uint room) { return SeamlessData[34 + room]; }
// The air of the camera's space (the street's, or the interior's), for the air between the camera
// and a merged room's doorway; as SeamlessRemoteFog*.
float4 SeamlessFrontFogParam() { return SeamlessData[38]; }
float4 SeamlessFrontFogNear() { return SeamlessData[39]; }
float4 SeamlessFrontFogFar() { return SeamlessData[40]; }
// A room merged into the interior the player is in (or the street, room 0): its light coming out
// through its doorway into the player's space, as the opening's radiance (rgb). The merged room
// takes the player's space's in through SeamlessRoomDaylight(room) the same way.
float4 SeamlessHostDaylight(uint room) { return SeamlessData[41 + room]; }
// Distance fog of each merged space (the street merged into an interior as outdoors, a room its
// cell's own): as the engine's FogParam (x near / (far - near), y 1 / (far - near), z power, w most
// it covers) and its near and far colours; w of the near colour: 1 when set.
float4 SeamlessRemoteFogParam(uint room) { return SeamlessData[45 + room * 3]; }
float4 SeamlessRemoteFogNear(uint room) { return SeamlessData[46 + room * 3]; }
float4 SeamlessRemoteFogFar(uint room) { return SeamlessData[47 + room * 3]; }
// Room 0's door swung across its doorway, up to two leaves, each an upright box: xyz its centre
// (world), w its half height (0: none); then xy its unit horizontal axis across, z its half width,
// w its half thickness.
float4 SeamlessLeafCenter(uint leaf) { return SeamlessData[57 + leaf * 2]; }
float4 SeamlessLeafAxis(uint leaf) { return SeamlessData[58 + leaf * 2]; }

// The tag of the shape being drawn (SeamlessPortal_ShapeTag). Macros, not functions: only the
// shaders that mask include Common/Permutation.hlsli.
#define SEAMLESS_TAG (SEAMLESS_TAG_DESCRIPTOR >> SEAMLESS_TAG_SHIFT)
#define SeamlessShapeRemote ((SEAMLESS_TAG & 1) != 0)      // a shape of a space merged in behind a door
#define SeamlessShapeUnmasked ((SEAMLESS_TAG & 2) != 0)    // drawn on both sides of the doorway (the player)
#define SeamlessShapeRoom ((SEAMLESS_TAG >> 2) & 3)        // which merged room a remote shape is in
#define SeamlessShapeLightView ((SEAMLESS_TAG & 16) != 0)  // drawn into a shadow map, from a light: never masked

// Camera-relative position of a pixel of the main view from its SV_Position. The depth
// prepass (Utility.hlsl) and the lighting pass must mask exactly the same pixels, or the
// doorway's edge z-fights; both derive the position this way, from identical inputs.
float3 SeamlessPixelPosition(float4 svPosition)
{
	float2 uv = svPosition.xy * BufferDim.zw * FrameBuffer::DynamicResolutionParams2.xy;
	float4 position = mul(SEAMLESS_VIEW_PROJ_INVERSE, float4(2 * float2(uv.x, 1 - uv.y) - 1, svPosition.z, 1));
	return position.xyz / position.w;
}

// A merged space's directional ambient for a normal (like the per-geometry DirectionalAmbient).
float3 SeamlessRemoteAmbientFor(float3 normal, uint room)
{
	return mul(float3x4(SeamlessRemoteAmbient(room * 3), SeamlessRemoteAmbient(room * 3 + 1), SeamlessRemoteAmbient(room * 3 + 2)), float4(normal, 1.0));
}

// The street merged into an interior is lit with the sky's IBL, as outdoors, though IBL is off
// for the interior itself (ImageBasedLighting::GetStreetDiffuseIBL).
bool SeamlessStreetIBL()
{
	return SeamlessParams().w > 1.5;
}

// A shape of the street merged into an interior: room 0 while SeamlessParams().w is set. The rooms
// merged beside it are interiors and keep their own light, shadows and fog. remote: the shape is
// merged (SeamlessShapeRemote), room its room.
bool SeamlessStreetShape(bool remote, uint room)
{
	return remote && room == 0 && SeamlessParams().w > 0;
}

// A merged shape that keeps its own ambient where a screen-space replacement of the ambient finds
// nothing to fall back to: any but the street taking the sky's IBL.
bool SeamlessOwnAmbientShape(bool remote, uint room)
{
	return remote && !(room == 0 && SeamlessStreetIBL());
}

// The point is on a leaf of room 0's door (SeamlessLeafCenter). The door on the player's side is
// drawn on both sides of the doorway, swung into the space it opens into; told apart by position
// alone, the composites gave the leaf the street's ambient beyond the door plane and the room's in
// front of it, in rectangles. For the composites only (SeamlessPixelSpace): the leaves are drawn
// unmasked, and a box isn't a door; in the mask, the floor at a leaf's foot and the corners above
// an arched one were cut away inside it, holes onto nothing.
bool SeamlessOnDoorLeaf(float3 positionCameraRelative)
{
	[unroll] for (uint i = 0; i < 2; ++i) {
		float4 center = SeamlessLeafCenter(i);
		float4 axis = SeamlessLeafAxis(i);
		float3 d = positionCameraRelative - (center.xyz - SEAMLESS_CAMERA_POS_ADJUST.xyz);
		if (center.w > 0 && abs(dot(d.xy, axis.xy)) <= axis.z && abs(dot(d.xy, float2(-axis.y, axis.x))) <= axis.w && abs(d.z) <= center.w)
			return true;
	}
	return false;
}

// SeamlessSkyrim: spaces drawn in one pass, each merged room moved so that its door lies on the
// world's. A line of sight from the camera passes into another space at the first doorway it
// goes through (from the camera's side, to a point beyond the door plane), and each pixel is
// drawn only where it is in the space its line of sight has reached: a room only through its
// own doorway and in front of any other doorway on the way, the world wherever no doorway
// leads elsewhere. Returns the merged room the line of sight to the position is in; -1: the
// camera's own space, when that isn't a merged room.
int SeamlessSeenRoom(float3 positionCameraRelative)
{
	if (SeamlessParams().x <= 0)
		return -1;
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
	bool cameraMerged = SeamlessParams().z > 0.5;
	int reached = -1;  // the doorway the line of sight passes first, -1 none
	float reachedAt = 2.0;
	[unroll] for (uint i = 0; i < 4; ++i)
	{
		if (SeamlessDoorPlane(i).w <= 0 || (cameraMerged && i > 0))
			continue;
		float3 normal = SeamlessDoorPlane(i).xyz;
		// Made camera-relative here, with the camera of the pass being drawn: the CPU side has no
		// reliable "current camera" when the shared data is uploaded.
		float3 center = SeamlessDoorCenter(i).xyz - SEAMLESS_CAMERA_POS_ADJUST.xyz;
		float sidePixel = dot(positionCameraRelative - center, normal);  // > 0: beyond the door, the merged space's side
		float sideCamera = dot(-center, normal);
		bool camera = cameraMerged && i == 0;
		// Room 0 as a city gate (SeamlessParams().y): the other worldspace is the portal pass's, and
		// through the gate the world is its own again beyond where its far gate stands (the two
		// share coordinates). In between is the world's own side of the gatehouse, which the
		// other one has in its place: Solitude's showed a wall where the sky was.
		bool passed = i == 0 && SeamlessParams().y > 0 && sidePixel > SeamlessParams().y;
		if (!passed && (camera ? (sideCamera > 0 && sidePixel < -margin) : (sideCamera < 0 && sidePixel > margin))) {
			float along = sideCamera / (sideCamera - sidePixel);
			float3 hit = positionCameraRelative * along - center;
			if (along < reachedAt && abs(dot(hit, SeamlessDoorRight(i).xyz)) < SeamlessDoorCenter(i).w && abs(hit.z) < SeamlessDoorRight(i).w) {
				reached = int(i);
				reachedAt = along;
			}
		}
	}
	// The space the line of sight is in at the pixel: the camera's own unless it passed a doorway.
	// Through room 0's doorway with the camera inside, that is the world.
	if (reached < 0)
		return cameraMerged ? 0 : -1;
	return cameraMerged && reached == 0 ? -1 : reached;
}

// Whether the pixel of a shape must not be drawn: it isn't in the space its line of sight has
// reached (SeamlessSeenRoom). mergedSpace: the shape is a merged room's, room which one.
bool SeamlessDoorClips(float3 positionCameraRelative, bool mergedSpace, uint room = 0)
{
	if (SeamlessParams().x <= 0)
		return false;
	const int seen = SeamlessSeenRoom(positionCameraRelative);
	if (mergedSpace != (seen >= 0))
		return true;
	return mergedSpace && uint(seen) != room;
}

// The space of a pixel for the passes after the lighting (the composites), as SeamlessSeenRoom,
// but the doorway's door's leaves are the player's space wherever they stand.
int SeamlessPixelSpace(float3 positionCameraRelative)
{
	return SeamlessOnDoorLeaf(positionCameraRelative) ? -1 : SeamlessSeenRoom(positionCameraRelative);
}

// A pixel of the street merged into an interior (SeamlessStreetShape), by its position, for the
// composites.
bool SeamlessStreetPixel(float3 positionCameraRelative)
{
	return SeamlessParams().w > 0 && SeamlessPixelSpace(positionCameraRelative) == 0;
}

// A pixel of a merged space that keeps its own ambient (SeamlessOwnAmbientShape), by its position.
bool SeamlessOwnAmbientPixel(float3 positionCameraRelative)
{
	const int seen = SeamlessPixelSpace(positionCameraRelative);
	return seen >= 0 && !(seen == 0 && SeamlessStreetIBL());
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
		if (SeamlessDoorPlane(i).w <= 0)
			continue;
		float3 normal = SeamlessDoorPlane(i).xyz;
		float3 center = SeamlessDoorCenter(i).xyz - SEAMLESS_CAMERA_POS_ADJUST.xyz;
		float sidePixel = dot(positionCameraRelative - center, normal);
		float sideCamera = dot(-center, normal);
		if (sideCamera < 0 && sidePixel > 0) {
			float t = sideCamera / (sideCamera - sidePixel);
			float3 hit = positionCameraRelative * t - center;
			if (t < along && abs(dot(hit, SeamlessDoorRight(i).xyz)) < SeamlessDoorCenter(i).w && abs(hit.z) < SeamlessDoorRight(i).w) {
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

// SeamlessSkyrim: a pixel of a merged room seen through its doorway is fogged by the air of the
// camera's space (the street's, or the interior's) up to the doorway and by the room's beyond it. Without the street's, a
// doorway across the market stood out sharp and bright from the haze on the walls around it.
// False for any other pixel. color, amount: the fog's colour and FogParam.w as the engine's,
// before Color::Fog and Color::FogAlpha.
bool SeamlessRoomFog(float3 positionCameraRelative, out float3 color, out float amount)
{
	color = 0;
	amount = 0;
	float along;
	if (SeamlessFrontFogNear().w <= 0 || SeamlessParams().z > 0.5)
		return false;
	const int room = SeamlessDoorPassed(positionCameraRelative, along);
	// The street merged into an interior is fogged as outdoors all the way (SeamlessRemoteFog).
	if (room < 0 || (room == 0 && SeamlessParams().w > 0))
		return false;
	// Through a city gate, past where the portal pass draws, the world is its own again
	// (SeamlessSeenRoom) and fogged as the frame. Fogged as a room by the air up to the gate only,
	// the mountains through Whiterun's gate stood clear of the haze once a room had been merged
	// beside it.
	if (room == 0 && SeamlessParams().y > 0 &&
		dot(positionCameraRelative - (SeamlessDoorCenter(0).xyz - SEAMLESS_CAMERA_POS_ADJUST.xyz), SeamlessDoorPlane(0).xyz) > SeamlessParams().y)
		return false;
	float distance = length(positionCameraRelative);
	float front = SeamlessFogAmount(SeamlessFrontFogParam(), distance * along);
	float3 frontColor = lerp(SeamlessFrontFogNear().xyz, SeamlessFrontFogFar().xyz, front);
	float behind = SeamlessRemoteFogNear(room).w > 0 ? SeamlessFogAmount(SeamlessRemoteFogParam(room), distance * (1 - along)) : 0;
	float3 behindColor = lerp(SeamlessRemoteFogNear(room).xyz, SeamlessRemoteFogFar(room).xyz, behind);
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
	float3 center = SeamlessDoorCenter(room).xyz - SEAMLESS_CAMERA_POS_ADJUST.xyz - positionCameraRelative;
	float3 right = SeamlessDoorRight(room).xyz * SeamlessDoorCenter(room).w;
	float3 up = float3(0, 0, SeamlessDoorRight(room).w);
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
	if (!any(SeamlessPortalClip().xyz))
		return false;
	return dot(positionCameraRelative + SEAMLESS_CAMERA_POS_ADJUST.xyz, SeamlessPortalClip().xyz) < SeamlessPortalClip().w;
}

// Whether the pixel of the shape with this tag (SEAMLESS_TAG) must not be drawn: cut at the far
// door in a portal pass, or masked at a merged doorway. mainView: the position comes from
// SV_Position, exactly as in the depth prepass, or the two passes z-fight at a doorway's edge;
// other views (reflections, cubemaps) have no prepass to agree with and take worldPosition.
bool SeamlessMasks(float4 svPosition, float3 worldPosition, bool mainView, uint tag)
{
	if ((tag & 16) || (SeamlessParams().x <= 0 && !any(SeamlessPortalClip().xyz)))
		return false;
	float3 position = mainView ? SeamlessPixelPosition(svPosition) : worldPosition;
	if (SeamlessPortalClips(position))
		return true;
	return SeamlessParams().x > 0 && !(tag & 2) && SeamlessDoorClips(position, tag & 1, (tag >> 2) & 3);
}

// The light that comes through a merged doorway from its other side, to add to a pixel's ambient:
// rgb the opening's radiance, w how much of the pixel's view the doorway takes. A room merged into
// the street takes the street's (lit by its own alone it was warm and even to its threshold against
// the daylight round the door), and each merged room lights the player's space in turn, so that two
// rooms joined by an open door look joined from either side. remoteLit: a merged shape with its own
// light.
float4 SeamlessDoorwayLight(float3 positionCameraRelative, float3 normal, bool remoteLit, bool remoteShape, uint room)
{
	if (remoteLit && any(SeamlessRoomDaylight(room).rgb > 0))
		return float4(SeamlessRoomDaylight(room).rgb, SeamlessDoorwayView(positionCameraRelative, normal, room));
	if (remoteShape)
		return 0;
	// Several doorways as one: their mean radiance, weighted by how much of the view each takes, and
	// all they take together. The call site's colour conversion sees one colour, as with one doorway.
	float3 light = 0;
	float view = 0;
	[unroll] for (uint i = 0; i < 4; ++i)
	{
		if (SeamlessDoorPlane(i).w > 0 && any(SeamlessHostDaylight(i).rgb > 0)) {
			float w = SeamlessDoorwayView(positionCameraRelative, normal, i);
			light += SeamlessHostDaylight(i).rgb * w;
			view += w;
		}
	}
	return view > 0 ? float4(light / view, view) : 0;
}

// The fog of a merged space's pixel, as SeamlessRoomFog gives it; false: fogged as the frame.
// The street merged into an interior is fogged as outdoors: the interior's fog, a few thousand
// units deep and dark, turned the distant mountains black. throughDoorway: also a room seen through
// its doorway (SeamlessRoomFog). room: the shape's merged room.
bool SeamlessRemoteFog(float3 positionCameraRelative, bool throughDoorway, uint room, out float3 color, out float amount)
{
	if (throughDoorway && SeamlessRoomFog(positionCameraRelative, color, amount))
		return true;
	color = 0;
	amount = 0;
	if (SeamlessRemoteFogNear(room).w <= 0)
		return false;
	const float4 fog = SeamlessRemoteFogParam(room);
	amount = min(fog.w, exp2(fog.z * log2(saturate(length(positionCameraRelative) * fog.y - fog.x))));
	color = lerp(SeamlessRemoteFogNear(room).xyz, SeamlessRemoteFogFar(room).xyz, amount);
	return true;
}

// Whether any merged space or the air in front of a doorway has a fog of its own (SeamlessPixelFog).
bool SeamlessAnyFog()
{
	return SeamlessFrontFogNear().w > 0 || SeamlessRemoteFogNear(0).w > 0 || SeamlessRemoteFogNear(1).w > 0 || SeamlessRemoteFogNear(2).w > 0 ||
	       SeamlessRemoteFogNear(3).w > 0;
}

// The deferred fog (ISSAOComposite) of a pixel by its position: through a doorway as SeamlessRoomFog,
// else that of the merged space it is in, by the composite's own distance term (fogDistanceFactor);
// false: fogged as the frame. color, amount as SeamlessRoomFog's.
bool SeamlessPixelFog(float3 positionCameraRelative, float fogDistanceFactor, out float3 color, out float amount)
{
	color = 0;
	amount = 0;
	if (SeamlessOnDoorLeaf(positionCameraRelative))
		return false;
	if (SeamlessRoomFog(positionCameraRelative, color, amount))
		return true;
	const int room = SeamlessSeenRoom(positionCameraRelative);
	if (room < 0 || SeamlessRemoteFogNear(room).w <= 0)
		return false;
	const float4 fog = SeamlessRemoteFogParam(room);
	amount = min(fog.w, pow(saturate(fogDistanceFactor * fog.y - fog.x), fog.z));
	color = lerp(SeamlessRemoteFogNear(room).xyz, SeamlessRemoteFogFar(room).xyz, amount);
	return true;
}
