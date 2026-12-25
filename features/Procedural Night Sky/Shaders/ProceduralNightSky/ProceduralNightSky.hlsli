// SPDX-License-Identifier: MIT AND (LicenseRef-GPL-3.0-with-Modding-Exception WITH GPL-3.0-linking-source-exception)
// Noise and star code adapted from WGSL-Generator, Copyright (c) 2026 NeaByteLab (MIT)

#ifndef PROCEDURAL_NIGHT_SKY_HLSLI
#define PROCEDURAL_NIGHT_SKY_HLSLI

namespace ProceduralNightSky
{
	static const float MaxStarRadius = 0.2;
	static const uint AuroraSteps = 8;
	static const float AuroraHeight = 1.1;
	static const float AuroraHorizonBend = 0.26;
	static const float AuroraArcSpacing = 1.7;
	static const float AuroraSheetThickness = 0.075;
	static const float AuroraHazeWidth = 0.5;
	static const float AuroraPeriod = 256.0;
	static const float3 GalaxyNormal = float3(0.72247, -0.0429, 0.69007);
	static const float3 GalaxyCore = float3(-0.68886, 0.0409, 0.72374);
	static const float3 GalaxyBinormal = float3(-0.05927, -0.99824, 0.0);
	static const float GalaxyReach = 0.52;
	static const uint GalaxySteps = 32;
	static const float GalaxyDepth = 2.6;
	static const float GalaxyLayerTop = 0.3;
	static const float3 GalaxyObserver = float3(-1.0, 0.0, 0.003);
	static const float GalaxyStarLength = 0.33;
	static const float GalaxyStarHeight = 0.04;
	static const float GalaxyDustLength = 0.5;
	static const float GalaxyDustHeight = 0.014;
	static const float GalaxyDustDensity = 3.0;
	static const float GalaxyArmCount = 4.0;
	static const float GalaxyArmWinding = 4.33;
	static const float GalaxyArmPhase = 2.4;
	static const float GalaxyArmSharpness = 3.0;
	static const float GalaxyDustLead = -0.6;
	static const float GalaxyBarAngle = 0.47;
	static const float3 GalaxyBarSize = float3(0.16, 0.07, 0.055);
	static const float GalaxyBulgeDensity = 15.0;
	static const float3 GalaxyOldColor = float3(1.0, 0.86, 0.68) * 0.6;
	static const float3 GalaxyYoungColor = float3(0.72, 0.82, 1.0);
	static const float3 GalaxyHiiColor = float3(0.6, 0.19, 0.25);
	static const float3 GalaxyBulgeColor = float3(1.0, 0.8, 0.58);
	static const float3 GalaxyReddening = float3(0.6, 0.78, 1.0);
	static const float3x3 GalaxyOctaveRotation = float3x3(0.0, 0.8, 0.6, -0.8, 0.36, -0.48, -0.6, -0.48, 0.64);
	static const float GalaxyNebulaCells = 48.0;
	static const float GalaxyClusterCells = 90.0;
	static const float3 GalaxyNebulaColor = float3(1.0, 0.42, 0.5);
	static const float3 GalaxyNebulaCoreColor = float3(0.75, 1.0, 0.95);
	static const float3 NeighbourDirection = float3(0.11217, -0.43583, 0.89302);
	static const float NeighbourRadius = 0.2;
	static const float NeighbourTilt = 0.42;
	static const float NeighbourAngle = 0.6;
	static const float NeighbourWinding = 3.2;
	static const float NeighbourReach = 0.965;

	float Hash12(float2 p)
	{
		float2 q = frac(p * float2(123.34, 456.21));
		q += dot(q, q + 45.32);
		return frac(q.x * q.y);
	}

	float2 Hash22(float2 p)
	{
		float3 q = frac(p.xyx * float3(0.1031, 0.1030, 0.0973));
		q += dot(q, q.yzx + 33.33);
		return frac((q.xx + q.yz) * q.zy);
	}

	float2 WrapCell(float2 cell)
	{
		return cell - AuroraPeriod * floor(cell / AuroraPeriod);
	}

	float2 NextWrappedCell(float2 wrapped)
	{
		float2 next = wrapped + 1.0;
		return next >= AuroraPeriod ? 0.0 : next;
	}

	float GradientNoise(float2 p)
	{
		float2 cell = floor(p);
		float2 offset = p - cell;
		float2 blend = offset * offset * offset * (offset * (offset * 6.0 - 15.0) + 10.0);

		float2 low = WrapCell(cell);
		float2 high = NextWrappedCell(low);
		float bottom = lerp(dot(Hash22(low) * 2.0 - 1.0, offset), dot(Hash22(float2(high.x, low.y)) * 2.0 - 1.0, offset - float2(1.0, 0.0)), blend.x);
		float top = lerp(dot(Hash22(float2(low.x, high.y)) * 2.0 - 1.0, offset - float2(0.0, 1.0)), dot(Hash22(high) * 2.0 - 1.0, offset - 1.0), blend.x);
		return lerp(bottom, top, blend.y);
	}

	float RibbonNoise(float x, float row)
	{
		float cell = floor(x);
		float blend = x - cell;
		blend = blend * blend * blend * (blend * (blend * 6.0 - 15.0) + 10.0);

		float low = WrapCell(cell).x;
		float high = NextWrappedCell(low).x;
		return lerp(Hash12(float2(low, row)), Hash12(float2(high, row)), blend);
	}

	float3 Hash33(float3 p)
	{
		p = frac(p * float3(0.1031, 0.1030, 0.0973));
		p += dot(p, p.yxz + 33.33);
		return frac((p.xxy + p.yxx) * p.zyx);
	}

	float GradientNoise3(float3 p)
	{
		float3 cell = floor(p);
		float3 offset = p - cell;
		float3 blend = offset * offset * offset * (offset * (offset * 6.0 - 15.0) + 10.0);

		float n000 = dot(Hash33(cell) * 2.0 - 1.0, offset);
		float n100 = dot(Hash33(cell + float3(1.0, 0.0, 0.0)) * 2.0 - 1.0, offset - float3(1.0, 0.0, 0.0));
		float n010 = dot(Hash33(cell + float3(0.0, 1.0, 0.0)) * 2.0 - 1.0, offset - float3(0.0, 1.0, 0.0));
		float n110 = dot(Hash33(cell + float3(1.0, 1.0, 0.0)) * 2.0 - 1.0, offset - float3(1.0, 1.0, 0.0));
		float n001 = dot(Hash33(cell + float3(0.0, 0.0, 1.0)) * 2.0 - 1.0, offset - float3(0.0, 0.0, 1.0));
		float n101 = dot(Hash33(cell + float3(1.0, 0.0, 1.0)) * 2.0 - 1.0, offset - float3(1.0, 0.0, 1.0));
		float n011 = dot(Hash33(cell + float3(0.0, 1.0, 1.0)) * 2.0 - 1.0, offset - float3(0.0, 1.0, 1.0));
		float n111 = dot(Hash33(cell + 1.0) * 2.0 - 1.0, offset - 1.0);

		float front = lerp(lerp(n000, n100, blend.x), lerp(n010, n110, blend.x), blend.y);
		float back = lerp(lerp(n001, n101, blend.x), lerp(n011, n111, blend.x), blend.y);
		return lerp(front, back, blend.z);
	}

	float GalaxyFbm(float3 p, uint octaves, float footprint)
	{
		float sum = 0.0;
		float amplitude = 0.5;
		float frequency = 1.0;
		for (uint i = 0; i < octaves; i++) {
			sum += GradientNoise3(p) * amplitude * saturate(1.5 - 2.0 * footprint * frequency);
			p = mul(GalaxyOctaveRotation, p) * 2.03 + 11.7;
			amplitude *= 0.5;
			frequency *= 2.03;
		}
		return sum;
	}

	float2 ToOctahedron(float3 direction)
	{
		direction /= abs(direction.x) + abs(direction.y) + abs(direction.z);
		float2 folded = (1.0 - abs(direction.yx)) * float2(direction.x >= 0.0 ? 1.0 : -1.0, direction.y >= 0.0 ? 1.0 : -1.0);
		return direction.z >= 0.0 ? direction.xy : folded;
	}

	float3 StarLayer(float2 uv, float cells, float density, float baseRadius, float pixelAngle, float twinkle, float timer)
	{
		float2 grid = uv * cells;
		float2 cell = floor(grid);
		float pick = Hash12(cell);
		float3 star = 0.0;
		if (pick <= density) {
			float2 seed = Hash22(cell);
			float radius = min(max(baseRadius, pixelAngle * cells * 0.9), MaxStarRadius);
			float2 offset = frac(grid) - 0.5 - (seed - 0.5) * (0.9 - 2.0 * MaxStarRadius);
			float falloff = saturate(1.0 - length(offset) / radius);
			if (falloff > 0.0) {
				float rank = 1.0 - pick / density;
				float magnitude = rank * rank * rank * rank;
				float flicker = 1.0 + twinkle * sin(timer * (1.5 + 4.0 * seed.y) + seed.x * 6.2831853);
				float area = baseRadius * baseRadius / (radius * radius);

				float colorPick = Hash12(cell + float2(123.4, 567.8));
				float3 color = colorPick > 0.8 ? float3(0.6, 0.8, 1.0) : (colorPick < 0.2 ? float3(1.0, 0.9, 0.7) : float3(1.0, 1.0, 1.0));
				star = color * (pow(falloff, 6.0) * 2.5 + falloff * falloff * 0.5) * magnitude * flicker * area;
			}
		}
		return star;
	}

	float3 Stars(float3 direction, float pixelAngle, float twinkle, float timer, float3 density)
	{
		float2 uv = ToOctahedron(direction);
		float3 stars = StarLayer(uv, 200.0, min(0.5 * density.x, 0.95), 0.09, pixelAngle, twinkle, timer) * 0.6;
		stars += StarLayer(uv + float2(5.4, 2.7), 110.0, min(0.4 * density.y, 0.95), 0.06, pixelAngle, twinkle, timer);
		stars += StarLayer(uv + float2(1.9, 8.4), 55.0, min(0.2 * density.z, 0.95), 0.035, pixelAngle, twinkle, timer) * 2.0;
		return stars;
	}

	struct GalaxyStyle
	{
		float exposure;
		float contrast;
		float saturation;
		float dust;
		float filaments;
		float sharpness;
		float hii;
		float nebulae;
		float clusters;
		float concentration;
		bool neighbour;
	};

	GalaxyStyle GetGalaxyStyle(uint style)
	{
		GalaxyStyle result;
		result.exposure = 0.35;
		result.contrast = 0.6;
		result.saturation = 1.0;
		result.dust = 1.0;
		result.filaments = 0.6;
		result.sharpness = 0.5;
		result.hii = 1.0;
		result.nebulae = 0.6;
		result.clusters = 0.6;
		result.concentration = 1.0;
		result.neighbour = style == 2;
		if (style == 1) {
			result.exposure = 0.5;
			result.contrast = 0.72;
			result.saturation = 1.9;
			result.dust = 1.35;
			result.filaments = 1.0;
			result.sharpness = 1.0;
			result.hii = 2.2;
			result.nebulae = 1.4;
			result.clusters = 1.0;
			result.concentration = 1.4;
		}
		return result;
	}

	float3 GalaxyTone(float3 light, GalaxyStyle style)
	{
		float luminance = max(dot(light, float3(0.2126, 0.7152, 0.0722)), 1e-6);
		float3 chroma = max(lerp(1.0, light / luminance, style.saturation), 0.0);
		return chroma * pow(luminance * style.exposure, style.contrast);
	}

	float GalaxyBand(float3 direction)
	{
		float latitude = asin(clamp(dot(direction, GalaxyNormal), -1.0, 1.0));
		float toCore = saturate(dot(direction, GalaxyCore) * 0.5 + 0.5);
		float width = 0.16 + 0.12 * toCore;
		return exp(-latitude * latitude / (width * width)) * (0.7 + 0.5 * toCore);
	}

	float GalacticDistanceSq(float longitude, float latitude, float centerLongitude, float centerLatitude)
	{
		float dl = longitude - centerLongitude;
		dl -= 6.2831853 * round(dl / 6.2831853);
		dl *= cos(latitude);
		float db = latitude - centerLatitude;
		return dl * dl + db * db;
	}

	float3 GalaxyNebulae(float3 direction, float longitude, float latitude, float pixelAngle)
	{
		float cellWidth = 6.2831853 / GalaxyNebulaCells;
		float baseCell = floor(longitude / cellWidth);
		float3 light = 0.0;
		for (int k = -1; k <= 1; k++) {
			float cell = baseCell + float(k);
			float wrapped = cell - GalaxyNebulaCells * floor(cell / GalaxyNebulaCells);
			float2 pick = Hash22(float2(wrapped, 13.1));
			float2 shape = Hash22(float2(wrapped, 71.7));
			float radius = cellWidth * (0.16 + 0.3 * shape.y);
			float d2 = GalacticDistanceSq(longitude, latitude, (cell + 0.25 + 0.5 * pick.y) * cellWidth, (shape.x - 0.5) * 0.1);
			[branch] if (pick.x < 0.5 && d2 < 4.0 * radius * radius)
			{
				float scale = 2.5 / radius;
				float billow = GalaxyFbm(direction * scale + wrapped * 3.7, 4, pixelAngle * scale * 2.0);
				float glow = exp(-d2 / (radius * radius));
				float body = glow * saturate(0.35 + 1.8 * billow);
				float core = exp(-d2 / (0.05 * radius * radius));
				light += (GalaxyNebulaColor * body + GalaxyNebulaCoreColor * core * 0.8) * (0.6 + 1.6 * pick.x);
			}
		}
		return light;
	}

	float3 GalaxyClusters(float2 starUv, float longitude, float latitude, float pixelAngle)
	{
		float cellWidth = 6.2831853 / GalaxyClusterCells;
		float baseCell = floor(longitude / cellWidth);
		float mask = 0.0;
		float3 glow = 0.0;
		for (int k = -1; k <= 1; k++) {
			float cell = baseCell + float(k);
			float wrapped = cell - GalaxyClusterCells * floor(cell / GalaxyClusterCells);
			float2 pick = Hash22(float2(wrapped, 29.3));
			float2 shape = Hash22(float2(wrapped, 47.9));
			float radius = cellWidth * (0.1 + 0.22 * shape.y);
			float d2 = GalacticDistanceSq(longitude, latitude, (cell + 0.25 + 0.5 * pick.y) * cellWidth, (shape.x - 0.5) * 0.22);
			float profile = pick.x < 0.45 ? exp(-d2 / (radius * radius)) : 0.0;
			mask = max(mask, profile);
			glow += lerp(GalaxyYoungColor, GalaxyBulgeColor, shape.x) * profile * 0.12;
		}
		float3 stars = 0.0;
		[branch] if (mask > 0.02)
			stars = StarLayer(starUv + float2(8.1, 4.6), 1400.0, 0.95, 0.045, pixelAngle, 0.0, 0.0) * mask * 2.5;
		return glow + stars;
	}

	float3 NeighbourGalaxy(float3 direction, float pixelAngle, float dustAmount, GalaxyStyle style)
	{
		float3 light = 0.0;
		float facing = dot(direction, NeighbourDirection);
		[branch] if (facing > NeighbourReach)
		{
			float3 axisX = normalize(cross(NeighbourDirection, float3(0.0, 0.0, 1.0)));
			float3 axisY = cross(NeighbourDirection, axisX);
			float2 plane = float2(dot(direction, axisX), dot(direction, axisY)) / facing;
			float2 turn = float2(cos(NeighbourAngle), sin(NeighbourAngle));
			plane = float2(plane.x * turn.x - plane.y * turn.y, plane.x * turn.y + plane.y * turn.x);
			float2 disk = float2(plane.x, plane.y / NeighbourTilt) / NeighbourRadius;
			float radius = length(disk);
			float footprint = pixelAngle / (NeighbourRadius * NeighbourTilt);

			float warp = GalaxyFbm(float3(disk * 2.0, 4.2), 4, footprint * 2.0);
			float spiral = atan2(disk.y, disk.x) - log(max(radius, 1e-3)) * NeighbourWinding;
			float inner = smoothstep(0.05, 0.25, radius);
			float arms = pow(0.5 + 0.5 * cos(2.0 * spiral + warp * 2.0), 3.0) * inner;
			float dustArms = pow(0.5 + 0.5 * cos(2.0 * spiral + warp * 2.0 - 0.8), 6.0) * inner;
			float knots = smoothstep(0.2, 0.5, GalaxyFbm(float3(disk * 12.0, 9.1), 3, footprint * 12.0)) * arms;
			float body = exp(-radius / 0.24) * smoothstep(1.2, 0.6, radius + 0.25 * warp);
			float bulge = 2.5 * exp(-length(float2(disk.x, disk.y * NeighbourTilt / 0.7)) / 0.06);

			float nearSide = smoothstep(0.2, -0.4, disk.y);
			float3 absorb = exp(-dustArms * body * (0.5 + 2.0 * nearSide) * 2.5 * dustAmount * style.dust * GalaxyReddening);
			float3 emission = (GalaxyOldColor + GalaxyYoungColor * arms * 1.3 + GalaxyHiiColor * knots * 2.0 * style.hii) * body + GalaxyBulgeColor * bulge;
			light = GalaxyTone(emission * absorb * 1.5, style) * smoothstep(NeighbourReach, NeighbourReach + 0.01, facing);
		}
		return light;
	}

	struct GalaxySample
	{
		float3 light;
		float3 transmittance;
	};

	GalaxySample Galaxy(float3 direction, float pixelAngle, float dustAmount, GalaxyStyle style)
	{
		GalaxySample galaxy;
		galaxy.light = 0.0;
		galaxy.transmittance = 1.0;

		float s = dot(direction, GalaxyNormal);
		float latitude = asin(clamp(s, -1.0, 1.0));
		[branch] if (abs(latitude) < GalaxyReach)
		{
			float3 ray = float3(dot(direction, GalaxyCore), dot(direction, GalaxyBinormal), s);
			float3 p = direction + GalaxyNormal * s * 1.5;
			float footprint = pixelAngle * 2.5;

			float3 warp = float3(GradientNoise3(p * 3.0 + 31.0), GradientNoise3(p * 3.0 + 57.0), GradientNoise3(p * 3.0 + 83.0));
			float3 q = p * 3.0 + warp * 0.6;
			float nearDust = saturate(0.55 + 1.8 * GalaxyFbm(q * 0.8, 4, footprint * 2.4));
			float farDust = saturate(0.5 + 2.0 * GalaxyFbm(q * 3.0 + 3.1, 5, footprint * 9.0));
			float lanes = saturate(1.0 - 3.0 * abs(GalaxyFbm(q * 1.6 + 7.7, 4, footprint * 4.8)));
			lanes *= lanes;
			lanes *= lanes * saturate(1.5 - 19.5 * footprint) * smoothstep(0.1, 0.5, nearDust);
			nearDust = saturate(lerp(nearDust, smoothstep(0.3, 0.7, nearDust), style.sharpness) + lanes * style.filaments);
			farDust = lerp(farDust, smoothstep(0.25, 0.75, farDust), style.sharpness);
			float clouds = GalaxyFbm(p * 7.0, 5, footprint * 7.0);
			float knots = GalaxyFbm(p * 23.0 + 5.3, 3, footprint * 23.0);
			float grain = 0.5 * GradientNoise3(p * 71.0 + 9.1) * saturate(1.5 - 2.0 * footprint * 71.0);
			float starClouds = pow(clamp(0.45 + 1.6 * clouds + 0.6 * knots, 0.0, 1.8), 1.6) * (1.0 + 0.6 * grain);
			float hii = smoothstep(0.18, 0.4, GalaxyFbm(q * 6.0 + 17.0, 3, footprint * 18.0));
			float3 youngColor = GalaxyYoungColor + GalaxyHiiColor * hii * style.hii;

			float tMax = min(GalaxyDepth, GalaxyLayerTop / max(abs(s), 0.02));
			float2 barAxis = float2(cos(GalaxyBarAngle), sin(GalaxyBarAngle));
			float3 transmittance = 1.0;
			float3 light = 0.0;
			for (uint i = 0; i < GalaxySteps; i++) {
				float u = (float(i) + 0.5) / float(GalaxySteps);
				float t = tMax * u * u;
				float dt = 2.0 * tMax * u / float(GalaxySteps);
				float3 x = GalaxyObserver + ray * t;

				float radius = max(length(x.xy), 1e-3);
				float spiral = atan2(x.y, x.x) - log(radius) * GalaxyArmWinding;
				float crest = pow(0.5 + 0.5 * cos(GalaxyArmCount * spiral + GalaxyArmPhase), GalaxyArmSharpness) * smoothstep(0.25, 0.55, radius);
				float dustCrest = pow(0.5 + 0.5 * cos(GalaxyArmCount * spiral + GalaxyArmPhase + GalaxyDustLead), GalaxyArmSharpness);

				float scaleHeight = GalaxyStarHeight * (1.0 + 0.5 * max(radius - 1.0, 0.0));
				float starSech = 1.0 / cosh(x.z / scaleHeight);
				float dustSech = 1.0 / cosh(x.z / GalaxyDustHeight);
				float disk = exp((1.0 - radius) / GalaxyStarLength) * starSech * starSech * smoothstep(0.12, 0.4, radius) * smoothstep(2.0, 1.5, radius);

				float2 barPlane = float2(dot(x.xy, barAxis), dot(x.xy, float2(-barAxis.y, barAxis.x)));
				float bulge = GalaxyBulgeDensity * exp(-length(float3(barPlane / GalaxyBarSize.xy, x.z / GalaxyBarSize.z)));

				float clump = lerp(nearDust, farDust, saturate(t * 3.0));
				float dust = GalaxyDustDensity * dustAmount * style.dust * exp((1.0 - radius) / GalaxyDustLength) * dustSech * dustSech * (0.55 + 0.9 * dustCrest) * smoothstep(0.08, 0.3, radius) * clump * clump * 2.2;

				float unresolved = saturate(t * 4.0);
				unresolved *= unresolved;
				float3 emission = (GalaxyOldColor * disk + youngColor * disk * crest * 1.2) * lerp(1.0, starClouds, saturate(t * 2.0)) + GalaxyBulgeColor * bulge;

				float3 depth = dust * dt * GalaxyReddening;
				light += transmittance * exp(-0.5 * depth) * emission * unresolved * dt;
				transmittance *= exp(-depth);
			}

			float fade = smoothstep(GalaxyReach, GalaxyReach - 0.07, abs(latitude));
			float luminance = max(dot(light, float3(0.2126, 0.7152, 0.0722)), 1e-6);
			float shaped = pow(luminance * style.exposure, style.contrast);
			float2 starUv = ToOctahedron(direction);
			float3 denseStars = StarLayer(starUv + float2(3.3, 7.1), 520.0, 0.75, 0.05, pixelAngle, 0.0, 0.0) * saturate(shaped * 1.5) * min(starClouds, 1.2) * 0.8;

			float longitude = atan2(ray.y, ray.x);
			float featureScale = 0.35 + shaped;
			float3 features = 0.0;
			[branch] if (style.nebulae > 0.0)
				features += GalaxyNebulae(direction, longitude, latitude, pixelAngle) * style.nebulae * 0.5;
			[branch] if (style.clusters > 0.0)
				features += GalaxyClusters(starUv, longitude, latitude, pixelAngle) * style.clusters;
			features *= featureScale * sqrt(transmittance);

			galaxy.transmittance = lerp(1.0, sqrt(transmittance), fade);
			galaxy.light = (GalaxyTone(light, style) + denseStars + features) * fade;
		}
		return galaxy;
	}

	float3 ShootingStar(float3 view, float pixelAngle, float3 head, float3 tail, float width)
	{
		float3 axis = head - tail;
		float along = saturate(dot(view - tail, axis) / max(dot(axis, axis), 1e-8));
		float3 offset = view - lerp(tail, head, along);
		float taperedWidth = width * (0.2 + 0.8 * along);
		float radius = max(taperedWidth, pixelAngle);
		float core = exp(-dot(offset, offset) / (radius * radius)) * taperedWidth / radius;
		return lerp(float3(1.0, 0.62, 0.35), float3(0.85, 0.95, 1.0), along) * core * along * along;
	}

	float AuroraFold(float2 p, float timer)
	{
		float2 drift = float2(timer * 0.021, -timer * 0.009);
		float2 warp = float2(GradientNoise(p * 0.23 + drift.yx + 31.0), GradientNoise(p * 0.23 - drift + 57.0));
		float broad = GradientNoise(p * 0.31 + drift + warp * 0.35);
		float curl = GradientNoise(p * 0.83 + float2(-timer * 0.033, timer * 0.017 + 9.0) + warp * 0.5);
		float ripple = GradientNoise(p * 2.1 + float2(timer * 0.05, 21.0));
		return broad * 3.4 + curl * 1.1 + ripple * 0.3;
	}

	float3 Aurora(float3 view, float timer, float3 lowColor, float3 highColor)
	{
		float2 plane = view.xy / (view.z + AuroraHorizonBend);
		float foldLow = AuroraFold(plane, timer);
		float foldHigh = AuroraFold(plane * (1.0 + AuroraHeight), timer);

		// Each step stands for a slice of altitude: the sheet is widened by how far it moves across the slice and the
		// height profile is averaged over it, so the sum needs no dither and has no grain
		float stepSize = 1.0 / float(AuroraSteps);
		float stepLength = abs(plane.y * AuroraHeight + foldHigh - foldLow) * stepSize;
		float spread = sqrt(AuroraSheetThickness * AuroraSheetThickness + stepLength * stepLength);
		// Rays finer than the distance a slice travels along the curtain would alias into stripes, so they fade to their mean
		float alongStep = (plane.x * AuroraHeight + 0.6 * (foldHigh - foldLow)) * stepSize;
		alongStep = sqrt(alongStep * alongStep + 0.04 * stepLength * stepLength);
		float3 detail = saturate(1.8 - alongStep * float3(6.5, 13.7, 29.0) * 2.4);

		float3 glow = 0.0;
		for (uint i = 0; i < AuroraSteps; i++) {
			float sliceLow = float(i) * stepSize;
			float altitude = sliceLow + 0.5 * stepSize;
			float2 p = plane * (1.0 + altitude * AuroraHeight);
			float fold = lerp(foldLow, foldHigh, altitude);

			float phase = (p.y + fold + timer * 0.012) / AuroraArcSpacing;
			float arc = floor(phase + 0.5);
			float offset = (phase - arc) * AuroraArcSpacing;
			float sheet = exp(-offset * offset / (spread * spread)) * 2.2 * AuroraSheetThickness / spread;
			float haze = exp(-offset * offset / (AuroraHazeWidth * AuroraHazeWidth)) * 0.2;
			// Each arc has its own pattern, so it has to reach zero where the nearest arc changes
			float window = smoothstep(0.5, 0.36, abs(phase - arc));

			float along = p.x + fold * 0.6 + arc * 17.3;
			float presence = 0.42 + 0.58 * smoothstep(-0.12, 0.2, GradientNoise(float2(along * 0.17 + timer * 0.013, arc * 3.7 + 40.0)));
			float pulse = 0.8 + 0.4 * RibbonNoise(along * 0.45 - timer * 0.09, arc + 50.0);
			float base = 0.03 + 0.16 * RibbonNoise(along * 0.9 + timer * 0.04, arc + 60.0);
			float rays = 0.5;
			float strands = 0.5;
			float fine = 0.5;
			// detail falls with frequency, so a faded layer means every finer one is faded too
			[branch] if (detail.x > 0.0)
			{
				rays = lerp(0.5, RibbonNoise(along * 6.5 + timer * 0.21, arc + 70.0), detail.x);
				[branch] if (detail.y > 0.0)
				{
					strands = lerp(0.5, RibbonNoise(along * 13.7 - timer * 0.33, arc + 75.0), detail.y);
					[branch] if (detail.z > 0.0)
						fine = lerp(0.5, RibbonNoise(along * 29.0 - timer * 0.47, arc + 80.0), detail.z);
				}
			}
			float streak = 0.12 + 1.5 * rays * rays * rays + 0.5 * strands * strands * (0.25 + rays) + 0.7 * fine * fine * fine * (0.3 + rays);

			// Brighter rays reach higher
			float falloff = 3.6 / (0.7 + 0.6 * rays);
			float from = max(sliceLow - base, 0.0);
			float to = max(sliceLow + stepSize - base, 0.0);
			float profile = (exp(-from * falloff) - exp(-to * falloff)) / (falloff * stepSize);
			float lift = 0.5 * (from + to);
			glow += lerp(lowColor, highColor * 0.75, saturate(lift * 1.9)) * (sheet + haze) * window * presence * pulse * streak * profile;
		}

		float slant = sqrt(1.0 + dot(plane, plane));
		return glow * slant * smoothstep(0.0, 0.2, view.z) / float(AuroraSteps);
	}

	float4 ToAdditiveBlend(float3 emitted, float radianceLimit)
	{
		emitted = max(emitted, 0.0);
		float peak = max(emitted.x, max(emitted.y, emitted.z));
		float4 result = 0.0;
		if (peak > 0.0) {
			float alpha = clamp(peak / max(radianceLimit, 1.0), 1.0 / 256.0, 1.0);
			result = float4(emitted / alpha, alpha);
		}
		return result;
	}

	float3 EvaluateAurora(float3 view)
	{
		const SharedData::ProceduralNightSkySettings settings = SharedData::proceduralNightSkySettings;

		float3 lowColor = ColorManagement::SRGBToWorking(settings.auroraLowColor);
		float3 highColor = ColorManagement::SRGBToWorking(settings.auroraHighColor);
		return Aurora(view, settings.auroraTime, lowColor, highColor) * settings.auroraIntensity;
	}

	float4 Shade(float3 starDirection, float3 view, float pixelAngle, float3 starTint, float horizon)
	{
		const SharedData::ProceduralNightSkySettings settings = SharedData::proceduralNightSkySettings;

		GalaxyStyle galaxyStyle = GetGalaxyStyle(settings.galaxyStyle);
		bool proceduralGalaxy = settings.galaxyProcedural != 0 && settings.galaxyIntensity > 0.0;

		float3 starDensity = 1.0;
		[branch] if (proceduralGalaxy)
		{
			float concentration = galaxyStyle.concentration * saturate(settings.galaxyIntensity);
			starDensity = 1.0 + concentration * (float3(1.6, 1.0, 0.4) * GalaxyBand(starDirection) - float3(0.25, 0.15, 0.05));
		}

		float3 starLight = 0.0;
		[branch] if (settings.starIntensity > 0.0)
			starLight = Stars(starDirection, pixelAngle, settings.starTwinkle, SharedData::Timer, starDensity) * settings.starIntensity;

		float3 galaxyLight = 0.0;
		[branch] if (proceduralGalaxy)
		{
			GalaxySample galaxy = Galaxy(starDirection, pixelAngle, settings.galaxyDust, galaxyStyle);
			starLight *= galaxy.transmittance;
			galaxyLight = galaxy.light;
			[branch] if (galaxyStyle.neighbour)
				galaxyLight += NeighbourGalaxy(starDirection, pixelAngle, settings.galaxyDust, galaxyStyle);
			galaxyLight *= settings.galaxyIntensity;
		}

		[branch] if (settings.shootingStarIntensity > 0.0)
			starLight += ShootingStar(view, pixelAngle, settings.shootingStarHead, settings.shootingStarTail, settings.shootingStarWidth) * settings.shootingStarIntensity;

		float3 emitted = (ColorManagement::SRGBToWorking(starLight) + ColorManagement::SRGBToWorking(galaxyLight)) * starTint;
		return ToAdditiveBlend(emitted * horizon, settings.radianceLimit);
	}
}

#endif
