// Terrain RVT bake of LOD land: blends the LAND layers (C++: LodTerrain) into a page's scratch tile, encoded
// as loaded land bakes it (TerrainVT::EncodeAlbedo). Albedo alpha is coverage: 0 where no LAND data is loaded.
// LodTerrainData: ExtendedMaterialsLodTerrain.hlsli. LodTerrainPalette (t28): slice 2p diffuse, 2p + 1 normal (gloss in alpha) of palette entry p.
// Texel rows grow with world y. Targets as TerrainVTBakePS; a legacy quad is encoded with RMAOS defaults.

// Palette texels per layer UV tile.
#define EM_LOD_TERRAIN_PALETTE_TEXELS 512.0
#define EM_VT_BAKE_TILE 144.0

#include "Common/ColorManagement.hlsli"
#include "Common/Random.hlsli"
#include "ExtendedMaterials/ExtendedMaterialsLodTerrain.hlsli"
#include "ExtendedMaterials/ExtendedMaterialsTerrainBlend.hlsli"
#include "ExtendedMaterials/ExtendedMaterialsTerrainVT.hlsli"

#if defined(TERRAIN_VARIATION)
#	include "TerrainVariation/TerrainVariation.hlsli"
#endif

Texture2DArray<float4> LodTerrainPalette : register(t28);
SamplerState BakeSampler : register(s0);

struct VSOut
{
	float4 position: SV_Position;
};

VSOut FullscreenVS(uint id : SV_VertexID)
{
	VSOut o;
	const float2 uv = float2((id << 1) & 2, id & 2);
	o.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
	return o;
}

float4 UnpackBytes(uint bytes)
{
	return float4(bytes & 0xFF, (bytes >> 8) & 0xFF, (bytes >> 16) & 0xFF, bytes >> 24) / 255.0;
}

void Accumulate(uint4 texel, float f, inout float4 w1, inout float4 w2, inout float3 color)
{
	w1 += f * UnpackBytes(texel.x);
	w2 += f * UnpackBytes(texel.y);
	color += f * UnpackBytes(texel.w).xyz;
}

struct PSOut
{
	float4 albedo: SV_Target0;
	float4 normal: SV_Target1;
	float4 rmaos: SV_Target2;
	float4 height: SV_Target3;
};

/// A palette entry's diffuse as its texture samples on loaded land: the palette holds a TruePBR diffuse display-encoded.
float4 SamplePaletteDiffuse(float2 uv, uint slice, float lod, bool pbrLayer)
{
	const float4 texel = LodTerrainPalette.SampleLevel(BakeSampler, float3(uv, slice * 2), lod);
	return pbrLayer ? float4(TransferFunctions::Gamma22ToLinear(texel.rgb), texel.a) : texel;
}

PSOut TerrainVTLodBakePS(VSOut input)
{
	PSOut o;
	o.albedo = float4(0, 0, 0, 0);
	o.normal = float4(0.5, 0.5, 1, 0);
	o.rmaos = float4(1, 0, 1, 0.04);
	o.height = TerrainVT::EncodeHeight(0.0);

	const float2 worldXY = LodBakeRect.xy + input.position.xy / EM_VT_BAKE_TILE * LodBakeRect.zw;
	const float2 local = worldXY - LodTerrainWindow.xy;
#if defined(TERRAIN_VARIATION)
	// Quad reads: taken before the per-texel branch.
	const StochasticOffsets variation = ComputeStochasticOffsets(worldXY, input.position.xy);
#endif
	// Bake texel against the palette texel (palette texels across a quad = its UV tiles * EM_LOD_TERRAIN_PALETTE_TEXELS).
	const float lod = log2(max(LodBakeRect.z / EM_VT_BAKE_TILE * LodTerrainWindow.w * EM_LOD_TERRAIN_PALETTE_TEXELS / EM_LOD_TERRAIN_QUAD_UNITS, 1.0));

	const float2 cellF = local / EM_LOD_TERRAIN_CELL_UNITS;
	const int2 cell = (int2)floor(cellF);
	const int2 absCell = LodTerrainCell.xy + cell;
	const uint2 slot = (uint2)(absCell & (EM_LOD_TERRAIN_CELLS - 1));
	const float2 inCell = (cellF - cell) * 2.0;
	const uint2 q = min((uint2)inCell, 1u);
	const uint2 quadTexel = uint2((slot.x * 2 + q.x) * 2, EM_LOD_TERRAIN_CELLS * 34 + slot.y * 2 + q.y);
	const uint key = (uint(absCell.x) & 0xFFFF) | (uint(absCell.y) << 16);
	const uint4 quadInfo = LodTerrainData.Load(int3(quadTexel + uint2(1, 0), 0));
	[branch] if (LodTerrainWindow.z != 0.0 && all(cell >= 0) && all(cell < EM_LOD_TERRAIN_CELLS) && quadInfo.x == key)
	{
		const uint4 quadLayers = LodTerrainData.Load(int3(quadTexel, 0));
		const bool pbr = (quadInfo.w & EM_LOD_TERRAIN_QUAD_PBR) != 0;
		// As the engine's land mesh: from 0 at the quad's south-west corner, v northward.
		const float2 uv = (inCell - q) * LodTerrainWindow.w;

		const float2 grid = (inCell - q) * 16.0;
		const uint2 v0 = min((uint2)grid, 15u);
		const float2 f = grid - v0;
		const int2 base = int2(slot * 34 + q * 17 + v0);
		float4 w1 = 0;
		float4 w2 = 0;
		float3 vertexColor = 0;
		Accumulate(LodTerrainData.Load(int3(base, 0)), (1 - f.x) * (1 - f.y), w1, w2, vertexColor);
		Accumulate(LodTerrainData.Load(int3(base + int2(1, 0), 0)), f.x * (1 - f.y), w1, w2, vertexColor);
		Accumulate(LodTerrainData.Load(int3(base + int2(0, 1), 0)), (1 - f.x) * f.y, w1, w2, vertexColor);
		Accumulate(LodTerrainData.Load(int3(base + int2(1, 1), 0)), f.x * f.y, w1, w2, vertexColor);

		const float weightSum = max(dot(w1, 1.0) + dot(w2, 1.0), 1e-6);
		w1 /= weightSum;
		w2 /= weightSum;
		// Loaded land blends by height only where its parallax is on (LANDSCAPE_PARALLAX_ENABLED).
		const bool parallax = SharedData::extendedMaterialSettings.EnableParallax && (quadInfo.w & (EM_LOD_TERRAIN_QUAD_PBR | EM_LOD_TERRAIN_QUAD_DISPLACED)) != 0;
		const bool heightBlend = SharedData::extendedMaterialSettings.EnableHeightBlending && (parallax || (!pbr && SharedData::extendedMaterialSettings.EnableTerrainParallax));
		[branch] if (heightBlend)
			ShapeTerrainWeights(worldXY, uint4(quadLayers.zw, quadInfo.yz), w1, w2);

		float4 diffuse[EM_TERRAIN_LAYERS], normals[EM_TERRAIN_LAYERS], rmaosLayers[EM_TERRAIN_LAYERS];
		float specPowers[EM_TERRAIN_LAYERS], heights[EM_TERRAIN_LAYERS];
		[unroll] for (uint layer = 0; layer < EM_TERRAIN_LAYERS; layer++)
		{
			diffuse[layer] = 0;
			normals[layer] = 0;
			rmaosLayers[layer] = 0;
			specPowers[layer] = 0;
			heights[layer] = 0;
			const uint slice = (quadLayers[layer >> 2] >> ((layer & 3) * 8)) & 0xFF;
			[branch] if ((layer < 4 ? w1[layer & 3] : w2[layer & 3]) > 0.0 && slice != 0xFF)
			{
				// As loaded TruePBR land: a TruePBR set's RMAOS, two-channel normal; a legacy set beside one gets
				// roughness 1 - gloss and no specular.
				rmaosLayers[layer] = LodTerrainPbr[slice];
				const bool pbrLayer = any(rmaosLayers[layer] != 0.0);
				// Each tap converts to working space before the blend, as loaded land's do.
#if defined(TERRAIN_VARIATION)
				const float2 uv1 = uv + variation.offset1;
				const float2 uv2 = uv + variation.offset2;
				diffuse[layer] = StochasticBlendColorTaps(SamplePaletteDiffuse(uv1, slice, lod, pbrLayer), SamplePaletteDiffuse(uv2, slice, lod, pbrLayer), variation, true, pbrLayer);
				normals[layer] = StochasticBlendColorTaps(LodTerrainPalette.SampleLevel(BakeSampler, float3(uv1, slice * 2 + 1), lod), LodTerrainPalette.SampleLevel(BakeSampler, float3(uv2, slice * 2 + 1), lod), variation);
#else
				diffuse[layer] = ColorManagement::DiffuseToWorking(SamplePaletteDiffuse(uv, slice, lod, pbrLayer), pbrLayer);
				normals[layer] = LodTerrainPalette.SampleLevel(BakeSampler, float3(uv, slice * 2 + 1), lod);
#endif
#if !defined(ENABLE_LL)
				if (pbr && !pbrLayer)
					diffuse[layer].rgb = TransferFunctions::Gamma22ToLinear(diffuse[layer].rgb / Color::PBRLightingScale);
#endif
				specPowers[layer] = LodTerrainSpecPower[slice >> 2][slice & 3];
				if (pbrLayer) {
					const float2 xy = normals[layer].xy * 2.0 - 1.0;
					normals[layer].z = sqrt(saturate(1.0 - dot(xy, xy))) * 0.5 + 0.5;
				} else {
					rmaosLayers[layer] = float4(1.0 - normals[layer].w, 0.0, 1.0, 0.0);
				}
				// As SampleTerrainHeights: the weight floor, and no height for a legacy set on TruePBR land.
				if ((layer < 4 ? w1[layer & 3] : w2[layer & 3]) > 0.01 && (pbrLayer || !pbr))
					heights[layer] = diffuse[layer].a - 0.5;
			}
			else if (layer < 4)
			{
				w1[layer & 3] = 0;
			}
			else
			{
				w2[layer & 3] = 0;
			}
		}
		// The layers' heights at HeightScale 1, as the loaded bake stores them (BlendLandscapeHeights).
		float height;
		[branch] if (heightBlend)
			height = SharpenTerrainLayers(heights, w1, w2);
		else height = dot(w1, float4(heights[0], heights[1], heights[2], heights[3])) + dot(w2, float4(heights[4], heights[5], heights[6], heights[7]));

		float3 blended = 0;
		float4 normalGloss = 0;
		float specPower = 0;
		float4 rmaos = 0;
		float total = 0;
		[unroll] for (uint k = 0; k < EM_TERRAIN_LAYERS; k++)
		{
			const float w = k < 4 ? w1[k & 3] : w2[k & 3];
			// The weight floor of the loaded land's layer blend.
			const float drawn = w > 0.01 ? w : 0.0;
			blended += diffuse[k].rgb * drawn;
			normalGloss += normals[k] * drawn;
			rmaos += rmaosLayers[k] * drawn;
			specPower += specPowers[k] * w;
			total += w;
		}
		[branch] if (total > 0.0)
		{
			// As loaded terrain: tinted by the vertex colour normalized by its largest channel.
			float3 albedo = blended / total;
			if (!SharedData::lodBlendingSettings.DisableTerrainVertexColors)
				albedo *= ColorManagement::SRGBToWorking(vertexColor / max(max(max(vertexColor.x, vertexColor.y), vertexColor.z), 1e-6));
			o.albedo = float4(TerrainVT::EncodeAlbedo(albedo), 1);
#if !defined(ENABLE_LL)
			// EncodeAlbedo under TRUE_PBR.
			if (pbr)
				o.albedo.rgb = TransferFunctions::LinearToGamma22(saturate(albedo));
#endif
			o.height = TerrainVT::EncodeHeight(height);
			// Toksvig, as TerrainVTBakePS: the averaged normal's shortening widens the highlight.
			normalGloss /= total;
			specPower /= total;
			const float normalLength = clamp(length(normalGloss.xyz * 2.0 - 1.0), 0.05, 1.0);
			[branch] if (pbr)
			{
				// Toksvig on the roughness, as TerrainVTBakePS bakes TruePBR land.
				rmaos /= total;
				const float alpha = rmaos.x * rmaos.x;
				rmaos.x = sqrt(sqrt(alpha * alpha + rcp(normalLength) - 1.0));
				o.normal = float4(normalGloss.xy, 0.0, saturate(normalGloss.w));
				o.rmaos = saturate(rmaos);
			}
			else
			{
				const float toksvig = normalLength / lerp(specPower, 1.0, normalLength);
				o.normal = float4(normalGloss.xy, TerrainVT::EncodeSpecPower(toksvig * specPower), normalGloss.w * (1.0 + toksvig * specPower) / (1.0 + specPower));
			}
		}
	}
	return o;
}
