RWTexture2D<float> BlendedDepthTexture : register(u0);
#ifndef NO_DEPTH16
RWTexture2D<unorm float> BlendedDepthTexture16 : register(u1);
#endif

#ifdef REVERSE_Z
Texture2D<float> MainDepthTexture : register(t0);
#	if !defined(MERGE)
Texture2D<float> TerrainDepthTexture : register(t1);
#	endif
#else
Texture2D<unorm float> MainDepthTexture : register(t0);
#	if !defined(MERGE)
Texture2D<unorm float> TerrainDepthTexture : register(t1);
#	endif
#endif

[numthreads(8, 8, 1)] void main(uint3 DTid : SV_DispatchThreadID) {
#if defined(MERGE)
	// Read the accumulator through its UAV to avoid overlapping SRV/UAV bindings.
	float other = BlendedDepthTexture[DTid.xy];
#else
	float other = TerrainDepthTexture[DTid.xy];
#endif
#ifdef REVERSE_Z
	float mixedDepth = max(MainDepthTexture[DTid.xy], other);
#else
	float mixedDepth = min(MainDepthTexture[DTid.xy], other);
#endif
	BlendedDepthTexture[DTid.xy] = mixedDepth;
#ifndef NO_DEPTH16
	BlendedDepthTexture16[DTid.xy] = mixedDepth;
#endif
}
