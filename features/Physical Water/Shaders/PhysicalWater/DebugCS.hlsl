// Renders one cascade of the simulated surface into a displayable image for the
// feature's Debug section. Modes: 0 normal, 1 height, 2 Jacobian, 3 foam.

#include "PhysicalWater/Simulation.hlsli"

Texture2DArray<float4> Displacement : register(t0);
Texture2DArray<float4> Slope : register(t1);
RWTexture2D<unorm float4> DebugOut : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	const int4 location = int4(id.xy, DebugCascade, 0);
	const float4 displacement = Displacement.Load(location);
	const float4 slope = Slope.Load(location);

	float3 color;
	if (DebugMode == 0) {
		color = normalize(float3(-slope.xy, 1.0)) * 0.5 + 0.5;
	} else if (DebugMode == 1) {
		const float height = displacement.z / max(DebugScale, 1e-4);
		color = saturate(float3(height, abs(height) * 0.25, -height)) + 0.5 * saturate(1.0 - abs(height));
	} else if (DebugMode == 2) {
		// White at an undisturbed surface (J = 1), red where the surface folds (J <= 0)
		const float jacobian = displacement.w;
		color = jacobian > 0.0 ? lerp(float3(1, 0.4, 0), 1.0, saturate(jacobian)) : float3(1, 0, 0);
	} else {
		color = slope.w;
	}

	DebugOut[id.xy] = float4(color, 1.0);
}
