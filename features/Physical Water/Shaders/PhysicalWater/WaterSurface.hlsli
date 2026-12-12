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
//   inside the pixel. For GGX, alpha^2 is that total slope variance (Beckmann slopes have a
//   variance of alpha^2 / 2 per axis), so distant water spreads the sun into a glitter path
//   instead of aliasing. Flowmapped rivers carry the simulated waves downstream at the speed
//   their flow normals scrolled. Water without the simulation keeps its vanilla noise and flow
//   normals, with roughness from the water type's sun specular power.
// - Reflection: water's F0 of 0.02 with the split-sum environment term for the sky and scene,
//   and GGX for the sun and lights.
// - Body: the scene behind, dimmed per channel by the daylight's way down to it and the view's
//   way back, plus the light the water column scatters back, from the optics preset of the draw's
//   water type (PhysicalWater::SetDrawWaterBody). Water types without a preset keep their colours:
//   the deep colour sets which channels the water absorbs first, and the fog distance how fast.
// - Foam where the simulated surface folds over, broken into a cellular lace fixed to the water;
//   surf, where bores roll in parallel to the shore, break and leave foam that drains into a
//   churning lace, with swash at the waterline; and sunlight through the thin tops of wave crests.

#ifndef PHYSICAL_WATER_SURFACE_HLSLI
#define PHYSICAL_WATER_SURFACE_HLSLI

#if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
namespace WaterSurface
{
	static const float kMinAlpha = 0.01;                 // GGX alpha of the ripples finer than the smallest cascade
	static const float kCubemapLodPerRoughness = 8.0;    // Mirrors DynamicCubemaps' roughness to mip mapping
	static const float kOpticalDepthAtVisibility = 3.0;  // the water form's fog distance leaves ~5% in the clearest channel
	static const float kMaxAbsorptionRatio = 8.0;        // fastest absorption relative to the clearest channel
	static const float kOpaquePath = 1e6;                // water path, game units, with nothing visible behind it
	static const float kFoamAlbedo = 0.8;
	static const float kCrestScattering = 8.0;
	static const float kCrestPath = 2.0;            // metres of water sunlight crosses in the top of a crest, which tints it
	static const float kSkyTransmission = 0.93;     // share of the sky's diffuse light a level water surface lets in
	static const float kMinWaveHeight = 0.05;       // significant wave height, metres, below which water forms no crests and no surf
	static const float kBreakingRatio = 0.78;       // wave height over water depth at which a wave breaks (McCowan 1894)
	static const float kLoopPeriod = 1024.0;        // Mirrors PhysicalWater::kLoopPeriod: seconds after which FlowClock starts over
	static const float kPeriodPerRootHeight = 5.0;  // peak period of a wind sea, seconds per root metre of significant wave height (Pierson & Moskowitz 1964)
	static const float kMinSurfPeriod = 2.0;        // seconds between the waves coming ashore, at least ...
	static const float kMaxSurfPeriod = 12.0;       // ... and at most
	static const float kSurfBands = 2.5;            // waves between the depth the tallest break at and the shore
	static const float kSurfSetMin = 0.45;          // height of the smallest wave, relative to the sea's significant wave height ...
	static const float kSurfSetMax = 1.35;          // ... and of the tallest
	static const float kSurfSetSize = 20.0;         // metres along the shore over which a wave keeps its height
	static const float kSurfBend = 0.5;             // waves by which the bed's unevenness lets the bores lead or lag along the shore
	static const float kSurfBendSize = 30.0;        // metres over which the bores' lead or lag changes
	static const float kSurfOnset = 0.3;            // share of its breaking depth a wave runs in before its foam is full
	static const float kRollerShare = 0.12;         // share of the period a bore's front stays white
	static const float kFrontSoftness = 0.02;       // share of the period over which a bore's front whitens
	static const float kSurfFoamLife = 3.0;         // seconds for the foam a bore leaves behind to thin to 1/e
	static const float kSurfMaxCurrent = 0.4;       // current, metres per second, at which surf has given way to an even band of foam
	static const float kSwashDepth = 0.2;           // depth the swash covers as a bore runs ashore, relative to the deepest breaking depth
	static const float kSwashLife = 1.5;            // seconds for the swash's foam to thin to 1/e
	static const uint kSurfSeed = 0x6A09E667u;
	static const float kLaceCell = 1.2;           // foam lace cell size, metres: the holes foam leaves as it drains
	static const float kLaceFineCell = 0.35;      // finer cells that break up the strands
	static const float kLaceFineWeight = 0.35;    // share of the finer cells in the pattern
	static const float kLaceBorder = 0.6;         // distance from a cell border, in cells, from which the pattern is a hole
	static const float kLaceHoleRadius = 0.75;    // distance from a cell's feature point, in cells, at which a hole has closed
	static const float kLaceRoundness = 0.5;      // share of the round holes against the cells' straight borders
	static const float kLaceWarp = 1.0;           // metres the pattern is pushed about by, which bends the cells' borders
	static const float kLaceWarpSize = 2.5;       // metres over which the push changes
	static const float kLaceFray = 0.35;          // share of the pattern's range the fine noise adds, which frays the lace's edges
	static const float kLaceFrayCell = 0.3;       // metres; size of the coarser of its two octaves
	static const float kLaceSoftness = 0.1;       // softness of the lace's edges, in the pattern's range
	static const float kLaceMinPixels = 3.0;      // cell size, pixels, below which a scale of cells has faded to even coverage
	static const float kLaceFadePixels = 5.0;     // ... over this many pixels more
	static const float kThinFoamDensity = 0.55;   // opacity of thin foam, a film of bubbles the water shows through ...
	static const float kSolidFoamCoverage = 0.7;  // ... rising to opaque by this coverage
	static const float kFoamFilm = 0.15;          // opacity, per unit of coverage, of the scattered bubbles between the strands
	static const float kFoamGrain = 0.3;          // share of the foam's opacity the fine noise takes away in its thinner patches
	static const uint kLaceSeed = 0xBB67AE85u;
	static const uint kSurfLaceSeed = 0x3C6EF372u;
	static const float kSurfLaceChurn = 0.2;         // cells the surf lace's feature points wander by as its foam drains
	static const float kLaceChurnMinCycles = 40.0;   // wanders a feature point makes per FlowClock loop, at least ...
	static const float kLaceChurnCycleRange = 80.0;  // ... and up to this many more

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
		float roughness;   // perceptual GGX roughness: alpha = roughness^2
		float foam;        // fraction of the pixel covered by foam
		float height;      // height of the surface above the mean water level, metres
		float waveHeight;  // significant wave height of the water's waves, metres
		float current;     // speed of the water's current, metres per second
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
		const float2 flowmapDimensions = input.TexCoord4.xy;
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
		const float2 flowmapDimensions = input.TexCoord4.xy;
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
			// Near the camera the flow simulation's current replaces the river's, and the water it piles against rocks and
			// bodies, or draws down behind them, tilts the surface
			const PhysicalWater::ShallowFlow shallow = PhysicalWater::GetShallowFlow(RestPosition(input), FrameBuffer::CameraPosAdjust.xyz, Normals01Sampler);
			flowVelocity = lerp(flowVelocity, shallow.velocity, shallow.weight);
			const PhysicalWater::Surface simulated = PhysicalWater::GetSurface(RestPosition(input), FrameBuffer::CameraPosAdjust.xyz, flowVelocity, PhysicalWater::FlowClock, Normals01Sampler, SharedData::MipBias);
			normal = normalize(float3(-(simulated.slope + shallow.slope * shallow.weight), 1.0));
			variance = simulated.variance;
			surface.foam = 1.0 - (1.0 - simulated.foam) * (1.0 - shallow.foam * shallow.weight);
			surface.height = simulated.height;
			surface.waveHeight = simulated.waveHeight;
			surface.current = length(flowVelocity) / PhysicalWater::kUnitsPerMetre;
#	if !defined(UNDERWATER)
			normal = normalize(lerp(float3(0, 0, 1), normal, normalsDepthFactor));
			variance *= normalsDepthFactor * normalsDepthFactor;
#	endif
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
			const float rippleStrengthModifier = (wetnessOcclusion * wetnessOcclusion) * distanceFadeout;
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
#	if defined(HORIZON_FIX)
		if (HorizonFix::IsEmptyDepth(DepthTex.Load(float3(pixel, 0)).x))
			column = kOpaquePath;
#	endif
		return column;
	}

	/** How far up its wave this point of the surface sits: 0 at the mean water level and below, 1 at a typical crest. */
	float CrestElevation(SurfaceData surface)
	{
		return saturate(surface.height / max(0.5 * surface.waveHeight, kMinWaveHeight));
	}

	/** How far a wave of this height has broken at this depth: 0 until it is taller than 0.78 of the depth (McCowan 1894), 1 once its foam is full. */
	float Broken(float waveHeight, float depth)
	{
		return saturate((1.0 - kBreakingRatio * depth / max(waveHeight, 1e-3)) / kSurfOnset);
	}

	/**
	 * Share of the water covered by the foam of waves breaking on a shore, before the lace breaks it up.
	 *
	 * Waves come ashore once per peak period of the sea, about 5 sqrt(Hs) seconds for a wind sea (Pierson and
	 * Moskowitz 1964), rounded so that FlowClock's loop holds a whole number of them. In shallow water a wave
	 * travels at sqrt(g h), so on an even slope the time it takes to reach the shore grows with the root of the
	 * depth: the bores roll in along the depth contours, parallel to the shore, slowing and crowding together as the
	 * water shallows. The shader cannot see the slope, so the breaking zone always holds kSurfBands of them and the
	 * slope sets only their spacing; the bed's unevenness along the shore lets them lead or lag. Each wave has its
	 * own height, which varies along the shore, and breaks once it is taller than 0.78 of the depth; from there a
	 * white roller rides its front, and the foam it leaves behind drains away. Where the bores crowd closer than a
	 * pixel, and on flowing water, which carries no surf, the foam is the bores' average. Each bore that runs ashore
	 * spreads a sheet of swash over the shallowest water.
	 * @param depth Depth of the bottom below the surface, metres
	 * @param depthWidth Change of the depth across the pixel, metres
	 * @param restPosition Absolute rest position of the water, game units
	 */
	float ShoreFoam(SurfaceData surface, float depth, float depthWidth, float2 restPosition)
	{
		const float breakingHeight = surface.waveHeight * PhysicalWater::ShoreFoam;
		const float breakingDepth = kSurfSetMax * breakingHeight / kBreakingRatio;  // where the tallest waves break
		depth = max(depth, 0.0);
		float foam = 0.0;
		[branch] if (breakingHeight >= kMinWaveHeight && depth < breakingDepth)
		{
			const float waves = max(round(kLoopPeriod / clamp(kPeriodPerRootHeight * sqrt(surface.waveHeight), kMinSurfPeriod, kMaxSurfPeriod)), 1.0);
			const float period = kLoopPeriod / waves;
			const float2 position = restPosition / PhysicalWater::kUnitsPerMetre;

			// Waves that have come ashore here, and from that the bores between here and the shore
			const float ashore = PhysicalWater::FlowClock * (waves / kLoopPeriod) + kSurfBend * PhysicalWater::ValueNoise(position / kSurfBendSize, kSurfSeed);
			const float phase = ashore + kSurfBands * sqrt(depth / breakingDepth);
			const float phaseWidth = kSurfBands * depthWidth / (2.0 * sqrt(max(depth, 1e-4) * breakingDepth));
			const float flowing = saturate(surface.current / kSurfMaxCurrent);
			const float spread = max(smoothstep(0.15, 0.5, phaseWidth), flowing);

			// The last bore to pass, a share of a period ago, and the one before it
			const float wave = floor(phase);
			const float age = phase - wave;
			const uint index = (uint)wave % (uint)waves;
			const uint previous = (index + (uint)waves - 1) % (uint)waves;
			const float2 setPosition = position / kSurfSetSize;
			const float height = lerp(kSurfSetMin, kSurfSetMax, PhysicalWater::ValueNoise(setPosition, kSurfSeed + 1 + index)) * breakingHeight;
			const float previousHeight = lerp(kSurfSetMin, kSurfSetMax, PhysicalWater::ValueNoise(setPosition, kSurfSeed + 1 + previous)) * breakingHeight;
			const float life = kSurfFoamLife / period;
			const float front = saturate(age / max(phaseWidth, kFrontSoftness));
			const float latest = Broken(height, depth) * front * exp(-max(age - kRollerShare, 0.0) / life);
			const float left = Broken(previousHeight, depth) * exp(-(age + 1.0 - kRollerShare) / life);
			const float bores = 1.0 - (1.0 - latest) * (1.0 - left);

			// The same over a whole period, for a wave of middling height
			const float tail = exp(-(1.0 - kRollerShare) / life);
			const float meanLatest = kRollerShare + life * (1.0 - tail);
			const float meanLeft = life * tail * (1.0 - exp(-1.0 / life));
			const float mean = Broken(0.5 * (kSurfSetMin + kSurfSetMax) * breakingHeight, depth) * (1.0 - (1.0 - meanLatest) * (1.0 - meanLeft));
			foam = lerp(bores, mean, spread);

			// Swash: each bore that runs ashore covers the shallowest water, which drains as the next comes in
			const float sinceAshore = frac(ashore);
			const float swashDepth = kSwashDepth * breakingDepth * (1.0 - sinceAshore);
			const float swash = saturate(1.0 - depth / max(swashDepth, 1e-3)) * exp(-sinceAshore * period / kSwashLife) * (1.0 - flowing);
			foam = 1.0 - (1.0 - foam) * (1.0 - swash);
		}
		return foam;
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
		[branch] if (coverage > 0.0 && detail > 0.0)
		{
			const float2 position = restPosition / PhysicalWater::kUnitsPerMetre;
			const float2 warpPosition = position / kLaceWarpSize;
			const float2 warped = position + kLaceWarp * (float2(PhysicalWater::ValueNoise(warpPosition, seed + 2), PhysicalWater::ValueNoise(warpPosition, seed + 3)) - 0.5);
			float pattern = CellPattern(warped / kLaceCell, seed, churn);
			const float fineDetail = saturate((kLaceFineCell / footprint - kLaceMinPixels) / kLaceFadePixels);
			[branch] if (fineDetail > 0.0)
				pattern = lerp(pattern, CellPattern(warped / kLaceFineCell, seed + 1, churn), kLaceFineWeight * fineDetail);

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
	 * @param column Path and depth under the pixel before refraction (MeasureColumn, or the fallbacks without scene depth)
	 * @param sceneDepth Scene depth under the pixel before refraction, 0 without scene depth
	 * @param refractionsDepthFactor The water type's damping of refraction in shallow water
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

			// Mirrors GetWaterDiffuseColor: the lookup is offset along the surface normal by the water type's refraction
			// magnitude. The offset is applied from this pixel, which the waves may have moved from the rest point the
			// projection maps.
			const float4 projectedRest = mul(transpose(TextureProj), float4(input.MPosition.xyz, 1));
			const float4 projectedOffset = mul(transpose(TextureProj), float4((VarAmounts.w * SharedData::waterCustomizationSettings.RefractionAmount * refractionsDepthFactor * normal.xy) + input.MPosition.xy, input.MPosition.z, 1));
			const float2 pixelUv = FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
			float2 refractionUv = pixelUv + float2(projectedOffset.x, projectedOffset.w - projectedOffset.y) / projectedOffset.ww - float2(projectedRest.x, projectedRest.w - projectedRest.y) / projectedRest.ww;
			uint2 refractionDimensions;
			RefractionTex.GetDimensions(refractionDimensions.x, refractionDimensions.y);
			const float2 refractionRenderSize = float2(refractionDimensions) * FrameBuffer::DynamicResolutionParams1.xy;
			const float2 depthRenderSize = FrameBuffer::DynamicResolutionParams1.xy / VPOSOffset.xy;
			const float2 minUv = max(0.5 / refractionRenderSize, 0.5 / depthRenderSize);
			const float2 maxUv = min((floor(refractionRenderSize) - 0.5) / refractionRenderSize, (floor(depthRenderSize) - 0.5) / depthRenderSize);
			refractionUv = clamp(refractionUv, minUv, maxUv);

			[branch] if (WaterHasSceneDepth())
			{
				const float2 refractionPixel = FrameBuffer::DynamicResolutionParams1.xy * (refractionUv / VPOSOffset.xy);
				float refractedDepth;
				const float2 refractedColumn = MeasureColumn(refractionPixel, VPOSOffset.zw + refractionUv, input.WPosition.xyz, refractedDepth);
				[branch] if (refractedColumn.x < 0.0)
				{
					// The offset lookup landed on something in front of the water: look straight through instead
					refractionUv = pixelUv;
				}
				else
				{
					result.pathLength = refractedColumn.x;
					result.verticalDepth = refractedColumn.y;
					result.sceneDepth = refractedDepth;
					float4 scenePosition = mul(FrameBuffer::CameraViewProjInverse, float4((refractionUv * 2 - 1) * float2(1, -1), DepthTex.Load(float3(refractionPixel, 0)).x, 1));
					result.refractedDirection = normalize(scenePosition.xyz / scenePosition.w - input.WPosition.xyz);
				}
			}

			const float2 sampleUv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(clamp(refractionUv, minUv, maxUv));
			result.scene = PreExposure::Decode(RefractionTex.SampleLevel(RefractionSampler, sampleUv, 0).xyz);
		}
#	endif
		return result;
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
#	if defined(UNIFIED_WATER)
	const float distanceBlendFactor = 1.0;
#	else
	const float distanceBlendFactor = distanceFactor;
#	endif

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
			if (LightLimitFix::IsLightIgnored(light) || (specularBlocked && !SharedData::InInterior))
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
	}
#		if defined(PARTICLE_SIM)
	waterColor = ApplyBloodDye(waterColor, positionWS.xy + FrameBuffer::CameraPosAdjust.xy);
	body.scene = ApplyBloodDye(body.scene, positionWS.xy + FrameBuffer::CameraPosAdjust.xy);
#		endif

	float3 columnRadiance = waterColor;
	float3 foamRadiance = WaterSurface::kFoamAlbedo * interiorWaterIrradiance;
	[branch] if (SharedData::InInterior)
	{
		columnRadiance *= interiorWaterIrradiance;
	}
	else
	{
		const float3 ambientLight = ColorManagement::SceneColor::ScaleByLinear(ShadowSampling::GetAmbientLighting(positionWS), skylightingDiffuse);
		[branch] if (presetOptics)
		{
			// The daylight entering the water: the sun on a level surface less what the surface reflects, shadowed inside
			// the water, and the sky's light less its average reflection
			const float sunCosine = saturate(SunDir.z);
			const float sunReflected = WATER_F0 + (1.0 - WATER_F0) * pow(1.0 - sunCosine, 5.0);
			const float3 sunIrradiance = ShadowSampling::GetDirectionalLighting() * (sunCosine * (1.0 - sunReflected) * dirShadow * Color::BRDFScale);
			columnRadiance = waterColor * (sunIrradiance + WaterSurface::kSkyTransmission * ambientLight);
		}
		else
		{
			// Lit as vanilla lights the water colour: its directional share shadowed, its ambient share by the sky's visibility
			float3 dirColor;
			float3 ambientColor;
			ShadowSampling::ExtractLighting(columnRadiance, positionWS, dirColor, ambientColor);
			columnRadiance = dirColor * dirShadow + ColorManagement::SceneColor::ScaleByLinear(ambientColor, skylightingDiffuse);
		}
		foamRadiance = WaterSurface::kFoamAlbedo * (ShadowSampling::GetDirectionalLighting() * (saturate(dot(normal, SunDir.xyz)) * surfaceShadow * Color::BRDFScale) + ambientLight);
	}

#		if defined(UNDERWATER)
	// Seen from below: the world above through Snell's window, and outside it the water reflecting itself
	const float3 internalReflection = lerp(presetOptics ? columnRadiance : shallowColor * interiorWaterIrradiance, reflection + lightSpecular, 0.5);
	const float3 above = body.hasScene ? body.scene : columnRadiance;
	const float toAir = GetWaterTransmissionToAir(normal, viewDirection, WATER_F0);
	float3 finalColor = saturate(1 - length(positionWS) * 0.002) * (toAir * (above - internalReflection)) + internalReflection;
#			if defined(SNOW_COVER)
	if (iceSurface)
		finalColor = IceCover::ApplyUnderwater(ice, finalColor);
#			endif
#		else
	const float NdotV = saturate(dot(normal, V));
	const float2 environmentBRDF = BRDF::EnvBRDF(roughness, NdotV);
	const float fresnel = lerp(SharedData::waterCustomizationSettings.FresnelMin, SharedData::waterCustomizationSettings.FresnelMax, WATER_F0 * environmentBRDF.x + environmentBRDF.y);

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

	// The simulation's foam, broken into lace, and the surf of waves breaking on the shore in a churning lace of its own
	const bool bottomKnown = body.hasScene && WaterHasSceneDepth();
	const float2 restPosition = WaterSurface::RestPosition(input).xy + FrameBuffer::CameraPosAdjust.xy;
	const float2 restMetres = restPosition / PhysicalWater::kUnitsPerMetre;
	const float footprint = max(length(ddx(restMetres)), length(ddy(restMetres)));
	const float depthMetres = clamp(body.verticalDepth / PhysicalWater::kUnitsPerMetre, 0.0, 1e3);
	const float depthWidth = fwidth(depthMetres);
	float foam = WaterSurface::FoamLace(restPosition, footprint, surface.foam, WaterSurface::kLaceSeed, 0.0);
	[branch] if (bottomKnown)
	{
		const float surf = WaterSurface::ShoreFoam(surface, depthMetres, depthWidth, restPosition);
		foam = 1.0 - (1.0 - foam) * (1.0 - WaterSurface::FoamLace(restPosition, footprint, surf, WaterSurface::kSurfLaceSeed, WaterSurface::kSurfLaceChurn));
	}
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
		IceCover::Apply(ice, positionWS, viewDirection, reflection, dirShadow, skylightingDiffuse, Normals01Sampler, surfaceColor, opacity);
#			endif
	surfaceColor = ApplyWaterSurfaceMedium(surfaceColor, input);

	float3 sceneColor = 0.0;
	[branch] if (body.hasScene)
		sceneColor = ApplyWaterRefractionFog(body.scene, body.sceneDepth, positionWS) * (transmittance / max(sceneTransmittance, 1e-4));

	float3 finalColor = lerp(sceneColor, surfaceColor, opacity);

#			if defined(HORIZON_FIX) && (defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG))
	if (SharedData::PostWaterComposite && inWorld && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection))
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
