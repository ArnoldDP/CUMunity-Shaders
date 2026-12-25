// Shallow-water simulation of the water around the camera (PhysicalWater/ShallowWater.hlsli describes the grid).
//
// Each frame ShallowWater::Update runs, in order:
//   TERRAIN     moves the window with the camera, reads the riverbed and the river, starts cells that entered it, and
//               works the rapids into the water: boulders under them, a stirred current, whitewater
//   MOMENTUM    } once per substep: the face velocities, then the depths, so every substep is
//   CONTINUITY  } a full step of the shallow-water equations
//   FOAM        whitewater where the flow is turbulent, carried with the current; and the textures the water reads
// and DEBUG draws a top-down view for the menu.
//
// The game's water is flat and still apart from its flowmap, so the river is held to it: the depth relaxes toward the
// game's water level and the current toward the flowmap's, slowly enough that what the simulation adds (flow around
// rocks and bodies, the water they pile up, eddies, wakes) develops on top. Along the window's edge both are held
// tightly, so water flows in and out of the window as the river would.

#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#include "PhysicalWater/ShallowWater.hlsli"

#if defined(SKYLIGHTING) && defined(TERRAIN)
#	include "Skylighting/Skylighting.hlsli"
#endif

#if defined(TERRAIN)
#	include "Common/Random.hlsli"
#endif

static const uint kSize = ShallowWater::kSize;
static const float kCellUnits = ShallowWater::kCellUnits;
static const float kCellMetres = ShallowWater::kCellMetres;
static const uint kLevelCells = ShallowWater::kLevelCells;
static const uint kMaxActors = ShallowWater::kMaxActors;
static const uint kMaxSources = ShallowWater::kMaxSources;
static const float kNoLevel = ShallowWater::kNoLevel;
static const float kUnitsPerMetre = ShallowWater::kUnitsPerMetre;
static const float kWetDepth = ShallowWater::kWetDepth;
static const uint kSpongeCells = ShallowWater::kSpongeCells;

// Mirrors ShallowWater::SimulationCB
cbuffer ShallowWaterCB : register(b0)
{
	float2 Origin;      // absolute world position of the window's south-west corner, game units
	int2 Shift;         // the window's move since the last frame: a cell now at c was at c + Shift
	float DeltaTime;    // substep, seconds
	float FrameTime;    // time this frame advances, seconds
	float BedBlend;     // share of a new riverbed reading taken this frame
	uint Reset;         // 1 to start every cell afresh
	float2 FlowOffset;  // Unified Water's flowmap: its corner, cells
	float2 FlowSize;    // ... and its size, cells; zero without a flowmap
	float FoamGain;     // scale on the whitewater the turbulence makes
	float FoamDecay;    // share of the whitewater left after this frame
	uint ActorCount;
	uint DebugView;
	float2 Camera;     // absolute camera position, game units
	float LevelBase;   // metres; the water levels written for the water shader are relative to it
	float RiverSpeed;  // m/s of a river at full flow strength
	uint SourceCount;  // rapids meshes handed to the simulation (Rapids::Source)
	float Clock;       // seconds simulated, looping, for the eddies rapids stir
	float2 Pad0;
	float4 Actors[ShallowWater::kMaxActors * 2];  // [2n]: xy = absolute position, game units; z = radius, game units. [2n + 1]: xy = velocity, m/s
	// [3n]: xy = absolute centre, game units; zw = cosine and sine of the angle from east to its local x axis.
	// [3n + 1]: xy = half its size along its local axes, game units. [3n + 2]: x = whitewater, 1/s; y = roughness, the
	// share of the depth its tallest boulders rise; z = stir, m/s; w = boil, m/s
	float4 Sources[ShallowWater::kMaxSources * 3];
};

SamplerState LinearClamp : register(s0);

static const float kGravity = 9.81;
static const float kDryDepth = 0.002;        // metres of water below which a cell is dry
static const float kMaxFluxDepth = 4.0;      // metres of water that take part in the flow; deeper water below is still
static const float kMaxSpeed = 6.0;          // m/s; with the 1/240 s substep a face moves at most a quarter of a cell
static const float kManning = 0.035;         // Manning's n of a natural stream with stones and weeds, s/m^(1/3) (Chow 1959)
static const float kCurrentTime = 3.0;       // seconds over which the current relaxes toward the river's
static const float kLevelTime = 2.0;         // seconds over which the surface relaxes toward the game's water level
static const float kSpongeTime = 0.05;       // ... and both along the window's edge
static const float kDefaultDepth = 1.5;      // metres of water assumed where neither the terrain nor the top-down capture shows the bed
static const float kMinDepth = 0.3;          // ... at least, where only the terrain or a floating mesh shows it: rivers cut below the terrain
static const float kOverhang = 3.0;          // metres above the water above which a surface spans the water rather than standing in it
static const float kFloatBelow = 0.03;       // a surface within this far below the water level ...
static const float kFloatAbove = 0.3;        // ... and this far above is on the water, such as a foam mesh, not the bed
static const float kHighBed = 1.0e4;         // bed of land the simulation has no reading of: a wall
static const float kEntrainSpeed = 0.8;      // m/s at which a turbulent surface starts drawing air into the water
static const float kEntrainRange = 1.2;      // ... and the further speed at which it fully does
static const float kConvergenceOnset = 1.0;  // 1/s of convergence, water piling up as in a hydraulic jump, before it breaks
static const float kShearOnset = 2.0;        // 1/s of strain, as in a rock's wake, before it breaks the surface
static const float kShearShare = 0.5;        // whitewater from strain relative to convergence
static const float kMaxFoam = 1.5;
static const float kWakeOnset = 0.3;          // m/s a body moves through the water before it churns it
static const float kWakeFoam = 1.5;           // whitewater a body makes per m/s past that, relative to convergence
static const float kWakeCells = 3.0;          // cells either side of a body's edge it churns
static const float kSourceFeather = 0.5;      // share of a rapids footprint, by squared distance out to its edge, it fades in over
static const float kBoulderCells = 6.0;       // cells between the boulders rapids lay on the bed
static const float kBoulderDensity = 0.6;     // share of those places that have a boulder
static const float kBoulderClearance = 0.08;  // metres of water left over the tallest boulder
static const float kEddyMetres = 0.8;         // size of the eddies rapids stir, metres
static const float kEddySeconds = 1.5;        // seconds over which they change
static const float kStirTime = 2.0;           // seconds over which rapids spin their eddies up to their stir
static const float kBoilTime = 0.5;           // seconds over which a fall's pool takes up its boil
static const float kPatchMetres = 1.2;        // size of the patches rapids' whitewater comes in, metres
static const float kPatchSeconds = 2.0;       // seconds over which they change

/** Spare cells between a cell and the window's nearest edge. */
float EdgeCells(int2 cell)
{
	return min(min(cell.x, cell.y), min(int(kSize) - 1 - cell.x, int(kSize) - 1 - cell.y));
}

/** Extra relaxation rate along the window's edge, 1/s, rising to 1 / kSpongeTime at the edge. */
float SpongeRate(int2 cell)
{
	const float inside = saturate(EdgeCells(cell) / float(kSpongeCells));
	return (1.0 - inside) * (1.0 - inside) / kSpongeTime;
}

/** Absolute world position of a point given in cells from the window's corner, game units. */
float2 WorldPosition(float2 cells)
{
	return Origin + cells * kCellUnits;
}

#if defined(TERRAIN)
Texture2D<float4> StateIn : register(t0);
Texture2D<float4> TerrainIn : register(t1);
Texture2D<float2> Levels : register(t2);  // x = the game's water level, y = the terrain height, metres; kNoLevel where unknown
Texture2D<float> ZenithDepth : register(t3);
Texture2D<float4> FlowMap : register(t4);
RWTexture2D<float4> StateOut : register(u0);
RWTexture2D<float4> TerrainOut : register(u1);

/**
 * The river's current at a point, m/s, from Unified Water's flowmap of the whole worldspace: its direction, at
 * RiverSpeed times its flow strength, as WaterSurface's FlowVelocity reads it for the water outside the window. The
 * flowmap's rows run south as world y runs north, and TexCoord3's with them, so the direction WaterSurface's CellFlow
 * gives in TexCoord3 space, (r, -g), is (r, g) in the world.
 */
float2 RiverCurrent(float2 position)
{
	float2 current = 0.0;
	const float2 uv = float2((position.x / 4096.0 + FlowOffset.x) / FlowSize.x, 1.0 - (position.y / 4096.0 + FlowOffset.y) / FlowSize.y);
	[branch] if (FlowSize.x > 0.0 && FlowSize.y > 0.0 && all(uv >= 0.0) && all(uv < 1.0))
	{
		const float4 flow = FlowMap.SampleLevel(LinearClamp, uv, 0);
		const float2 direction = flow.xy * 2.0 - 1.0;
		current = direction * (RiverSpeed * flow.w);
	}
	return current;
}

/**
 * The game's water level over a level sample, metres. A sample whose centre is dry takes the lowest level of the wet
 * samples around it, so the shore falls where the riverbed rises out of the water rather than on the samples' grid;
 * the lowest, so water from above a step never spreads over it.
 * @param own Whether the level is the sample's own
 */
float LevelAt(int2 sample, out bool own)
{
	float level = Levels.Load(int3(sample, 0)).x;
	own = level > kNoLevel * 0.5;
	[branch] if (!own)
	{
		float lowest = -kNoLevel;
		[unroll] for (int y = -1; y <= 1; y++)
		{
			[unroll] for (int x = -1; x <= 1; x++)
			{
				const int2 neighbour = sample + int2(x, y);
				const float neighbourLevel = all(neighbour >= 0) && all(neighbour < int(kSize / kLevelCells)) ? Levels.Load(int3(neighbour, 0)).x : kNoLevel;
				if (neighbourLevel > kNoLevel * 0.5)
					lowest = min(lowest, neighbourLevel);
			}
		}
		level = lowest < -kNoLevel * 0.5 ? lowest : kNoLevel;
	}
	return level;
}

/** Terrain height at a cell, metres, bilinear between the level samples that have it; kNoLevel where none does. */
float LandHeight(int2 cell)
{
	const float2 samples = (cell + 0.5) / float(kLevelCells) - 0.5;
	const int2 corner = int2(floor(samples));
	const float2 blend = samples - corner;
	float total = 0.0;
	float weight = 0.0;
	[unroll] for (int y = 0; y < 2; y++)
	{
		[unroll] for (int x = 0; x < 2; x++)
		{
			const int2 sample = clamp(corner + int2(x, y), 0, int(kSize / kLevelCells) - 1);
			const float land = Levels.Load(int3(sample, 0)).y;
			const float share = (x ? blend.x : 1.0 - blend.x) * (y ? blend.y : 1.0 - blend.y);
			if (land > kNoLevel * 0.5) {
				total += land * share;
				weight += share;
			}
		}
	}
	return weight > 1e-4 ? total / weight : kNoLevel;
}

/**
 * Height of the topmost surface Skylighting's top-down capture saw at a point, metres; false where it has no reading.
 * @param position Absolute world position, game units
 * @param referenceZ Absolute height to project the point at, game units: inside the capture's depth range
 */
bool CapturedHeight(float2 position, float referenceZ, out float height)
{
	height = 0.0;
	bool seen = false;
#	if defined(SKYLIGHTING)
	const float3 positionMS = float3(position - FrameBuffer::CameraPosAdjust.xy, referenceZ - FrameBuffer::CameraPosAdjust.z);
	float gap;  // depth from the topmost surface down to the point
	uint2 dims;
	[branch] if (Skylighting::SampleZenith(ZenithDepth, positionMS, gap, dims))
	{
		const float depth = Skylighting::ZenithProject(positionMS).z;
		const float occluder = depth - gap;
		// Depth is linear in height in the orthographic capture; the cleared far and near planes mean nothing was drawn.
		// The margin absorbs the rounding of taking the gap back off the depth.
		const float depthPerUnit = (Skylighting::ZenithProject(positionMS + float3(0.0, 0.0, 64.0)).z - depth) / 64.0;
		seen = abs(depthPerUnit) >= 1e-9 && occluder > 1e-6 && occluder < 1.0 - 1e-6;
		if (seen)
			height = (referenceZ - gap / depthPerUnit) / kUnitsPerMetre;
	}
#	endif
	return seen;
}

/** What the rapids over a point add to the water there (Rapids::Source). */
struct SourceEffect
{
	float whitewater;  // 1/s
	float roughness;   // share of the depth the tallest boulders rise
	float stir;        // m/s
	float2 boil;       // m/s, out from under a fall
	float boilShare;   // how much the current is held to the boil
};

SourceEffect GatherSources(float2 position)
{
	SourceEffect effect = (SourceEffect)0;
	[loop] for (uint index = 0; index < min(SourceCount, kMaxSources); index++)
	{
		const float4 placement = Sources[3 * index];
		const float2 offset = position - placement.xy;
		// The footprint is the ellipse inside the mesh's bound
		const float2 local = float2(dot(offset, placement.zw), dot(offset, float2(-placement.w, placement.z))) / Sources[3 * index + 1].xy;
		const float radiusSquared = dot(local, local);
		[branch] if (radiusSquared < 1.0)
		{
			const float4 strength = Sources[3 * index + 2];
			const float mask = saturate((1.0 - radiusSquared) / kSourceFeather);
			effect.whitewater += mask * strength.x;
			effect.roughness = max(effect.roughness, mask * strength.y);
			effect.stir = max(effect.stir, mask * strength.z);
			// The water a fall drives down spreads out from under it, fastest halfway to the pool's edge
			const float2 outward = offset / max(length(offset), 1e-3);
			effect.boil += outward * strength.w * sin(3.14159265 * sqrt(radiusSquared));
			effect.boilShare = max(effect.boilShare, strength.w > 0.0 ? mask : 0.0);
		}
	}
	return effect;
}

/** Height of the boulders rapids lay on the bed at a point, as a share of the tallest: scattered domes, fixed in the world. */
float BoulderShare(float2 position)
{
	const float spacing = kBoulderCells * kCellUnits;
	const int2 home = int2(floor(position / spacing));
	float share = 0.0;
	[unroll] for (int y = -1; y <= 1; y++)
	{
		[unroll] for (int x = -1; x <= 1; x++)
		{
			const int2 place = home + int2(x, y);
			const float3 random = float3(Random::pcg3d(uint3(asuint(place), 0x5EEDu))) / 4294967295.0;
			const float2 centre = (place + 0.15 + 0.7 * random.xy) * spacing;
			const float radius = spacing * (0.3 + 0.35 * random.z);
			const float height = 0.5 + 0.5 * frac(random.z * 7.31);
			const float dome = saturate(1.0 - dot(position - centre, position - centre) / (radius * radius));
			if (frac(random.x * 13.7 + random.y * 5.3) < kBoulderDensity)
				share = max(share, height * dome * dome);
		}
	}
	return share;
}

/** Eddies rapids stir at a point: the curl of slowly changing noise, so they neither gather nor drain water. About 1. */
float2 Eddies(float2 position)
{
	const float3 p = float3(position / (kEddyMetres * kUnitsPerMetre), Clock / kEddySeconds);
	const float step = 0.1;
	// Differences along x, then y; a loop, so the noise compiles once
	float2 change = 0.0;
	[loop] for (uint i = 0; i < 4; i++)
	{
		const float2 side = float2(i < 2, i >= 2) * (i & 1 ? -1.0 : 1.0);
		change += side * Random::perlinNoise(p + float3(side * step, 0.0));
	}
	return float2(change.y, -change.x) / (2.0 * step);
}

/** Patchiness of rapids' whitewater at a point, 0.35 to 1. */
float Patches(float2 position)
{
	const float3 p = float3(position / (kPatchMetres * kUnitsPerMetre), Clock / kPatchSeconds + 17.0);
	return 0.35 + 0.65 * saturate(0.5 + Random::perlinNoise(p));
}

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const int2 cell = int2(dispatchID.xy);
	const float2 position = WorldPosition(cell + 0.5);

	bool ownLevel;
	const float level = LevelAt(int2(dispatchID.xy / kLevelCells), ownLevel);
	// Terrain between the samples' centres, so the bed has no steps where it falls back to it
	const float land = LandHeight(cell);
	const bool hasLevel = level > kNoLevel * 0.5;
	const bool hasLand = land > kNoLevel * 0.5;

	const int2 previous = cell + Shift;
	const bool kept = !Reset && all(previous >= 0) && all(previous < int(kSize));
	const float4 oldTerrain = kept ? TerrainIn[previous] : 0.0;
	const float4 oldState = kept ? StateIn[previous] : 0.0;

	// The bed the terrain alone gives, for where the capture has nothing better. Rivers often run over terrain
	// that was never cut below them, so where the game has water the bed lies at least a little below it.
	float fallback = kHighBed;
	if (hasLevel && !hasLand)
		fallback = level - kDefaultDepth;
	else if (hasLand)
		fallback = ownLevel ? min(land, level - kMinDepth) : land;

	float captured;
	const bool seen = CapturedHeight(position, (hasLevel ? level : FrameBuffer::CameraPosAdjust.z / kUnitsPerMetre) * kUnitsPerMetre, captured);
	float bed = fallback;
	if (seen) {
		// A surface high over the water is a canopy, a bridge or an overhang, and one at the waterline a mesh floating on it;
		// the bed beneath either is unseen. Anything else is the bed, or a rock or bank standing out of the water. A
		// floating mesh shows there is water under it, even where the coarse terrain rises above the level (rapids
		// meshes often lie over such mounds), so the bed there lies below the water.
		const bool spans = hasLevel && captured > level + kOverhang;
		const bool floats = hasLevel && captured > level - kFloatBelow && captured < level + kFloatAbove;
		bed = spans ? fallback : floats ? min(fallback, level - kMinDepth) :
		                                  captured;
	}
	// Rapids lay boulders on the bed for the river to break over, always under some water
	SourceEffect sources = (SourceEffect)0;
	[branch] if (hasLevel && SourceCount > 0)
		sources = GatherSources(position);
	[branch] if (sources.roughness > 0.0 && level > bed)
	{
		const float depth = level - bed;
		bed += min(depth * sources.roughness * BoulderShare(position), max(depth - kBoulderClearance, 0.0));
	}
	// Each reading moves the bed part of the way, so the capture's texels shifting under the camera leave no ripples
	if (kept)
		bed = lerp(oldTerrain.x, bed, BedBlend);

	const float2 current = hasLevel ? RiverCurrent(position) : 0.0;

	float4 state;
	if (kept) {
		// Keep the surface where it was as the bed under it moves
		state = oldState;
		state.x = max(oldState.x + oldTerrain.x - bed, 0.0);
		// Rapids stir eddies into the current, a fall's pool boils out from under it, and both churn the water white
		[branch] if (state.x >= kDryDepth && (sources.whitewater > 0.0 || sources.stir > 0.0 || sources.boilShare > 0.0))
		{
			state.yz += sources.stir * Eddies(position) * (FrameTime / kStirTime);
			state.yz += (current + sources.boil - state.yz) * sources.boilShare * (1.0 - exp(-FrameTime / kBoilTime));
			state.yz = clamp(state.yz, -kMaxSpeed, kMaxSpeed);
			state.w += FoamGain * sources.whitewater * Patches(position) * FrameTime;
		}
	} else {
		state = float4(hasLevel ? max(level - bed, 0.0) : 0.0, current, 0.0);
	}

	TerrainOut[cell] = float4(bed, hasLevel ? level : kNoLevel, current);
	StateOut[cell] = state;
}
#endif

#if defined(MOMENTUM) || defined(CONTINUITY) || defined(FOAM) || defined(DEBUG)
Texture2D<float4> StateIn : register(t0);    // x = depth, y = east face velocity, z = north face velocity, w = whitewater
Texture2D<float4> TerrainIn : register(t1);  // x = bed, y = the game's water level or kNoLevel, zw = the river's current

float4 LoadState(int2 cell)
{
	return StateIn[clamp(cell, 0, int(kSize) - 1)];
}

float4 LoadTerrain(int2 cell)
{
	return TerrainIn[clamp(cell, 0, int(kSize) - 1)];
}
#endif

#if defined(MOMENTUM)
RWTexture2D<float4> StateOut : register(u0);

/** East face velocities at a point given in cells, bilinear: cell c's lies at c + (1, 0.5). */
float SampleU(float2 cells)
{
	return StateIn.SampleLevel(LinearClamp, (cells - float2(0.5, 0.0)) / float(kSize), 0).y;
}

/** North face velocities at a point given in cells, bilinear: cell c's lies at c + (0.5, 1). */
float SampleV(float2 cells)
{
	return StateIn.SampleLevel(LinearClamp, (cells - float2(0.0, 0.5)) / float(kSize), 0).z;
}

/**
 * Advances the velocity across the face between cells a and b, along axis.
 * @param advected The velocity carried to the face by the flow
 * @param facePosition Absolute world position of the face, game units
 */
float UpdateFace(float advected, float4 stateA, float4 terrainA, float4 stateB, float4 terrainB, float target, float sponge, float2 facePosition, float2 axis)
{
	const float surfaceA = terrainA.x + stateA.x;
	const float surfaceB = terrainB.x + stateB.x;
	const bool dryA = stateA.x < kDryDepth;
	const bool dryB = stateB.x < kDryDepth;
	// Nothing crosses between two dry cells, or onto a dry cell whose bed stands above the water beside it
	// (Stelling and Duinmeijer 2003)
	const bool closed = (dryA && dryB) || (dryA && terrainA.x > surfaceB) || (dryB && terrainB.x > surfaceA);

	// The slope of the surface accelerates the water down it
	float velocity = advected - kGravity * DeltaTime * (surfaceB - surfaceA) / kCellMetres;

	// Friction with the bed (Manning), implicit so it can only slow the water
	const float depth = max(0.5 * (stateA.x + stateB.x), kDryDepth);
	velocity /= 1.0 + DeltaTime * kGravity * kManning * kManning * abs(velocity) / pow(depth, 4.0 / 3.0);

	velocity += (target - velocity) * (1.0 - exp(-DeltaTime * (1.0 / kCurrentTime + sponge)));

	// Bodies in the water carry the water they cover with them
	[loop] for (uint index = 0; index < min(ActorCount, kMaxActors); index++)
	{
		const float4 body = Actors[2 * index];
		const float2 bodyVelocity = Actors[2 * index + 1].xy;
		const float cover = saturate((body.z - distance(facePosition, body.xy)) / kCellUnits + 0.5);
		velocity = lerp(velocity, dot(bodyVelocity, axis), cover);
	}
	return closed ? 0.0 : clamp(velocity, -kMaxSpeed, kMaxSpeed);
}

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const int2 cell = int2(dispatchID.xy);
	const float4 state = LoadState(cell);
	const float4 terrain = LoadTerrain(cell);
	const float4 east = LoadState(cell + int2(1, 0));
	const float4 north = LoadState(cell + int2(0, 1));
	const float sponge = SpongeRate(cell);
	const float travel = DeltaTime / kCellMetres;

	// East face, at cell + (1, 0.5): carried along the flow from where it was a substep ago (Stam 1999)
	const float crossV = 0.25 * (state.z + east.z + LoadState(cell - int2(0, 1)).z + LoadState(cell + int2(1, -1)).z);
	const float2 eastFace = cell + float2(1.0, 0.5);
	const float advectedU = SampleU(eastFace - float2(state.y, crossV) * travel);
	const float4 eastTerrain = LoadTerrain(cell + int2(1, 0));
	const float u = UpdateFace(advectedU, state, terrain, east, eastTerrain, 0.5 * (terrain.z + eastTerrain.z), sponge, WorldPosition(eastFace), float2(1.0, 0.0));

	// North face, at cell + (0.5, 1)
	const float crossU = 0.25 * (state.y + north.y + LoadState(cell - int2(1, 0)).y + LoadState(cell + int2(-1, 1)).y);
	const float2 northFace = cell + float2(0.5, 1.0);
	const float advectedV = SampleV(northFace - float2(crossU, state.z) * travel);
	const float4 northTerrain = LoadTerrain(cell + int2(0, 1));
	const float v = UpdateFace(advectedV, state, terrain, north, northTerrain, 0.5 * (terrain.w + northTerrain.w), sponge, WorldPosition(northFace), float2(0.0, 1.0));

	StateOut[cell] = float4(state.x, u, v, state.w);
}
#endif

#if defined(CONTINUITY)
RWTexture2D<float4> StateOut : register(u0);

/**
 * Water crossing a face per unit width, m^2/s: the velocity times the depth of the cell it leaves (Stelling and
 * Duinmeijer 2003), so a cell never gives more than it holds. Only the top kMaxFluxDepth of deep water moves.
 */
float Flux(float velocity, float depthBehind, float depthAhead)
{
	return velocity * min(velocity > 0.0 ? depthBehind : depthAhead, kMaxFluxDepth);
}

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const int2 cell = int2(dispatchID.xy);
	const float4 state = LoadState(cell);
	const float4 terrain = LoadTerrain(cell);
	const float4 west = LoadState(cell - int2(1, 0));
	const float4 south = LoadState(cell - int2(0, 1));
	const float4 east = LoadState(cell + int2(1, 0));
	const float4 north = LoadState(cell + int2(0, 1));

	const float outflow = Flux(state.y, state.x, east.x) - Flux(west.y, west.x, state.x) + Flux(state.z, state.x, north.x) - Flux(south.z, south.x, state.x);
	float depth = state.x - DeltaTime * outflow / kCellMetres;

	// The game's water level holds the river's depth; land drains
	const bool hasLevel = terrain.y > kNoLevel * 0.5;
	const float targetDepth = hasLevel ? max(terrain.y - terrain.x, 0.0) : 0.0;
	depth += (targetDepth - depth) * (1.0 - exp(-DeltaTime * (1.0 / kLevelTime + SpongeRate(cell))));

	StateOut[cell] = float4(max(depth, 0.0), state.yzw);
}
#endif

#if defined(FOAM) || defined(DEBUG)
/** Velocity at a cell's centre, the mean of its two faces on each axis. */
float2 CentreVelocity(int2 cell)
{
	const float4 state = LoadState(cell);
	return float2(0.5 * (state.y + LoadState(cell - int2(1, 0)).y), 0.5 * (state.z + LoadState(cell - int2(0, 1)).z));
}

/** Rise of the surface above the game's water level at a cell, metres, or the fallback where it is dry or has another level. */
float Rise(int2 cell, float level, float fallback)
{
	const float4 state = LoadState(cell);
	const float4 terrain = LoadTerrain(cell);
	return state.x >= kDryDepth && terrain.y == level ? terrain.x + state.x - level : fallback;
}
#endif

#if defined(FOAM)
RWTexture2D<float4> StateOut : register(u0);
RWTexture2D<float4> SurfaceOut : register(u2);  // xy = current, m/s; zw = slope of the surface's rise above the water level
RWTexture2D<float4> CoverOut : register(u3);    // x = whitewater coverage, y = the simulation's weight on the surface, z = the water level less LevelBase

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	const int2 cell = int2(dispatchID.xy);
	const float4 state = LoadState(cell);
	const float4 terrain = LoadTerrain(cell);
	const bool hasLevel = terrain.y > kNoLevel * 0.5;
	const bool wet = hasLevel && state.x >= kDryDepth;

	const float2 velocity = CentreVelocity(cell);
	const float4 west = LoadState(cell - int2(1, 0));
	const float4 south = LoadState(cell - int2(0, 1));
	const float dudx = (state.y - west.y) / kCellMetres;
	const float dvdy = (state.z - south.z) / kCellMetres;
	const float dudy = (CentreVelocity(cell + int2(0, 1)).x - CentreVelocity(cell - int2(0, 1)).x) / (2.0 * kCellMetres);
	const float dvdx = (CentreVelocity(cell + int2(1, 0)).y - CentreVelocity(cell - int2(1, 0)).y) / (2.0 * kCellMetres);

	// A turbulent surface draws air in once it moves fast enough, where the water piles up and breaks (convergence)
	// and where it shears past rocks and bodies (strain)
	const float convergence = -(dudx + dvdy);
	const float strain = sqrt(2.0 * (dudx * dudx + dvdy * dvdy) + (dudy + dvdx) * (dudy + dvdx));
	const float entrainment = saturate((length(velocity) - kEntrainSpeed) / kEntrainRange);
	float production = entrainment * (max(convergence - kConvergenceOnset, 0.0) + kShearShare * max(strain - kShearOnset, 0.0));

	// Bodies moving through the water churn it where they meet it
	const float2 position = WorldPosition(cell + 0.5);
	[loop] for (uint index = 0; index < min(ActorCount, kMaxActors); index++)
	{
		const float4 body = Actors[2 * index];
		const float ring = saturate(1.0 - abs(distance(position, body.xy) - body.z) / (kWakeCells * kCellUnits));
		production += kWakeFoam * ring * max(length(Actors[2 * index + 1].xy - velocity) - kWakeOnset, 0.0);
	}

	// Whitewater drifts with the current and fades as its bubbles rise and burst
	const float2 upstream = (cell + 0.5) - velocity * FrameTime / kCellMetres;
	float foam = StateIn.SampleLevel(LinearClamp, upstream / float(kSize), 0).w;
	foam = (foam + FoamGain * production * FrameTime) * FoamDecay;
	foam = wet ? min(foam, kMaxFoam) : 0.0;

	// Slope of the surface's rise above its water level; where the level steps, each side keeps to its own
	const float rise = wet ? terrain.x + state.x - terrain.y : 0.0;
	const float2 slope = float2(Rise(cell + int2(1, 0), terrain.y, rise) - Rise(cell - int2(1, 0), terrain.y, rise),
							 Rise(cell + int2(0, 1), terrain.y, rise) - Rise(cell - int2(0, 1), terrain.y, rise)) /
	                     (2.0 * kCellMetres);

	// The simulation fades out over the edge cells, where it is held to the game's river anyway
	const float edge = saturate((EdgeCells(cell) - 0.5 * kSpongeCells) / (0.5 * kSpongeCells));
	const float weight = wet ? saturate(state.x / kWetDepth) * edge : 0.0;

	StateOut[cell] = float4(state.xyz, foam);
	SurfaceOut[cell] = weight > 0.0 ? float4(velocity, slope) : 0.0;
	CoverOut[cell] = float4(saturate(foam), weight, hasLevel ? terrain.y - LevelBase : 0.0, 0.0);
}
#endif

#if defined(DEBUG)
RWTexture2D<unorm float4> DebugOut : register(u0);

/** Hue of a direction, for drawing currents. */
float3 Hue(float2 direction)
{
	const float angle = atan2(direction.y, direction.x) / 6.2831853 + 0.5;
	return saturate(abs(frac(angle + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
}

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	// North up in the menu
	const int2 cell = int2(dispatchID.x, int(kSize) - 1 - int(dispatchID.y));
	const float4 state = LoadState(cell);
	const float4 terrain = LoadTerrain(cell);
	const bool hasLevel = terrain.y > kNoLevel * 0.5;
	const bool wet = hasLevel && state.x >= kDryDepth;

	float3 colour;
	if (!hasLevel)
		colour = float3(0.05, 0.05, 0.05);  // no water here in the game
	else if (!wet)
		colour = float3(0.35, 0.25, 0.15);  // bed above the water: rock, bank or land
	else if (DebugView == 0)
		colour = Hue(CentreVelocity(cell)) * saturate(length(CentreVelocity(cell)) / 3.0);  // current: hue is direction, brightness speed up to 3 m/s
	else if (DebugView == 1)
		colour = float3(0.1, 0.3, 1.0) * saturate(state.x / 3.0) + 0.05;  // depth up to 3 m
	else if (DebugView == 2)
		colour = lerp(float3(0.0, 0.05, 0.2), 1.0, saturate(state.w));  // whitewater
	else {
		const float rise = terrain.x + state.x - terrain.y;  // rise above the water level, red up and blue down to 10 cm
		colour = float3(saturate(rise / 0.1), 0.1, saturate(-rise / 0.1));
	}

	// The camera
	const float2 camera = (Camera - Origin) / kCellUnits;
	if (distance(cell + 0.5, camera) < 3.0)
		colour = 1.0;
	DebugOut[dispatchID.xy] = float4(colour, 1.0);
}
#endif
