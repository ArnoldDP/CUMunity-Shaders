#include "RadianceCascades/Common.hlsli"

Texture2D<float4> IrradianceAO : register(t0);
Texture2D<float4> DepthNormal : register(t1);
Texture2D<float3> HistoryStats : register(t2);

RWTexture2D<float4> OutIrradianceAO : register(u0);

static const float kConvergedFrames = 6.0;

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	if (any(dtid.xy >= WorkSize))
		return;

	const int2 pixel = (int2)dtid.xy;
	const float4 centre = IrradianceAO[pixel];
	const float4 dn = DepthNormal[pixel];
	const float blend = saturate((kConvergedFrames - HistoryStats[pixel].x) / (kConvergedFrames - 1.0));
	[branch] if (blend <= 0.0 || dn.x <= SharedData::CameraData.y || dn.x > 1e6)
	{
		OutIrradianceAO[pixel] = centre;
		return;
	}

	const float3 P = WorkToViewPosition(pixel + 0.5, dn.x);
	const float tolerance = max(dn.x * 0.02, 1.0);
	const int stride = blend > 0.5 ? 2 : 1;
	float3 sum = centre.rgb;
	float wsum = 1.0;
	[unroll] for (int dy = -2; dy <= 2; ++dy)
		[unroll] for (int dx = -2; dx <= 2; ++dx)
	{
		if (dx == 0 && dy == 0)
			continue;
		const int2 tap = pixel + int2(dx, dy) * stride;
		if (any(tap < 0) || any(tap >= (int2)WorkSize))
			continue;
		const float4 tdn = DepthNormal[tap];
		if (tdn.x <= SharedData::CameraData.y || tdn.x > 1e6)
			continue;
		const float3 Q = WorkToViewPosition(tap + 0.5, tdn.x);
		const float facing = saturate(dot(tdn.yzw, dn.yzw));
		const float facing2 = facing * facing;
		const float w = exp(-0.25 * (dx * dx + dy * dy)) * exp(-abs(dot(Q - P, dn.yzw)) / tolerance) * facing2 * facing2;
		sum += w * IrradianceAO[tap].rgb;
		wsum += w;
	}
	OutIrradianceAO[pixel] = float4(lerp(centre.rgb, sum / wsum, blend), centre.a);
}
