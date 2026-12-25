Texture2D<float4> Accumulation : register(t0);
Texture2D<float4> Revealage : register(t1);

float4 VSMain(uint vertexID : SV_VertexID) : SV_Position
{
	float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
	return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position) : SV_Target
{
	int3 texel = int3(position.xy, 0);
	float4 revealage = Revealage.Load(texel);
	float transmittance = saturate(revealage.a);
	if (transmittance >= 1.0 && all(revealage.rgb <= 0.0))
		discard;
	float4 accumulation = Accumulation.Load(texel);
	float3 color = accumulation.rgb / max(accumulation.a, 1e-7) * (1.0 - transmittance) + revealage.rgb;
	return float4(color, transmittance);
}
