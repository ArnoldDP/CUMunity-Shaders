// Travel times of waves to the shore over the terrain around the camera (PhysicalWater/ShoreField.hlsli describes the
// grid).
//
// A wave travels at the phase speed c(h) of its period at the local depth, so the time it takes to reach the shore from
// a point is the shortest time over every path there: T solves the eikonal equation |grad T| = 1 / c(h), with T = 0 on
// the shore. Its level sets are the crests, which therefore bend toward the shallows and come ashore along the depth
// contours (wave refraction), and they move down grad T toward the shore.
//
// RELAX runs ShoreWaves::kIterations times a frame. Each texel takes the Godunov upwind update of the eikonal equation
// from its neighbours' times of the last pass (Rouy and Tourin 1992), so the times relax toward the solution, a texel
// further from the shore each pass, and follow the window and any change of the bed without restarting. A wet texel
// next to dry ground takes the time from the waterline between them instead: on a bed sloping evenly from the
// waterline, a wave that travels at sqrt(g h) takes 2 d / sqrt(g h) to cross the d metres to it.
// DEBUG draws a top-down view for the menu.

#include "PhysicalWater/ShoreField.hlsli"

static const uint kSize = ShoreField::kSize;
static const int kWrap = int(kSize) - 1;  // kSize is a power of two, so x & kWrap is x mod kSize, also for negative x
static const float kTexelMetres = ShoreField::kTexelMetres;
static const float kNoLevel = ShoreField::kNoLevel;
static const float kUnknownLand = ShoreField::kUnknownLand;
static const float kFar = 1.0e6;           // time, seconds, of a texel no shore has reached
static const float kUnknownDepth = 1.0e3;  // metres of water taken under a texel not sampled yet: too deep for the shore to reach

// Mirrors ShoreWaves::FieldCB
cbuffer ShoreFieldCB : register(b0)
{
	int2 Corner;          // world texel of the window's south-west corner
	int2 PreviousCorner;  // ... when the last pass wrote Previous
	float Period;         // seconds; the period whose phase speed the travel times are measured with
	uint Reset;           // 1 when nothing in Previous carries over
	float2 Camera;        // absolute camera position, game units, for DEBUG
};

Texture2D<float2> Bed : register(t0);  // x = height of the ground, y = level of its water or kNoLevel, metres; x = kUnknownLand until sampled

/** The world texel a storage texel holds while the window's corner is at @p corner. */
int2 WorldTexel(uint2 storage, int2 corner)
{
	return corner + ((int2(storage) - corner) & kWrap);
}

/** What the bed sample says about a texel. */
struct Ground
{
	bool known;   // sampled
	bool wet;     // water stands over the ground
	float depth;  // metres of water over the ground; negative on dry ground, below the water level where it has one
	float level;  // metres; the ground's own height where it has no water
};

Ground ReadGround(uint2 storage)
{
	const float2 bed = Bed[storage];
	Ground ground;
	ground.known = bed.x > 0.5 * kUnknownLand;
	const bool hasWater = bed.y > 0.5 * kNoLevel;
	ground.level = hasWater ? bed.y : bed.x;
	ground.depth = ground.known ? (hasWater ? bed.y - bed.x : -1.0) : kUnknownDepth;
	ground.wet = !ground.known || ground.depth > 0.0;
	if (!ground.known)
		ground.level = 0.0;
	return ground;
}

#if defined(RELAX)
Texture2D<float4> Previous : register(t1);  // the last pass: x = travel time, seconds; y = depth, metres; z = water level, metres; w = 1 where sampled
RWTexture2D<float4> Field : register(u0);   // this pass, the same

static const int2 kNeighbours[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };

/** True while a world texel lay inside the window when the last pass ran, so Previous holds its time. */
bool HeldBefore(int2 world)
{
	const int2 offset = world - PreviousCorner;
	return Reset == 0 && all(offset >= 0) && all(offset < int(kSize));
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	const uint2 storage = id.xy;
	const int2 world = WorldTexel(storage, Corner);
	const Ground ground = ReadGround(storage);

	float time = 0.0;
	[branch] if (ground.wet)
	{
		const float slowness = 1.0 / ShoreField::PhaseSpeed(ground.depth, Period);
		float alongX = kFar;  // earliest time of the wet neighbours east and west ...
		float alongY = kFar;  // ... and north and south
		float shore = kFar;   // time from the waterline toward a dry neighbour
		[unroll] for (uint i = 0; i < 4; i++)
		{
			const int2 neighbour = world + kNeighbours[i];
			const int2 offset = neighbour - Corner;
			[branch] if (any(offset < 0) || any(offset >= int(kSize))) continue;
			const uint2 neighbourStorage = uint2((int2(storage) + kNeighbours[i]) & kWrap);
			const Ground other = ReadGround(neighbourStorage);
			[branch] if (!other.wet)
			{
				// The waterline lies where the depth crosses zero between the two texel centres
				const float distance = kTexelMetres * ground.depth / (ground.depth - other.depth);
				shore = min(shore, 2.0 * distance * slowness);
			}
			else if (HeldBefore(neighbour))
			{
				const float neighbourTime = Previous[neighbourStorage].x;
				if (i < 2)
					alongX = min(alongX, neighbourTime);
				else
					alongY = min(alongY, neighbourTime);
			}
		}

		time = kFar;
		const float earliest = min(alongX, alongY);
		[branch] if (earliest < kFar)
		{
			// Godunov upwind update: the front crosses the texel from the earlier neighbours, from one of them when the
			// other is too late to have reached it first
			const float step = slowness * kTexelMetres;
			const float gap = alongX - alongY;
			time = abs(gap) >= step ? earliest + step : 0.5 * (alongX + alongY + sqrt(2.0 * step * step - gap * gap));
		}
		time = min(time, shore);
	}
	Field[storage] = float4(time, ground.depth, ground.level, ground.known ? 1.0 : 0.0);
}
#endif  // RELAX

#if defined(DEBUG)
Texture2D<float4> Times : register(t1);  // the field as RELAX left it
RWTexture2D<unorm float4> View : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	// North up: the top row is the window's north edge
	const int2 world = Corner + int2(id.x, kSize - 1 - id.y);
	const uint2 storage = uint2(world & kWrap);
	const Ground ground = ReadGround(storage);
	const float time = Times[storage].x;

	float3 colour;
	if (!ground.known)
		colour = 0.15;
	else if (!ground.wet)
		colour = float3(0.45, 0.35, 0.2);
	else {
		// Deeper water is darker; a white line every wave period of travel time, which are the crests
		colour = lerp(float3(0.3, 0.75, 0.85), float3(0.02, 0.1, 0.35), saturate(ground.depth / 10.0));
		const float crest = frac(time / max(Period, 0.1));
		if (time < kFar && crest < 0.12)
			colour = lerp(colour, 1.0, 0.8);
		if (time >= kFar)
			colour = float3(0.4, 0.1, 0.4);
	}

	const float2 cameraTexel = Camera / ShoreField::kTexelUnits - 0.5;
	if (length(float2(world) - cameraTexel) < 2.0)
		colour = 1.0;
	View[id.xy] = float4(colour, 1.0);
}
#endif  // DEBUG
