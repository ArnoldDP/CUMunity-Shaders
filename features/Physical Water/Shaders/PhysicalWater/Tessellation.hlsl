// Hull and domain stages that displace Physical Water's surface with the simulated waves.
//
// PhysicalWater::ApplyDrawState routes the surface techniques (SPECULAR at every light count,
// UNDERWATER) and STENCIL through these stages; PhysicalWater/WaterVertex.hlsli defines their vertex
// output. The game's vertex shader still runs. The hull stage subdivides each triangle by its size on
// screen, and the domain stage moves every point of the rest surface x0 to x0 + lambda D(x0) and lifts it
// by h(x0) (Tessendorf, "Simulating Ocean Water", 2001), reading the cascades the simulation wrote. In the
// shallows the cascades give way to the waves coming ashore (PhysicalWater/ShoreWaves.hlsli), which turn, grow
// and break over the terrain around the camera; beyond the terrain the shore waves are solved over, the cascades
// shrink with the depth of the scene behind the water instead. Frozen water carries no waves at all
// (PhysicalWater/IceCalm.hlsli).
//
// Clip positions are affine in world positions, so the domain stage interpolates the vertex outputs and
// adds the displacement through the transforms the vertex shader used: the draw's World and WorldViewProj,
// which ApplyDrawState binds to the domain stage at b2. The per-frame buffer at b12 supplies only what turning
// the camera leaves unchanged (the camera position, the projection, and the lengths of view-projection rows),
// so a per-frame buffer written at a different point in the frame than the draw's own matrices cannot move
// the displaced surface while the camera turns.
//
// Points shared by two patches must land in the same place or the surface cracks: every value here is
// a function of the point's interpolated position alone, and `precise` keeps the arithmetic in order.

#include "Common/FrameBuffer.hlsli"
#include "PhysicalWater/IceCalm.hlsli"
#include "PhysicalWater/PhysicalWater.hlsli"
#include "PhysicalWater/ShoreWaves.hlsli"
#include "PhysicalWater/WaterVertex.hlsli"

// Mirrors PhysicalWater::TessellationCB
cbuffer TessellationCB : register(b0)
{
	float TrianglePixels;  // target on-screen length of a tessellated edge, pixels
	float MinSpacing;      // finest vertex spacing, game units
	float RenderHeight;    // render target height, pixels
	float FadeStart;       // camera distance where displacement starts to fade, game units
	float FadeEnd;         // camera distance where it is gone and tessellation stops
	float ShoreDepth;      // beyond the shore waves' field, water depth over which waves grow to full height, game units; 0 turns it off
	float MaxHorizontal;   // bound on the horizontal displacement, game units, for culling
	float MaxVertical;     // bound on the vertical displacement, game units
	uint PreviousValid;    // PreviousDisplacement holds last frame's waves
	float3 Pad0;
};

#if defined(DOMAINSHADER)
// Mirrors PhysicalWater::DrawCB
cbuffer DrawCB : register(b1)
{
	float4 WaveHeight;  // xyz = the water body's share of each cascade's displacement, as PhysicalWater::GetSurface weights its heights
	float4 Shore;       // the water body's shore waves, as PhysicalWater::Shore; w = their phase last frame
};

// Mirrors the vertex shader's PerGeometry in Water.hlsl: the draw's own transforms
cbuffer PerGeometry : register(b2)
{
	row_major float4x4 World : packoffset(c0);          // model to camera-relative world
	row_major float4x4 PreviousWorld : packoffset(c4);  // unused here; keeps the layout
	row_major float4x4 WorldViewProj : packoffset(c8);  // model to clip, with the frame's jitter
};
#endif

Texture2DArray<float4> Displacement : register(t0);          // xy = horizontal, z = height, metres (FFTCS.hlsl)
Texture2DArray<float4> PreviousDisplacement : register(t1);  // last frame's, for STENCIL's motion vectors
Texture2D<float> SceneDepth : register(t2);                  // opaque depth before water
Texture2D<float4> ShoreFieldTexture : register(t3);          // travel times to the shore (ShoreWavesCS.hlsl)
SamplerState DisplacementSampler : register(s0);             // linear, wrapping

static const float kTexels = 256.0;           // Mirrors PhysicalWater::kSize
static const float kMaxTessellation = 64.0;   // D3D11 limit
static const float kCameraClearance = 20.0;   // gap kept between the camera and the surface, game units
static const float kCameraDuckInner = 96.0;   // horizontal distance from the camera where the gap holds in full
static const float kCameraDuckOuter = 512.0;  // ... and where waves are left alone

#if defined(STENCIL)
#	define SURFACE_POSITION WorldPosition
#else
#	define SURFACE_POSITION WPosition
#endif

struct PatchConstants
{
	float Edges[3] : SV_TessFactor;
	float Inside : SV_InsideTessFactor;
};

/** Pixels covered by one game unit at one game unit from the camera. */
float PixelScale()
{
	return length(FrameBuffer::CameraViewProj[1].xyz) * 0.5 * RenderHeight;
}

/** Vertex spacing the hull stage aims for at a camera distance, game units. */
float TargetSpacing(float distance)
{
	return max(MinSpacing, TrianglePixels * max(distance, 1.0) / PixelScale());
}

#if defined(HULLSHADER)
float EdgeFactor(float3 a, float3 b)
{
	// Both patches that share the edge see its ends in the same order, so they agree on its factor
	[flatten] if (a.x > b.x || (a.x == b.x && a.y > b.y))
	{
		const float3 swap = a;
		a = b;
		b = swap;
	}

	// Distance to the nearest point of the edge, so a tile the camera stands on is fine all over
	precise float3 edge = b - a;
	precise float along = saturate(-dot(a, edge) / max(dot(edge, edge), 1e-6));
	precise float distance = length(a + edge * along);
	precise float factor = 1.0;
	[branch] if (distance < FadeEnd)
		factor = clamp(length(edge) / TargetSpacing(distance), 1.0, kMaxTessellation);
	// Powers of two keep the vertices in place as the camera moves; a level change adds or removes every other one
	return exp2(round(log2(factor)));
}

/**
 * Largest change in a clip-space plane distance when a point moves within the displacement bounds. It takes the
 * plane's length alone, which turning the camera leaves unchanged, so the bound holds whatever orientation the
 * per-frame buffer was written with.
 */
float PlaneReach(float3 plane)
{
	return length(plane) * length(float3(MaxHorizontal, MaxHorizontal, MaxVertical));
}

bool IsPatchCulled(float4 p0, float4 p1, float4 p2)
{
	const float4 rowX = FrameBuffer::CameraViewProj[0];
	const float4 rowY = FrameBuffer::CameraViewProj[1];
	const float4 rowW = FrameBuffer::CameraViewProj[3];

	// A patch that displacement could carry across the camera plane is kept
	bool culled = false;
	[branch] if (min(p0.w, min(p1.w, p2.w)) > PlaneReach(rowW.xyz))
	{
		const float4 reach = float4(PlaneReach(rowX.xyz - rowW.xyz), PlaneReach(-rowX.xyz - rowW.xyz), PlaneReach(rowY.xyz - rowW.xyz), PlaneReach(-rowY.xyz - rowW.xyz));
		const float4 corners[3] = { p0, p1, p2 };
		float4 outside = 1.0;
		[unroll] for (uint i = 0; i < 3; i++)
		{
			const float4 corner = corners[i];
			outside *= float4(float4(corner.x - corner.w, -corner.x - corner.w, corner.y - corner.w, -corner.y - corner.w) > reach);
		}
		culled = any(outside);
	}
	return culled;
}

PatchConstants PatchConstantFunction(InputPatch<VS_OUTPUT, 3> patch)
{
	PatchConstants output;
	output.Edges[0] = 0.0;
	output.Edges[1] = 0.0;
	output.Edges[2] = 0.0;
	output.Inside = 0.0;

	[branch] if (!IsPatchCulled(patch[0].HPosition, patch[1].HPosition, patch[2].HPosition))
	{
		const float3 p0 = patch[0].SURFACE_POSITION.xyz;
		const float3 p1 = patch[1].SURFACE_POSITION.xyz;
		const float3 p2 = patch[2].SURFACE_POSITION.xyz;
		output.Edges[0] = EdgeFactor(p1, p2);
		output.Edges[1] = EdgeFactor(p2, p0);
		output.Edges[2] = EdgeFactor(p0, p1);
		output.Inside = max(output.Edges[0], max(output.Edges[1], output.Edges[2]));
	}
	return output;
}

[domain("tri")]
[partitioning("pow2")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("PatchConstantFunction")]
[maxtessfactor(64.0)]
VS_OUTPUT main(InputPatch<VS_OUTPUT, 3> patch, uint id : SV_OutputControlPointID)
{
	return patch[id];
}
#endif  // HULLSHADER

#if defined(DOMAINSHADER)
#	define INTERPOLATE(member) output.member = patch[0].member * bary.x + patch[1].member * bary.y + patch[2].member * bary.z

/** View-space depth of a clip-space point, through the projection alone. */
float ViewDepth(float4 clip)
{
	const float4 view = mul(FrameBuffer::CameraProjInverse, clip);
	return view.z / view.w;
}

/** Share of the waves kept at a rest point as they fade out with distance. */
float DistanceFade(float3 rest)
{
	return 1.0 - smoothstep(FadeStart, FadeEnd, length(rest));
}

/**
 * Share of the cascades' waves kept over shallow water where the shore waves' field does not reach: they shrink with
 * the depth of the scene the point covers on screen, so they stay off the shore. The scene point lies on the same ray
 * from the camera as the rest point, at the ratio of their view depths, which needs the projection but not the
 * camera's orientation. Seen from below the rest plane, the scene behind the water is above it, so damping applies
 * only from above.
 */
float ScreenShoreDamping(float3 rest, float4 clipPosition)
{
	float amplitude = 1.0;
	[branch] if (ShoreDepth > 0.0 && rest.z < 0.0 && clipPosition.w > 0.0)
	{
		const float2 ndc = clipPosition.xy / clipPosition.w;
		[branch] if (all(abs(ndc) < 1.0))
		{
			uint2 dimensions;
			SceneDepth.GetDimensions(dimensions.x, dimensions.y);
			const float2 uv = ndc * float2(0.5, -0.5) + 0.5;
			const uint2 pixel = min(uint2(uv * FrameBuffer::DynamicResolutionParams1.xy * float2(dimensions)), dimensions - 1);
			const float restDepth = ViewDepth(clipPosition);
			const float sceneDepth = ViewDepth(float4(ndc, SceneDepth.Load(int3(pixel, 0)), 1.0));
			// Something in front of the water hides what is under it; keep the waves
			[branch] if (restDepth > 1e-3 && sceneDepth > restDepth)
				amplitude = smoothstep(0.0, ShoreDepth, rest.z * (1.0 - sceneDepth / restDepth));
		}
	}
	return amplitude;
}

/**
 * The cascades' displacement at a rest point, game units, leaving out waves the vertices are too far apart to carry.
 * Each cascade is weighted by the water body's share of it as PhysicalWater::GetSurface weights its heights, and by
 * the share the shallows leave it, so the geometry carries the waves the shading shows.
 * @param keep Share of each cascade's waves kept over shallow water
 */
float3 SimulatedOffset(Texture2DArray<float4> field, float3 rest, float3 keep)
{
	const float2 position = rest.xy + FrameBuffer::CameraPosAdjust.xy;
	// A wave needs about two vertices per wavelength: read the mip that has averaged the shorter ones away
	const float spacing = TargetSpacing(length(rest));
	float3 offset = 0.0;
	[unroll] for (uint cascade = 0; cascade < PhysicalWater::kCascades; cascade++)
	{
		const float4 scale = PhysicalWater::CascadeScale[cascade];
		const float mip = log2(max(2.0 * spacing * scale.x * kTexels, 1.0));
		offset += field.SampleLevel(DisplacementSampler, float3(position * scale.x, cascade), mip).xyz * (saturate(WaveHeight[cascade]) * keep[cascade]);
	}
	return offset * PhysicalWater::kUnitsPerMetre;
}

/**
 * Keeps the surface clear of the camera. The game decides whether the camera is underwater from the rest
 * plane, so a wave reaching past the camera would be drawn from the wrong side.
 */
float3 DuckCamera(float3 rest, float3 offset)
{
	precise float duck = 1.0 - smoothstep(kCameraDuckInner, kCameraDuckOuter, length(rest.xy + offset.xy));
	// rest.z is the water's height relative to the camera
	precise float limited = rest.z < 0.0 ? min(offset.z, max(-kCameraClearance - rest.z, 0.0)) : max(offset.z, min(kCameraClearance - rest.z, 0.0));
	return float3(offset.xy, lerp(offset.z, limited, duck));
}

/**
 * Clip-space change for a camera-relative world-space offset, through the draw's own transforms: back to
 * model space by World's inverse, then out through WorldViewProj, as the vertex shader projected the rest point.
 */
float4 ProjectOffset(float3 offset)
{
	precise float3 rowX = World[0].xyz;
	precise float3 rowY = World[1].xyz;
	precise float3 rowZ = World[2].xyz;
	precise float3 columnX = cross(rowY, rowZ);
	precise float3 columnY = cross(rowZ, rowX);
	precise float3 columnZ = cross(rowX, rowY);
	precise float determinant = dot(rowX, columnX);
	precise float4 projected = 0.0;
	[branch] if (abs(determinant) > 1e-12)
	{
		precise float3 model = (columnX * offset.x + columnY * offset.y + columnZ * offset.z) / determinant;
		projected = mul(WorldViewProj, float4(model, 0.0));
	}
	return projected;
}

[domain("tri")]
VS_OUTPUT main(PatchConstants constants, float3 bary : SV_DomainLocation, const OutputPatch<VS_OUTPUT, 3> patch)
{
	VS_OUTPUT output;

	precise float4 clipPosition = patch[0].HPosition * bary.x + patch[1].HPosition * bary.y + patch[2].HPosition * bary.z;
	INTERPOLATE(NormalsScale);
#	if defined(STENCIL)
	INTERPOLATE(WorldPosition);
	INTERPOLATE(PreviousWorldPosition);
#	else
#		if !defined(UNIFIED_WATER)
	INTERPOLATE(FogParam);
#		endif
	INTERPOLATE(WPosition);
	INTERPOLATE(TexCoord1);
	INTERPOLATE(TexCoord2);
	INTERPOLATE(TexCoord3);
	INTERPOLATE(MPosition);
	output.TexCoord4 = patch[0].TexCoord4;
#	endif

	precise float3 rest = output.SURFACE_POSITION.xyz;
	const float fade = DistanceFade(rest);
	// Frozen water carries no waves
	const float calm = PhysicalWater::IceCalm(rest + FrameBuffer::CameraPosAdjust.xyz);
	ShoreWaves::Body body = ShoreWaves::MakeBody(Shore);
	float3 keep = 1.0;
	precise float3 offset = 0.0;
	[branch] if (fade > 0.0 && calm > 0.0)
	{
		// The shore waves where their field covers the water, and below them what the shallows leave of the cascades;
		// beyond the field, the cascades shrink with the depth of the scene on screen
		const ShoreWaves::Wave shore = ShoreWaves::Evaluate(ShoreFieldTexture, DisplacementSampler, rest, FrameBuffer::CameraPosAdjust.xyz, body);
		const float screenKeep = shore.weight < 1.0 ? ScreenShoreDamping(rest, clipPosition) : 1.0;
		keep = lerp(screenKeep, ShoreWaves::CascadeKeep(shore, body), shore.weight) * calm;
		offset = DuckCamera(rest, (SimulatedOffset(Displacement, rest, keep) + shore.offset * (calm * PhysicalWater::kUnitsPerMetre)) * fade);
	}
	precise float4 displacedPosition = clipPosition + ProjectOffset(offset);
	output.HPosition = displacedPosition;

#	if defined(STENCIL)
	// Motion vectors follow each point from where last frame's waves put it
	precise float3 previousOffset = offset;
	[branch] if (PreviousValid != 0 && fade > 0.0 && calm > 0.0)
	{
		body.phase = Shore.w;
		const ShoreWaves::Wave previousShore = ShoreWaves::Evaluate(ShoreFieldTexture, DisplacementSampler, rest, FrameBuffer::CameraPosAdjust.xyz, body);
		previousOffset = DuckCamera(rest, (SimulatedOffset(PreviousDisplacement, rest, keep) + previousShore.offset * (calm * PhysicalWater::kUnitsPerMetre)) * fade);
	}
	output.WorldPosition.xyz = rest + offset;
	output.PreviousWorldPosition.xyz += previousOffset;
	output.SurfaceOffset = offset;
#	else
	output.WPosition.xyz = rest + offset;
	output.WPosition.w = length(output.WPosition.xyz);
	output.SurfaceOffset = offset;
#	endif
	return output;
}
#endif  // DOMAINSHADER
