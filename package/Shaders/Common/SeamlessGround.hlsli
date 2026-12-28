#ifndef __SEAMLESS_GROUND_HLSLI__
#define __SEAMLESS_GROUND_HLSLI__

#include "Common/SharedData.hlsli"

// SeamlessSkyrim: the street merged into an interior is drawn moved so that its door lies on the interior's, but
// the terrain virtual texture keeps the ground's material by its coordinates in its worldspace. Looked up where it
// is drawn, the ground seen through a doorway was plain grey. Everything here leaves its argument as it is while no
// street is merged into an interior. Not in Common/Seamless.hlsli, the same file in every patched base: a change to
// that has players of the bases without this texture compile all their shaders again.
namespace SeamlessGround
{
	// Render::ShaderData::streetGround: xy the x row of the turn into the street's worldspace, z its offset, w: 1
	// while set; then the y row and its offset, w: the offset in z. Between doors of different sizes the street is
	// drawn larger or smaller than it is: the rows, and z, have the scale back to its own size.
	float4 Row(uint row) { return SharedData::SeamlessData[61 + row]; }
	bool Moved() { return Row(0).w > 0; }

	float Scale() { return Moved() ? length(Row(0).xy) : 1; }

	// From one drawn point to another.
	float2 Offset(float2 drawn)
	{
		return Moved() ? float2(dot(drawn, Row(0).xy), dot(drawn, Row(1).xy)) : drawn;
	}

	// Of a unit vector: stays one.
	float2 Direction(float2 drawn) { return Offset(drawn) / Scale(); }

	float3 Position(float3 drawn)
	{
		return Moved() ? float3(Offset(drawn.xy), drawn.z * Scale()) + float3(Row(0).z, Row(1).zw) : drawn;
	}

	// A direction in the street's worldspace as it is drawn.
	float2 DrawnDirection(float2 direction)
	{
		return Moved() ? (direction.x * Row(0).xy + direction.y * Row(1).xy) / Scale() : direction;
	}
}

#endif
