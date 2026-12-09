// Vertex output of the water techniques Physical Water draws through its hull and domain stages
// (PhysicalWater/Tessellation.hlsl): the surface techniques (SPECULAR at every light count, UNDERWATER)
// and STENCIL. Water.hlsl's vertex and pixel shaders and the tessellation stages all use this one
// definition, so their signatures always link.
//
// Every water vertex shader of a technique writes the full set, because one pixel shader serves all of
// the technique's flag combinations (PhysicalWater/WaterSurface.hlsli); members a flag combination does
// not use stay zero.

#ifndef PHYSICAL_WATER_VERTEX_HLSLI
#define PHYSICAL_WATER_VERTEX_HLSLI

struct VS_OUTPUT
{
	float4 HPosition : SV_POSITION0;
#if defined(STENCIL)
	float4 WorldPosition : POSITION1;
	float4 PreviousWorldPosition : POSITION2;
	// How far the domain stage moved this point from the rest surface, game units; zero without tessellation
	float3 SurfaceOffset : TEXCOORD6;
#else
#	if !defined(UNIFIED_WATER)
	float4 FogParam : COLOR0;
#	endif
	float4 WPosition : TEXCOORD0;
	float4 TexCoord1 : TEXCOORD1;
	float4 TexCoord2 : TEXCOORD2;
	float4 TexCoord3 : TEXCOORD3;
	nointerpolation float2 TexCoord4 : TEXCOORD4;
	float4 MPosition : TEXCOORD5;
	// How far the domain stage moved this point from the rest surface, game units; zero without tessellation.
	// The simulation's textures are indexed by the rest position (WPosition - SurfaceOffset).
	float3 SurfaceOffset : TEXCOORD6;
#endif
	float4 NormalsScale : TEXCOORD8;
};

#endif  // PHYSICAL_WATER_VERTEX_HLSLI
