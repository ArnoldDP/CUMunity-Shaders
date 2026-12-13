// Copies the planar mirror's render into the mirror the water reads, with its coverage in alpha: texels the render drew
// keep their colour at full coverage; the rest, the sky the render leaves out and the rows below the view's, are cleared
// to none, so the water reads the cubemaps there. Colour is premultiplied by coverage, so the mips built after blend the
// edges of what the render drew softly into the cubemaps. Mirrors WaterMirror::CoverageCB and ResolvePlanar.

cbuffer CoverageCB : register(b0)
{
	uint Width;  // texels of the mirror's top mip
	uint Height;
	uint Rows;       // rows the view rendered, from the top
	float FarDepth;  // the depth the render's depth is cleared to, where it draws nothing
};

Texture2D<float4> Scene : register(t0);
Texture2D<float> Depth : register(t1);
RWTexture2D<float4> Mirror : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	if (id.x >= Width || id.y >= Height)
		return;
	const bool drawn = id.y < Rows && abs(Depth[id.xy] - FarDepth) > 1e-6;
	Mirror[id.xy] = drawn ? float4(Scene[id.xy].rgb, 1.0) : 0.0;
}
