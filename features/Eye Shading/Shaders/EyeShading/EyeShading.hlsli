#ifndef EYE_SHADING_HLSLI
#define EYE_SHADING_HLSLI

namespace EyeShading
{
	static const float CorneaF0 = 0.025;
	static const float CorneaIor = 1.336;
	static const float IrisRadius = 0.165;
	static const float2 EyeballExtent = float2(0.5, 0.25);

	float2 GetEyeballOffset(float2 uv)
	{
		const float v = frac(uv.y);
		return float2(uv.x - 0.5, v - (v < 0.5 ? 0.245 : 0.745));
	}

	// Lashes and lid shadow share the eyeball's mesh and texture; only their near-zero gloss tells them apart.
	float GetCornea(float gloss)
	{
		return saturate(gloss * 1.2 - 0.2);
	}

	// The iris is recessed most at the pupil and level with the eyeball at its rim; the cornea bends the view towards it.
	float2 GetIrisUV(float2 uv, float3 viewDirection, float3x3 tbnTr, float gloss)
	{
		const float2 iris = GetEyeballOffset(uv) / IrisRadius;
		const float depth = SharedData::eyeShadingSettings.IrisDepth * saturate(1.0 - dot(iris, iris)) * GetCornea(gloss);
		const float2 viewTS = mul(tbnTr, viewDirection).xy;
		const float iorSquared = CorneaIor * CorneaIor;
		return uv - viewTS * (depth / sqrt(iorSquared - min(1.0, dot(viewTS, viewTS))));
	}

	float GetLidOcclusion(float2 uv)
	{
		const float lid = length(GetEyeballOffset(uv) / EyeballExtent);
		return lerp(1.0, 1.0 - SharedData::eyeShadingSettings.ScleraOcclusion, smoothstep(0.4, 1.0, lid));
	}

	float GetCorneaF0()
	{
		return CorneaF0 * SharedData::eyeShadingSettings.CorneaReflectance;
	}

	// Only the lights' highlights: an eye mirrors nothing but its own cubemap, so it never outshines the light on it.
	void ApplyCornea(inout MaterialProperties material)
	{
		material.CorneaRoughness = SharedData::eyeShadingSettings.CorneaRoughness;
		material.Glossiness = GetCornea(material.Glossiness);
	}
}

#endif
