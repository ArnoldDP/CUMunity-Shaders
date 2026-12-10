// Constants of the shallow-water simulation around the camera (ShallowWaterCS.hlsl), shared with the water
// pixel shader that reads its results.
//
// The simulation solves the shallow-water (Saint-Venant) equations on a square window of cells that follows the
// camera. Depth sits at cell centres and velocity on cell faces (a staggered grid): u on each cell's east face, v on
// its north face. Cell (i, j) covers [Origin + (i, j) kCellUnits, Origin + (i + 1, j + 1) kCellUnits] in world xy,
// with i east and j north. Depths and heights are metres, velocities metres per second.

#ifndef PHYSICAL_WATER_SHALLOW_WATER_HLSLI
#define PHYSICAL_WATER_SHALLOW_WATER_HLSLI

namespace ShallowWater
{
	static const uint kSize = 512;         // Mirrors ShallowWater::kSize: cells along each side of the window
	static const float kCellUnits = 7.0;   // Mirrors ShallowWater::kCellUnits: cell size, game units (10 cm)
	static const float kCellMetres = 0.1;  // the same, metres
	static const uint kLevelCells = 8;     // Mirrors ShallowWater::kLevelCells: cells per water level sample
	static const uint kMaxActors = 16;     // Mirrors ShallowWater::kMaxActors
	static const uint kMaxSources = 48;    // Mirrors Rapids::kMaxSources: rapids meshes handed to the simulation at once
	static const float kNoLevel = -1.0e6;  // Mirrors ShallowWater::kNoLevel: no water at a level sample
	static const float kUnitsPerMetre = 70.0;

	static const float kWetDepth = 0.05;  // water depth, metres, over which the simulation takes over the surface
	static const uint kSpongeCells = 24;  // cells along the window's edge held to the river's own state
}

#endif  // PHYSICAL_WATER_SHALLOW_WATER_HLSLI
