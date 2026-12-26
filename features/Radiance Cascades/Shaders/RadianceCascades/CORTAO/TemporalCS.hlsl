#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "RadianceCascades/Common.hlsli"

Texture2D<uint> Packed : register(t0);
Texture2D<unorm float4> BentNormalOcclusion : register(t1);
Texture2D<float4> History : register(t2);
Texture2D<float2> MotionVectors : register(t3);

RWTexture2D<float4> OutOcclusionDepthNormal : register(u0);  // x: AO, y: view depth, zw: world-space bent normal

static const float kMaxStoredDepth = 65000.0;

float4 LoadCurrent(int2 pixel)
{
	const float4 packed = BentNormalOcclusion[pixel];
	return float4((packed.xyz * 2.0 - 1.0) * float3(1, 1, -1), packed.w);
}

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	if (any(dtid.xy >= FullSize))
		return;

	const float viewZ = asfloat(Packed[dtid.xy]);
	if (viewZ == 0.0) {
		OutOcclusionDepthNormal[dtid.xy] = float4(1, 0, 0, 0);
		return;
	}

	const float4 current = LoadCurrent(dtid.xy);
	float4 lowest = current;
	float4 highest = current;
	[unroll] for (int dy = -1; dy <= 1; ++dy)
		[unroll] for (int dx = -1; dx <= 1; ++dx)
	{
		const int2 tap = (int2)dtid.xy + int2(dx, dy);
		if (all((uint2)tap < FullSize) && Packed[tap] != 0u) {
			const float4 neighbour = LoadCurrent(tap);
			lowest = min(lowest, neighbour);
			highest = max(highest, neighbour);
		}
	}

	const float2 uv = (dtid.xy + 0.5) / (float2)FullSize;
	const float2 prevUV = uv + MotionVectors[dtid.xy];
	float4 history = 0;
	float confidence = 0;
	[branch] if (DetailAOHistory > 0 && all(prevUV >= 0) && all(prevUV <= 1))
	{
		const float3 P = float3((NDCToViewMul * uv + NDCToViewAdd) * viewZ, viewZ);
		const float3 prevWS = FrameBuffer::ViewToWorld(P) + FrameBuffer::CameraPosAdjust.xyz - FrameBuffer::CameraPreviousPosAdjust.xyz;
		const float stillZ = min(mul(FrameBuffer::CameraPreviousViewProjUnjittered, float4(prevWS, 1)).w, kMaxStoredDepth);
		const float storedZ = min(viewZ, kMaxStoredDepth);
		const float tolerance = max(storedZ * 0.05, 1.0);
		const float2 prevPos = prevUV * FullSize - 0.5;
		const int2 base = (int2)floor(prevPos);
		const float2 f = prevPos - base;
		[unroll] for (uint k = 0; k < 4; ++k)
		{
			const int2 tap = base + int2(k & 1, k >> 1);
			const float4 previous = History[tap];
			const float change = min(abs(previous.y - storedZ), abs(previous.y - stillZ));
			float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
			w *= saturate(1.0 - change / tolerance);
			w = all((uint2)tap < FullSize) && previous.y > 0 ? w : 0.0;
			history += w * float4(GBuffer::DecodeNormal(previous.zw), previous.x);
			confidence += w;
		}
	}

	float4 result = current;
	if (confidence > 1e-3) {
		const float4 previous = float4(FrameBuffer::WorldToView(history.xyz, false), history.w) / confidence;
		result = lerp(current, clamp(previous, lowest, highest), DetailAOHistory * saturate(confidence * 2.0));
	}
	const float3 bentNormal = normalize(FrameBuffer::ViewToWorld(result.xyz, false));
	OutOcclusionDepthNormal[dtid.xy] = float4(result.w, min(viewZ, kMaxStoredDepth), GBuffer::EncodeNormal(bentNormal));
}
