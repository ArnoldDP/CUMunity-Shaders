// Falling water drawn along the game's waterfall meshes (Lighting.hlsl, env-mapped permutations).
//
// A waterfall mesh only gives the path its water takes (PhysicalWater/Waterfalls.h flags its draws with
// Permutation::ExtraFeatureFlags::Waterfall). Its look comes from the water's fall instead of its textures:
//
// - Water leaves the lip at kLipSpeed and gains speed with the height it has fallen, v = sqrt(v0^2 + 2 g h), up to
//   kMaxSpeed, where the air holds a falling sheet back.
// - Its pattern is noise over the distance across the falls and the moment the water at a point left the lip,
//   which is now less its time of flight. Water that left together stays together, so each streak falls at the
//   water's own speed and stretches as the water speeds up. Ribbons of water a metre or so wide carry finer streaks.
// - Distance across the falls is the mesh's own texture coordinate that runs across it, as its author laid the
//   texture out to flow down the mesh. It is continuous over the mesh, where the meshes' normals often are not
//   (foam layers are commonly given upright normals), and the time of flight needs only height. The metres one unit
//   of it spans, read from screen derivatives, set the pattern's scale; the pattern blends between the two nearest
//   powers of two of that scale, as a texture between mips, so triangles of slightly different stretch meet without
//   a seam.
// - The churn below a falls spreads over the pool as much as it spills down, where height says little of how far
//   the water has come. Its pattern lies over both of the mesh's texture coordinates instead, in metres, and drifts
//   with the texture's own scrolling, which the mesh's author set to the water's speed.
// - It draws air into itself as it falls, glassier at the lip and white well below it (aeration). Air turns a share
//   of the water white, its brightest streaks first, leaving dark glassy water between them. The churn is mostly
//   white throughout.
// - Waterfall meshes are built in layers: a glassy sheet, untextured or dark, under foam layers the game alpha
//   tests. Each keeps its part. A sheet is clear water, milky along the white streaks, and white only as far as its
//   own texture is bright. A foam layer draws only the white water: the streaks decide where, their edges ragged by
//   the lace in the layer's texture alpha, and the foam greys toward those edges, where it thins over the water
//   beneath. The lace is read a few mips coarser than the pixel, so its rags are several pixels wide and an alpha
//   test never breaks the foam into specks a pixel wide, and its contrast is set about the texture's own mean
//   alpha, so dense and sparse foam textures rag alike. The layer's vertex alpha, which its author painted to thin
//   the foam toward its edges, narrows the streaks only where it falls well below the level the layer is drawn at
//   (kOutlineKnee), down to none where it would hide the whole texture.
// - The pattern's relief tilts the shape's own normal, normal map included (a surface gradient).
//
// Every time-varying pattern repeats after PhysicalWater::kLoopPeriod, the period of FlowClock.

#ifndef PHYSICAL_WATER_WATERFALL_HLSLI
#define PHYSICAL_WATER_WATERFALL_HLSLI

#include "Common/Random.hlsli"

namespace PhysicalWater
{
	namespace Waterfall
	{
		static const float kUnitsPerMetre = 70.0;  // Mirrors PhysicalWater::kUnitsPerMetre
		static const float kChurn = 1.0;           // Mirrors Waterfalls::Kind::Churn, in WaterfallData.y
		static const float kGravity = 9.81;
		static const float kLipSpeed = 1.0;      // m/s the water leaves the lip at
		static const float kMaxSpeed = 12.0;     // m/s a falling sheet reaches before the air holds it back
		static const float kChurnStretch = 1.5;  // how much longer the churn's cells are down the flow than across it
		static const uint kChurnPeriod = 65536;  // cells down the flow after which the churn's pattern repeats

		// The pattern's octaves: cells across per ribbon, and seconds of launch time a cell spans. A cell's length down
		// the falls is the water's speed times its seconds. The seconds divide kLoopPeriod into a power of two of cells.
		static const float kRibbonWidth = 0.6;  // metres across a ribbon of water
		static const uint kOctaves = 3;
		static const float kOctaveCells[kOctaves] = { 1.0, 3.0, 9.0 };         // ribbons, streaks, fine streaks
		static const float kOctaveSeconds[kOctaves] = { 0.5, 0.125, 0.0625 };  // whole cells per 1024 s
		static const uint kOctavePeriod[kOctaves] = { 2048, 8192, 16384 };     // 1024 / kOctaveSeconds
		static const float kOctaveWeight[kOctaves] = { 0.5, 0.3, 0.2 };
		static const float kOctaveRelief[kOctaves] = { 0.03, 0.006, 0.0015 };  // metres of relief
		static const float kContrast = 1.8;                                    // restores the spread a sum of octaves loses
		static const uint kSeed = 0x6A09E667u;

		// Aeration
		static const float kAerationDrop = 2.5;  // metres of fall over which the water draws in most of its air
		static const float kLipWhite = 0.25;     // share of the water that is white as it leaves the lip
		static const float kMaxWhite = 0.8;      // and once fully aerated
		static const float kChurnWhite = 0.6;    // and of the churn
		static const float kClumpCells = 0.3;    // clumps of more or less air, across per ribbon
		static const float kClumpSeconds = 2.0;  // whole cells per 1024 s
		static const uint kClumpPeriod = 512;    // 1024 / kClumpSeconds
		static const float kClumpRange = 0.4;    // how much more or less air a clump holds than the mean
		static const uint kClumpSeed = 0xBB67AE85u;
		static const float kEdgeSoftness = 0.07;  // the white streaks' soft edges, in the pattern's units
		static const float kMilk = 0.25;          // whiteness aerated water keeps between its white streaks

		// Look: albedos as sRGB colours, the glassy water at the lip and the white of fully aerated water, which matches
		// the foam on Physical Water (WaterSurface::kFoamAlbedo, 0.8 linear)
		static const float3 kClearAlbedo = float3(0.04, 0.09, 0.14);
		static const float3 kFoamAlbedo = 0.906;
		static const float kClearGlossiness = 1.0;
		static const float kFoamGlossiness = 0.1;
		static const float kClearShininess = 300.0;
		static const float kFoamShininess = 10.0;
		static const float kFoamReflectance = 0.1;  // env-map reflection of white water, as a share of the clear water's

		// Sheets: how bright a sheet's texture is, as albedo in the working colour space, where its author drew it
		// white, and how milky its clear water turns
		static const float3 kLuminance = float3(0.2126, 0.7152, 0.0722);
		static const float kAuthoredWhite = 0.2;
		static const float kSheetMilk = 0.35;

		// Foam layers
		static const float kLaceLevels = 2.5;       // mips coarser than the pixel the lace is read at
		static const float kLaceMean = 0.6;         // the lace's mean
		static const float kLaceContrast = 2.0;     // its spread, as a multiple of the texture's own
		static const float kMeanLevel = 15.0;       // a mip level past the end of any texture's chain: its mean
		static const float kLaceRag = 0.25;         // how far the lace moves a streak's edge, in the streaks' units
		static const float kLaceWidth = 0.15;       // distance inside a streak's edge, in its units, of full white
		static const float kLaceWhite = 0.55;       // whiteness at a streak's edge
		static const float kOutlineAlpha = 0.7;     // texture alpha the vertex alpha is taken to scale
		static const float kOutlineKnee = 0.6;      // share of the texture's mean drawn below which the foam thins
		static const float kOutlineThinning = 1.0;  // how far vertex alpha narrows the streaks there, in their units

		/** The pattern at one scale. */
		struct Pattern
		{
			float value;     // deviation from its mean of 0.5
			float height;    // metres of relief
			float contrast;  // share of its spread left where its cells are finer than a pixel
			float clump;     // the clumps' noise, in [0, 1]
		};

		/** A waterfall's water at one pixel. */
		struct Water
		{
			float pattern;      // the noise, in [0, 1], faded to its mean where it is finer than a pixel
			float white;        // share of the water that is white with air
			float streaks;      // how much this pixel lies in a white streak, in [0, 1]
			float lace;         // a foam layer's lace, about kLaceMean
			float whiteness;    // how white the water is here, in [0, 1]
			float3 gradient;    // surface gradient of the pattern's relief
			float3 albedo;      // sRGB
			float glossiness;   // vanilla specular strength
			float shininess;    // vanilla specular exponent
			float reflectance;  // scale on the env-map reflection
		};

		/** Uniform random value in [0, 1) for a cell of a lattice that repeats every period cells along y. */
		float CellRandom(int2 cell, uint period, uint seed)
		{
			return Random::pcg3d(uint3(asuint(cell.x), asuint(cell.y) & (period - 1u), seed)).x * (1.0 / 4294967296.0);
		}

		/** Value noise over the unit lattice, in [0, 1], repeating every period cells along y (a power of two). */
		float PeriodicNoise(float2 position, uint period, uint seed)
		{
			const float2 lattice = floor(position);
			const float2 f = position - lattice;
			const float2 w = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
			const int2 cell = int2(lattice);
			const float a = CellRandom(cell, period, seed);
			const float b = CellRandom(cell + int2(1, 0), period, seed);
			const float c = CellRandom(cell + int2(0, 1), period, seed);
			const float d = CellRandom(cell + int2(1, 1), period, seed);
			return a + (b - a) * w.x + (c - a) * w.y + (a - b - c + d) * w.x * w.y;
		}

		/**
		 * The pattern across the falls and down it; each octave fades to its mean where its cells are finer than a
		 * pixel.
		 * @param ribbons Distance across the falls, in ribbons
		 * @param along For falling water, when the water here left the lip, FlowClock's seconds; for the churn,
		 * distance down the flow, in ribbons
		 * @param churn The pattern is the churn's
		 */
		Pattern SamplePattern(float ribbons, float along, bool churn)
		{
			Pattern pattern = (Pattern)0;
			float weight = 0.0;
			[unroll] for (uint octave = 0; octave < kOctaves; octave++)
			{
				const float down = churn ? along * kOctaveCells[octave] / kChurnStretch : along / kOctaveSeconds[octave];
				const float2 cell = float2(ribbons * kOctaveCells[octave], down);
				const float2 footprint = fwidth(cell);
				const float contrast = saturate(1.5 - 2.0 * max(footprint.x, footprint.y));
				const float noise = contrast * (PeriodicNoise(cell, churn ? kChurnPeriod : kOctavePeriod[octave], kSeed + octave) - 0.5);
				pattern.value += kOctaveWeight[octave] * noise;
				pattern.height += kOctaveRelief[octave] * noise;
				pattern.contrast += kOctaveWeight[octave] * contrast;
				weight += kOctaveWeight[octave];
			}
			pattern.contrast /= weight;
			const float clumpDown = churn ? along * kClumpCells / kChurnStretch : along / kClumpSeconds;
			pattern.clump = PeriodicNoise(float2(ribbons * kClumpCells, clumpDown), churn ? kChurnPeriod : kClumpPeriod, kClumpSeed);
			return pattern;
		}

		/**
		 * Surface gradient of a height field given only at pixels, from its screen derivatives (Mikkelsen 2010, "Bump
		 * Mapping Unparametrized Surfaces on the GPU"): needs no tangent frame. A normal less it is the bumped normal.
		 */
		float3 SurfaceGradient(float3 position, float3 normal, float height)
		{
			const float3 dpdx = ddx_fine(position);
			const float3 dpdy = ddy_fine(position);
			const float3 r1 = cross(dpdy, normal);
			const float3 r2 = cross(normal, dpdx);
			const float det = dot(dpdx, r1);
			return abs(det) > 1e-20 ? (ddx_fine(height) * r1 + ddy_fine(height) * r2) / det : 0.0;
		}

		/** Sets the look that follows from the water's whiteness. */
		void Shade(inout Water water)
		{
			water.albedo = lerp(kClearAlbedo, kFoamAlbedo, water.whiteness);
			water.glossiness = lerp(kClearGlossiness, kFoamGlossiness, water.whiteness);
			water.shininess = lerp(kClearShininess, kFoamShininess, water.whiteness);
			water.reflectance = lerp(1.0, kFoamReflectance, water.whiteness);
		}

		/**
		 * The water at a pixel of a waterfall shape.
		 * @param positionWS Camera-relative world position, game units
		 * @param uv The shape's texture coordinate
		 * @param shadingNormal The shape's normal there, which the relief is measured from
		 * @param textureColor The shape's own texture colour there, as albedo in the working colour space
		 * @param data Permutation::WaterfallData: x = absolute world height of the lip, game units; y = kChurn for the
		 * churn where a falls lands
		 * @param clock FlowClock, seconds
		 */
		Water Describe(float3 positionWS, float2 uv, float3 shadingNormal, float3 textureColor, float4 data, float clock)
		{
			Water water = (Water)0;

			// Which texture axis runs across the falls: the one whose direction over the surface is the more level
			const float3 dpdx = ddx(positionWS);
			const float3 dpdy = ddy(positionWS);
			const float2 duvdx = ddx(uv);
			const float2 duvdy = ddy(uv);
			const float det = duvdx.x * duvdy.y - duvdy.x * duvdx.y;
			const bool degenerate = abs(det) < 1e-12;
			// Each times det: the surface's change per unit of u and of v
			const float3 dpdu = dpdx * duvdy.y - dpdy * duvdx.y;
			const float3 dpdv = dpdy * duvdx.x - dpdx * duvdy.x;
			const bool acrossIsU = degenerate || abs(normalize(dpdu + 1e-12).z) <= abs(normalize(dpdv + 1e-12).z);
			const float across = acrossIsU ? uv.x : uv.y;
			// Ribbons per unit of that coordinate, between the two nearest powers of two
			const float metresPerUnit = degenerate ? 1.0 : length(acrossIsU ? dpdu : dpdv) / (abs(det) * kUnitsPerMetre);
			const float scale = log2(clamp(metresPerUnit / kRibbonWidth, 1e-3, 1e4));
			const float scaleFloor = floor(scale);
			const float scaleBlend = scale - scaleFloor;

			const bool churn = data.y >= kChurn;
			const float drop = max(data.x - (positionWS.z + FrameBuffer::CameraPosAdjust.z), 0.0) / kUnitsPerMetre;
			float along;
			if (churn) {
				// Distance down the flow in units of the across coordinate: the texture's aspect, snapped to a power of
				// two as textures are laid out, so triangles of slightly different stretch agree
				const float metresAlong = degenerate ? 1.0 : length(acrossIsU ? dpdv : dpdu) / (abs(det) * kUnitsPerMetre);
				const float aspect = exp2(round(log2(clamp(metresAlong / metresPerUnit, 1.0 / 64.0, 64.0))));
				along = (acrossIsU ? uv.y : uv.x) * aspect;
			} else {
				// Time since the water left the lip, from the height it has fallen
				const float speed = min(sqrt(kLipSpeed * kLipSpeed + 2.0 * kGravity * drop), kMaxSpeed);
				const float steadyDrop = (kMaxSpeed * kMaxSpeed - kLipSpeed * kLipSpeed) / (2.0 * kGravity);
				along = clock - ((speed - kLipSpeed) / kGravity + max(drop - steadyDrop, 0.0) / kMaxSpeed);
			}

			// The pattern at both scales; two unrelated patterns blended lose spread, which the blend's norm restores
			const Pattern coarse = SamplePattern(across * exp2(scaleFloor), churn ? along * exp2(scaleFloor) : along, churn);
			const Pattern fine = SamplePattern(across * exp2(scaleFloor + 1.0), churn ? along * exp2(scaleFloor + 1.0) : along, churn);
			const float spread = rsqrt(scaleBlend * scaleBlend + (1.0 - scaleBlend) * (1.0 - scaleBlend));
			const float value = spread * lerp(coarse.value, fine.value, scaleBlend);
			const float height = spread * lerp(coarse.height, fine.height, scaleBlend);
			const float contrast = lerp(coarse.contrast, fine.contrast, scaleBlend);
			const float clump = lerp(coarse.clump, fine.clump, scaleBlend);
			water.pattern = saturate(0.5 + kContrast * value);

			// The share of the water that is white, in clumps
			const float aeration = churn ? kChurnWhite : lerp(kLipWhite, kMaxWhite, 1.0 - exp(-drop / kAerationDrop));
			water.white = saturate(aeration * (1.0 + kClumpRange * (2.0 * clump - 1.0)));
			// Its brightest streaks turn white first. Where the streaks are finer than a pixel, the pixel takes their
			// mean: white over the white share of it.
			const float threshold = 1.0 - water.white;
			water.streaks = lerp(water.white, smoothstep(threshold - kEdgeSoftness, threshold + kEdgeSoftness, water.pattern), contrast);
			// A sheet's clear water turns milky along the streaks; it is white only as far as its texture says
			const float foam = water.streaks + (1.0 - water.streaks) * kMilk * water.white;
			const float milk = kSheetMilk * water.white * (0.5 + 0.5 * water.streaks);
			water.whiteness = lerp(milk, foam, saturate(dot(textureColor, kLuminance) / kAuthoredWhite));

			water.gradient = SurfaceGradient(positionWS, shadingNormal, height * kUnitsPerMetre);
			Shade(water);
			return water;
		}

		/** A normal tilted by the water's relief. */
		float3 Perturb(float3 normal, Water water)
		{
			const float3 bumped = normal - water.gradient;
			return dot(bumped, bumped) > 1e-12 ? normalize(bumped) : normal;
		}

		/**
		 * A foam layer's lace: its texture's alpha read kLaceLevels mips coarser than the pixel, its contrast set
		 * about the texture's mean alpha. A texture without mips gives kLaceMean throughout: smooth streak edges.
		 */
		float Lace(Texture2D<float4> colorTexture, SamplerState colorSampler, float2 uv)
		{
			const float level = colorTexture.CalculateLevelOfDetailUnclamped(colorSampler, uv) + kLaceLevels;
			const float alpha = colorTexture.SampleLevel(colorSampler, uv, level).w;
			const float mean = colorTexture.SampleLevel(colorSampler, uv, kMeanLevel).w;
			return kLaceMean + kLaceContrast * (alpha - mean);
		}

		/**
		 * Alpha of a foam layer, 1 where its foam covers the pixel and 0 where it does not, and the foam's whiteness
		 * there. The layer draws the white streaks, their edges ragged by its lace and narrowed where its vertex alpha
		 * is low; the foam greys toward the streaks' edges.
		 * @param water The water there, its lace read; its whiteness and look are set to the foam's
		 * @param fade The layer's vertex and material alpha
		 * @param alphaTestRef The alpha below which the game would not draw the layer
		 */
		float Coverage(inout Water water, float fade, float alphaTestRef)
		{
			// How much of the texture's mean the game would draw there, from 1 where it draws all of it down to 0
			const float outline = saturate(fade * kOutlineAlpha / max(alphaTestRef, 1e-3));
			const float thinning = kOutlineThinning * saturate(1.0 - outline / kOutlineKnee);
			const float inside = water.streaks + kLaceRag * (water.lace - kLaceMean) - 0.5 - thinning;
			water.whiteness = lerp(kLaceWhite, 1.0, saturate(inside / kLaceWidth));
			Shade(water);
			return inside >= 0.0 ? 1.0 : 0.0;
		}
	}
}

#endif  // PHYSICAL_WATER_WATERFALL_HLSLI
