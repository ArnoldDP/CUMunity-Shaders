// Physical Water's water pixel shader.
//
// Water.hlsl includes this in place of its vanilla pixel shader when Physical Water is loaded.
// State::ModifyShaderLookup strips the vanilla flags (vertex colour, refractions, depth, vertex
// alpha depth, wading, flowmap, blend normals) from the water pixel shader lookup and folds the
// light-pass techniques into one, so water compiles one pixel shader per technique. This shader
// reads the flags, and the light pass its light count, back from the draw's descriptor.
//
// Shading:
// - Surface: the simulated slope, weighted per cascade by the draw's water body (a lake carries
//   less of the sea's swell), and, from the slope texture's mips, the variance of the slopes
//   inside the pixel, plus that of the wind's capillary ripples finer than the finest cascade
//   (PhysicalWater::WaveSlope.w). For GGX, alpha^2 is that total slope variance (Beckmann slopes
//   have a variance of alpha^2 / 2 per axis), so distant water spreads the sun into a glitter
//   path instead of aliasing, and a breeze blurs the reflections. Flowmapped rivers carry the
//   simulated waves downstream at the speed their flow normals scrolled. Water without the
//   simulation keeps its vanilla noise and flow normals, with roughness from the water type's
//   sun specular power.
// - Reflection: water's F0 of 0.02 with the split-sum environment term for the sky and scene,
//   and GGX for the sun and lights.
// - Body: the scene behind, seen along the view as the surface bends it (Snell's law), dimmed per
//   channel by the daylight's way down to it and the view's way back, plus the light the water
//   column scatters back, from the optics preset of the draw's water type
//   (PhysicalWater::SetDrawWaterBody). Water types without a preset keep their colours: the deep
//   colour sets which channels the water absorbs first, and the fog distance how fast.
// - From below: the world above through Snell's window, and outside it the water below, mirrored
//   whole by total internal reflection, both dimmed toward the water's own colour by the water
//   between the camera and the surface.
// - Shore waves: in the shallows the simulated waves give way to waves that turn toward the
//   shore, grow and break over the terrain around the camera (PhysicalWater/ShoreWaves.hlsli),
//   which tilt the normal as the displacement moves the surface.
// - Ice: frozen water carries no waves, foam or caustics (PhysicalWater/IceCalm.hlsli), nor do
//   rivers under the ice along their banks; Ice Cover draws the sheet over it.
// - Foam where the simulated surface folds over, broken into a cellular lace fixed to the water;
//   surf, where the shore waves break, white on the breaking face and leaving foam that drains
//   into a churning lace, with swash at the waterline; on rivers, which have no surf, foam the
//   current carries gathers in drifting streaks along the banks; and sunlight through the thin
//   tops of wave crests.

#ifndef PHYSICAL_WATER_SURFACE_HLSLI
#define PHYSICAL_WATER_SURFACE_HLSLI

#include "PhysicalWater/IceCalm.hlsli"
#include "PhysicalWater/ShoreWaves.hlsli"

#if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
namespace WaterSurface
{
	Texture2D<float4> ShoreFieldTexture : register(t119);  // travel times to the shore (ShoreWavesCS.hlsl)

	static const float kMinAlpha = 0.01;                 // least GGX alpha, which keeps a glassy surface's highlights finite
	static const float kCubemapLodPerRoughness = 8.0;    // Mirrors DynamicCubemaps' roughness to mip mapping
	static const float kOpticalDepthAtVisibility = 3.0;  // the water form's fog distance leaves ~5% in the clearest channel
	static const float kMaxAbsorptionRatio = 8.0;        // fastest absorption relative to the clearest channel
	static const float kOpaquePath = 1e6;                // water path, game units, with nothing visible behind it
	static const uint kRefractionPasses = 2;             // times the bent view is followed to the scene's depth where it lands
	static const float kMinRefractedDescent = 0.1;       // least downward share of the bent view the bed's depth is divided by
	static const float kMinTargetDepth = 1.0;            // view depth, game units, in front of the camera a bent view's point must lie
	static const float kFoamAlbedo = 0.8;
	static const float kCrestScattering = 8.0;
	static const float kCrestPath = 2.0;         // metres of water sunlight crosses in the top of a crest, which tints it
	static const float kSkyTransmission = 0.93;  // share of the sky's diffuse light a level water surface lets in
	static const float kMinSunHeight = 0.05;     // sine of the sun's elevation the light inside the water is figured for, at least
	// Width, per unit of depth, over which the waves focusing sunlight onto the bed are averaged. A wave of steepness s
	// and length L brings the light it refracts to a focus about 0.64 L / s below it; at the steepness of 0.1 typical of
	// short wind waves, the waves shorter than this have focused their light above the bed and spread it over the bed
	// evenly.
	static const float kCausticSmoothing = 0.15;
	// Least area of the bed a patch of the surface lights, per its own area. Past a focus the light from several patches
	// overlaps, which the map from one patch to the bed cannot follow, so the brightest caustic is held to ten times the
	// light under a level surface.
	static const float kMinCausticSpread = 0.1;
	static const float kMinBedLight = 1.0 / 1024.0;     // share of the bed's unscattered sunlight reaching the eye below which caustics are too faint to see
	static const uint kShaftSamples = 8;                // shadow samples along the view through the water
	static const float kShaftCutoff = 0.01;             // transmittance, in the clearest channel, beyond which the view's light is not sampled
	static const float kMinWaveHeight = 0.05;           // significant wave height, metres, below which water forms no crests and no surf
	static const float kLoopPeriod = 1024.0;            // Mirrors PhysicalWater::kLoopPeriod: seconds after which FlowClock starts over
	static const float kSurfBands = 2.5;                // without the shore field, waves between the depth the tallest break at and the shore
	static const float kRollerShare = 0.12;             // share of the period a broken wave's crest stays white behind its face
	static const float kFaceShare = 0.08;               // share of the period ahead of a breaking crest, its steep face, that whitens
	static const float kFrontSoftness = 0.02;           // without the shore field, share of the period over which a bore's front whitens
	static const float kSurfFoamLife = 3.0;             // seconds for the foam a broken wave leaves behind to thin to 1/e
	static const float kSurfMaxCurrent = 0.4;           // current, metres per second, from which water is a river and its banks have no surf
	static const float kSwashDepth = 0.2;               // depth the swash covers as a wave runs ashore, relative to the deepest breaking depth
	static const float kSwashLife = 1.5;                // seconds for the swash's foam to thin to 1/e
	static const float kLaceCell = 1.2;                 // foam lace cell size, metres: the holes foam leaves as it drains
	static const float kLaceFineCell = 0.35;            // finer cells that break up the strands
	static const float kLaceFineWeight = 0.35;          // share of the finer cells in the pattern
	static const float kLaceBorder = 0.6;               // distance from a cell border, in cells, from which the pattern is a hole
	static const float kLaceHoleRadius = 0.75;          // distance from a cell's feature point, in cells, at which a hole has closed
	static const float kLaceRoundness = 0.5;            // share of the round holes against the cells' straight borders
	static const float kLaceWarp = 1.0;                 // metres the pattern is pushed about by, which bends the cells' borders
	static const float kLaceWarpSize = 2.5;             // metres over which the push changes
	static const float kLaceFray = 0.35;                // share of the pattern's range the fine noise adds, which frays the lace's edges
	static const float kLaceFrayCell = 0.3;             // metres; size of the coarser of its two octaves
	static const float kLaceSoftness = 0.1;             // softness of the lace's edges, in the pattern's range
	static const float kLaceMinPixels = 3.0;            // cell size, pixels, below which a scale of cells has faded to even coverage
	static const float kLaceFadePixels = 5.0;           // ... over this many pixels more
	static const float kThinFoamDensity = 0.55;         // opacity of thin foam, a film of bubbles the water shows through ...
	static const float kSolidFoamCoverage = 0.7;        // ... rising to opaque by this coverage
	static const float kFoamFilm = 0.15;                // opacity, per unit of coverage, of the scattered bubbles between the strands
	static const float kFoamGrain = 0.3;                // share of the foam's opacity the fine noise takes away in its thinner patches
	static const float kMinLaceCoverage = 1.0 / 512.0;  // foam cover below which its lace is too faint to see
	static const uint kLaceSeed = 0xBB67AE85u;
	static const uint kSurfLaceSeed = 0x3C6EF372u;
	static const float kSurfLaceChurn = 0.2;         // cells the surf lace's feature points wander by as its foam drains
	static const float kLaceChurnMinCycles = 40.0;   // wanders a feature point makes per FlowClock loop, at least ...
	static const float kLaceChurnCycleRange = 80.0;  // ... and up to this many more
	static const float kBankFoamCoverage = 0.45;     // share of the water at a river's edge its foam covers
	static const float kBankFoamDepth = 0.15;        // depth, metres, over which a river's foam thins to 1/e away from the bank
	static const float kBankFoamCurrent = 1.5;       // current, metres per second, at which a river carries its full load of foam
	static const float kBankDrift = 0.6;             // share of the river's current the water by a bank, and its foam, flows at
	static const float kBankDriftCycle = 8.0;        // seconds each of two copies of the streaks drifts before it is replaced; divides kLoopPeriod
	static const float kBankCopySpread = 200.0;      // metres over which each new copy of the streaks is moved, so none repeats the last
	static const float kStreakLength = 3.0;          // metres; length of the streaks a river's foam is drawn into along the current ...
	static const float kStreakWidth = 0.35;          // ... and their width
	static const float kStreakFineScale = 0.3;       // size of the finer streaks that break them up, relative to the coarse ...
	static const float kStreakFineWeight = 0.35;     // ... and their share of the pattern
	static const uint kStreakDirections = 16;        // directions the streaks are drawn along; a current between two blends them
	static const uint kBankSeed = 0xA54FF53Au;

	bool HasFlag(uint flag)
	{
		return (Permutation::PixelShaderDescriptor & flag) != 0;
	}

	/** Where this point of the water rests before the waves displace it; the simulation's textures are indexed by it. */
	float3 RestPosition(PS_INPUT input)
	{
#	if defined(SPECULAR) || defined(UNDERWATER)
		return input.WPosition.xyz - input.SurfaceOffset;
#	else
		return input.WPosition.xyz;
#	endif
	}

	struct SurfaceData
	{
		float3 normal;
		float roughness;         // perceptual GGX roughness: alpha = roughness^2
		float foam;              // fraction of the pixel covered by foam
		float height;            // height of the surface above the mean water level, metres
		float waveHeight;        // significant wave height of the water's waves, metres
		float current;           // speed of the water's current, metres per second
		float2 flow;             // velocity of the current the waves drift with, game units per second
		ShoreWaves::Wave shore;  // the waves coming ashore here
		float calm;              // share of the waves, foam and surf the ice leaves: 0 on frozen water
	};

	/** Mirrors the noise normals of Water.hlsl's GetWaterNormal: three scrolling normal maps weighted by the water type's amplitudes. */
	float3 NoiseNormal(PS_INPUT input, float4 amplitude)
	{
		const float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, input.TexCoord1.xy, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#	if defined(LOD)
		return normalize(float3(0, 0, 1) + amplitude.xxx * normals1);
#	else
		const float3 normals2 = Normals02Tex.SampleBias(Normals02Sampler, input.TexCoord1.zw, SharedData::MipBias).xyz * 2.0 - 1.0;
		const float3 normals3 = Normals03Tex.SampleBias(Normals03Sampler, input.TexCoord2.xy, SharedData::MipBias).xyz * 2.0 - 1.0;
		return normalize(float3(0, 0, 1) + amplitude.x * normals1 + amplitude.y * normals2 + amplitude.z * normals3);
#	endif
	}

	/** GGX alpha^2 of noise-normal water, from the water type's Phong sun specular power: alpha^2 = 2 / (n + 2) (Walter et al. 2007). */
	float NoiseVariance()
	{
		return VarAmounts.x > 0.0 ? 2.0 / (VarAmounts.x + 2.0) : 0.01;
	}

#	if defined(SPECULAR) || defined(UNDERWATER)
	/**
	 * Mirrors the flowmap normals of Water.hlsl's GetWaterNormal, without Water Effects' parallax: four flow-scrolled
	 * samples of the flow normal map, blended across the flowmap's cells.
	 * @param blendFactor How much the flow normals replace the still-water normals on water that blends the two
	 */
	float3 FlowmapNormal(PS_INPUT input, float normalsDepthFactor, out float blendFactor)
	{
#		if defined(UNIFIED_WATER)
		const float2 flowmapDimensions = useFlowmapAtlas ? input.TexCoord4.xy : input.TexCoord4.xx;
#		else
		const float2 flowmapDimensions = input.TexCoord4.xx;
#		endif
		const float2 uvShift = 1 / (128 * flowmapDimensions);
		const float2 normalMul = 0.5 + -(-0.5 + abs(frac(input.TexCoord2.zw * (64 * flowmapDimensions)) * 2 - 1));

		// Mip from the unrotated flow UVs; the flow-rotated ones are discontinuous
		const float2 baseUV = 64 * input.TexCoord3.xy;
		const float2 dx = ddx(baseUV);
		const float2 dy = ddy(baseUV);
		const float3 normal0 = GetFlowmapNormal(input, uvShift, 9.92, 0, dx, dy);
		const float3 normal1 = GetFlowmapNormal(input, float2(0, uvShift.y), 10.64, 0.27, dx, dy);
		const float3 normal2 = GetFlowmapNormal(input, 0.0.xx, 8, 0, dx, dy);
		const float3 normal3 = GetFlowmapNormal(input, float2(uvShift.x, 0), 8.48, 0.62, dx, dy);

		const float2 weighted = normalMul.y * (normalMul.x * normal2.xy + (1 - normalMul.x) * normal3.xy) +
		                        (1 - normalMul.y) * (normalMul.x * normal1.xy + (1 - normalMul.x) * normal0.xy);
		const float2 denominator = sqrt(normalMul * normalMul + (1 - normalMul) * (1 - normalMul));
		float3 flowNormal = float3(((-0.5 + weighted) / (denominator.x * denominator.y)) * max(0.4, normalsDepthFactor), 0);
		flowNormal.z = sqrt(saturate(1 - dot(flowNormal.xy, flowNormal.xy)));

		blendFactor = normalMul.y * ((1 - normalMul.x) * normal3.z + normalMul.x * normal2.z) +
		              (1 - normalMul.y) * (normalMul.x * normal1.z + (1 - normalMul.x) * normal0.z);
		return flowNormal;
	}
#	endif

#	if defined(SPECULAR) || defined(UNDERWATER)
	/**
	 * Direction and strength of one flowmap cell's current, in TexCoord3 space. GetFlowmapNormal samples the flow
	 * normals at Rot(rg) * 64 sqrt(1.01 - b) TexCoord3 - (multiplier * clock * a, 0), so their pattern moves along
	 * (r, -g), and a is the cell's flow strength. The flowmap holds no speed beyond that: nearly every river cell has
	 * full strength, and b, which only sizes the flow normals, at 1.
	 */
	float2 CellFlow(PS_INPUT input, float2 uvShift)
	{
		const float4 flow = FlowMapTex.SampleLevel(FlowMapSampler, input.TexCoord2.zw + uvShift, 0);
		const float2 direction = flow.xy * 2 - 1;
		return float2(direction.x, -direction.y) * flow.w;
	}

	/**
	 * The current at this pixel, game units per second: the flowmap's four nearest cells, blended with FlowmapNormal's
	 * weights and turned to world space through the screen derivatives of TexCoord3, so cell, placed and Unified Water
	 * map it alike whatever their orientation; at full strength it runs at PhysicalWater::RiverSpeed.
	 */
	float2 FlowVelocity(PS_INPUT input)
	{
#		if defined(UNIFIED_WATER)
		const float2 flowmapDimensions = useFlowmapAtlas ? input.TexCoord4.xy : input.TexCoord4.xx;
#		else
		const float2 flowmapDimensions = input.TexCoord4.xx;
#		endif
		const float2 uvShift = 1 / (128 * flowmapDimensions);
		const float2 normalMul = 0.5 + -(-0.5 + abs(frac(input.TexCoord2.zw * (64 * flowmapDimensions)) * 2 - 1));
		const float2 flow0 = CellFlow(input, uvShift);
		const float2 flow1 = CellFlow(input, float2(0, uvShift.y));
		const float2 flow2 = CellFlow(input, 0.0.xx);
		const float2 flow3 = CellFlow(input, float2(uvShift.x, 0));
		const float2 velocity = normalMul.y * (normalMul.x * flow2 + (1 - normalMul.x) * flow3) +
		                        (1 - normalMul.y) * (normalMul.x * flow1 + (1 - normalMul.x) * flow0);

		// velocity = c.x * ddx(TexCoord3) + c.y * ddy(TexCoord3) points along c.x * ddx(position) + c.y * ddy(position)
		const float2 texDx = ddx(input.TexCoord3.xy);
		const float2 texDy = ddy(input.TexCoord3.xy);
		const float3 position = RestPosition(input);
		const float2 positionDx = ddx(position.xy);
		const float2 positionDy = ddy(position.xy);
		const float determinant = texDx.x * texDy.y - texDy.x * texDx.y;
		const float2 coefficients = float2(texDy.y * velocity.x - texDy.x * velocity.y, texDx.x * velocity.y - texDx.y * velocity.x);
		const float2 world = abs(determinant) > 1e-20 ? (coefficients.x * positionDx + coefficients.y * positionDy) / determinant : 0.0;
		const float worldLength = length(world);
		return worldLength > 1e-6 ? world * (length(velocity) * PhysicalWater::RiverSpeed / worldLength) : 0.0;
	}
#	endif

	/**
	 * Normal, roughness and foam of the water at this pixel.
	 * @param normalsDepthFactor The water type's damping of waves in shallow water, 1 in deep water
	 * @param wetnessOcclusion How exposed the water is to rain
	 */
	SurfaceData GetSurfaceData(PS_INPUT input, float normalsDepthFactor, float wetnessOcclusion)
	{
		SurfaceData surface;
		surface.foam = 0.0;
		surface.height = 0.0;
		surface.waveHeight = 0.0;
		surface.current = 0.0;
		surface.flow = 0.0;
		surface.shore = (ShoreWaves::Wave)0;
		surface.calm = 1.0;
		const float4 amplitude = NormalsAmplitude;

		float3 normal = float3(0, 0, 1);
		float variance = 0.0;
#	if defined(SPECULAR) || defined(UNDERWATER)
		const bool flowmap = HasFlag(Permutation::WaterFlags::Flowmap);
#	endif
		[branch] if (PhysicalWater::Active)
		{
			// Rivers carry the simulated waves downstream instead of scrolling their flow normal map
			float2 flowVelocity = 0.0;
#	if defined(SPECULAR) || defined(UNDERWATER)
			[branch] if (flowmap)
				flowVelocity = FlowVelocity(input);
#	endif
			// Frozen water carries no waves, as the displacement leaves it flat; a river's open water keeps its waves, but
			// not under the ice along its banks
			surface.calm = PhysicalWater::IceCalm(RestPosition(input) + FrameBuffer::CameraPosAdjust.xyz);
#	if defined(SNOW_COVER) && (defined(SPECULAR) || defined(UNDERWATER))
			[branch] if (flowmap)
				surface.calm *= 1.0 - IceCover::GetCover(RestPosition(input));
#	endif

			// Near the camera the flow simulation's current replaces the river's, and the water it piles against rocks and
			// bodies, or draws down behind them, tilts the surface
			const PhysicalWater::ShallowFlow shallow = PhysicalWater::GetShallowFlow(RestPosition(input), FrameBuffer::CameraPosAdjust.xyz, Normals01Sampler);
			flowVelocity = lerp(flowVelocity, shallow.velocity, shallow.weight);
			const float shallowShare = shallow.weight * surface.calm;

			// The waves coming ashore, and what they leave of the simulated waves; rivers carry no surf and stay flat
			const ShoreWaves::Body body = ShoreWaves::MakeBody(PhysicalWater::Shore);
#	if defined(SPECULAR) || defined(UNDERWATER)
			[branch] if (!flowmap)
#	endif
				surface.shore = ShoreWaves::Evaluate(ShoreFieldTexture, Normals01Sampler, RestPosition(input), FrameBuffer::CameraPosAdjust.xyz, body);
			const float3 cascadeKeep = lerp(1.0, ShoreWaves::CascadeKeep(surface.shore, body), surface.shore.weight) * surface.calm;
			surface.shore.offset *= surface.calm;
			surface.shore.slope *= surface.calm;
			surface.shore.elevation *= surface.calm;

			const PhysicalWater::Surface simulated = PhysicalWater::GetSurface(RestPosition(input), FrameBuffer::CameraPosAdjust.xyz, flowVelocity, PhysicalWater::FlowClock, Normals01Sampler, SharedData::MipBias, cascadeKeep);
			normal = normalize(float3(-(simulated.slope + shallow.slope * shallowShare), 1.0));
			variance = simulated.variance;
			surface.foam = 1.0 - (1.0 - simulated.foam) * (1.0 - shallow.foam * shallowShare);
			surface.height = simulated.height + surface.shore.elevation;
			surface.waveHeight = simulated.waveHeight;
			surface.current = length(flowVelocity) / PhysicalWater::kUnitsPerMetre;
			surface.flow = flowVelocity;
#	if !defined(UNDERWATER)
			normal = normalize(lerp(float3(0, 0, 1), normal, normalsDepthFactor));
			variance *= normalsDepthFactor * normalsDepthFactor;
#	endif
			// Ripples a centimetre or two long feel no bed deeper than a few millimetres, so the damping leaves them too
			variance += simulated.ripples * surface.calm * surface.calm;
			// The shore waves already shrink with the depth, so the water type's damping leaves their slope alone
			normal = normalize(float3(normal.xy / max(normal.z, 1e-3) - surface.shore.slope, 1.0));
		}
		else
		{
#	if defined(SPECULAR) || defined(UNDERWATER)
			const bool flowOnly = flowmap && !HasFlag(Permutation::WaterFlags::BlendNormals);
			[branch] if (!flowOnly)
#	endif
			{
				normal = NoiseNormal(input, amplitude);
				variance = NoiseVariance();
#	if !defined(UNDERWATER)
				normal = normalize(lerp(float3(0, 0, 1), normal, normalsDepthFactor));
				variance *= normalsDepthFactor * normalsDepthFactor;
#	endif
			}
#	if defined(SPECULAR) || defined(UNDERWATER)
			[branch] if (flowmap)
			{
				float blendFactor;
				const float3 flowNormal = FlowmapNormal(input, normalsDepthFactor, blendFactor);
				const float weight = flowOnly ? 1.0 : blendFactor;
				normal = normalize(lerp(normal, flowNormal, weight));
				variance = lerp(variance, NoiseVariance(), weight);
			}
#	endif
		}

#	if defined(SPECULAR) || defined(UNDERWATER)
		// Ripples the engine simulates around wading actors (mirrors GetWaterNormal)
		[branch] if (HasFlag(Permutation::WaterFlags::Wading))
		{
			const float2 displacementUv = flowmap ? input.TexCoord3.zw : input.TexCoord3.xy;
			const float3 displacement = normalize(float3(amplitude.w * (-0.5 + DisplacementTex.SampleLevel(DisplacementSampler, displacementUv, 0).zw), 0.04));
			normal = lerp(displacement, normal, displacement.z);
		}
#	endif

#	if defined(WETNESS_EFFECTS)
		// Raindrop rings (mirrors GetWaterNormal)
		float4 raindropInfo = float4(0, 0, 1, 0);
		const float maxRainDropDistance = SharedData::wetnessEffectsSettings.RaindropFxRange * SharedData::wetnessEffectsSettings.RaindropFxRange * 3;
		const float rainDropDistance = dot(input.WPosition.xyz, input.WPosition.xyz);
		const float distanceFadeout = saturate((1 - saturate(rainDropDistance / maxRainDropDistance)) * 3);
		if (normal.z > 0 && SharedData::wetnessEffectsSettings.Raining > 0.0f && SharedData::wetnessEffectsSettings.EnableRaindropFx &&
			(rainDropDistance < maxRainDropDistance) && wetnessOcclusion > 0.05) {
			// Rain falling on ice leaves no rings
			const float rippleStrengthModifier = (wetnessOcclusion * wetnessOcclusion) * distanceFadeout * surface.calm;
			float3 rippleWPosition = input.WPosition.xyz + normal * 16;
#		if defined(SPECULAR) || defined(UNDERWATER)
			[branch] if (flowmap)
			{
				// The rings drift with the current
				const FlowmapData worldFlowData = GetFlowmapDataWorldSpace(input, float2(0, 0));
				rippleWPosition.xy += WetnessEffects::GetFlowAwareRippleOffset(worldFlowData.flowVector, worldFlowData.color.w, 0.001 * ReflectionColor.w, 9.26, 0.125);
			}
#		endif
			float rippleLens;
			raindropInfo = WetnessEffects::GetRainDrops(rippleWPosition + FrameBuffer::CameraPosAdjust.xyz, SharedData::wetnessEffectsSettings.Time, normal, rippleLens, rippleStrengthModifier);
		}
		normal = ReorientNormal(normalize(raindropInfo.xyz), normal);
#	endif

		const float waveAmplitude = SharedData::waterCustomizationSettings.WaveAmplitude;
		surface.normal = normalize(lerp(float3(0, 0, 1), normal, waveAmplitude));
		variance *= waveAmplitude * waveAmplitude;
		surface.roughness = min(sqrt(sqrt(variance + kMinAlpha * kMinAlpha)), 1.0);
		return surface;
	}

	/**
	 * GGX reflection of a light with water's Fresnel, per unit of light: D * Vis * F * NdotL.
	 * @param disk Sin and cos of the light's angular radius (LightDisk::DirectionalSource), which widens the lobe
	 */
	float Specular(float3 normal, float3 V, float3 L, float roughness, float2 disk)
	{
		const float3 H = normalize(L + V);
		const float NdotL = saturate(dot(normal, L));
		const float NdotV = saturate(dot(normal, V)) + 1e-5;
		const float NdotH = saturate(dot(normal, H));
		const float VdotH = saturate(dot(V, H));
		const float D = BRDF::D_GGX(roughness, NdotH) * LightDisk::GGXNormalization(roughness, disk);
		return D * BRDF::Vis_SmithJointApprox(roughness, NdotV, NdotL) * BRDF::F_Schlick(WATER_F0.xxx, VdotH).x * NdotL;
	}

	/**
	 * Water between the surface and the scene behind it at one screen point. The scene point is taken along the view
	 * through this pixel's surface point, which the waves may have moved off the water's rest plane.
	 * @param pixel Depth buffer texel of the scene point
	 * @param uv Screen position of the scene point, 0 to 1
	 * @param surfacePosition This pixel's point on the water surface, camera-relative
	 * @param sceneDepth View depth of the scene point
	 * @return x = path through the water along the view, y = depth of the scene point below the surface, game units;
	 *         negative when the scene point is in front of the water
	 */
	float2 MeasureColumn(float2 pixel, float2 uv, float3 surfacePosition, out float sceneDepth)
	{
		sceneDepth = GetScreenDepthWater(pixel);
		const float distance = length(float3((uv * 2 - 1) * sceneDepth / ProjData.xy, sceneDepth));
		const float surfaceDistance = length(surfacePosition);
		const float path = distance - surfaceDistance;
		const float depthBelow = abs(surfacePosition.z - surfacePosition.z * (distance / surfaceDistance));
		float2 column = float2(path, path >= 0.0 ? depthBelow : -depthBelow);
#	if defined(EXTENDED_HORIZON)
		if (ExtendedHorizon::Enabled() && ExtendedHorizon::IsEmptyDepth(DepthTex.Load(float3(pixel, 0)).x))
			column = kOpaquePath;
#	endif
		return column;
	}

	/** How far up its wave this point of the surface sits: 0 at the mean water level and below, 1 at a typical crest. */
	float CrestElevation(SurfaceData surface)
	{
		return saturate(surface.height / max(0.5 * surface.waveHeight, kMinWaveHeight));
	}

	/**
	 * Share of the water covered by the foam of the shore waves breaking, before the lace breaks it up.
	 *
	 * A wave breaks once it has grown taller than 0.78 of the depth (ShoreWaves::Broken), each to its own height as the
	 * displacement draws it. From there its steep face whitens, a white roller rides its crest, and the foam it leaves
	 * behind drains away over a few seconds. Where the crests crowd closer than a pixel, the foam is the waves' average.
	 * @param phaseWidth Change of the shore waves' phase across the pixel
	 * @param positionMetres Absolute rest position, metres
	 */
	float BreakingFoam(ShoreWaves::Wave shore, ShoreWaves::Body body, float phaseWidth, float2 positionMetres)
	{
		// A wave of the sea's significant height, grown to this depth
		const float grown = body.breakingHeight * ShoreWaves::Shoaling(shore.depth, body.period);
		float foam = 0.0;
		// Where the tallest wave of a set has not broken, none has
		[branch] if (ShoreWaves::Broken(grown * ShoreWaves::kSetMax, shore.depth) > 0.0)
		{
			const float wave = floor(shore.phase);
			const float age = shore.phase - wave;
			const float life = kSurfFoamLife / body.period;
			// What the wave before the latest left, the latest, and the face of the next
			const float3 strength = float3(exp(-(age + 1.0 - kRollerShare) / life), exp(-max(age - kRollerShare, 0.0) / life), smoothstep(1.0 - kFaceShare, 1.0, age));
			float clear = 1.0;
			[loop] for (uint i = 0; i < 3; i++)
			{
				const float share = i == 0 ? strength.x : (i == 1 ? strength.y : strength.z);
				[branch] if (share > 0.0)
					clear *= 1.0 - share * ShoreWaves::Broken(grown * ShoreWaves::SetHeight(positionMetres, max(wave + float(i) - 1.0, 0.0)), shore.depth);
			}

			// The same over a whole period, for a wave of middling height
			const float tail = exp(-(1.0 - kRollerShare) / life);
			const float meanLatest = kRollerShare + life * (1.0 - tail);
			const float meanLeft = life * tail * (1.0 - exp(-1.0 / life));
			const float meanBroken = ShoreWaves::Broken(grown * 0.5 * (ShoreWaves::kSetMin + ShoreWaves::kSetMax), shore.depth);
			const float mean = meanBroken * (1.0 - (1.0 - meanLatest) * (1.0 - meanLeft) * (1.0 - 0.5 * kFaceShare));
			foam = lerp(1.0 - clear, mean, smoothstep(0.15, 0.5, phaseWidth));
		}
		return foam;
	}

	/**
	 * Where the shore field does not reach, the surf's foam from the depth under the pixel alone. In shallow water a wave
	 * travels at sqrt(g h), so on an even slope the time it takes to reach the shore grows with the root of the depth:
	 * the bores roll in along the depth contours, slowing and crowding together. The shader cannot see the slope, so the
	 * breaking zone always holds kSurfBands of them and the slope sets only their spacing. Each breaks once it is taller
	 * than 0.78 of the depth; from there a white roller rides its front, and the foam it leaves behind drains away.
	 * @param ashore The body's waves that have come ashore here
	 * @param depth Depth of the bottom below the surface, metres
	 * @param depthWidth Change of the depth across the pixel, metres
	 * @param positionMetres Absolute rest position, metres
	 */
	float DepthSurf(ShoreWaves::Body body, float ashore, float depth, float depthWidth, float2 positionMetres)
	{
		const float breakingDepth = ShoreWaves::kSetMax * body.breakingHeight / ShoreWaves::kBreakingRatio;  // where the tallest waves break
		float foam = 0.0;
		[branch] if (depth < breakingDepth)
		{
			const float phase = ashore + kSurfBands * sqrt(depth / breakingDepth);
			const float phaseWidth = kSurfBands * depthWidth / (2.0 * sqrt(max(depth, 1e-4) * breakingDepth));
			const float spread = smoothstep(0.15, 0.5, phaseWidth);

			// The last bore to pass, a share of a period ago, and the one before it
			const float wave = floor(phase);
			const float age = phase - wave;
			const float height = ShoreWaves::SetHeight(positionMetres, wave) * body.breakingHeight;
			const float previousHeight = ShoreWaves::SetHeight(positionMetres, max(wave - 1.0, 0.0)) * body.breakingHeight;
			const float life = kSurfFoamLife / body.period;
			const float front = saturate(age / max(phaseWidth, kFrontSoftness));
			const float latest = ShoreWaves::Broken(height, depth) * front * exp(-max(age - kRollerShare, 0.0) / life);
			const float left = ShoreWaves::Broken(previousHeight, depth) * exp(-(age + 1.0 - kRollerShare) / life);
			const float bores = 1.0 - (1.0 - latest) * (1.0 - left);

			// The same over a whole period, for a wave of middling height
			const float tail = exp(-(1.0 - kRollerShare) / life);
			const float meanLatest = kRollerShare + life * (1.0 - tail);
			const float meanLeft = life * tail * (1.0 - exp(-1.0 / life));
			const float mean = ShoreWaves::Broken(0.5 * (ShoreWaves::kSetMin + ShoreWaves::kSetMax) * body.breakingHeight, depth) * (1.0 - (1.0 - meanLatest) * (1.0 - meanLeft));
			foam = lerp(bores, mean, spread);
		}
		return foam;
	}

	/**
	 * Share of the water covered by surf, before the lace breaks it up: the shore waves breaking where their field covers
	 * the water, else bores timed by the depth under the pixel alone. Over both, each wave that runs ashore spreads a
	 * sheet of swash over the shallowest water, which drains as the next comes in. Shore Foam scales the height the
	 * foam takes the waves to have, so a higher setting whitens them in deeper water. Rivers have no surf: the surf
	 * gives way as the current rises to kSurfMaxCurrent, and BankFoam takes its place.
	 * @param depth Depth of the bottom below the surface under this pixel, metres
	 * @param depthWidth Change of the depth across the pixel, metres
	 * @param bottomKnown The depth under this pixel is measured
	 * @param phaseWidth Change of the shore waves' phase across the pixel
	 * @param restPosition Absolute rest position of the water, game units
	 */
	float ShoreFoam(SurfaceData surface, float depth, float depthWidth, bool bottomKnown, float phaseWidth, float2 restPosition)
	{
		ShoreWaves::Body body = ShoreWaves::MakeBody(PhysicalWater::Shore);
		body.breakingHeight *= PhysicalWater::ShoreFoam;
		const float still = 1.0 - saturate(surface.current / kSurfMaxCurrent);
		float foam = 0.0;
		[branch] if (body.breakingHeight >= kMinWaveHeight && still > 0.0)
		{
			const float2 position = restPosition / PhysicalWater::kUnitsPerMetre;
			const float ashore = body.phase + ShoreWaves::kBend * PhysicalWater::ValueNoise(position / ShoreWaves::kBendSize, ShoreWaves::kSeed);
			depth = max(depth, 0.0);

			const float weight = surface.shore.weight;
			float fieldFoam = 0.0;
			[branch] if (weight > 0.0)
				fieldFoam = BreakingFoam(surface.shore, body, phaseWidth, position);
			float depthFoam = 0.0;
			[branch] if (weight < 1.0 && bottomKnown)
				depthFoam = DepthSurf(body, ashore, depth, depthWidth, position);
			foam = lerp(depthFoam, fieldFoam, weight);

			[branch] if (bottomKnown)
			{
				const float breakingDepth = ShoreWaves::kSetMax * body.breakingHeight / ShoreWaves::kBreakingRatio;
				const float sinceAshore = frac(ashore);
				const float swashDepth = kSwashDepth * breakingDepth * (1.0 - sinceAshore);
				const float swash = saturate(1.0 - depth / max(swashDepth, 1e-3)) * exp(-sinceAshore * body.period / kSwashLife);
				foam = 1.0 - (1.0 - foam) * (1.0 - swash);
			}
		}
		return foam * still;
	}

	/**
	 * Lace pattern of a jittered grid of cells, from the distances to the two nearest of its feature points (Worley
	 * 1996): 1 on a cell border and 0 at a feature point. Closeness to the border alone gives straight-sided holes,
	 * and distance from the feature point alone round ones; foam drains into holes in between. With churn, each
	 * feature point circles by that many cells on its own whole number of cycles per FlowClock loop, so the lace
	 * changes as its foam drains and does not jump as the clock starts over.
	 * @param position Position in cells
	 * @param churn Cells the feature points wander by, at most 0.5
	 */
	float CellPattern(float2 position, uint seed, float churn)
	{
		const float2 lattice = floor(position);
		const float2 f = position - lattice;
		const int2 cell = (int2)lattice;
		const float loop = PhysicalWater::FlowClock / kLoopPeriod;
		float nearest = 1e6;  // squared distances to the nearest two feature points
		float second = 1e6;
		[unroll] for (int y = -1; y <= 1; y++)
		{
			[unroll] for (int x = -1; x <= 1; x++)
			{
				const int2 offset = int2(x, y);
				const float3 random = PhysicalWater::LatticeRandom(cell + offset, seed);
				float2 wander;
				sincos(6.2831853 * frac((kLaceChurnMinCycles + floor(random.z * kLaceChurnCycleRange)) * loop + random.z), wander.y, wander.x);
				const float2 featurePoint = 0.5 + (random.xy - 0.5) * (1.0 - 2.0 * churn) + churn * wander;
				const float2 toPoint = offset + featurePoint - f;
				const float distance = dot(toPoint, toPoint);
				second = distance < nearest ? nearest : min(second, distance);
				nearest = min(nearest, distance);
			}
		}
		const float border = 1.0 - saturate((sqrt(second) - sqrt(nearest)) / kLaceBorder);
		const float round = saturate(sqrt(nearest) / kLaceHoleRadius);
		return lerp(border, round, kLaceRoundness);
	}

	/**
	 * Foam over a share of the water, broken into lace. Foam drains through holes as it thins, so thin foam keeps only
	 * strands along the borders of cells and thick foam leaves only small holes: the foam shows where the lace pattern
	 * exceeds one minus the coverage. The pattern is two sizes of cells, bent by a slow push of the position so their
	 * borders curve, with finer noise that frays the edges. It is fixed to the rest position, so it rides the waves and
	 * never repeats. Thin foam is a film of bubbles the water shows through, so it is translucent, and the same noise
	 * thins the foam in patches and scatters bubbles between the strands. Each size fades into even coverage as it
	 * shrinks to a few pixels, so distant foam keeps its amount without shimmering.
	 * @param restPosition Absolute rest position of the water, game units
	 * @param footprint Size of the pixel on the water, metres
	 * @param coverage Share of the water covered by foam
	 * @param churn Cells the pattern's feature points wander by over time (CellPattern); 0 holds it still
	 * @return Opacity of the foam over the pixel
	 */
	float FoamLace(float2 restPosition, float footprint, float coverage, uint seed, float churn)
	{
		const float density = lerp(kThinFoamDensity, 1.0, saturate(coverage / kSolidFoamCoverage));
		const float film = kFoamFilm * coverage;
		float foam = 1.0 - (1.0 - coverage * density) * (1.0 - film);
		const float detail = saturate((kLaceCell / footprint - kLaceMinPixels) / kLaceFadePixels);
		[branch] if (coverage > kMinLaceCoverage && detail > 0.0)
		{
			const float2 position = restPosition / PhysicalWater::kUnitsPerMetre;
			const float2 warpPosition = position / kLaceWarpSize;
			const float2 warped = position + kLaceWarp * (float2(PhysicalWater::ValueNoise(warpPosition, seed + 2), PhysicalWater::ValueNoise(warpPosition, seed + 3)) - 0.5);
			const float fineDetail = saturate((kLaceFineCell / footprint - kLaceMinPixels) / kLaceFadePixels);
			// The coarse cells, then the finer ones where they show; a loop, so the cells compile once
			float pattern = 0.0;
			[loop] for (uint size = 0; size < 2; size++)
			{
				const float share = size == 0 ? 1.0 : kLaceFineWeight * fineDetail;
				[branch] if (share > 0.0)
					pattern = lerp(pattern, CellPattern(warped / (size == 0 ? kLaceCell : kLaceFineCell), seed + size, churn), share);
			}

			// Two octaves of finer noise fray the edges and thin the foam in patches
			const float frayDetail = saturate((kLaceFrayCell / footprint - kLaceMinPixels) / kLaceFadePixels);
			float fray = 0.5;
			[branch] if (frayDetail > 0.0)
			{
				const float2 frayPosition = position / kLaceFrayCell;
				fray = lerp(0.5, 0.65 * PhysicalWater::ValueNoise(frayPosition, seed + 4) + 0.35 * PhysicalWater::ValueNoise(frayPosition * 2.2, seed + 5), frayDetail);
			}
			pattern += kLaceFray * (fray - 0.5);

			// The threshold runs from just above the pattern's top at no coverage to just below its bottom at full coverage
			const float edge = max(kLaceSoftness, footprint / (kLaceBorder * kLaceCell));
			const float range = 1.0 + kLaceFray * frayDetail;
			const float top = 0.5 + 0.5 * range;
			const float threshold = top + edge - coverage * (range + 2.0 * edge);
			const float lace = smoothstep(threshold - edge, threshold + edge, pattern);
			const float grain = 1.0 - kFoamGrain * saturate(2.0 * fray - 1.0);
			foam = lerp(foam, 1.0 - (1.0 - lace * density * grain) * (1.0 - film), detail);
		}
		return foam;
	}

	/**
	 * Value noise drawn out into streaks along one of kStreakDirections fixed directions, with a mean of 0.5. Each
	 * direction's pattern covers the whole world unbent, so a current that turns blends neighbouring directions instead
	 * of twisting the pattern about.
	 * @param position Position, metres
	 * @param direction Index of the direction, counterclockwise from +x
	 * @param fineDetail How far the finer streaks show, 0 to 1
	 */
	float DirectedStreaks(float2 position, uint direction, float fineDetail)
	{
		float2 along;
		sincos(direction * (6.2831853 / kStreakDirections), along.y, along.x);
		const float2 cells = float2(dot(position, along), dot(position, float2(-along.y, along.x))) / float2(kStreakLength, kStreakWidth);
		float streaks = PhysicalWater::ValueNoise(cells, kBankSeed);
		[branch] if (fineDetail > 0.0)
			streaks = lerp(streaks, PhysicalWater::ValueNoise(cells / kStreakFineScale, kBankSeed + 1), kStreakFineWeight * fineDetail);
		return streaks;
	}

	/**
	 * Streaks along a current, from the two fixed directions either side of it. Two independent patterns blended by w and
	 * 1 - w spread less about their mean than either, so the blend is scaled back up to keep the streaks' contrast.
	 * @param position Position, metres
	 * @param current Direction of the current; any length
	 * @param fineDetail How far the finer streaks show, 0 to 1
	 */
	float Streaks(float2 position, float2 current, float fineDetail)
	{
		const float turn = atan2(current.y, current.x) * (kStreakDirections / 6.2831853);
		const float direction = turn < 0.0 ? turn + kStreakDirections : turn;
		const float lower = floor(direction);
		const float blend = direction - lower;
		const uint first = (uint)lower % kStreakDirections;
		const float a = DirectedStreaks(position, first, fineDetail) - 0.5;
		const float b = DirectedStreaks(position, (first + 1) % kStreakDirections, fineDetail) - 0.5;
		return 0.5 + lerp(a, b, blend) * rsqrt((1.0 - blend) * (1.0 - blend) + blend * blend);
	}

	/**
	 * Foam a river carries, gathered along its banks. Rapids and falls upstream stir foam into the current, and it drifts
	 * into the slower water by the banks, where it collects in streaks drawn out along the flow. The faster the river,
	 * the more foam it carries; away from the bank the foam thins with the depth, over a reach Shore Foam scales. The
	 * streaks drift with the water by the bank as two copies kBankDriftCycle seconds apart, each fading in, carried,
	 * and fading out before a new copy takes its place (Vlachos 2010), so a current that varies over the river never
	 * stretches them for long. The copies are blended before the foam's edge is drawn, so the streaks never show double.
	 * @param depth Depth of the bottom below the surface under this pixel, metres
	 * @param footprint Size of the pixel on the water, metres
	 * @param restPosition Absolute rest position of the water, game units
	 * @return Opacity of the foam over the pixel
	 */
	float BankFoam(SurfaceData surface, float depth, float footprint, float2 restPosition)
	{
		const float reach = kBankFoamDepth * PhysicalWater::ShoreFoam;
		float foam = 0.0;
		[branch] if (reach > 0.0 && surface.current > 0.0)
		{
			const float coverage = kBankFoamCoverage * saturate(surface.current / kBankFoamCurrent) * exp(-max(depth, 0.0) / reach);
			const float density = lerp(kThinFoamDensity, 1.0, saturate(coverage / kSolidFoamCoverage));
			const float film = kFoamFilm * coverage;
			foam = 1.0 - (1.0 - coverage * density) * (1.0 - film);
			const float detail = saturate((kStreakWidth / footprint - kLaceMinPixels) / kLaceFadePixels);
			[branch] if (coverage > 1e-3 && detail > 0.0)
			{
				const float fineDetail = saturate((kStreakFineScale * kStreakWidth / footprint - kLaceMinPixels) / kLaceFadePixels);
				const float2 position = restPosition / PhysicalWater::kUnitsPerMetre;
				const float2 drift = surface.flow * (kBankDrift / PhysicalWater::kUnitsPerMetre);
				const float cycle = PhysicalWater::FlowClock / kBankDriftCycle;
				const float copies = kLoopPeriod / kBankDriftCycle;
				float field = 0.0;
				float weights = 0.0;
				[unroll] for (uint i = 0; i < 2; i++)
				{
					const float shifted = cycle + 0.5 * i;
					const float age = frac(shifted);
					const float weight = 1.0 - abs(2.0 * age - 1.0);
					const int copy = (int)fmod(floor(shifted), copies);
					const float2 moved = (PhysicalWater::LatticeRandom(int2(copy, i), kBankSeed + 2).xy - 0.5) * kBankCopySpread;
					field += weight * (Streaks(position - drift * (age * kBankDriftCycle) + moved, drift, fineDetail) - 0.5);
					weights += weight * weight;
				}
				field = 0.5 + field * rsqrt(max(weights, 1e-4));

				// As FoamLace: the foam shows where the streaks rise above one minus the coverage
				const float edge = max(kLaceSoftness, footprint / kStreakWidth);
				const float threshold = 1.0 + edge - coverage * (1.0 + 2.0 * edge);
				const float streaks = smoothstep(threshold - edge, threshold + edge, field);
				foam = lerp(foam, 1.0 - (1.0 - streaks * density) * (1.0 - film), detail);
			}
		}
		return foam;
	}

	/** What lies behind the water at this pixel. */
	struct Column
	{
		float3 scene;               // the scene behind, before the water attenuates it
		float sceneDepth;           // view depth of the scene sample, for its fog
		float pathLength;           // water between the surface and the scene along the view, game units
		float verticalDepth;        // depth of the bottom below the surface, game units
		float3 refractedDirection;  // from the surface toward the scene sample
		bool hasScene;
	};

	/**
	 * The water under this pixel and the scene seen through it.
	 *
	 * The view bends where it crosses the surface, by Snell's law, and the scene is read where the bent view reaches
	 * it. From above, the bent view is followed down to the bed, taken level at the depth found so far; the depth where
	 * it lands sets the next pass. From below, it is followed out of the water by the distance to the scene behind the
	 * surface, and outside Snell's window, where none of the view leaves the water, the scene is read straight through.
	 * Without the scene's depth there is nothing to follow the bent view to, and the lookup is offset along the normal
	 * by the water type's refraction magnitude, as vanilla offsets it.
	 * @param column Path and depth under the pixel before refraction (MeasureColumn, or the fallbacks without scene depth)
	 * @param sceneDepth Scene depth under the pixel before refraction, 0 without scene depth
	 * @param refractionsDepthFactor The water type's damping of its refraction offset in shallow water
	 */
	Column GetColumn(PS_INPUT input, float3 normal, float3 viewDirection, float2 column, float sceneDepth, float refractionsDepthFactor)
	{
		Column result;
		result.scene = 0.0;
		result.sceneDepth = sceneDepth;
		result.pathLength = column.x;
		result.verticalDepth = column.y;
		result.refractedDirection = viewDirection;
		result.hasScene = false;

#	if !defined(LOD)
		[branch] if (HasFlag(Permutation::WaterFlags::Refractions))
		{
			result.hasScene = true;

			const float3 surface = input.WPosition.xyz;
			const float2 pixelUv = FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
			uint2 refractionDimensions;
			RefractionTex.GetDimensions(refractionDimensions.x, refractionDimensions.y);
			const float2 refractionRenderSize = float2(refractionDimensions) * FrameBuffer::DynamicResolutionParams1.xy;
			const float2 depthRenderSize = FrameBuffer::DynamicResolutionParams1.xy / VPOSOffset.xy;
			const float2 minUv = max(0.5 / refractionRenderSize, 0.5 / depthRenderSize);
			const float2 maxUv = min((floor(refractionRenderSize) - 0.5) / refractionRenderSize, (floor(depthRenderSize) - 0.5) / depthRenderSize);
			float2 refractionUv = pixelUv;

			[branch] if (WaterHasSceneDepth())
			{
#		if defined(UNDERWATER)
				const float3 refracted = refract(viewDirection, -normal, WaterRefractiveIndex);
				float distance = column.x;
				const bool follow = any(refracted != 0.0);
#		else
				const float3 refracted = refract(viewDirection, normal, 1.0 / WaterRefractiveIndex);
				float distance = column.y / max(-refracted.z, kMinRefractedDescent);
				const bool follow = any(refracted != 0.0) && column.x < kOpaquePath;
#		endif
				// Points are mapped to the screen from where this pixel's own point maps, so the lookup is the pixel itself
				// where the view does not bend
				const float2 surfaceUv = FrameBuffer::ViewToUV(FrameBuffer::WorldToView(surface));
				[branch] if (follow)
				{
					[loop] for (uint i = 0; i < kRefractionPasses; i++)
					{
						const float3 target = FrameBuffer::WorldToView(surface + refracted * distance);
						[branch] if (target.z < kMinTargetDepth) break;
						const float2 uv = clamp(pixelUv + FrameBuffer::ViewToUV(target) - surfaceUv, minUv, maxUv);
						const float2 pixel = FrameBuffer::DynamicResolutionParams1.xy * (uv / VPOSOffset.xy);
						float depth;
						const float2 measured = MeasureColumn(pixel, VPOSOffset.zw + uv, surface, depth);
						// Something in front of the water there: keep the last lookup
						[branch] if (measured.x < 0.0) break;
						[branch] if (measured.x >= kOpaquePath)
						{
							refractionUv = uv;
							result.sceneDepth = depth;
							result.pathLength = kOpaquePath;
							result.verticalDepth = kOpaquePath;
							result.refractedDirection = refracted;
							break;
						}
						const float4 scene = mul(FrameBuffer::CameraViewProjInverse, float4((uv * 2 - 1) * float2(1, -1), DepthTex.Load(float3(pixel, 0)).x, 1));
						const float3 toScene = scene.xyz / scene.w - surface;
						// The scene there lies on this side of the surface, as the shore past the water's edge does: keep the
						// last lookup
#		if defined(UNDERWATER)
						[branch] if (toScene.z < 0.0) break;
#		else
						[branch] if (toScene.z > 0.0) break;
#		endif

						refractionUv = uv;
						result.sceneDepth = depth;
						result.pathLength = length(toScene);
						result.verticalDepth = abs(toScene.z);
						result.refractedDirection = toScene / max(result.pathLength, 1e-4);
#		if defined(UNDERWATER)
						distance = result.pathLength;
#		else
						distance = result.verticalDepth / max(-refracted.z, kMinRefractedDescent);
#		endif
					}
				}
			}
			else
			{
				// Mirrors GetWaterDiffuseColor, without the user's scale: the lookup is offset along the surface normal by
				// the water type's refraction magnitude, from this pixel, which the waves may have moved from the rest
				// point the projection maps
				const float4 projectedRest = mul(transpose(TextureProj), float4(input.MPosition.xyz, 1));
				const float4 projectedOffset = mul(transpose(TextureProj), float4((VarAmounts.w * refractionsDepthFactor * normal.xy) + input.MPosition.xy, input.MPosition.z, 1));
				refractionUv = pixelUv + float2(projectedOffset.x, projectedOffset.w - projectedOffset.y) / projectedOffset.ww - float2(projectedRest.x, projectedRest.w - projectedRest.y) / projectedRest.ww;
			}

			const float2 sampleUv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(clamp(refractionUv, minUv, maxUv));
			result.scene = PreExposure::Decode(RefractionTex.SampleLevel(RefractionSampler, sampleUv, 0).xyz);
#		if defined(UNDERWATER)
			// Waves scatter the sun disc into single glaring pixels, which flicker and flood bloom. Mirrors
			// GetWaterDiffuseColor.
			result.scene *= min(1.0, MaxUnderwaterExposedRadiance * PreExposure::InverseScale / max(max(result.scene.x, max(result.scene.y, result.scene.z)), 1e-6));
#		endif
		}
#	endif
		return result;
	}

	/** Direction of the sun, held at least kMinSunHeight above the horizon. */
	float3 SunAbove()
	{
		return normalize(float3(SunDir.xy, max(SunDir.z, kMinSunHeight)));
	}

	/** Direction sunlight travels in once it has crossed a level surface into the water. */
	float3 SunInWater()
	{
		return refract(-SunAbove(), float3(0.0, 0.0, 1.0), 1.0 / WaterRefractiveIndex);
	}

	/**
	 * How far from a point in the water its shadow is looked up, per unit of its depth.
	 *
	 * Sunlight crosses the surface further toward the sun than the straight ray from the sun through the point, then
	 * refracts down more steeply. Whatever stands over the water shades the point along the straight ray through that
	 * crossing, so the shadow maps, which hold straight rays, are read where that ray reaches the point's depth.
	 * @param sunInWater SunInWater()
	 */
	float2 SunShadowShift(float3 sunInWater)
	{
		const float3 sun = SunAbove();
		return sunInWater.xy / sunInWater.z - sun.xy / sun.z;
	}

	/**
	 * Unshadowed share of the sunlight at a point in the water.
	 * @param position Camera-relative position in the water, game units
	 * @param depth Depth of the position below the surface, game units
	 * @param shift SunShadowShift()
	 */
	float SunVisibility(float3 position, float depth, float2 shift)
	{
		const float3 lookup = float3(position.xy + shift * depth, position.z);
		float detailedShadow;
		return ShadowSampling::GetLightingShadow(lookup, detailedShadow) * ShadowSampling::GetWorldShadow(lookup, FrameBuffer::CameraPosAdjust.xyz);
	}

	/**
	 * Unshadowed share, per channel, of the sunlight the water along the view scatters toward the camera, so the
	 * shadows of what stands over the water fall through it as shafts.
	 *
	 * Each stretch of the view scatters in proportion to its extinction and to the light left to it, so the samples are
	 * spaced evenly in the clearest channel's transmittance, and each channel weighs a sample by its own share of the
	 * scattering there.
	 * @param surface Camera-relative position on the surface, game units
	 * @param direction Direction of the view in the water
	 * @param extinction Extinction along the view, per game unit: of the view, and of the daylight as the view descends
	 * @param pathLength Length of the view in the water, game units
	 * @param noise Offset of the samples, in [0, 1)
	 * @param sunInWater SunInWater()
	 */
	float3 ColumnSunVisibility(float3 surface, float3 direction, float3 extinction, float pathLength, float noise, float3 sunInWater)
	{
		const float sampleExtinction = max(min(extinction.x, min(extinction.y, extinction.z)), 1e-7);
		const float reach = 1.0 - max(exp(-sampleExtinction * pathLength), kShaftCutoff);
		const float descent = max(-direction.z, 0.0);
		const float2 shift = SunShadowShift(sunInWater);
		float3 visible = 0.0;
		float3 total = 0.0;
		[loop] for (uint i = 0; i < kShaftSamples; i++)
		{
			const float distance = -log(1.0 - reach * (float(i) + noise) / kShaftSamples) / sampleExtinction;
			const float3 weight = extinction * exp((sampleExtinction - extinction) * distance);
			visible += weight * SunVisibility(surface + direction * distance, distance * descent, shift);
			total += weight;
		}
		return visible / max(total, 1e-20);
	}

	/** Where sunlight crossing the surface at a slope reaches a depth, from where it crossed, game units. */
	float2 CausticLanding(float2 slope, float depth, float3 sun)
	{
		const float3 refracted = refract(-sun, normalize(float3(-slope, 1.0)), 1.0 / WaterRefractiveIndex);
		return refracted.xy * (depth / max(-refracted.z, kMinSunHeight));
	}

	/**
	 * Mean slope of the waves over a square of the surface, as the caustics read it: the simulated waves smoothed by their
	 * mips, less what the shallows take of them, and the shore waves.
	 * @param position Absolute rest position, game units
	 * @param width Side of the square, game units
	 * @param flowVelocity Current the waves drift with, game units per second
	 * @param slopeScale Scale on the simulated waves' slopes, as on the surface's normal
	 * @param shoreScale Scale on the shore waves' slopes; 0 where there are none
	 * @param levelMetres The water's level, metres
	 */
	float2 CausticSlope(float2 position, float width, float2 flowVelocity, float slopeScale, float shoreScale, float levelMetres, ShoreWaves::Body body)
	{
		float3 keep = 1.0;
		float2 shoreSlope = 0.0;
		[branch] if (shoreScale > 0.0)
		{
			const ShoreWaves::Wave shore = ShoreWaves::Evaluate(ShoreFieldTexture, Normals01Sampler, position, levelMetres, body);
			keep = lerp(1.0, ShoreWaves::CascadeKeep(shore, body), shore.weight);
			shoreSlope = shore.slope * shoreScale;
		}
		return PhysicalWater::GetSmoothedSlope(position, width, flowVelocity, PhysicalWater::FlowClock, Normals01Sampler, keep) * slopeScale + shoreSlope;
	}

	/**
	 * Sunlight on the bed under the waves, relative to the light under a level surface.
	 *
	 * Each patch of the surface refracts the sunlight it catches its own way, and the light lands spread over the patch's
	 * image on the bed, so the bed is lit in inverse proportion to the image's area: the determinant of the map from the
	 * surface to the bed.
	 * @param bed Camera-relative position of the bed, game units
	 * @param depth Depth of the bed below the surface, game units
	 * @param footprint Width of the pixel on the bed, game units
	 * @param flowVelocity Current the waves drift with, game units per second
	 * @param slopeScale Scale on the simulated waves' slopes, as on the surface's normal
	 * @param shoreScale Scale on the shore waves' slopes; 0 where there are none
	 * @param levelMetres The water's level, metres
	 * @param sunInWater SunInWater()
	 */
	float Caustics(float3 bed, float depth, float footprint, float2 flowVelocity, float slopeScale, float shoreScale, float levelMetres, float3 sunInWater)
	{
		const float3 sun = SunAbove();
		const ShoreWaves::Body body = ShoreWaves::MakeBody(PhysicalWater::Shore);
		// Where the light reaching the bed crossed the surface
		const float2 entry = bed.xy + FrameBuffer::CameraPosAdjust.xy + sunInWater.xy * (depth / sunInWater.z);
		const float width = max(footprint, depth * kCausticSmoothing);
		// Where the light from the entry point and from a width along either axis lands; a loop, so the waves compile once
		float2 landing = 0.0;
		float2 alongX = 0.0;
		float2 alongY = 0.0;
		[loop] for (uint i = 0; i < 3; i++)
		{
			const float2 side = float2(i == 1, i == 2);
			const float2 slope = CausticSlope(entry + side * width, width, flowVelocity, slopeScale, shoreScale, levelMetres, body);
			const float2 lands = CausticLanding(slope, depth, sun);
			[flatten] if (i == 0)
				landing = lands;
			else if (i == 1)
				alongX = side + (lands - landing) / width;
			else alongY = side + (lands - landing) / width;
		}
		return 1.0 / max(abs(alongX.x * alongY.y - alongX.y * alongY.x), kMinCausticSpread);
	}
}
#endif

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

#if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
	const float3 positionWS = input.WPosition.xyz;
	const float3 viewDirection = normalize(positionWS);  // from the camera to the water
	const float3 V = -viewDirection;
	const float2 screenPosition = FrameBuffer::DynamicResolutionParams1.xy * (FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy);
	const float3 viewPosition = mul(FrameBuffer::CameraView, float4(positionWS, 1)).xyz;
	const float2 screenUV = FrameBuffer::ViewToUV(viewPosition);
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);

	const float distanceFactor = saturate(lerp(FrameBuffer::FrameParams.w, 1, (length(positionWS) - 8192) / (WaterParams.x - 8192)));
	const float distanceBlendFactor = useUnifiedSurface ? 1.0 : distanceFactor;

	// Water under the pixel before refraction: measured from the scene depth, read from the vertex alpha where the mesh
	// stores it, or else the water type's alpha
	const float visibility = max(FogParam.z, 1.0);
	float2 column = saturate(lerp(VarAmounts.z, 1, 1 - distanceFactor)) * visibility;
	float sceneDepth = 0.0;
	[branch] if (WaterHasSceneDepth())
	{
		column = max(WaterSurface::MeasureColumn(screenPosition, FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw, positionWS, sceneDepth), 0.0);
	}
#	if defined(SPECULAR) || defined(UNDERWATER)
	else if (WaterSurface::HasFlag(Permutation::WaterFlags::Depth) && WaterSurface::HasFlag(Permutation::WaterFlags::Vc))
	{
		column = saturate(input.TexCoord3.z) * visibility;
	}
#	endif

	// The water type damps waves and refraction in shallow water
#	if defined(UNDERWATER) || defined(LOD) || (defined(SPECULAR) && NUM_SPECULAR_LIGHTS != 0)
	const float normalsDepthFactor = 1.0;
	const float refractionsDepthFactor = 1.0;
#	else
	const float4 depthControl = DepthControl * (saturate(float4(column.xx, column.yy) / visibility) - 1) + 1;
	const float normalsDepthFactor = depthControl.z;
	const float refractionsDepthFactor = depthControl.y;
#	endif

#	if defined(SKYLIGHTING)
	sh2 skylightingSH = Skylighting::Sample(positionWS, float3(0, 0, 1));
	const float skylighting = SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1));
	const float skylightingDiffuse = Skylighting::EvaluateDiffuse(skylightingSH, float3(0, 0, 1), Skylighting::GetFadeOutFactor(positionWS));
	const float wetnessOcclusion = inWorld ? pow(saturate(skylighting), 2) : 0;
#	else
	const float skylightingDiffuse = 1.0;
	const float wetnessOcclusion = inWorld;
#	endif

	const WaterSurface::SurfaceData surface = WaterSurface::GetSurfaceData(input, normalsDepthFactor, wetnessOcclusion);
	float3 normal = surface.normal;
	const float roughness = surface.roughness;

#	if defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	// The light-pass techniques share this shader; the descriptor keeps the technique, which is the light count
	float3 finalColor = 0.0;
#		if !defined(LIGHT_LIMIT_FIX)
	const uint lightCount = clamp((Permutation::PixelShaderDescriptor >> 11) & 0xF, 1, 7);
	[loop] for (uint lightIndex = 0; lightIndex < lightCount; ++lightIndex)
	{
		const float3 lightVector = LightPos[lightIndex].xyz - (PosAdjust.xyz + positionWS);
		const float lightFade = saturate(length(lightVector) / LightPos[lightIndex].w);
		float lightColorMul = 1 - lightFade * lightFade;
#			if defined(ENABLE_LL)
		lightColorMul = pow(lightColorMul, TransferFunctions::GAME_GAMMA);
#			endif
		finalColor += WaterSurface::Specular(normal, V, normalize(lightVector), roughness, float2(0, 1)) * Color::PointLight(LightColor[lightIndex].xyz) * lightColorMul;
	}
	finalColor *= GetWaterDirectSpecularScale();
#		endif
	psout.Lighting = float4(PreExposure::EncodeScene(finalColor * SharedData::waterCustomizationSettings.Brightness), 1);
#	else

	// Ice, as vanilla places it: not on vertex-coloured water
#		if defined(SNOW_COVER)
	IceCover::Surface ice = (IceCover::Surface)0;
#			if defined(UNDERWATER)
	const bool iceSurface = true;
	{
		ice = IceCover::GetSurface(positionWS, float3(0.0, 0.0, -1.0), GetIceFlow(input), Normals01Sampler);
#			else
	const bool iceSurface = !WaterSurface::HasFlag(Permutation::WaterFlags::Vc);
	[branch] if (iceSurface)
	{
		ice = IceCover::GetSurface(positionWS, viewDirection, GetIceFlow(input), Normals01Sampler);
#			endif
		normal = normalize(lerp(normal, float3(0.0, 0.0, 1.0), IceCover::GetAlpha(ice)));
	}
#		endif

#		if defined(SKYLIGHTING)
	sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(normal, -viewDirection, 0.0);
	const float skylightingSpecular = Skylighting::EvaluateSpecular(skylightingSH, specularLobe, Skylighting::GetFadeOutFactor(positionWS));
#		else
	const float skylightingSpecular = 1.0;
#		endif

	const float3 reflection = GetWaterSpecularColor(input, normal, viewDirection, distanceBlendFactor, skylightingSpecular, roughness * WaterSurface::kCubemapLodPerRoughness);
	WaterSurface::Column body = WaterSurface::GetColumn(input, normal, viewDirection, column, sceneDepth, refractionsDepthFactor);
	const float3 sunInWater = WaterSurface::SunInWater();
#		if !defined(UNDERWATER) && !defined(LOD)
	// The bed under this pixel, and the width the pixel covers there
	const float3 bedPosition = positionWS + body.refractedDirection * body.pathLength;
	const float bedFootprint = max(length(ddx(bedPosition.xy)), length(ddy(bedPosition.xy)));
#		endif

	float3 lightSpecular = 0.0;
	float3 interiorLightIrradiance = 0.0;
#		if defined(LIGHT_LIMIT_FIX)
	uint clusterIndex = 0;
	if (LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex)) {
		const uint lightCount = LightLimitFix::lightGrid[clusterIndex].lightCount;
		const uint lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
		[loop] for (uint i = 0; i < lightCount; i++)
		{
			const uint clusteredLightIndex = LightLimitFix::lightList[lightOffset + i];
			LightLimitFix::Light light = LightLimitFix::lights[clusteredLightIndex];
			// Water has no engine shadow mask, so only shadow casters with a cached local shadow can light it.
			const bool localShadow = light.lightFlags & LightLimitFix::LightFlags::LocalShadow;
			const bool specularBlocked = (light.lightFlags & LightLimitFix::LightFlags::ShadowCaster) && !localShadow;
			if (LightLimitFix::IsLightIgnored(light) || (light.lightFlags & LightLimitFix::LightFlags::NoWater) || (specularBlocked && !SharedData::InInterior))
				continue;

			const float3 lightVector = light.positionWS.xyz - positionWS;
			const float lightDistance = length(lightVector);
			const float3 lightDirection = lightVector / max(lightDistance, 1e-4);
			const float3 attenuatedLightColor = Color::PointLight(light.color.xyz) * light.fade * LightLimitFix::GetAttenuation(lightDistance, light);

			if (SharedData::InInterior)
				interiorLightIrradiance += attenuatedLightColor * saturate(lightDirection.z);

			if (specularBlocked)
				continue;

			float3 lightColor = attenuatedLightColor * (WaterSurface::Specular(normal, V, lightDirection, roughness, float2(0, 1)) * GetWaterDirectSpecularScale());

			// The local shadow (a filtered cube map lookup) is only read where the reflection adds something
			[branch] if (localShadow && max(lightColor.x, max(lightColor.y, lightColor.z)) > 1e-4)
				lightColor *= LightLimitFix::GetLocalShadowWithLightFade(DepthSampler, light.localShadowIndex, positionWS, FrameBuffer::CameraPosAdjust.xyz, lightDirection, false, Random::InterleavedGradientNoise(input.HPosition.xy, SharedData::FrameCount));

			lightSpecular += lightColor;
		}
	}
#		endif

	float surfaceShadow;
	const float dirShadow = ShadowSampling::Get3DFilteredShadow(positionWS, body.refractedDirection, input.HPosition.xy, surfaceShadow);

	float3 interiorWaterIrradiance = 1.0;
	[branch] if (SharedData::InInterior)
		interiorWaterIrradiance = Color::Ambient(max(0, SharedData::GetAmbient(float3(0, 0, 1)))) + interiorLightIrradiance * Color::BRDFScale;

	// The water column, from the draw's optics preset where it has one, else from its water type's colours tinted as the
	// user asks
	const bool presetOptics = PhysicalWater::OpticsDeepAlbedo.w > 0.0;
	const float3 waterTint = Color::LinearToPBRMaterial(PhysicalWater::WaterTint.xyz);
	const float3 shallowColor = GetWaterColor(ShallowColor.xyz) * waterTint;
	float3 transmittance;
	float3 waterColor;
	float3 crestColor;
	float3 viewExtinction;  // extinction along the view in the water, per game unit
	float3 bedCoherence;    // share of the sunlight on the bed that crossed the water unscattered
	[branch] if (presetOptics)
	{
		// Light reaching the scene fades with its depth below the surface (diffuse attenuation) and the view of it along
		// the path back (beam attenuation). The water in between scatters light back toward the deep water's radiance as
		// the same optical depth grows; waterColor is that radiance per unit of the light falling on the water.
		const float3 opticalDepth = (PhysicalWater::OpticsBeam.xyz * body.pathLength + PhysicalWater::OpticsDiffuse.xyz * body.verticalDepth) / PhysicalWater::kUnitsPerMetre;
		transmittance = body.hasScene ? exp(-opticalDepth) : 0.0;
		// Without Linear Lighting the scene and its colours are gamma encoded
		transmittance = Color::LinearToPBRMaterial(transmittance);
		waterColor = Color::LinearToPBRMaterial(PhysicalWater::OpticsDeepAlbedo.xyz);
		crestColor = Color::LinearToPBRMaterial(exp(-PhysicalWater::OpticsDiffuse.xyz * WaterSurface::kCrestPath)) * Color::BRDFScale;
		viewExtinction = (PhysicalWater::OpticsBeam.xyz + PhysicalWater::OpticsDiffuse.xyz * max(-body.refractedDirection.z, 0.0)) / PhysicalWater::kUnitsPerMetre;
		// Light scattered on its way down still reaches the bed, as the diffuse attenuation counts it, but evenly: only
		// the light that crossed unscattered, which the beam attenuation counts, keeps the pattern the waves gave it
		bedCoherence = exp(-max(PhysicalWater::OpticsBeam.xyz / -sunInWater.z - PhysicalWater::OpticsDiffuse.xyz, 0.0) * (body.verticalDepth / PhysicalWater::kUnitsPerMetre));
	}
	else
	{
		// The water type's colours: extinction set by its fog distance, faster in the channels the deep colour lacks,
		// and the light the water scatters back shading from the shallow colour toward the deep one with depth
		const float3 deepColor = GetWaterColor(DeepColor.xyz) * waterTint;
		const float3 absorptionColor = max(deepColor, 1e-4);
		const float clearest = max(absorptionColor.x, max(absorptionColor.y, absorptionColor.z));
		const float extinctionScale = WaterSurface::kOpticalDepthAtVisibility / visibility * SharedData::waterCustomizationSettings.Muddiness;
		const float3 extinction = extinctionScale * min(clearest / absorptionColor, WaterSurface::kMaxAbsorptionRatio);
		transmittance = body.hasScene ? exp(-extinction * body.pathLength) : 0.0;
		waterColor = lerp(shallowColor, deepColor, 1.0 - exp(-extinctionScale * body.pathLength));
		crestColor = shallowColor;
		viewExtinction = extinction;
		bedCoherence = exp(-extinction * (body.verticalDepth / -sunInWater.z));
	}
#		if defined(PARTICLE_SIM)
	waterColor = ApplyBloodDye(waterColor, positionWS.xy + FrameBuffer::CameraPosAdjust.xy);
	body.scene = ApplyBloodDye(body.scene, positionWS.xy + FrameBuffer::CameraPosAdjust.xy);
#		endif

	float3 columnRadiance = waterColor;
	float3 foamRadiance = WaterSurface::kFoamAlbedo * interiorWaterIrradiance;
	float3 bedLight = 1.0;  // the bed's light relative to the light the game lit it with
	[branch] if (SharedData::InInterior)
	{
		columnRadiance *= interiorWaterIrradiance;
	}
	else
	{
		const float3 ambientLight = ColorManagement::SceneColor::ScaleByLinear(ShadowSampling::GetAmbientLighting(positionWS), skylightingDiffuse);
		// The sunlight entering the water: the sun on a level surface less what the surface reflects
		const float sunCosine = saturate(SunDir.z);
		const float sunReflected = WATER_F0 + (1.0 - WATER_F0) * pow(1.0 - sunCosine, 5.0);
		const float3 sunLight = ShadowSampling::GetDirectionalLighting() * (sunCosine * (1.0 - sunReflected) * Color::BRDFScale);

		// Shadow on the sunlight the water along the view scatters: along the whole view with Light Shafts, else over
		// its first couple of metres
		float3 columnShadow = dirShadow;
#		if !defined(UNDERWATER) && !defined(LOD)
		[branch] if (PhysicalWater::LightFlags & PhysicalWater::kLightShafts)
		{
			const float noise = Random::InterleavedGradientNoise(input.HPosition.xy, SharedData::FrameCount);
			columnShadow = WaterSurface::ColumnSunVisibility(positionWS, body.refractedDirection, viewExtinction, body.hasScene ? body.pathLength : WaterSurface::kOpaquePath, noise, sunInWater);
		}

		// The bed's sunlight as the waves focus it, in the share of the bed's light the sun gives
		// where enough of it reaches the eye unscattered to show
		const float3 bedShown = bedCoherence * transmittance;
		[branch] if (max(bedShown.x, max(bedShown.y, bedShown.z)) > WaterSurface::kMinBedLight && (PhysicalWater::LightFlags & PhysicalWater::kLightCaustics) && PhysicalWater::Active && body.hasScene && WaterHasSceneDepth() && !WaterSurface::HasFlag(Permutation::WaterFlags::Interior))
		{
			const float bedDepth = max(body.verticalDepth, 0.0);
			const float waveAmplitude = SharedData::waterCustomizationSettings.WaveAmplitude;
			// Under ice the surface is flat, and focuses nothing
			const float shoreScale = WaterSurface::HasFlag(Permutation::WaterFlags::Flowmap) ? 0.0 : waveAmplitude * surface.calm;
			const float levelMetres = (WaterSurface::RestPosition(input).z + FrameBuffer::CameraPosAdjust.z) / PhysicalWater::kUnitsPerMetre;
			const float caustics = WaterSurface::Caustics(bedPosition, bedDepth, bedFootprint, surface.flow, normalsDepthFactor * waveAmplitude * surface.calm, shoreScale, levelMetres, sunInWater);
			const float bedSun = Color::RGBToLuminance(sunLight) * WaterSurface::SunVisibility(bedPosition, bedDepth, WaterSurface::SunShadowShift(sunInWater));
			const float sunShare = bedSun / max(bedSun + Color::RGBToLuminance(WaterSurface::kSkyTransmission * ambientLight), 1e-6);
			bedLight = 1.0 + (sunShare * (caustics - 1.0)) * bedCoherence;
		}
#		endif

		[branch] if (presetOptics)
		{
			// The daylight in the water: the sun's, shadowed, and the sky's less its average reflection
			columnRadiance = waterColor * (sunLight * columnShadow + WaterSurface::kSkyTransmission * ambientLight);
		}
		else
		{
			// Lit as vanilla lights the water colour: its directional share shadowed, its ambient share by the sky's visibility
			float3 dirColor;
			float3 ambientColor;
			ShadowSampling::ExtractLighting(columnRadiance, positionWS, dirColor, ambientColor);
			columnRadiance = dirColor * columnShadow + ColorManagement::SceneColor::ScaleByLinear(ambientColor, skylightingDiffuse);
		}
		foamRadiance = WaterSurface::kFoamAlbedo * (ShadowSampling::GetDirectionalLighting() * (saturate(dot(normal, SunDir.xyz)) * surfaceShadow * Color::BRDFScale) + ambientLight);
	}
	body.scene *= bedLight;

#		if defined(UNDERWATER)
	// Seen from below: the world above through Snell's window, and outside it the water below, which total internal
	// reflection mirrors whole. The water between the camera and the surface dims both toward the water's own colour,
	// unless Water Effects' underwater look absorbs along the whole view.
	const float3 waterBelow = presetOptics ? columnRadiance : shallowColor * interiorWaterIrradiance;
	const float3 above = body.hasScene ? body.scene : columnRadiance;
	const float toAir = GetWaterTransmissionToAir(normal, viewDirection, WATER_F0);
	float3 viewTransmittance = 1.0;
	[branch] if (!SharedData::waterEffectsSettings.Underwater)
	{
		viewTransmittance = exp(-viewExtinction * length(positionWS));
		// Without Linear Lighting the preset's colours are gamma encoded
		if (presetOptics)
			viewTransmittance = Color::LinearToPBRMaterial(viewTransmittance);
	}
	float3 finalColor = waterBelow + viewTransmittance * (toAir * (above - waterBelow));
#			if defined(SNOW_COVER)
	if (iceSurface)
		finalColor = IceCover::ApplyUnderwater(ice, finalColor);
#			endif
#		else
	const float NdotV = saturate(dot(normal, V));
	const float2 environmentBRDF = BRDF::EnvBRDF(roughness, NdotV);
	// Water's reflectance from its refractive index (Schlick), averaged over the roughness lobe (Karis's split sum)
	const float fresnel = WATER_F0 * environmentBRDF.x + environmentBRDF.y;

	float3 sunSpecular = 0.0;
	float3 crestLight = 0.0;
	[branch] if (!WaterSurface::HasFlag(Permutation::WaterFlags::Interior))
	{
		// The sun's disk as the water sees it, sized even without Physical Sky
		const float diskCos = GetWaterLightDiskCos();
		const float2 disk = float2(sqrt(saturate(1.0 - diskCos * diskCos)), diskCos);
		const float3 sunDirection = LightDisk::SpecularDirection(normal, V, SunDir.xyz, disk);
		sunSpecular = WaterSurface::Specular(normal, V, sunDirection, roughness, disk) * GetWaterDirectSpecularScale() * surfaceShadow * GetWaterSunLight(reflect(viewDirection, normal), positionWS);

		// Sunlight through thin wave crests, seen against the light: steep faces turned from the sun glow with the colour
		// of daylight through a couple of metres of the water (the shallow colour without a preset), most near the top of
		// a wave, where the water the light crosses is thinnest
		const float towardSun = pow(saturate(dot(viewDirection, SunDir.xyz)), 4.0);
		const float backFace = pow(0.5 - 0.5 * dot(SunDir.xyz, normal), 3.0);
		const float thinness = length(normal.xy) * WaterSurface::CrestElevation(surface);
		crestLight = (WaterSurface::kCrestScattering * PhysicalWater::CrestScattering * towardSun * backFace * thinness * surfaceShadow) * crestColor * ShadowSampling::GetDirectionalLighting();
	}

	// Light leaving the surface, and how much of the scene behind still shows through it
	const float transmission = 1.0 - fresnel;
	float3 surfaceRadiance = fresnel * reflection + sunSpecular + lightSpecular + transmission * (columnRadiance * (1.0 - transmittance) + crestLight);
	const float sceneTransmittance = max(transmittance.x, max(transmittance.y, transmittance.z));
	float opacity = 1.0 - transmission * sceneTransmittance;

	// The simulation's foam, broken into lace; the surf of waves breaking on the shore in a churning lace of its own; and
	// on rivers, the foam the current carries along the banks. Frozen water has none of them.
	const bool bottomKnown = body.hasScene && WaterHasSceneDepth();
	const float2 restPosition = WaterSurface::RestPosition(input).xy + FrameBuffer::CameraPosAdjust.xy;
	const float2 restMetres = restPosition / PhysicalWater::kUnitsPerMetre;
	const float footprint = max(length(ddx(restMetres)), length(ddy(restMetres)));
	const float depthMetres = clamp(body.verticalDepth / PhysicalWater::kUnitsPerMetre, 0.0, 1e3);
	const float depthWidth = fwidth(depthMetres);
	const float shorePhaseWidth = fwidth(surface.shore.phase);
	float surf = 0.0;
	[branch] if (bottomKnown || surface.shore.weight > 0.0)
		surf = WaterSurface::ShoreFoam(surface, depthMetres, depthWidth, bottomKnown, shorePhaseWidth, restPosition) * surface.calm;
	// The waves' foam, then the surf's; a loop, so the lace compiles once
	float foam = 0.0;
	[loop] for (uint layer = 0; layer < 2; layer++)
	{
		const float coverage = layer == 0 ? surface.foam : surf;
		[branch] if (coverage > 0.0)
			foam = 1.0 - (1.0 - foam) * (1.0 - WaterSurface::FoamLace(restPosition, footprint, coverage, layer == 0 ? WaterSurface::kLaceSeed : WaterSurface::kSurfLaceSeed, layer == 0 ? 0.0 : WaterSurface::kSurfLaceChurn));
	}
	[branch] if (bottomKnown)
		foam = 1.0 - (1.0 - foam) * (1.0 - WaterSurface::BankFoam(surface, depthMetres, footprint, restPosition) * surface.calm);
	surfaceRadiance = lerp(surfaceRadiance, foamRadiance, foam);
	opacity = lerp(opacity, 1.0, foam);

	// The surface fades out over the last few units of depth, so the waterline is soft
	const float waterline = bottomKnown ? saturate(body.verticalDepth / ShoreFadeDepth) : 1.0;
	surfaceRadiance *= waterline;
	opacity *= waterline;

	// Vanilla's composite: the surface colour over the scene by opacity, each through its own stretch of air
	float3 surfaceColor = surfaceRadiance / max(opacity, 1e-3);
#			if defined(SNOW_COVER)
	[branch] if (iceSurface)
	{
		// The share of the sun that the sky and the fog let through to the ice. Mirrors Water.hlsl's.
		float3 iceSunlight = dirShadow;
#				if defined(PHYSICAL_SKY)
		if (SharedData::physSkyData.enabled)
			iceSunlight *= PhysSky::SampleDirLightTr(DepthSampler) * PhysSky::GetDirlightTransmittance(positionWS + FrameBuffer::CameraPosAdjust.xyz, DepthSampler, true);
#				endif
#				if defined(EXP_HEIGHT_FOG)
		if (SharedData::exponentialHeightFogSettings.enabled)
			iceSunlight *= ExponentialHeightFog::GetSunlightFogAttenuation(positionWS, FrameBuffer::CameraPosAdjust.xyz);
#				endif
		IceCover::Apply(ice, positionWS, viewDirection, reflection, iceSunlight, skylightingDiffuse, Normals01Sampler, surfaceColor, opacity);
	}
#			endif
	surfaceColor = ApplyWaterSurfaceMedium(surfaceColor, input);

	float3 sceneColor = 0.0;
	[branch] if (body.hasScene)
		sceneColor = ApplyWaterRefractionFog(body.scene, body.sceneDepth, positionWS) * (transmittance / max(sceneTransmittance, 1e-4));

	float3 finalColor = lerp(sceneColor, surfaceColor, opacity);

#			if defined(EXTENDED_HORIZON) && (defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG))
	if (ExtendedHorizon::Enabled() && SharedData::PostWaterComposite && inWorld && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection))
		finalColor = ApplyFarWaterMedium(finalColor, positionWS, input.HPosition.z, screenUV);
#			endif
#		endif

	psout.Lighting = float4(PreExposure::EncodeScene(finalColor * SharedData::waterCustomizationSettings.Brightness), 0);
#	endif
#endif

#if defined(STENCIL)
	// ISWaterBlend sets the water's history weight from this mask, sized for the angle between the view and the
	// water plane. It is measured on the rest surface: facets of displaced waves that slope away from the camera
	// would drive it to zero or below, holding reflections that slide over the surface in history for many frames
	// and dropping the blend where it turns negative.
	const float3 restPosition = input.WorldPosition.xyz - input.SurfaceOffset;
	float3 viewDirection = normalize(restPosition);
	float3 normal = normalize(cross(ddx_coarse(restPosition), ddy_coarse(restPosition)));
	float VdotN = dot(viewDirection, normal);
	psout.WaterMask = float4(0, 0, VdotN, 0);

	psout.MotionVector = MotionBlur::GetSSMotionVector(input.WorldPosition, input.PreviousWorldPosition);
#endif

	return psout;
}

#endif  // PHYSICAL_WATER_SURFACE_HLSLI
