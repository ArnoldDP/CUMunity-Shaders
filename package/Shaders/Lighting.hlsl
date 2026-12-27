// SPDX-License-Identifier: MIT AND (LicenseRef-GPL-3.0-with-Modding-Exception WITH GPL-3.0-linking-source-exception)
// Original code Copyright (c) 2022 Ilya Perapechka (MIT), modifications GPL-3.0 with Modding Exception (see EXCEPTIONS.md)

#define LIGHTING
#define PHYSSKY_CACHED_DIRLIGHT_TR

#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/LodLandscape.hlsli"
#include "Common/Math.hlsli"
#include "Common/MotionBlur.hlsli"
#include "Common/NeuralRenderingCategories.hlsli"
#include "Common/Permutation.hlsli"
#include "Common/Random.hlsli"
#include "Common/Shading.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Skinned.hlsli"

#if defined(SOFT_BODY)
#	include "SoftBody/SoftBody.hlsli"
#endif
#include "Common/Triplanar.hlsli"

#if defined(FACEGEN) || defined(FACEGEN_RGB_TINT)
#	define SKIN
#endif

#if !defined(DYNAMIC_CUBEMAPS) && defined(IBL)
#	undef IBL
#endif

#if (defined(TREE_ANIM) || defined(LANDSCAPE)) && !defined(VC)
#	define VC
#endif  // TREE_ANIM || LANDSCAPE || !VC

#if defined(LODOBJECTS) || defined(LODOBJECTSHD) || defined(LODLANDNOISE) || defined(WORLD_MAP)
#	define LOD
#endif

#if defined(SKINNED) || defined(SKIN) || defined(EYE) || defined(HAIR)
#	undef SNOW_COVER
#endif

#if defined(SNOW_COVER)
#	if defined(TRUE_PBR) && !defined(GLINT)
#		define SNOW_COVER_GLINT
#		define GLINT
#	endif
#endif

#if defined(FUR_SHELLS)
#	include "FurShells/FurShells.hlsli"
#endif

#if defined(TREE_INSTANCING) && defined(VSHADER)
#	include "TreeInstancing/TreeInstancing.hlsli"
#endif

// The terrain virtual texture bake blends the layers itself, so it never reads the virtual texture.
#if defined(EM_VT_BAKE)
#	undef EM_TERRAIN_VT
#endif

#if defined(VSHADER)
struct VS_INPUT
{
	float4 Position: POSITION0;
	float2 TexCoord0: TEXCOORD0;
#	if !defined(MODELSPACENORMALS)
	float4 Normal: NORMAL0;
	float4 Bitangent: BINORMAL0;
#	endif  // !MODELSPACENORMALS

#	if defined(VC)
	float4 Color: COLOR0;
#		if defined(LANDSCAPE)
	float4 LandBlendWeights1: TEXCOORD2;
	float4 LandBlendWeights2: TEXCOORD3;
#		endif  // LANDSCAPE
#	endif      // VC
#	if defined(SKINNED)
	float4 BoneWeights: BLENDWEIGHT0;
	float4 BoneIndices: BLENDINDICES0;
#	endif  // SKINNED
#	if defined(EYE)
	float EyeParameter: TEXCOORD2;
#	endif  // EYE
};
#endif

struct RasterOutput
{
	float4 Position: SV_POSITION0;
#if (defined(PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
	float4
#else
	float2
#endif  // (defined (PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
		TexCoord0: TEXCOORD0;

#if defined(WORLD_MAP)
	float3 InputPosition: TEXCOORD4;
#endif

#if defined(SKINNED) || !defined(MODELSPACENORMALS)
	float3 TBN0: TEXCOORD1;
	float3 TBN1: TEXCOORD2;
	float3 TBN2: TEXCOORD3;
#endif  // defined(SKINNED) || !defined(MODELSPACENORMALS)
#if defined(EYE)
	float3 EyeNormal: TEXCOORD6;
#elif defined(LANDSCAPE)
	float4 LandBlendWeights1: TEXCOORD6;
	float4 LandBlendWeights2: TEXCOORD7;
#elif defined(PROJECTED_UV) && !defined(SKINNED)
	float3 TexProj: TEXCOORD7;
#endif  // EYE

	float4 WorldPosition: POSITION1;
	float4 PreviousWorldPosition: POSITION2;
	float4 Color: COLOR0;
	float4 FogParam: COLOR1;

	float3 ModelPosition: TEXCOORD12;
#if defined(FUR_SHELLS)
	nointerpolation float FurShell: TEXCOORD13;
	float4 FurRoot: TEXCOORD14;
#endif

#if defined(SOFT_BODY) && defined(SKINNED)
	float4 SoftBodyContact: TEXCOORD19;  // pressure, stretch, curve weight; w: 1 on a shape the soft body plugin publishes
#endif
};

#if defined(SOFT_BODY) && defined(SKINNED) && !defined(PSHADER)
struct VS_OUTPUT : RasterOutput
{
	SoftBody::CurvePoint SoftBodyCurve;
};
#else
typedef RasterOutput VS_OUTPUT;
#endif
#ifdef VSHADER

cbuffer PerTechnique : register(b0)
{
	float4 HighDetailRange : packoffset(c0);  // loaded cells center in xy, size in zw
	float4 FogParam : packoffset(c1);
	float4 FogNearColor : packoffset(c2);
	float4 FogFarColor : packoffset(c3);
};

#	if defined(SKINNED)
// Soft Body Physics: a deformed shape's vertices as drawn last frame, behind a header (stride, valid). Bound only for those
// shapes' draws; unbound reads as size 0, so every other skinned draw keeps its own previous position
ByteAddressBuffer SoftBodyPrevVertices : register(t121);
#		include "Common/SoftSkin.hlsli"
#	endif

cbuffer PerMaterial : register(b1)
{
	float4 LeftEyeCenter : packoffset(c0);
	float4 RightEyeCenter : packoffset(c1);
	float4 TexcoordOffset : packoffset(c2);
};

cbuffer PerGeometry : register(b2)
{
	row_major float3x4 World : packoffset(c0);
	row_major float3x4 PreviousWorld : packoffset(c3);
	float4 EyePosition : packoffset(c6);
	float4 LandBlendParams : packoffset(c7);  // offset in xy, gridPosition in yw
	float4 TreeParams : packoffset(c8);       // wind magnitude in y, amplitude in z, leaf frequency in w
	float2 WindTimers : packoffset(c9);
	row_major float3x4 TextureProj : packoffset(c10);
	float IndexScale : packoffset(c13);
	float4 WorldMapOverlayParameters : packoffset(c14);
};

#	if defined(EM_VT_BAKE)
#		include "ExtendedMaterials/ExtendedMaterialsLodTerrain.hlsli"
#	endif

cbuffer VS_PerFrame : register(b12)
{
	row_major float3x3 ScreenProj : packoffset(c0);
	row_major float4x4 Proj : packoffset(c4);
	row_major float4x4 ViewProj : packoffset(c8);
#	if defined(SKINNED)
	float3 BonesPivot : packoffset(c40);
	float3 PreviousBonesPivot : packoffset(c41);
#	endif  // SKINNED
};

#	if defined(TREE_ANIM)
float2 GetTreeShiftVector(float4 position, float4 color, float4 treeParams, float2 windTimers)
{
	precise float4 tmp1 = (treeParams.w * treeParams.y).xxxx * windTimers.xxyy;
	precise float4 tmp2 = float4(0.1, 0.25, 0.1, 0.25) * tmp1 + dot(position.xyz, 1.0.xxx).xxxx;
	precise float4 tmp3 = abs(-1.0.xxxx + 2.0.xxxx * frac(0.5.xxxx + tmp2.xyzw));
	precise float4 tmp4 = (tmp3 * tmp3) * (3.0.xxxx - 2.0.xxxx * tmp3);
	return (tmp4.xz + 0.1.xx * tmp4.yw) * (treeParams.z * color.w).xx;
}
#	endif  // TREE_ANIM

#	if defined(TREE_WIND) && defined(VC) && !defined(TREE_ANIM) && !defined(LOD) && !defined(LODLANDSCAPE) && !defined(LANDSCAPE) && !defined(SKINNED) && !defined(EYE)
#		define TREE_WIND_VS
#		include "TreeWind/TreeWind.hlsli"
#	endif

#	if defined(EXTENDED_MATERIALS) && defined(EM_TERRAIN_VT) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE)) && !defined(WORLD_MAP)
#		define EM_LOD_TERRAIN_VS
#		include "ExtendedMaterials/ExtendedMaterialsLodTerrain.hlsli"
#	endif

VS_OUTPUT main(VS_INPUT input
#	if defined(FUR_SHELLS) || defined(TREE_INSTANCING)
	, uint instanceID : SV_InstanceID
#	endif
	, uint vertexID : SV_VertexID
)
{
	VS_OUTPUT vsout;

#	if defined(TREE_INSTANCING)
	// One draw covers a group of trees, and each instance reads its own constants
	const TreeInstancing::LightingInstance treeInstance = TreeInstancing::LoadLighting(instanceID);
	const float3x4 geometryWorld = treeInstance.World;
	const float3x4 geometryPreviousWorld = treeInstance.PreviousWorld;
	const float4 geometryTreeParams = treeInstance.TreeParams;
	const float2 geometryWindTimers = treeInstance.WindTimers;
	const float3x4 geometryTextureProj = treeInstance.TextureProj;
#	else
	const float3x4 geometryWorld = World;
	const float3x4 geometryPreviousWorld = PreviousWorld;
	const float4 geometryTreeParams = TreeParams;
	const float2 geometryWindTimers = WindTimers;
	const float3x4 geometryTextureProj = TextureProj;
#	endif

	precise float4 inputPosition = float4(input.Position.xyz, 1.0);

#	if defined(EM_LOD_TERRAIN_VS)
	{
		// LOD meshes carry simplified, rounded heights, so where they meet the loaded cells their edge steps away from
		// the loaded land's. A vertex near the camera takes its height from the LAND data (LodTerrainSnap), so a
		// boundary vertex on the 128-unit LAND grid lands on the loaded land's edge. The vanilla drop below still sinks
		// the vertices inside the loaded cells. Utility.hlsl mirrors this for the depth prepass.
		// shortcut: between LOD edge vertices coarser than the grid the LOD edge stays a chord of the loaded land's;
		// add a skirt if those slivers show.
		inputPosition.z += LodTerrainSnap(mul(World, inputPosition).xyz) * rcp(World[2][2]);
	}
#	endif
#	if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	inputPosition = LodLandscape::AdjustLodLandscapeVertexPositionMS(inputPosition, float4x4(geometryWorld, float4(0, 0, 0, 1)), HighDetailRange);
#	endif  // defined(LODLANDNOISE) || defined(LODLANDSCAPE)                                                                   \

	precise float4 previousInputPosition = inputPosition;

#	if defined(FUR_SHELLS)
	float furShell = FurShells::GetShell(instanceID);
	float4 furRootPosition = inputPosition;
#		if defined(MODELSPACENORMALS)
	float3 furNormal = FurShells::GetModelNormal(input.TexCoord0.xy * TexcoordOffset.zw + TexcoordOffset.xy);
#		else
	float3 furNormal = input.Normal.xyz * 2.0 - 1.0;
#		endif
	float3 furOffset = furNormal * (FurShells::Length * furShell);
	inputPosition.xyz += furOffset;
	previousInputPosition.xyz += furOffset;
#	endif

#	if defined(TREE_ANIM)
	precise float2 treeShiftVector = GetTreeShiftVector(input.Position, input.Color, geometryTreeParams, geometryWindTimers);
	float3 normal = -1.0.xxx + 2.0.xxx * input.Normal.xyz;

	inputPosition.xyz += normal.xyz * treeShiftVector.x;
	previousInputPosition.xyz += normal.xyz * treeShiftVector.y;
#	endif

#	if defined(TREE_WIND_VS)
	if (TreeWind::IsEnabled()) {
		float nearScale = TreeWind::GetNearScale(World, input.Position.xyz);
		inputPosition.xy += TreeWind::GetOffset(input.Position.xyz, TreeWind::Wind.x, vertexID, nearScale);
		previousInputPosition.xy += TreeWind::GetOffset(input.Position.xyz, TreeWind::Wind.y, vertexID, nearScale);
	}
#	endif

#	if defined(SKINNED)
	precise int4 actualIndices = 765.01.xxxx * input.BoneIndices.xyzw;

	float3x4 previousWorldMatrix =
		Skinned::GetBoneTransformMatrix(PreviousBones, actualIndices, PreviousBonesPivot, input.BoneWeights);
	precise float4 previousSkinPosition = previousInputPosition;
	{
		uint prevSize;
		SoftBodyPrevVertices.GetDimensions(prevSize);
		if (prevSize >= 16) {
			const uint2 prevHead = SoftBodyPrevVertices.Load2(0);
			const uint  prevAt = 16 + vertexID * prevHead.x;
			if (prevHead.y == 1 && prevAt + 12 <= prevSize)
				previousSkinPosition.xyz = asfloat(SoftBodyPrevVertices.Load3(prevAt)) + (previousInputPosition.xyz - input.Position.xyz);  // with what was added to last frame's (fur, tree sway)
		}
	}
	precise float4 previousWorldPosition =
		float4(mul(previousSkinPosition, transpose(previousWorldMatrix)), 1);

	float3x4 worldMatrix = Skinned::GetBoneTransformMatrix(Bones, actualIndices, BonesPivot, input.BoneWeights);
	precise float4 worldPosition = float4(mul(inputPosition, transpose(worldMatrix)), 1);

#		if defined(SOFT_BODY_VS)
	SoftBody::Deformation softBody = SoftBody::Load(vertexID);
	previousWorldPosition.xyz += softBody.PreviousOffset;
	worldPosition.xyz += softBody.Offset;
#		endif

	const SoftSkin::Deformation softSkin = SoftSkin::Load(vertexID);
	previousWorldPosition.xyz += softSkin.PreviousOffset;
	worldPosition.xyz += softSkin.Offset;

#		if defined(FUR_SHELLS)
	float furDroop = FurShells::GetDroop(furShell);
	worldPosition.z -= furDroop;
	previousWorldPosition.z -= furDroop;
	float4 furRootWorldPosition = float4(mul(furRootPosition, transpose(worldMatrix)), 1);
#			if defined(SOFT_BODY_VS)
	furRootWorldPosition.xyz += softBody.Offset;
#			endif
	furRootWorldPosition.xyz += softSkin.Offset;
	float4 furRootViewPos = mul(ViewProj, furRootWorldPosition);
#		endif

	float4 viewPos = mul(ViewProj, worldPosition);
#	else  // !SKINNED
	precise float4 previousWorldPosition = float4(mul(geometryPreviousWorld, previousInputPosition), 1);
	precise float4 worldPosition = float4(mul(geometryWorld, inputPosition), 1);
	precise float4x4 world4x4 = float4x4(geometryWorld[0], geometryWorld[1], geometryWorld[2], float4(0, 0, 0, 1));
#	if defined(TREE_INSTANCING)
	// Same arithmetic as the mul below compiles to, so the depth matches the depth prepass bit for bit
	precise float4x4 modelView = TreeInstancing::MulRows(ViewProj, world4x4);
#	else
	precise float4x4 modelView = mul(ViewProj, world4x4);
#	endif
	float4 viewPos = mul(modelView, inputPosition);

#		if defined(FUR_SHELLS)
	float furDroop = FurShells::GetDroop(furShell);
	worldPosition.z -= furDroop;
	previousWorldPosition.z -= furDroop;
	float4 furRootViewPos = mul(modelView, furRootPosition);
	viewPos -= furDroop * float4(ViewProj[0].z, ViewProj[1].z, ViewProj[2].z, ViewProj[3].z);
#		endif
#	endif  // SKINNED

	const bool reverseProjection = FrameBuffer::IsReverseProjection(Proj);
	vsout.Position = viewPos;

#	if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float lodDepthBias = min(1, 1e-4 * max(0, FrameBuffer::ToStandardClipZ(viewPos, reverseProjection) - 70000)) * 0.5;
	vsout.Position = FrameBuffer::OffsetClipDepth(vsout.Position, lodDepthBias, reverseProjection);
#	elif defined(REVERSE_Z)
	vsout.Position = Permutation::OffsetDecalDepth(vsout.Position);
#	endif

	float2 uv = input.TexCoord0.xy * TexcoordOffset.zw + TexcoordOffset.xy;
#	if defined(LANDSCAPE)
	vsout.TexCoord0.zw = (uv * 0.010416667.xx + LandBlendParams.xy) * float2(1, -1) + float2(0, 1);
#	elif defined(PROJECTED_UV) && !defined(SKINNED)
	vsout.TexCoord0.z = mul(geometryTextureProj[0], inputPosition);
	vsout.TexCoord0.w = mul(geometryTextureProj[1], inputPosition);
#	endif
	vsout.TexCoord0.xy = uv;

#	if defined(WORLD_MAP)
	vsout.InputPosition.xyz = WorldMapOverlayParameters.xyz + worldPosition.xyz;
#	endif

#	if defined(SKINNED)
#		if defined(SOFT_BODY_VS)
	float3x3 boneRSMatrix = mul(softBody.Rotation, (float3x3)worldMatrix);
#		else
	float3x3 boneRSMatrix = Skinned::GetBoneRSMatrix(Bones, actualIndices, input.BoneWeights);
	boneRSMatrix = mul(boneRSMatrix, Skinned::DeformRotation(input.Position.w));  // OTouch: soft-body skin turns its normals (identity without OTouch)
#		endif
	boneRSMatrix = mul(softSkin.Rotation, boneRSMatrix);
#	endif

#	if !defined(MODELSPACENORMALS)
	float3 tbnAxis1 = input.Bitangent.xyz * 2.0.xxx + -1.0.xxx;
	float3 tbnAxis2 = input.Normal.xyz * 2.0.xxx + -1.0.xxx;
	float2 tbnAxis0YZ = float2(input.Normal.w * 2 - 1, input.Bitangent.w * 2 - 1);
#		if defined(SKINNED)
	// OTouch: a soft-body vertex has a turn in Position.w, so its x is rebuilt (unchanged without OTouch)
	float tbnAxis0X = Skinned::DeformSafeTangentX(input.Position.w, tbnAxis0YZ, tbnAxis1, tbnAxis2);
#		else
	float tbnAxis0X = input.Position.w;
#		endif
	float3x3 tbn = float3x3(float3(tbnAxis0X, tbnAxis0YZ), tbnAxis1, tbnAxis2);
	float3x3 tbnTr = transpose(tbn);

#		if defined(SKINNED)
	float3x3 worldTbnTr = transpose(mul(transpose(tbnTr), transpose(boneRSMatrix)));
	float3x3 worldTbnTrTr = transpose(worldTbnTr);
	worldTbnTrTr[0] = normalize(worldTbnTrTr[0]);
	worldTbnTrTr[1] = normalize(worldTbnTrTr[1]);
	worldTbnTrTr[2] = normalize(worldTbnTrTr[2]);
	worldTbnTr = transpose(worldTbnTrTr);
	vsout.TBN0.xyz = worldTbnTr[0];
	vsout.TBN1.xyz = worldTbnTr[1];
	vsout.TBN2.xyz = worldTbnTr[2];
#		else
	vsout.TBN0.xyz = mul(tbn, geometryWorld[0].xyz);
	vsout.TBN1.xyz = mul(tbn, geometryWorld[1].xyz);
	vsout.TBN2.xyz = mul(tbn, geometryWorld[2].xyz);
	float3x3 tempTbnTr = transpose(float3x3(vsout.TBN0.xyz, vsout.TBN1.xyz, vsout.TBN2.xyz));
	tempTbnTr[0] = normalize(tempTbnTr[0]);
	tempTbnTr[1] = normalize(tempTbnTr[1]);
	tempTbnTr[2] = normalize(tempTbnTr[2]);
	tempTbnTr = transpose(tempTbnTr);
	vsout.TBN0.xyz = tempTbnTr[0];
	vsout.TBN1.xyz = tempTbnTr[1];
	vsout.TBN2.xyz = tempTbnTr[2];
#		endif
#	elif defined(SKINNED)
	float3x3 boneRSMatrixTr = transpose(boneRSMatrix);
	float3x3 worldTbnTr = transpose(float3x3(normalize(boneRSMatrixTr[0]),
		normalize(boneRSMatrixTr[1]), normalize(boneRSMatrixTr[2])));

	vsout.TBN0.xyz = worldTbnTr[0];
	vsout.TBN1.xyz = worldTbnTr[1];
	vsout.TBN2.xyz = worldTbnTr[2];
#	endif

#	if defined(LANDSCAPE)
	vsout.LandBlendWeights1 = input.LandBlendWeights1;
	// w carried the vanilla LOD blend ring weight; MTLandLODBlend draws as MTLand (State.cpp), so nothing reads it.
	vsout.LandBlendWeights2 = float4(input.LandBlendWeights2.xyz, 0.0);
#	elif defined(PROJECTED_UV) && !defined(SKINNED)
	float3x3 texProjWorld3x3 = float3x3(geometryWorld[0].xyz, geometryWorld[1].xyz, geometryWorld[2].xyz);
	vsout.TexProj = mul(texProjWorld3x3, geometryTextureProj[2].xyz);
#	endif

#	if defined(EYE)
	precise float4 modelEyeCenter = float4(LeftEyeCenter.xyz + input.EyeParameter.xxx * (RightEyeCenter.xyz - LeftEyeCenter.xyz), 1);
	vsout.EyeNormal.xyz = normalize(worldPosition.xyz - mul(modelEyeCenter, transpose(worldMatrix)));
#	endif  // EYE

	vsout.WorldPosition = worldPosition;
	vsout.PreviousWorldPosition = previousWorldPosition;

#	if defined(VC)
	vsout.Color = input.Color;
#	else
	vsout.Color = 1.0.xxxx;
#	endif  // VC

	float fogColorParam = min(FogParam.w,
		exp2(FogParam.z * log2(saturate(length(FrameBuffer::ToStandardClip(viewPos, reverseProjection)) * FogParam.y - FogParam.x))));

	vsout.FogParam.xyz = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogColorParam);
	vsout.FogParam.w = fogColorParam;

	vsout.ModelPosition = input.Position.xyz;

#	if defined(FUR_SHELLS)
	vsout.FurShell = furShell;
	vsout.FurRoot = furRootViewPos;
#	endif

#	if defined(SOFT_BODY_VS)
	vsout.SoftBodyContact = float4(softBody.Contact, softBody.Published);
	vsout.SoftBodyCurve = SoftBody::GetCurvePoint(softBody, boneRSMatrix, ViewProj);
#	endif

#	if defined(EM_VT_BAKE)
	// Extended Materials terrain virtual texture bake: the landscape seen from above, drawn into the
	// scratch tile of the page being baked (VTBakeRect: xy tile minimum minus the camera, zw tile size,
	// world units). Tile row 0 is the minimum y, as TerrainVTLodBake.ps.hlsl and TerrainVT::Sample read it.
	const float2 tileUV = (worldPosition.xy - VTBakeRect.xy) * rcp(VTBakeRect.zw);
	vsout.Position = float4(tileUV.x * 2.0 - 1.0, 1.0 - tileUV.y * 2.0, 0.5, 1.0);
#	endif

	return vsout;
}
#endif  // VSHADER

#if defined(SOFT_BODY_CURVE)
#	define SOFT_BODY_CLIP Position
#	define SOFT_BODY_WORLD WorldPosition
#	include "SoftBody/Hull.hlsli"

#	if defined(DOMAINSHADER)
[domain("tri")] RasterOutput main(SoftBody::PatchConstants constants, float3 uvw : SV_DomainLocation, const OutputPatch<VS_OUTPUT, 3> patch) {
	RasterOutput vsout;
	SOFT_BODY_BLEND(Position);
	SOFT_BODY_BLEND(TexCoord0);
	SOFT_BODY_BLEND(TBN0);
	SOFT_BODY_BLEND(TBN1);
	SOFT_BODY_BLEND(TBN2);
#		if defined(EYE)
	SOFT_BODY_BLEND(EyeNormal);
#		endif
	// Keep this blend's mad sequence independent of the precise curve calculation.
	precise float4 interpolatedWorldPosition = mad(uvw.z, patch[2].WorldPosition, mad(uvw.x, patch[0].WorldPosition, uvw.y * patch[1].WorldPosition));
	vsout.WorldPosition = interpolatedWorldPosition;
	SOFT_BODY_BLEND(PreviousWorldPosition);
	SOFT_BODY_BLEND(Color);
	SOFT_BODY_BLEND(FogParam);
	SOFT_BODY_BLEND(ModelPosition);
#		if defined(FUR_SHELLS)
	vsout.FurShell = patch[0].FurShell;
	SOFT_BODY_BLEND(FurRoot);
#		endif
	SOFT_BODY_BLEND(SoftBodyContact);

	SoftBody::Bulge bulge = SoftBody::GetBulge(patch[0].SoftBodyCurve, patch[1].SoftBodyCurve, patch[2].SoftBodyCurve,
		patch[0].WorldPosition.xyz, patch[1].WorldPosition.xyz, patch[2].WorldPosition.xyz, uvw);
	vsout.Position += bulge.Clip;
	vsout.WorldPosition.xyz += bulge.World;
#		if defined(FUR_SHELLS)
	vsout.FurRoot += bulge.Clip;
#		endif
	vsout.PreviousWorldPosition.xyz += SoftBody::GetPreviousBulge(patch[0].SoftBodyCurve, patch[1].SoftBodyCurve, patch[2].SoftBodyCurve,
		patch[0].PreviousWorldPosition.xyz, patch[1].PreviousWorldPosition.xyz, patch[2].PreviousWorldPosition.xyz, uvw);
	return vsout;
}
#	endif
#endif

typedef VS_OUTPUT PS_INPUT;

#if defined(TERRAIN_BLENDING)
// Terrain Blending is loaded; objects only read its settings, so they keep this after the undef below.
#	define TERRAIN_BLENDING_OBJECTS
#endif
// With the terrain virtual texture objects fade into the ground themselves (EM_TERRAIN_VT_OBJECTS), and terrain draws opaque.
#if !defined(LANDSCAPE) || defined(EM_TERRAIN_VT)
#	undef TERRAIN_BLENDING
#endif

#if defined(DEFERRED)
struct PS_OUTPUT
{
	float4 Diffuse: SV_Target0;
	float4 MotionVectors: SV_Target1;
	float4 NormalGlossiness: SV_Target2;
	float4 Albedo: SV_Target3;
	float4 Specular: SV_Target4;
	float4 Reflectance: SV_Target5;
	float4 Masks: SV_Target6;
	float4 Masks2: SV_Target7;
};
#else
struct PS_OUTPUT
{
	float4 Diffuse: SV_Target0;
	float4 MotionVectors: SV_Target1;
	float4 NormalGlossiness: SV_Target2;
	// Neural Rendering material category; bound only for forward lighting draws after the deferred pass.
	float4 Masks2: SV_Target7;
};
#endif

#ifdef PSHADER

#	if defined(EXTENDED_MATERIALS) && defined(MULTI_LAYER_PARALLAX) && defined(PROJECTED_UV)
#		define PROJECTED_MLP
#	endif

#	if defined(TRUE_PBR) && !defined(LODLANDSCAPE) && !defined(LODLANDNOISE)
static const bool PBRTextures = true;
#	else
static const bool PBRTextures = false;
#	endif

SamplerState SampTerrainParallaxSampler : register(s1);

#	if defined(LANDSCAPE)

SamplerState SampColorSampler : register(s0);

#		define SampLandColor2Sampler SampColorSampler
#		define SampLandColor3Sampler SampColorSampler
#		define SampLandColor4Sampler SampColorSampler
#		define SampLandColor5Sampler SampColorSampler
#		define SampLandColor6Sampler SampColorSampler
#		define SampNormalSampler SampColorSampler
#		define SampLandNormal2Sampler SampColorSampler
#		define SampLandNormal3Sampler SampColorSampler
#		define SampLandNormal4Sampler SampColorSampler
#		define SampLandNormal5Sampler SampColorSampler
#		define SampLandNormal6Sampler SampColorSampler
#		define SampRMAOSSampler SampColorSampler
#		define SampLandRMAOS2Sampler SampColorSampler
#		define SampLandRMAOS3Sampler SampColorSampler
#		define SampLandRMAOS4Sampler SampColorSampler
#		define SampLandRMAOS5Sampler SampColorSampler
#		define SampLandRMAOS6Sampler SampColorSampler

#	else

SamplerState SampColorSampler : register(s0);

#		define SampNormalSampler SampColorSampler

#		if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
SamplerState SampSpecularSampler : register(s2);
#		endif
#		if defined(FACEGEN)
SamplerState SampTintSampler : register(s3);
SamplerState SampDetailSampler : register(s4);
#		elif defined(PARALLAX)
SamplerState SampParallaxSampler : register(s3);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
SamplerState SampProjDiffuseSampler : register(s3);
#		endif

#		if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
SamplerState SampEnvSampler : register(s4);
SamplerState SampEnvMaskSampler : register(s5);
#		endif

#		if defined(TRUE_PBR) && !defined(FACEGEN)
SamplerState SampParallaxSampler : register(s4);
#		endif
#		if defined(TRUE_PBR)
SamplerState SampRMAOSSampler : register(s5);
#		endif

SamplerState SampGlowSampler : register(s6);

#		if defined(PROJECTED_MLP)
// The inner layer shares the diffuse texture's material clamp and filtering.
#			define SampLayerSampler SampColorSampler
SamplerState SampProjNormalSampler : register(s8);
#		elif defined(MULTI_LAYER_PARALLAX)
SamplerState SampLayerSampler : register(s8);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
SamplerState SampProjNormalSampler : register(s8);
#		endif

SamplerState SampBackLightSampler : register(s9);

#		if defined(PROJECTED_UV)
SamplerState SampProjDetailSampler : register(s10);
#		endif

SamplerState SampCharacterLightProjNoiseSampler : register(s11);
SamplerState SampRimSoftLightWorldMapOverlaySampler : register(s12);

#		if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
SamplerState SampWorldMapOverlaySnowSampler : register(s13);
#		endif

#	endif

#	if defined(LODLANDNOISE)
SamplerState SampLandLodNoiseSampler : register(s15);
#	endif

SamplerState SampShadowMaskSampler : register(s14);

#	if defined(LANDSCAPE)

Texture2D<float4> TexColorSampler : register(t0);
Texture2D<float4> TexLandColor2Sampler : register(t1);
Texture2D<float4> TexLandColor3Sampler : register(t2);
Texture2D<float4> TexLandColor4Sampler : register(t3);
Texture2D<float4> TexLandColor5Sampler : register(t4);
Texture2D<float4> TexLandColor6Sampler : register(t5);
Texture2D<float4> TexNormalSampler : register(t7);
Texture2D<float4> TexLandNormal2Sampler : register(t8);
Texture2D<float4> TexLandNormal3Sampler : register(t9);
Texture2D<float4> TexLandNormal4Sampler : register(t10);
Texture2D<float4> TexLandNormal5Sampler : register(t11);
Texture2D<float4> TexLandNormal6Sampler : register(t12);

Texture2D<float4> TexLandTHDisp0Sampler : register(t92);
Texture2D<float4> TexLandTHDisp1Sampler : register(t93);
Texture2D<float4> TexLandTHDisp2Sampler : register(t94);
Texture2D<float4> TexLandTHDisp3Sampler : register(t95);
Texture2D<float4> TexLandTHDisp4Sampler : register(t96);
Texture2D<float4> TexLandTHDisp5Sampler : register(t97);

#		if defined(TRUE_PBR)

Texture2D<float4> TexLandDisplacement0Sampler : register(t80);
Texture2D<float4> TexLandDisplacement1Sampler : register(t81);
Texture2D<float4> TexLandDisplacement2Sampler : register(t82);
Texture2D<float4> TexLandDisplacement3Sampler : register(t83);
Texture2D<float4> TexLandDisplacement4Sampler : register(t84);
Texture2D<float4> TexLandDisplacement5Sampler : register(t85);

Texture2D<float4> TexRMAOSSampler : register(t86);
Texture2D<float4> TexLandRMAOS2Sampler : register(t87);
Texture2D<float4> TexLandRMAOS3Sampler : register(t88);
Texture2D<float4> TexLandRMAOS4Sampler : register(t89);
Texture2D<float4> TexLandRMAOS5Sampler : register(t90);
Texture2D<float4> TexLandRMAOS6Sampler : register(t91);

#		endif

#	else

Texture2D<float4> TexColorSampler : register(t0);
Texture2D<float4> TexNormalSampler : register(t1);  // normal in xyz, glossiness in w if not modelspacenormal

#		if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
Texture2D<float4> TexSpecularSampler : register(t2);
#		endif
#		if defined(FACEGEN)
Texture2D<float4> TexTintSampler : register(t3);
Texture2D<float4> TexDetailSampler : register(t4);
#		elif defined(PARALLAX)
Texture2D<float4> TexParallaxSampler : register(t3);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
Texture2D<float4> TexProjDiffuseSampler : register(t3);
#		endif

#		if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
TextureCube<float4> TexEnvSampler : register(t4);
Texture2D<float4> TexEnvMaskSampler : register(t5);
#		endif

#		if defined(TRUE_PBR) && !defined(FACEGEN)
Texture2D<float4> TexParallaxSampler : register(t4);
#		endif
#		if defined(TRUE_PBR)
Texture2D<float4> TexRMAOSSampler : register(t5);
#		endif

Texture2D<float4> TexGlowSampler : register(t6);

#		if defined(PROJECTED_MLP)
Texture2D<float4> TexLayerSampler : register(t7);  // ExtendedMaterials::SetupMaterial
Texture2D<float4> TexProjNormalSampler : register(t8);
#		elif defined(MULTI_LAYER_PARALLAX)
Texture2D<float4> TexLayerSampler : register(t8);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
Texture2D<float4> TexProjNormalSampler : register(t8);
#		endif

Texture2D<float4> TexBackLightSampler : register(t9);

#		if defined(PROJECTED_UV)
Texture2D<float4> TexProjDetail : register(t10);
#		endif

Texture2D<float4> TexCharacterLightProjNoiseSampler : register(t11);
Texture2D<float4> TexRimSoftLightWorldMapOverlaySampler : register(t12);

#		if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
Texture2D<float4> TexWorldMapOverlaySnowSampler : register(t13);
#		endif

#	endif

#	if defined(LODLANDNOISE)
Texture2D<float4> TexLandLodNoiseSampler : register(t15);
#	endif

Texture2D<float4> TexShadowMaskSampler : register(t14);

#	if defined(SKIN) && defined(CS_SKIN)
Texture2D<float4> TexSkinExtraSampler : register(t71);
Texture2D<float4> TexSkinWetnessSampler : register(t74);
Texture2D<float4> TexSkinSkSampler : register(t99);
#	endif

cbuffer PerTechnique : register(b0)
{
	float4 FogColor : packoffset(c0);           // Color in xyz, invFrameBufferRange in w
	float4 ColourOutputClamp : packoffset(c1);  // fLightingOutputColourClampPostLit in x, fLightingOutputColourClampPostEnv in y, fLightingOutputColourClampPostSpec in z
	float4 VPOSOffset : packoffset(c2);         // ???
};

cbuffer PerMaterial : register(b1)
{
	float4 LODTexParams : packoffset(c0);  // TerrainTexOffset in xy, LodBlendingEnabled in z
#	if !(defined(LANDSCAPE) && defined(TRUE_PBR))
	float4 TintColor : packoffset(c1);
	float4 EnvmapData : packoffset(c2);  // fEnvmapScale in x, 1 or 0 in y depending of if has envmask
	float4 ParallaxOccData : packoffset(c3);
	float4 SpecularColor : packoffset(c4);  // Shininess in w, color in xyz
	float4 SparkleParams : packoffset(c5);
	float4 MultiLayerParallaxData : packoffset(c6);  // Layer thickness in x, refraction scale in y, uv scale in zw
#	else
	float4 LandscapeTexture1GlintParameters : packoffset(c1);
	float4 LandscapeTexture2GlintParameters : packoffset(c2);
	float4 LandscapeTexture3GlintParameters : packoffset(c3);
	float4 LandscapeTexture4GlintParameters : packoffset(c4);
	float4 LandscapeTexture5GlintParameters : packoffset(c5);
	float4 LandscapeTexture6GlintParameters : packoffset(c6);
#	endif
	float4 LightingEffectParams : packoffset(c7);  // PBR balance, front/back specular weights, back roughness scale. Otherwise rolloff in x, rim power in y.
	float4 IBLParams : packoffset(c8);

#	if !defined(TRUE_PBR)
	float4 LandscapeTexture1to4IsSnow : packoffset(c9);
	float4 LandscapeTexture5to6IsSnow : packoffset(c10);  // bEnableSnowMask in z, inverse iLandscapeMultiNormalTilingFactor in w
	float4 LandscapeTexture1to4IsSpecPower : packoffset(c11);
	float4 LandscapeTexture5to6IsSpecPower : packoffset(c12);
	float4 SnowRimLightParameters : packoffset(c13);  // fSnowRimLightIntensity in x, fSnowGeometrySpecPower in y, fSnowNormalSpecPower in z, bEnableSnowRimLighting in w
#	endif

#	if defined(TRUE_PBR) && defined(LANDSCAPE)
	float3 LandscapeTexture2PBRParams : packoffset(c9);
	float3 LandscapeTexture3PBRParams : packoffset(c10);
	float3 LandscapeTexture4PBRParams : packoffset(c11);
	float3 LandscapeTexture5PBRParams : packoffset(c12);
	float3 LandscapeTexture6PBRParams : packoffset(c13);
#	endif

	float4 CharacterLightParams : packoffset(c14);

	uint PBRFlags : packoffset(c15.x);
	float3 PBRParams1 : packoffset(c15.y);  // roughness scale, displacement scale, specular level
	float4 PBRParams2 : packoffset(c16);    // subsurface color, subsurface opacity

	float4 MaterialObjectRGBScale : packoffset(c17);  // projected material RGB scale, fuzz roughness (negative uses base roughness)
};

#	if defined(PBR_MATO)
cbuffer MaterialObject : register(b8)
{
	float3 ProjectedColorScale;
	float ProjectedRoughness;
	float ProjectedSpecularLevel;
	uint ProjectedGlintEnabled;
	float4 ProjectedGlintParameters;
};
#	endif

cbuffer PerGeometry : register(b2)
{
	float3 DirLightDirection : packoffset(c0);
	float3 DirLightColor : packoffset(c1);
	float4 ShadowLightMaskSelect : packoffset(c2);
	float4 MaterialData : packoffset(c3);  // envmapLODFade in x, specularLODFade in y, alpha in z
	float AlphaTestRef : packoffset(c4);
	float3 EmitColor : packoffset(c4.y);
	float4 ProjectedUVParams : packoffset(c6);
	float4 SSRParams : packoffset(c7);
	float4 WorldMapOverlayParametersPS : packoffset(c8);
	float4 ProjectedUVParams2 : packoffset(c9);
	float4 ProjectedUVParams3 : packoffset(c10);  // fProjectedUVDiffuseNormalTilingScale in x, fProjectedUVNormalDetailTilingScale in y, EnableProjectedNormals in w
	row_major float3x4 DirectionalAmbient : packoffset(c11);
	float4 AmbientSpecularTintAndFresnelPower : packoffset(c14);  // Fresnel power in z, color in xyz
	float4 PointLightPosition[7] : packoffset(c15);               // point light radius in w
	float4 PointLightColor[7] : packoffset(c22);
	float2 NumLightNumShadowLight : packoffset(c29);
};

cbuffer AlphaTestRefBuffer : register(b11)
{
	float AlphaTestRefRS : packoffset(c0);
}

float GetSoftLightMultiplier(float angle)
{
	float softLightParam = saturate((LightingEffectParams.x + angle) / (1 + LightingEffectParams.x));
	float arg1 = (softLightParam * softLightParam) * (3 - 2 * softLightParam);
	float clampedAngle = saturate(angle);
	float arg2 = (clampedAngle * clampedAngle) * (3 - 2 * clampedAngle);
	float softLigtMul = saturate(arg1 - arg2);
	return softLigtMul;
}

float GetRimLightMultiplier(float3 V, float3 N, float backlight)
{
	float NdotV = saturate(dot(N, V));
	return exp2(LightingEffectParams.y * log2(1 - NdotV)) * backlight;
}

#	if !defined(TRUE_PBR)
float ProcessSparkleColor(float color)
{
	return SparkleParams.y > 0 ? exp2(SparkleParams.y * log2(min(1, abs(color)))) : 1.0;
}
#	endif

float3 TransformNormal(float3 normal)
{
	return normal * 2 + -1.0.xxx;
}

float GetLodLandBlendParameter(float3 color)
{
	float result = saturate(1.6666666 * (dot(color, 0.55.xxx) - 0.4));
	result = ((result * result) * (3 - result * 2));
#	if !defined(WORLD_MAP)
	result *= 0.8;
#	endif
	return result;
}

float GetLodLandBlendMultiplier(float parameter, float mask)
{
	return 0.8333333 * (parameter * (0.37 - mask) + mask) + 0.37;
}

#	if defined(LODLANDNOISE)
/// Noise multiplier of LOD land, calibrated for the gamma-encoded LOD diffuse.
float GetLodLandNoiseMultiplier(float3 encodedColor, float2 uv)
{
	const float noise = TexLandLodNoiseSampler.Sample(SampLandLodNoiseSampler, uv * 3.0.xx).x;
	return GetLodLandBlendMultiplier(GetLodLandBlendParameter(encodedColor), noise);
}
#	endif

#	if defined(FACEGEN)
float3 GetFacegenBaseColor(float3 rawBaseColor, float2 uv)
{
	float3 detailColor = TexDetailSampler.Sample(SampDetailSampler, uv).xyz;
	detailColor = float3(3.984375, 3.984375, 3.984375) * (float3(0.00392156886, 0, 0.00392156886) + detailColor);
	float3 tintColor = TexTintSampler.Sample(SampTintSampler, uv).xyz;
	tintColor = tintColor * rawBaseColor * 2.0.xxx;
	tintColor = tintColor - tintColor * rawBaseColor;
	return (rawBaseColor * rawBaseColor + tintColor) * detailColor;
}
#	endif

#	if defined(FACEGEN_RGB_TINT)
float3 GetFacegenRGBTintBaseColor(float3 rawBaseColor, float2 uv)
{
	float3 tintColor = TintColor.xyz * rawBaseColor * 2.0.xxx;
	tintColor = tintColor - tintColor * rawBaseColor;
	return float3(1.01171875, 0.99609375, 1.01171875) * (rawBaseColor * rawBaseColor + tintColor);
}
#	endif

#	if defined(WORLD_MAP)
float3 GetWorldMapNormal(PS_INPUT input, float3 rawNormal, float3 baseColor)
{
	float3 normal = normalize(rawNormal);
#		if defined(MODELSPACENORMALS)
	float3 worldMapNormalSrc = normal.xyz;
#		else
	float3 worldMapNormalSrc = float3(input.TBN0.z, input.TBN1.z, input.TBN2.z);
#		endif
	float3 worldMapNormal = 7.0.xxx * (-0.2.xxx + abs(normalize(worldMapNormalSrc)));
	worldMapNormal = max(0.01.xxx, worldMapNormal * worldMapNormal * worldMapNormal);
	worldMapNormal /= dot(worldMapNormal, 1.0.xxx);
	float3 worldMapColor1 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.yz).xyz;
	float3 worldMapColor2 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.xz).xyz;
	float3 worldMapColor3 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.xy).xyz;
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float3 worldMapSnowColor1 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.yz).xyz;
	float3 worldMapSnowColor2 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.xz).xyz;
	float3 worldMapSnowColor3 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.xy).xyz;
#		endif
	float3 worldMapColor = worldMapNormal.xxx * worldMapColor1 + worldMapNormal.yyy * worldMapColor2 + worldMapNormal.zzz * worldMapColor3;
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float3 worldMapSnowColor = worldMapSnowColor1 * worldMapNormal.xxx + worldMapSnowColor2 * worldMapNormal.yyy + worldMapSnowColor3 * worldMapNormal.zzz;
	float snowMultiplier = GetLodLandBlendParameter(baseColor);
	worldMapColor = snowMultiplier * (worldMapSnowColor - worldMapColor) + worldMapColor;
#		endif
	worldMapColor = normalize(2.0.xxx * (-0.5.xxx + (worldMapColor)));
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float worldMapLandTmp = saturate(19.9999962 * (rawNormal.z - 0.95));
	worldMapLandTmp = saturate(-(worldMapLandTmp * worldMapLandTmp) * (worldMapLandTmp * -2 + 3) + 1.5);
	float3 worldMapLandTmp1 = normalize(normal.zxy * float3(1, 0, 0) - normal.yzx * float3(0, 0, 1));
	float3 worldMapLandTmp2 = normalize(worldMapLandTmp1.yzx * normal.zxy - worldMapLandTmp1.zxy * normal.yzx);
	float3 worldMapLandTmp3 = normalize(worldMapColor.xxx * worldMapLandTmp1 + worldMapColor.yyy * worldMapLandTmp2 + worldMapColor.zzz * normal.xyz);
	float worldMapLandTmp4 = dot(worldMapLandTmp3, worldMapLandTmp3);
	if (worldMapLandTmp4 > 0.999 && worldMapLandTmp4 < 1.001) {
		normal.xyz = worldMapLandTmp * (worldMapLandTmp3 - normal.xyz) + normal.xyz;
	}
#		else
	normal.xyz = normalize(
		WorldMapOverlayParametersPS.zzz * (rawNormal.xyz - worldMapColor.xyz) + worldMapColor.xyz);
#		endif
	return normal;
}

float3 GetWorldMapBaseColor(float3 sampledBaseColor, float3 workingBaseColor, float texProjTmp)
{
#		if defined(LODOBJECTS) && !defined(PROJECTED_UV)
	return workingBaseColor;
#		endif
#		if defined(LODLANDSCAPE) || defined(LODOBJECTSHD) || defined(LODLANDNOISE)
	float lodMultiplier = GetLodLandBlendParameter(sampledBaseColor.xyz);
#		elif defined(LODOBJECTS) && defined(PROJECTED_UV)
	float lodMultiplier = saturate(10 * texProjTmp);
#		else
	float lodMultiplier = 1;
#		endif
#		if defined(LODOBJECTS)
	float4 lodColorMul = lodMultiplier.xxxx * float4(0.269999981, 0.281000018, 0.441000015, 0.441000015) + float4(0.0780000091, 0.09799999, -0.0349999964, 0.465000004);
	float4 lodColor = lodColorMul.xyzw * 2.0.xxxx;
#			if defined(TRUE_PBR)
	lodColor.xyz = Color::Albedo(Color::LinearSRGBToWorking(lodColor.xyz));
#			else
	lodColor.xyz = Color::Albedo(ColorManagement::SRGBToWorking(lodColor.xyz));
#			endif
	bool useLodColorZ = lodColorMul.w > 0.5;
	lodColor.xyz = max(lodColor.xyz, workingBaseColor.xyz);
	lodColor.w = useLodColorZ ? lodColor.z : min(lodColor.w, workingBaseColor.z);
	return (0.5 * lodMultiplier).xxx * (lodColor.xyw - workingBaseColor.xyz) + workingBaseColor;
#		else
	float4 lodColorMul = lodMultiplier.xxxx * float4(0.199999988, 0.441000015, 0.269999981, 0.281000018) + float4(0.300000012, 0.465000004, 0.0780000091, 0.09799999);
	float3 lodColor = lodColorMul.zwy * 2.0.xxx;
#			if defined(TRUE_PBR)
	lodColor.xyz = Color::Albedo(Color::LinearSRGBToWorking(lodColor.xyz));
#			else
	lodColor.xyz = Color::Albedo(ColorManagement::SRGBToWorking(lodColor.xyz));
#			endif
	lodColor.xy = max(lodColor.xy, workingBaseColor.xy);
	lodColor.z = lodColorMul.y > 0.5 ? max((lodMultiplier * 0.441 + -0.0349999964) * 2, workingBaseColor.z) : min(lodColor.z, workingBaseColor.z);
	return lodColorMul.xxx * (lodColor - workingBaseColor.xyz) + workingBaseColor;
#		endif
}
#	endif

// Decided before LOD drops EXTENDED_MATERIALS: LOD land keeps the Extended Materials terrain virtual texture.
#	if defined(EXTENDED_MATERIALS) && defined(EM_TERRAIN_VT) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE)) && !defined(WORLD_MAP)
#		define EM_LOD_TERRAIN
#	endif

#	if defined(LOD)
#		undef EXTENDED_MATERIALS
#		undef WATER_BLENDING
#		undef LIGHT_LIMIT_FIX
#		undef WETNESS_EFFECTS
#		undef DYNAMIC_CUBEMAPS
#		undef WATER_EFFECTS
#	endif

#	if defined(CUBEMAP_REFLECTIONS) && !defined(LANDSCAPE)
#		undef EXTENDED_MATERIALS
#		undef EXTENDED_TRANSLUCENCY
#		undef LIGHT_LIMIT_FIX
#		undef SCREEN_SPACE_SHADOWS
#		undef SKYLIGHTING
#		undef SSS
#		undef TERRAIN_BLENDING
#		undef VOLUMETRIC_SHADOWS
#		undef WATER_EFFECTS
#		undef WETNESS_EFFECTS
#		undef CS_SKIN
#		undef CS_HAIR
#		undef HAIR_BACKLIGHTING
#	endif

#	if defined(WORLD_MAP)
#		undef CLOUD_SHADOWS
#		undef SKYLIGHTING
#	endif

#	if defined(SKYLIGHTING)
#		define SKYLIGHTING_SHADOW_VIS
#	endif

#	include "Common/LightingCommon.hlsli"

#	if defined(WATER_EFFECTS)
#		include "WaterEffects/WaterCaustics.hlsli"
#	endif

#	if defined(EYE) || defined(EYE_SHADING)
#		undef WETNESS_EFFECTS
#	endif

#	if defined(EXTENDED_MATERIALS) && !defined(LOD) && (defined(PARALLAX) || defined(LANDSCAPE) || defined(ENVMAP) || defined(TRUE_PBR))
#		define EMAT
#	endif

// Loaded terrain reads its colour, normal and material from the terrain virtual texture.
#	if defined(EMAT) && defined(LANDSCAPE) && defined(EM_TERRAIN_VT)
#		define EM_TERRAIN_VT_LAND
#	endif

// Terrain Blending through the terrain virtual texture: static objects fade into the ground material they stand on.
// Actors walk over the ground, so skinned meshes keep their own. Skinned tangent-space meshes reach the pixel shader
// without SKINNED; TerrainBlending flags those, and loose items, TerrainNoBlend per draw.
#	if defined(TERRAIN_BLENDING_OBJECTS) && defined(EM_TERRAIN_VT) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE) && !defined(LOD) && !defined(SKINNED)
#		define EM_TERRAIN_VT_OBJECTS
// World units above the ground over which an object fades into it.
#		define EM_TERRAIN_OBJECT_BLEND 12.0
#	endif

#	if defined(EMAT) && (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE))
#		define EMAT_ENVMAP
#	endif

#	if defined(DYNAMIC_CUBEMAPS)
#		include "DynamicCubemaps/DynamicCubemaps.hlsli"
#	endif

#	if defined(TRUE_PBR) || defined(PBR_MATO)
#		include "Common/PBR.hlsli"
#	endif

#	if defined(LANDSCAPE)
#		include "Common/LandscapeSeams.hlsli"
#	endif

#	if defined(EYE_SHADING)
#		include "EyeShading/EyeShading.hlsli"
#	endif

#	if defined(EMAT)
#		include "ExtendedMaterials/ExtendedMaterials.hlsli"
#	endif

#	if defined(SCREEN_SPACE_SHADOWS)
#		include "ScreenSpaceShadows/ScreenSpaceShadows.hlsli"
#	endif

#	if defined(LIGHT_LIMIT_FIX)
#		include "LightLimitFix/LightLimitFix.hlsli"
#		if defined(LIGHT_BLEED_FIX)
#			include "LightBleedFix/LightBleedFix.hlsli"
#		endif
#	endif

#	if defined(TREE_ANIM)
#		undef WETNESS_EFFECTS
#	endif

#	if defined(WETNESS_EFFECTS)
#		include "WetnessEffects/WetnessEffects.hlsli"
#	endif

#	if defined(TERRAIN_BLENDING)
#		include "TerrainBlending/TerrainBlending.hlsli"
#	endif

#	if defined(LODOBJECTS) || defined(LODOBJECTSHD) || defined(LODLANDSCAPE)
static const uint RuntimeLightingFlags = 0;
#	elif defined(LANDSCAPE)
static const uint RuntimeLightingFlags = Permutation::LightingFlags::Specular;
#	else
static const uint RuntimeLightingFlags = Permutation::LightingFlags::Specular | Permutation::LightingFlags::SoftLighting | Permutation::LightingFlags::RimLighting | Permutation::LightingFlags::BackLighting;
#	endif

bool HasLightingFlag(uint flag)
{
	uint flags = Permutation::PixelShaderDescriptor & RuntimeLightingFlags;
#	if defined(SPECULAR)
	flags |= Permutation::LightingFlags::Specular;
#	endif
#	if defined(SOFT_LIGHTING)
	flags |= Permutation::LightingFlags::SoftLighting;
#	endif
#	if defined(RIM_LIGHTING)
	flags |= Permutation::LightingFlags::RimLighting;
#	endif
#	if defined(BACK_LIGHTING)
	flags |= Permutation::LightingFlags::BackLighting;
#	endif
	return flags & flag;
}

bool HasSpecular()
{
#	if defined(EM_LOD_TERRAIN)
	// Terrain pages carry the land's gloss and specular power; elsewhere LOD land's glossiness is 0.
	return true;
#	endif
	return HasLightingFlag(Permutation::LightingFlags::Specular);
}

bool IsEyeMaterial()
{
#	if defined(EYE) || defined(EYE_SHADING)
	return true;
#	else
	return (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsEye) != 0;
#	endif
}

// Lashes, brows and Argonian brow feathers share the eye's flag but take soft light and menu ambient like hair.
bool IsEyeball()
{
#	if defined(HAIR)
	return false;
#	else
	return IsEyeMaterial();
#	endif
}

bool HasSoftLighting()
{
#	if defined(SSS) && defined(SKIN) && defined(DEFERRED)
	return false;
#	else
	return !IsEyeball() && HasLightingFlag(Permutation::LightingFlags::SoftLighting);
#	endif
}

bool HasRimLighting()
{
	return !IsEyeball() && HasLightingFlag(Permutation::LightingFlags::RimLighting);
}

bool HasBackLighting()
{
	return !IsEyeball() && HasLightingFlag(Permutation::LightingFlags::BackLighting);
}

bool UseSkylightingShadowVisibility()
{
#	if defined(SKYLIGHTING_SHADOW_VIS)
#		if defined(TRUE_PBR)
	if (PBR::IsFoliageMaterial(PBRFlags) && (PBRFlags & PBR::Flags::Subsurface) != 0)
		return true;
#		endif
	return !IsEyeball() && HasLightingFlag(Permutation::LightingFlags::SoftLighting | Permutation::LightingFlags::RimLighting | Permutation::LightingFlags::BackLighting);
#	else
	return false;
#	endif
}

#	if defined(SKYLIGHTING)
#		include "Skylighting/Skylighting.hlsli"
#	endif

#	if defined(SNOW_COVER)
#		undef SNOW
#		include "SnowCover/SnowCover.hlsli"
#		define ICE_COVER_LAND_ONLY
#		include "IceCover/IceCover.hlsli"
#	endif

#	if defined(WETNESS_EFFECTS)
/** @brief Whether rain follows the model instead of the world, so it does not slide over animated meshes. */
bool IsWetnessAttachedToModel()
{
#		if defined(LANDSCAPE)
	return false;
#		else
	return (Permutation::VertexShaderDescriptor & Permutation::LightingFlags::Skinned) != 0 || ((Permutation::VertexShaderDescriptor >> 24) & 0x3F) == Permutation::LightingTechnique::TreeAnim;
#		endif
}

/** @brief Whether splashes likely cover the rain flow, from a cheaper occlusion estimate than the lighting uses. */
bool IsWallRainHidden(float3 worldPosition, float3 vertexNormal)
{
#		if defined(SKIN) || defined(HAIR)
	return false;
#		else
	bool hidden = WetnessEffects::GetSplashCoverage(vertexNormal, 1.0) >= 1.0;
#			if defined(SKYLIGHTING)
	const float occlusionMargin = 0.25;
	[branch] if (hidden)
	{
		float occlusion = SphericalHarmonics::Unproject(Skylighting::SampleNoBias(worldPosition), float3(0, 0, 1));
		hidden = occlusion >= WetnessEffects::SPLASH_OCCLUSION_CUTOFF + occlusionMargin;
	}
#			endif
	return hidden;
#		endif
}

/**
 * @brief Evaluates the surface rain flow, empty where it cannot show.
 *
 * Call it where few values are live: its registers add to the caller's for every pixel, raining or not.
 */
WetnessEffects::WallRainState EvaluateWallRain(PS_INPUT input, float3 vertexNormal, bool inWorld, float nearFactor, float2 parallaxOffset)
{
	WetnessEffects::WallRainState rainFlow = (WetnessEffects::WallRainState)0;
#		if defined(WETNESS_RAIN_FLOW)
	const bool attachToModel = IsWetnessAttachedToModel();
	// Derivatives are undefined next to pixels that skip the branch below, so take them before it.
	// Differentiate before adding the camera offset to preserve nearby detail far from the origin.
	float3 positionDx = ddx(input.WorldPosition.xyz);
	float3 positionDy = ddy(input.WorldPosition.xyz);
	float3 rainPositionDx = attachToModel ? ddx(input.ModelPosition.xyz) : positionDx;
	float3 rainPositionDy = attachToModel ? ddy(input.ModelPosition.xyz) : positionDy;
	[branch] if (WetnessEffects::GetWallRainFlowBlend(input.WorldPosition.xyz, vertexNormal, inWorld, nearFactor) > 0.0)
	{
		float3 rainPosition = attachToModel ? input.ModelPosition.xyz : input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
		rainPosition += rainPositionDx * parallaxOffset.x + rainPositionDy * parallaxOffset.y;
		[branch] if (!IsWallRainHidden(input.WorldPosition.xyz, vertexNormal))
		{
			rainFlow = WetnessEffects::GetWallRainState(rainPosition, normalize(vertexNormal), positionDx, positionDy, rainPositionDx, rainPositionDy, attachToModel);
		}
	}
#		endif
	return rainFlow;
}
#	endif

#	if defined(CS_HAIR_SHADING)
#		include "Hair/Hair.hlsli"
#	endif

#	if defined(LANDSCAPE)
#		include "Common/LightingLandscape.hlsli"
#	endif

#	if defined(TERRAIN_VARIATION) && !(defined(LOD) || defined(SKIN) || defined(HAIR) || defined(EYE) || defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS) || defined(DEPTH_WRITE_DECALS))
#		define TERRAIN_VARIATION_MESH
#	endif

#	if defined(TERRAIN_VARIATION) && (defined(LANDSCAPE) || defined(TERRAIN_VARIATION_MESH))
#		include "TerrainVariation/TerrainVariation.hlsli"
#	endif

#	if defined(EM_TERRAIN_VT_LAND) || defined(EM_LOD_TERRAIN) || defined(EM_TERRAIN_VT_OBJECTS) || (defined(EM_VT_BAKE) && defined(LANDSCAPE))
#		include "ExtendedMaterials/ExtendedMaterialsTerrainVT.hlsli"
#	endif
#	if defined(EM_TERRAIN_VT_OBJECTS)
#		include "ExtendedMaterials/ExtendedMaterialsLodTerrain.hlsli"
#		if defined(SNOW_COVER)
Texture2D<float> TexSnowBlanket : register(t108);

/** Height Snow Deformation lifts the loaded land by at a world position (BlanketAt in SnowDeformation/Common.hlsli). */
float SnowBlanketRaise(float2 worldXY)
{
	const float4 blanketFade = SharedData::snowBlanketSettings.Fade;
	const float2 fromCentre = abs(worldXY - blanketFade.xy);
	const float fade = saturate(max(fromCentre.x, fromCentre.y) * blanketFade.z + blanketFade.w);
	[branch] if (fade <= 0.0) return 0.0;
	return TexSnowBlanket.SampleLevel(SampColorSampler, frac(worldXY / 8192.0 + 0.5 / 256.0), 0) * fade;
}
#		endif
#	endif

#	if defined(EXTENDED_TRANSLUCENCY) && !(defined(LOD) || defined(SKIN) || defined(HAIR) || defined(EYE) || defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS) || defined(DEPTH_WRITE_DECALS))
#		include "ExtendedTranslucency/ExtendedTranslucency.hlsli"
#		define ANISOTROPIC_ALPHA
#	endif

#	if defined(CS_SKIN)
#		include "Skin/Skin.hlsli"
#	endif

#	if defined(PHYSICAL_SKY)
#		include "PhysicalSky/Common.hlsli"
#	endif

#	define LinearSampler SampColorSampler

#	include "Common/ShadowSampling.hlsli"
#	include "Common/WindowShadow.hlsli"

#	if defined(IBL)
#		include "IBL/IBL.hlsli"
#	endif

#	if defined(EXP_HEIGHT_FOG)
#		include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#	endif

#	if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
#		include "Common/ViewMedium.hlsli"
#	endif

#	include "Common/LightingEval.hlsli"

#	if defined(TRUE_PBR) || defined(PBR_MATO)
float3 GetPBRVertexColor(float3 vertexColor)
{
	float3 linearColor = ColorManagement::PBRVertexColorToLinear(vertexColor);
	return Color::LinearSRGBToWorking(PBR::ApplyVertexAOStrength(linearColor, SharedData::truePBRSettings.VertexAOStrength));
}
#	endif

#	if defined(MULTI_LAYER_PARALLAX)
float3 BlendMultilayerParallax(float4 surface, float2 uv, float3 normalColor, float3 viewDirection, float3x3 tbn, float viewNormalAngle)
{
	static const float LayerThicknessToUV = 1.0 / 1024.0;

	float layerValue = MultiLayerParallaxData.x * TexLayerSampler.Sample(SampLayerSampler, uv).w;
	float3 tangentViewDirection = mul(viewDirection, tbn);
	float3 layerNormal = MultiLayerParallaxData.yyy * (normalColor.xyz * 2.0.xxx + float3(-1, -1, -2)) + float3(0, 0, 1);
	float layerViewAngle = dot(-tangentViewDirection.xyz, layerNormal.xyz) * 2;
	float3 layerViewProjection = -layerNormal.xyz * layerViewAngle.xxx - tangentViewDirection.xyz;
	float2 layerUv = uv * MultiLayerParallaxData.zw + (LayerThicknessToUV * (layerValue / abs(layerViewProjection.z))).xx * layerViewProjection.xy;
	float3 layerColor = ColorManagement::DiffuseToWorking(TexLayerSampler.Sample(SampLayerSampler, layerUv).xyz);
	return lerp(surface.rgb, layerColor, saturate(viewNormalAngle) * (1.0 - surface.a));
}
#	endif

#	if defined(LANDSCAPE) && defined(EMAT)
#		if defined(TRUE_PBR)
#			define LANDSCAPE_PARALLAX_ENABLED (SharedData::extendedMaterialSettings.EnableParallax)
#		else
#			define LANDSCAPE_PARALLAX_ENABLED                                 \
				(SharedData::extendedMaterialSettings.EnableTerrainParallax || \
					(SharedData::extendedMaterialSettings.EnableParallax && ((Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::THLandHasDisplacement) != 0)))
#		endif
#	endif

#	if defined(LANDSCAPE)
#		if defined(TERRAIN_VARIATION) || defined(EMAT)
#			define LANDSCAPE_OFFSET_PARAM , StochasticOffsets sharedOffset
#			define LANDSCAPE_OFFSET_ARG , sharedOffset
#		else
#			define LANDSCAPE_OFFSET_PARAM
#			define LANDSCAPE_OFFSET_ARG
#		endif

/// The landscape layer blend of one pixel, in the form the shading below consumes it.
struct LandscapeBlend
{
	float3 rgb;  // blended diffuse in working space, before Color::Albedo
	float alpha;
	float3 normalRGB;  // blended normal map sample (TruePBR layers reconstructed to three channels)
	float normalAlpha;
	float4 rmaos;  // TruePBR roughness, metallic, AO, specular level
	float4 glint;
};

#		if !defined(EM_TERRAIN_VT_LAND)
/// Blends the six landscape layers (and the seams' borrowed ones) at `uv` with the weights in `input`.
LandscapeBlend BlendLandscapeLayers(PS_INPUT input, float2 uv, bool landscapeSeams LANDSCAPE_OFFSET_PARAM)
{
	float3 blendedRGB = 0;
	float blendedAlpha = 0;
	float3 blendedNormalRGB = 0;
	float blendedNormalAlpha = 0;
	float4 glintParameters = 0;
#			if defined(TRUE_PBR)
	float4 blendedRMAOS = 0;
#			endif

#			if defined(TERRAIN_VARIATION)
#				define SampleTerrain(TEX, SAMP, UV, OFFSET) StochasticEffectBias(TEX, SAMP, UV, OFFSET, SharedData::MipBias)
#				define SampleTerrainColor(TEX, SAMP, UV, OFFSET, PBR) StochasticEffectBias(TEX, SAMP, UV, OFFSET, SharedData::MipBias, true, PBR)
#			else
#				define SampleTerrain(TEX, SAMP, UV, OFFSET) TEX.SampleBias(SAMP, UV, SharedData::MipBias)
#				define SampleTerrainColor(TEX, SAMP, UV, OFFSET, PBR) ColorManagement::DiffuseToWorking(TEX.SampleBias(SAMP, UV, SharedData::MipBias), PBR)
#			endif
#			if defined(TRUE_PBR)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(0, TexColorSampler, SampColorSampler, TexNormalSampler, SampNormalSampler, TexRMAOSSampler, SampRMAOSSampler, PBRParams1, LandscapeTexture1GlintParameters, input.LandBlendWeights1.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(1, TexLandColor2Sampler, SampLandColor2Sampler, TexLandNormal2Sampler, SampLandNormal2Sampler, TexLandRMAOS2Sampler, SampLandRMAOS2Sampler, LandscapeTexture2PBRParams, LandscapeTexture2GlintParameters, input.LandBlendWeights1.y)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(2, TexLandColor3Sampler, SampLandColor3Sampler, TexLandNormal3Sampler, SampLandNormal3Sampler, TexLandRMAOS3Sampler, SampLandRMAOS3Sampler, LandscapeTexture3PBRParams, LandscapeTexture3GlintParameters, input.LandBlendWeights1.z)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(3, TexLandColor4Sampler, SampLandColor4Sampler, TexLandNormal4Sampler, SampLandNormal4Sampler, TexLandRMAOS4Sampler, SampLandRMAOS4Sampler, LandscapeTexture4PBRParams, LandscapeTexture4GlintParameters, input.LandBlendWeights1.w)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(4, TexLandColor5Sampler, SampLandColor5Sampler, TexLandNormal5Sampler, SampLandNormal5Sampler, TexLandRMAOS5Sampler, SampLandRMAOS5Sampler, LandscapeTexture5PBRParams, LandscapeTexture5GlintParameters, input.LandBlendWeights2.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(5, TexLandColor6Sampler, SampLandColor6Sampler, TexLandNormal6Sampler, SampLandNormal6Sampler, TexLandRMAOS6Sampler, SampLandRMAOS6Sampler, LandscapeTexture6PBRParams, LandscapeTexture6GlintParameters, input.LandBlendWeights2.y)
#			else
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(0, TexColorSampler, SampColorSampler, TexNormalSampler, SampNormalSampler, input.LandBlendWeights1.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(1, TexLandColor2Sampler, SampLandColor2Sampler, TexLandNormal2Sampler, SampLandNormal2Sampler, input.LandBlendWeights1.y)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(2, TexLandColor3Sampler, SampLandColor3Sampler, TexLandNormal3Sampler, SampLandNormal3Sampler, input.LandBlendWeights1.z)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(3, TexLandColor4Sampler, SampLandColor4Sampler, TexLandNormal4Sampler, SampLandNormal4Sampler, input.LandBlendWeights1.w)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(4, TexLandColor5Sampler, SampLandColor5Sampler, TexLandNormal5Sampler, SampLandNormal5Sampler, input.LandBlendWeights2.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(5, TexLandColor6Sampler, SampLandColor6Sampler, TexLandNormal6Sampler, SampLandNormal6Sampler, input.LandBlendWeights2.y)
#			endif
	// clang-format off
	[branch] if (landscapeSeams)
	{
		LANDSCAPE_SEAMS_BLEND_EXTRAS
	}
	// clang-format on
#			undef SampleTerrain
#			undef SampleTerrainColor

	LandscapeBlend result;
	result.rgb = blendedRGB;
	result.alpha = blendedAlpha;
	result.normalRGB = blendedNormalRGB;
	result.normalAlpha = blendedNormalAlpha;
#			if defined(TRUE_PBR)
	result.rmaos = blendedRMAOS;
#			else
	result.rmaos = 0;
#			endif
	result.glint = glintParameters;
	return result;
}
#		endif  // !EM_TERRAIN_VT_LAND
#	endif      // LANDSCAPE

#	if defined(LANDSCAPE) && defined(EMAT) && defined(EM_VT_BAKE)
/// Height of borrowed layer `layer`, sampled as SampleTerrainHeights samples the engine's.
float BorrowedLayerHeight(uint layer, Texture2D<float4> colorTexture, Texture2D<float4> displacementTexture, float weight, float2 coords, float mipLevel, StochasticOffsets sharedOffset)
{
	float height = 0.0;
	[branch] if (weight > 0.01)
	{
		[branch] if (LandscapeSeams::HasFlag(LandscapeSeams::FlagDisplacement, layer))
		{
			height = (ExtendedMaterials::TerrainParallaxTexSample(displacementTexture, coords, mipLevel, sharedOffset, layer).x - 0.5) * LandscapeSeams::Data.PBRParams[layer].y;
		}
#		if !defined(TRUE_PBR)
		else
		{
			height = ExtendedMaterials::TerrainColorHeight(colorTexture, coords, mipLevel, sharedOffset, layer) - 0.5;
		}
#		endif
	}
	return height;
}

/// Blended landscape height at HeightScale 1; height blending also sharpens the weights (sum 1, the two borrowed layers last).
float BlendLandscapeHeights(float2 world, float2 coords, float mipLevels[6], StochasticOffsets sharedOffset, inout float4 w1, inout float4 w2)
{
	DisplacementParams params[6];
	[unroll] for (uint i = 0; i < 6; i++)
	{
		params[i].DisplacementScale = 1.0;
		params[i].DisplacementOffset = 0.0;
		params[i].HeightScale = 1.0;
		params[i].FlattenAmount = 0.0;
	}
#		if defined(TRUE_PBR)
	params[0].HeightScale = PBRParams1.y;
	params[1].HeightScale = LandscapeTexture2PBRParams.y;
	params[2].HeightScale = LandscapeTexture3PBRParams.y;
	params[3].HeightScale = LandscapeTexture4PBRParams.y;
	params[4].HeightScale = LandscapeTexture5PBRParams.y;
	params[5].HeightScale = LandscapeTexture6PBRParams.y;
#		endif

	const bool heightBlend = SharedData::extendedMaterialSettings.EnableHeightBlending;
	if (heightBlend)
		ExtendedMaterials::ShapeTerrainWeights(world, Permutation::HeightPyramidSlices, w1, w2);

	float engineHeights[6];
	ExtendedMaterials::SampleTerrainHeights(coords, mipLevels, params, 0.0, w1, w2.xy, sharedOffset, engineHeights);
	float heights[EM_TERRAIN_LAYERS];
	[unroll] for (uint j = 0; j < 6; j++)
		heights[j] = engineHeights[j];
	heights[6] = BorrowedLayerHeight(0, LandscapeSeams::Color0, LandscapeSeams::Displacement0, w2.z, coords, mipLevels[0], sharedOffset);
	heights[7] = BorrowedLayerHeight(1, LandscapeSeams::Color1, LandscapeSeams::Displacement1, w2.w, coords, mipLevels[0], sharedOffset);

	float height;
	if (heightBlend)
		height = ExtendedMaterials::SharpenTerrainLayers(heights, w1, w2);
	else
		height = dot(w1, float4(heights[0], heights[1], heights[2], heights[3])) + dot(w2, float4(heights[4], heights[5], heights[6], heights[7]));
	return height;
}

struct VTBakeOutput
{
	float4 Albedo: SV_Target0;
	float4 Normal: SV_Target1;
	float4 Rmaos: SV_Target2;
	float4 Height: SV_Target3;
};

/// Extended Materials terrain virtual texture bake (ExtendedMaterials TerrainVT, entry point compiled
/// with EM_VT_BAKE): the landscape material of the page texel with the same layer blend, Terrain
/// Variation, height blend and landscape seams as shading uses, stored as TerrainVT documents:
/// albedo (TerrainVT::EncodeAlbedo), tangent-space normal xy * 0.5 + 0.5 with specular power (TerrainVT::EncodeSpecPower) and gloss,
/// TruePBR RMAOS, and the raw blended height the parallax trace reads (TerrainVT::EncodeHeight).
/// Albedo carries the vertex tint (colour over its brightest channel), as the LOD background and the LOD
/// diffuse do; shading keeps only the vertex brightness where the page shows.
VTBakeOutput TerrainVTBakePS(PS_INPUT input)
{
	const float2 world = input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy;
	const bool landscapeSeams = LandscapeSeams::IsActive();
	[branch] if (landscapeSeams)
	{
		LandscapeSeams::Load(world, input.LandBlendWeights1, input.LandBlendWeights2);
	}

	float4 w1 = input.LandBlendWeights1;
	float4 w2 = float4(input.LandBlendWeights2.xy, LandscapeSeams::ExtraWeights);
	const float totalWeight = dot(w1, 1.0) + dot(w2, 1.0);
	if (totalWeight > 0.0) {
		w1 /= totalWeight;
		w2 /= totalWeight;
	}

	const float2 uv = input.TexCoord0.xy;
	float mipLevels[6];
	float maxTexDim;
	ExtendedMaterials::InitializeTerrainMipLevels(uv, mipLevels, maxTexDim);
#		if defined(TERRAIN_VARIATION)
	StochasticOffsets sharedOffset = ComputeStochasticOffsets(world, input.Position.xy);
#		else
	StochasticOffsets sharedOffset = (StochasticOffsets)0;
#		endif

	float height = 0.0;
	[branch] if (LANDSCAPE_PARALLAX_ENABLED)
	{
		height = BlendLandscapeHeights(world, uv, mipLevels, sharedOffset, w1, w2);
	}
	input.LandBlendWeights1 = w1;
	input.LandBlendWeights2.xy = w2.xy;
	LandscapeSeams::ExtraWeights = w2.zw;

	const LandscapeBlend blend = BlendLandscapeLayers(input, uv, landscapeSeams LANDSCAPE_OFFSET_ARG);

	float3 albedo = blend.rgb;
	if (!SharedData::lodBlendingSettings.DisableTerrainVertexColors)
		albedo *= ColorManagement::SRGBToWorking(input.Color.rgb / max(max(max(input.Color.r, input.Color.g), input.Color.b), EPSILON_DIVISION));

	VTBakeOutput output;
	output.Albedo = float4(TerrainVT::EncodeAlbedo(albedo), 1.0);
	output.Height = TerrainVT::EncodeHeight(height);
	// Toksvig: the blended normal-map mip shortens with the normal spread a page texel averages, so coarse
	// (distant) pages widen their highlight by it instead of sparkling.
	const float normalLength = clamp(length(blend.normalRGB * 2.0 - 1.0), 0.05, 1.0);
#		if defined(TRUE_PBR)
	float4 rmaos = saturate(blend.rmaos);
	const float alpha = rmaos.x * rmaos.x;
	rmaos.x = sqrt(sqrt(alpha * alpha + rcp(normalLength) - 1.0));
	output.Normal = float4(blend.normalRGB.xy, 0.0, saturate(blend.normalAlpha));
	output.Rmaos = saturate(rmaos);
#		else
	float specPower = dot(input.LandBlendWeights1, LandscapeTexture1to4IsSpecPower) + dot(input.LandBlendWeights2.xy, LandscapeTexture5to6IsSpecPower.xy);
	if (landscapeSeams)
		specPower += dot(LandscapeSeams::ExtraWeights, LandscapeSeams::Data.SpecPower);
	const float toksvig = normalLength / lerp(specPower, 1.0, normalLength);
	const float gloss = saturate(blend.normalAlpha) * (1.0 + toksvig * specPower) / (1.0 + specPower);
	output.Normal = float4(blend.normalRGB.xy, TerrainVT::EncodeSpecPower(toksvig * specPower), gloss);
	output.Rmaos = float4(1.0, 0.0, 1.0, 0.04);
#		endif
	return output;
}
#	endif


#	if defined(NIGHT_EYE)
#		include "NightEye/NightEye.hlsli"
#	endif

#	if defined(PHYSICAL_WATER)
#		include "PhysicalWater/MeshCover.hlsli"
// Waterfall meshes are env-mapped
#		if defined(ENVMAP) && !defined(TRUE_PBR) && !defined(LANDSCAPE)
#			define PHYSICAL_WATER_FALLS
#			include "PhysicalWater/Waterfall.hlsli"
#		endif
#	endif

#	if defined(FUR_SHELLS) && !defined(FUR_SHELLS_DEPTH)
[earlydepthstencil]
#	endif
PS_OUTPUT main(PS_INPUT input, bool frontFace : SV_IsFrontFace)
{
	PS_OUTPUT psout;

	float3 viewPosition = mul(FrameBuffer::CameraView, float4(input.WorldPosition.xyz, 1)).xyz;
	float3 viewDirection = -normalize(input.WorldPosition.xyz);
#	if defined(TRUE_PBR)
	const bool isFoliage = PBR::IsFoliageMaterial(PBRFlags);
	const bool isThinSurface = PBR::IsThinSurfaceMaterial(PBRFlags);
#		if defined(TREE_ANIM)
	const bool foliageNormals = true;
#		else
	const bool foliageNormals = isFoliage;
#		endif
	const bool thinSurfaceNormals = foliageNormals || isThinSurface;
	float3 thinSurfaceFaceNormal = PBR::GetThinSurfaceFaceNormal(input.WorldPosition.xyz, viewDirection, float3(0, 0, 1));
#	endif

	float2 screenUV = FrameBuffer::ViewToUV(viewPosition);
	float screenNoise = Random::InterleavedGradientNoise(input.Position.xy, SharedData::FrameCount);

#	if defined(DEFERRED)
	const bool inWorld = true;
#	else
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);
#	endif
	const bool inReflection = Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection;

	const float3 worldEyePosition = SharedData::GetWorldEyePosition();

	float nearFactor = smoothstep(4096.0 * 2.5, 0.0, viewPosition.z);

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	float3x3 tbn = float3x3(input.TBN0.xyz, input.TBN1.xyz, input.TBN2.xyz);

#		if !defined(TREE_ANIM) && !defined(LOD)
	// Fix incorrect vertex normals on double-sided meshes
	bool flipBackFace = !frontFace && nearFactor > 0.5;
#			if defined(TRUE_PBR)
	flipBackFace = flipBackFace && !isThinSurface;
#			endif
#			if defined(FUR_SHELLS)
	flipBackFace = flipBackFace && input.FurShell <= 0.0;
#			endif
	if (flipBackFace)
		tbn = -tbn;
#		endif

	float3x3 tbnTr = transpose(tbn);

	tbnTr[0] = normalize(tbnTr[0]);
	tbnTr[1] = normalize(tbnTr[1]);
	tbnTr[2] = normalize(tbnTr[2]);

#		if defined(TRUE_PBR)
	// Winding is constant per triangle, so this cannot split bent normals mid-surface like a per-pixel flip.
	if (thinSurfaceNormals && !frontFace)
		tbnTr = -tbnTr;
#		endif

	tbn = transpose(tbnTr);

#	endif  // defined (SKINNED) || !defined (MODELSPACENORMALS)

#	if defined(LANDSCAPE)
	const bool landscapeSeams = LandscapeSeams::IsActive();
	[branch] if (landscapeSeams)
	{
		LandscapeSeams::Load(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy, input.LandBlendWeights1, input.LandBlendWeights2);
	}
#	endif

#	if !defined(TRUE_PBR)
#		if defined(LANDSCAPE)
	float shininess = dot(input.LandBlendWeights1, LandscapeTexture1to4IsSpecPower) + input.LandBlendWeights2.x * LandscapeTexture5to6IsSpecPower.x + input.LandBlendWeights2.y * LandscapeTexture5to6IsSpecPower.y;
	if (landscapeSeams)
		shininess += dot(LandscapeSeams::ExtraWeights, LandscapeSeams::Data.SpecPower);
#		elif defined(EM_LOD_TERRAIN)
	// LOD land draws set no material constants (they hold the previous draw's); the page supplies the power.
	float shininess = 0.0;
#		else
	float shininess = HasSpecular() ? SpecularColor.w : 0.0;
#		endif  // defined (LANDSCAPE)
#	endif

#	if defined(TERRAIN_BLENDING)
	float blendFactorTerrain = 0.0;
	[flatten] if (SharedData::terrainBlendingSettings.Enabled)
	{
		float depthSampled = TerrainBlending::TerrainBlendingMaskTexture[input.Position.xy].x;

		float depthSampledLinear = SharedData::GetScreenDepth(depthSampled);
		float depthPixelLinear = SharedData::GetScreenDepth(input.Position.z);

		blendFactorTerrain = saturate((depthSampledLinear - depthPixelLinear) / 10.0);

		if (input.Position.z == depthSampled)
			blendFactorTerrain = 1;
	}
#	endif

	float2 uv = input.TexCoord0.xy;
	float2 uvOriginal = uv;
	float2 uvOriginal_ddx = ddx(uvOriginal);
	float2 uvOriginal_ddy = ddy(uvOriginal);

#	if defined(FUR_SHELLS)
	float4 furSample = 0.0;
	FurShells::Coverage furCoverage = (FurShells::Coverage)0;
	[branch] if (input.FurShell > 0.0)
	{
		furSample = FurShells::TexShell.SampleBias(SampColorSampler, uv, SharedData::MipBias);
		furCoverage = FurShells::GetCoverage(FurShells::GetStrandAlpha(furSample), FurShells::GetThreshold(input.FurShell), uv);
		if (furCoverage.Value * (1.0 - FurShells::GetRootCover(input.FurRoot)) <= screenNoise)
			discard;
	}
#		if !defined(MODELSPACENORMALS)
	float furFacing = abs(dot(tbnTr[2], viewDirection));
#		elif !defined(SKINNED)
	float3 furFacingNormal = cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz));
	float furFacing = abs(dot(furFacingNormal, viewDirection)) * rsqrt(max(dot(furFacingNormal, furFacingNormal), 1e-12));
#		endif
#	endif

	// Lattice cell comes from the geometric UV, before the parallax block below rewrites uv.
#	if !defined(LANDSCAPE) && (defined(TERRAIN_VARIATION_MESH) || defined(EMAT))
	StochasticOffsets meshOffset = (StochasticOffsets)0;
#		if defined(TERRAIN_VARIATION_MESH)
	const bool applyMeshTV = (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::TVMeshVariation) != 0;
	[branch] if (applyMeshTV)
	{
		meshOffset = ComputeStochasticOffsetsMesh(uvOriginal, input.Position.xy);
	}
#		else
	const bool applyMeshTV = false;
#		endif
#	endif

#	if defined(TERRAIN_VARIATION_MESH) && !defined(LANDSCAPE)
#		define MESH_TV_SAMPLE(DEST, TEX, SAMP, UV)                     \
			{                                                           \
				[branch] if (applyMeshTV)                               \
				{                                                       \
					DEST = StochasticEffect(TEX, SAMP, UV, meshOffset); \
				}                                                       \
				else                                                    \
				{                                                       \
					DEST = TEX.Sample(SAMP, UV);                        \
				}                                                       \
			}
#		define MESH_TV_SAMPLE_BIAS(DEST, TEX, SAMP, UV)                                         \
			{                                                                                    \
				[branch] if (applyMeshTV)                                                        \
				{                                                                                \
					DEST = StochasticEffectBias(TEX, SAMP, UV, meshOffset, SharedData::MipBias); \
				}                                                                                \
				else                                                                             \
				{                                                                                \
					DEST = TEX.SampleBias(SAMP, UV, SharedData::MipBias);                        \
				}                                                                                \
			}
#		define MESH_TV_HEIGHT(DEST, TEX, SAMP, UV, MIP, CHANNEL)                            \
			{                                                                                \
				[branch] if (applyMeshTV)                                                    \
				{                                                                            \
					DEST = StochasticHeightChannel(TEX, SAMP, UV, MIP, CHANNEL, meshOffset); \
				}                                                                            \
				else                                                                         \
				{                                                                            \
					DEST = TEX.SampleLevel(SAMP, UV, MIP)[CHANNEL];                          \
				}                                                                            \
			}
#	else
#		define MESH_TV_SAMPLE(DEST, TEX, SAMP, UV) DEST = TEX.Sample(SAMP, UV)
#		define MESH_TV_SAMPLE_BIAS(DEST, TEX, SAMP, UV) DEST = TEX.SampleBias(SAMP, UV, SharedData::MipBias)
#		define MESH_TV_HEIGHT(DEST, TEX, SAMP, UV, MIP, CHANNEL) DEST = TEX.SampleLevel(SAMP, UV, MIP)[CHANNEL]
#	endif

#	if defined(EMAT)
	// Over the last quarter of ParallaxCheapDistance the shadow trace steps down to far quality one iteration at a time,
	// and terrain point-light parallax shadows (hasTerrainParallaxShadow, cut at that distance) fade out.
	const float parallaxFarFade = smoothstep(0.75 * ExtendedMaterials::ParallaxCheapDistance, ExtendedMaterials::ParallaxCheapDistance, viewPosition.z);
	float parallaxShadowQuality = lerp(ExtendedMaterials::ParallaxNearShadowQuality, ExtendedMaterials::ParallaxFarShadowQuality, parallaxFarFade);
	float terrainDirectionalShadowQuality = parallaxShadowQuality;
#		define COMPUTE_TERRAIN_SHADOW_BASE(OUT_SH0) ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, uv, mipLevels, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset, OUT_SH0)
#		define EVAL_TERRAIN_DIR_SHADOW(BASE_SH0, DIR_TS) ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, uv, mipLevels, DIR_TS, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset, BASE_SH0)
#	endif

#	if defined(LANDSCAPE)
#		if defined(TERRAIN_VARIATION) || defined(EMAT)
#			if defined(TERRAIN_VARIATION)
	StochasticOffsets sharedOffset = ComputeStochasticOffsets(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy, input.Position.xy);
#			else
	StochasticOffsets sharedOffset = (StochasticOffsets)0;
#			endif
#		endif
#		if defined(EMAT)
	float mipLevels[6];
	bool hasTerrainParallaxShadow = false;
#		endif
#	else
	float mipLevel = 0;
#	endif  // LANDSCAPE
	float sh0 = 0;
	float2 parallaxSurfaceHeight = float2(0.5, 0.0);
#	if defined(SNOW_COVER) && defined(EMAT)
	bool snowHeightSampled = false;
#	endif
	float snowBuried = 0.0;
#	if defined(LANDSCAPE)
	// snow deformation bury amount rides in WorldPosition.w (SnowDeformationDS.hlsl)
	snowBuried = saturate(input.WorldPosition.w - 1.0);
#	endif

#	if defined(EMAT)
#		if defined(LANDSCAPE)
	DisplacementParams displacementParams[6];
	displacementParams[0].DisplacementScale = 1.f;
	displacementParams[0].DisplacementOffset = 0.f;
	displacementParams[0].HeightScale = 1;
	displacementParams[0].FlattenAmount = 0;
#		else
	DisplacementParams displacementParams;
	displacementParams.DisplacementScale = 1.f;
	displacementParams.DisplacementOffset = 0.f;
	displacementParams.HeightScale = 1;
	displacementParams.FlattenAmount = 0;
#		endif

#	endif

	float curvature = 0;
	float normalSmoothness = 0;

#	if !defined(MODELSPACENORMALS)
	float3 vertexNormal = tbnTr[2];
#		if defined(EMAT)

	if (SharedData::extendedMaterialSettings.EnableParallaxWarpingFix
#			if defined(LANDSCAPE)
	    && LANDSCAPE_PARALLAX_ENABLED
#			endif
	) {
		float3 ndx = ddx(vertexNormal);
		float3 ndy = ddy(vertexNormal);
		float3 fdx = ddx(input.WorldPosition.xyz);
		float3 fdy = ddy(input.WorldPosition.xyz);
		float fragSize = rcp(length(max(abs(fdx), abs(fdy))));
		float normalDelta = length(max(abs(ndx), abs(ndy))) * fragSize;
		float3 flatWorldNormal = normalize(-cross(fdx, fdy));
		normalSmoothness = saturate(1.0 - dot(vertexNormal, flatWorldNormal));
#			if defined(LANDSCAPE)
		curvature = sqrt(normalDelta);
		displacementParams[0].HeightScale = saturate(1.0 - curvature);
		displacementParams[0].FlattenAmount = (normalSmoothness + curvature);
#			else
		// Objects: do not crush HeightScale (that flattens convex faces you are looking at).
		// Only add FlattenAmount past the facing hemisphere (grazing > facing) and only if bent.
		// Flat walls stay at bend ≈ 0. Flatten tracks UV stretch (÷ facing).
		curvature = normalDelta;
		float facing = saturate(dot(vertexNormal, viewDirection));
		float grazing = 1.0 - facing;
		float bend = saturate(normalSmoothness + curvature);
		float silhouette = saturate(grazing - facing);
		// Cap FlattenAmount: ÷facing tracks UV stretch but can explode at grazing (~14× at the 0.0625 floor).
		displacementParams.FlattenAmount = saturate(silhouette * bend * rcp(max(facing, 0.0625)));
#			endif
	}
#		endif
#	endif

	float3 entryNormal = 0;
	float3 entryNormalTS = 0;
	float eta = 1;
	float3 refractedViewDirection = viewDirection;
	float4 sampledCoatColor = PBRParams2;
	float3 complexSpecular = 1.0;  // Declare complexSpecular at a higher scope so it's available throughout the shader (NEEDED FOR STOCH. FIX)

#	if defined(EMAT)
#		if defined(PARALLAX) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
	if (SharedData::extendedMaterialSettings.EnableParallax) {
		mipLevel = ExtendedMaterials::GetMipLevel(uv, TexParallaxSampler);
		uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, viewDirection, tbnTr, screenNoise, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, displacementParams, applyMeshTV, meshOffset, parallaxSurfaceHeight);
		if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
			MESH_TV_HEIGHT(sh0, TexParallaxSampler, SampParallaxSampler, uv, mipLevel, 0);
#			if defined(SNOW_COVER)
			snowHeightSampled = true;
#			endif
		}
	}
#		endif  // defined(PARALLAX) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

	bool complexMaterial = false;
	bool complexMaterialParallax = false;
	float4 complexMaterialColor = 1.0;

#		if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float4 envMaskSample;
	MESH_TV_SAMPLE(envMaskSample, TexEnvMaskSampler, SampEnvMaskSampler, uv);
	float envMaskBase = envMaskSample.x;
	if (SharedData::extendedMaterialSettings.EnableComplexMaterial) {
		const float kMaskEpsilon = (4.0 / 255.0);

		const float4 mipSample = TexEnvMaskSampler.SampleLevel(SampEnvMaskSampler, uv, 15);
		complexMaterial = mipSample.w < (1.0 - kMaskEpsilon);

		const bool grayscaleMask = (abs(mipSample.x - mipSample.y) < kMaskEpsilon) &&
		                           (abs(mipSample.x - mipSample.z) < kMaskEpsilon) &&
		                           (abs(mipSample.y - mipSample.z) < kMaskEpsilon);
		// Preserve height-only masks while rejecting grayscale environment masks
		const bool solidBlackHeightMask = all(mipSample.xyz < kMaskEpsilon) &&
		                                  mipSample.w > kMaskEpsilon &&
		                                  mipSample.w < (1.0 - kMaskEpsilon);
		if (grayscaleMask && !solidBlackHeightMask)
			complexMaterial = false;

		if (complexMaterial) {
			if (envMaskSample.w > kMaskEpsilon && envMaskSample.w < (1.0 - kMaskEpsilon)) {
				complexMaterialParallax = true;
				mipLevel = ExtendedMaterials::GetMipLevel(uv, TexEnvMaskSampler);
				uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, viewDirection, tbnTr, screenNoise, TexEnvMaskSampler, SampTerrainParallaxSampler, 3, ExtendedMaterials::HeightSourceMeshEnvMask, displacementParams, applyMeshTV, meshOffset, parallaxSurfaceHeight);
				if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
					MESH_TV_HEIGHT(sh0, TexEnvMaskSampler, SampEnvMaskSampler, uv, mipLevel, 3);
#			if defined(SNOW_COVER)
					snowHeightSampled = true;
#			endif
				}
				MESH_TV_SAMPLE(complexMaterialColor, TexEnvMaskSampler, SampEnvMaskSampler, uv);
			} else {
				complexMaterialColor = envMaskSample;
			}
			envMaskBase = complexMaterialColor.x;
		}
	}
#		endif  // ENVMAP

#		if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	bool PBRParallax = false;
	[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture0) != 0)
	{
		float4 sampledCoatProperties;
		MESH_TV_SAMPLE(sampledCoatProperties, TexRimSoftLightWorldMapOverlaySampler, SampRimSoftLightWorldMapOverlaySampler, uv);
		sampledCoatColor.rgb *= Color::Albedo(Color::LinearSRGBToWorking(sampledCoatProperties.rgb));
		sampledCoatColor.a *= sampledCoatProperties.a;
	}
#			if !defined(FACEGEN) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
	[branch] if (SharedData::extendedMaterialSettings.EnableParallax && (PBRFlags & PBR::Flags::HasDisplacement) != 0)
	{
		PBRParallax = true;
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			displacementParams.HeightScale *= PBRParams1.y;
			displacementParams.DisplacementScale = 0.5;
			displacementParams.DisplacementOffset = -0.25;

			eta = lerp(1.0, (1 - sqrt(MultiLayerParallaxData.y)) / (1 + sqrt(MultiLayerParallaxData.y)), sampledCoatColor.w);
			[branch] if ((PBRFlags & PBR::Flags::CoatNormal) != 0)
			{
				entryNormalTS = normalize(TransformNormal(TexBackLightSampler.Sample(SampBackLightSampler, uvOriginal).xyz));
			}
			else
			{
				float3 entryNormalSample = TexNormalSampler.Sample(SampNormalSampler, uvOriginal).xyz;
#				if !defined(MODELSPACENORMALS)
				entryNormalSample = Math::ReconstructTwoChannelNormal(entryNormalSample);
#				endif
				entryNormalTS = normalize(TransformNormal(entryNormalSample));
			}
			entryNormal = normalize(mul(tbn, entryNormalTS));
			refractedViewDirection = -refract(-viewDirection, entryNormal, eta);
		}
		else
		{
			displacementParams.HeightScale *= PBRParams1.y;
		}
		mipLevel = ExtendedMaterials::GetMipLevel(uv, TexParallaxSampler);
		uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, refractedViewDirection, tbnTr, screenNoise, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, displacementParams, applyMeshTV, meshOffset, parallaxSurfaceHeight);
		if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
			MESH_TV_HEIGHT(sh0, TexParallaxSampler, SampParallaxSampler, uv, mipLevel, 0);
#				if defined(SNOW_COVER)
			snowHeightSampled = true;
#				endif
		}
	}
#			endif  // !FACEGEN && (SKINNED || !MODELSPACENORMALS)
#		endif      // TRUE_PBR

#	elif defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float4 envMaskSample;
	MESH_TV_SAMPLE(envMaskSample, TexEnvMaskSampler, SampEnvMaskSampler, uv);
	float envMaskBase = envMaskSample.x;
#	endif  // EMAT

	float2 diffuseUv = uv;

#	if defined(SPARKLE)
	diffuseUv = ProjectedUVParams2.yy * input.TexCoord0.zw;
#	endif  // SPARKLE

#	if defined(LANDSCAPE)
	// Normalise blend weights
	float totalWeight = input.LandBlendWeights1.x + input.LandBlendWeights1.y + input.LandBlendWeights1.z +
	                    input.LandBlendWeights1.w + input.LandBlendWeights2.x + input.LandBlendWeights2.y;
	if (landscapeSeams) {
		totalWeight += dot(LandscapeSeams::ExtraWeights, 1.0);
		if (totalWeight > 0.0)
			LandscapeSeams::ExtraWeights /= totalWeight;
	}
	if (totalWeight > 0.0) {
		input.LandBlendWeights1 /= totalWeight;
		input.LandBlendWeights2.xy /= totalWeight;
	}
	float3 blendedRGB = 0;
	float blendedAlpha = 0;
	float3 blendedNormalRGB = 0;
	float blendedNormalAlpha = 0;

#		if defined(TRUE_PBR)
	float4 blendedRMAOS = 0;
#		endif

#		if defined(EMAT)
	if (LANDSCAPE_PARALLAX_ENABLED) {
		float terrainMaxTexDim = 0.0;
		ExtendedMaterials::InitializeTerrainMipLevels(uv, mipLevels, terrainMaxTexDim);
		// Buried land has no relief of its own; InitTerrainParallax keeps this scale for every height it reads
		displacementParams[0].HeightScale *= 1.0 - snowBuried;
		ExtendedMaterials::InitTerrainParallax(input, uv, displacementParams[0].HeightScale);
		displacementParams[1] = displacementParams[0];
		displacementParams[2] = displacementParams[0];
		displacementParams[3] = displacementParams[0];
		displacementParams[4] = displacementParams[0];
		displacementParams[5] = displacementParams[0];
#			if defined(TRUE_PBR)
		displacementParams[0].HeightScale *= PBRParams1.y;
		displacementParams[1].HeightScale *= LandscapeTexture2PBRParams.y;
		displacementParams[2].HeightScale *= LandscapeTexture3PBRParams.y;
		displacementParams[3].HeightScale *= LandscapeTexture4PBRParams.y;
		displacementParams[4].HeightScale *= LandscapeTexture5PBRParams.y;
		displacementParams[5].HeightScale *= LandscapeTexture6PBRParams.y;
#			endif

#			if !defined(EM_TERRAIN_VT_LAND)  // the virtual texture bakes the broken-up weights per page
		if (SharedData::extendedMaterialSettings.EnableHeightBlending) {
			float4 w2 = float4(input.LandBlendWeights2.xy, LandscapeSeams::ExtraWeights);
			ExtendedMaterials::BreakUpTerrainWeights(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy, Permutation::HeightPyramidSlices, input.LandBlendWeights1, w2);
			input.LandBlendWeights2.xy = w2.xy;
			LandscapeSeams::ExtraWeights = w2.zw;
		}
#			endif
		float weights[6];
		weights[0] = input.LandBlendWeights1.x;
		weights[1] = input.LandBlendWeights1.y;
		weights[2] = input.LandBlendWeights1.z;
		weights[3] = input.LandBlendWeights1.w;
		weights[4] = input.LandBlendWeights2.x;
		weights[5] = input.LandBlendWeights2.y;

		const bool terrainHasDisplacement = ExtendedMaterials::TerrainHasAnyDisplacement() &&
		                                    ExtendedMaterials::TerrainMaxWeightedHeightScale(input, displacementParams) > 0.01;
		const bool doTerrainPom = viewPosition.z < 2048.0 && terrainHasDisplacement;
		[branch] if (doTerrainPom)
		{
			uv = ExtendedMaterials::GetParallaxCoords(input, viewPosition.z, uv, mipLevels, viewDirection, tbnTr, screenNoise, displacementParams, sharedOffset, parallaxSurfaceHeight, weights);
		}
#			if !defined(EM_TERRAIN_VT_LAND)  // the virtual texture bakes the height blend per page
		else if (SharedData::extendedMaterialSettings.EnableHeightBlending && viewPosition.z < 2048.0)
		{
			// Fades out over the same range as the parallax path's height blend (GetParallaxCoords).
			const float nearBlendToFar = smoothstep(1024.0 * 1024.0, 2048.0 * 2048.0, viewPosition.z * viewPosition.z);
			float unusedHeight;
			unusedHeight = ExtendedMaterials::GetTerrainHeight(screenNoise, input, uv, mipLevels, displacementParams, sqrt(saturate(1.0 - nearBlendToFar)), input.LandBlendWeights1, input.LandBlendWeights2.xy, sharedOffset, weights);
		}
#			endif

		if (SharedData::extendedMaterialSettings.EnableHeightBlending) {
			input.LandBlendWeights1.x = weights[0];
			input.LandBlendWeights1.y = weights[1];
			input.LandBlendWeights1.z = weights[2];
			input.LandBlendWeights1.w = weights[3];
			input.LandBlendWeights2.x = weights[4];
			input.LandBlendWeights2.y = weights[5];
			// Height blending covers only the engine layers; scale them back to their share beside the borrowed ones.
			const float engineWeight = dot(input.LandBlendWeights1, 1.0) + input.LandBlendWeights2.x + input.LandBlendWeights2.y;
			if (landscapeSeams && engineWeight > 0.0) {
				const float engineScale = saturate(1.0 - dot(LandscapeSeams::ExtraWeights, 1.0)) / engineWeight;
				input.LandBlendWeights1 *= engineScale;
				input.LandBlendWeights2.xy *= engineScale;
			}
		}
		hasTerrainParallaxShadow =
			viewPosition.z < ExtendedMaterials::ParallaxCheapDistance &&
			ExtendedMaterials::TerrainHasAnyDisplacement() &&
			ExtendedMaterials::TerrainMaxWeightedHeightScale(input, displacementParams) > 0.01;
	}
#		endif  // EMAT
#	endif      // LANDSCAPE

#	if defined(WETNESS_EFFECTS)
	float2 wetnessParallaxOffset = 0.0;
#		if defined(EMAT)
#			if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		parallaxSurfaceHeight.y = 0.0;
#			endif
	wetnessParallaxOffset = WetnessEffects::GetParallaxSampleOffset(uv - uvOriginal, uvOriginal_ddx, uvOriginal_ddy, parallaxSurfaceHeight.y);
#		endif
#		if !defined(MODELSPACENORMALS) && !defined(LANDSCAPE)
	WetnessEffects::WallRainState wetnessRainFlow = EvaluateWallRain(input, vertexNormal, inWorld, nearFactor, wetnessParallaxOffset);
#		endif
#	endif

#	if defined(SPARKLE)
	diffuseUv = ProjectedUVParams2.yy * (input.TexCoord0.zw + (uv - uvOriginal));
#	else
	diffuseUv = uv;
#	endif  // SPARKLE

#	if defined(EYE_SHADING) && !defined(MODELSPACENORMALS)
	diffuseUv = EyeShading::GetIrisUV(diffuseUv, viewDirection, tbnTr, TexNormalSampler.Sample(SampNormalSampler, uv).w);
#	endif

	float4 baseColor = 0;
	float4 normal = 0;
	float glossiness = 0;
#	if defined(CS_HAIR_SHADING)
	// A marked hair normal map (HairSpecular::NormalFlowMarker) holds the normal xy in RG and the flow xy in BA.
	const bool hairNormalFlow = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::HairNormalFlow) != 0;
	float2 packedHairFlow = 0;
#	endif
#	if defined(CS_SKIN)
	SharedData::SkinData skinData = Skin::GetSkinData();
#		if defined(CS_SKIN_SHADING)
	const bool skinEnabled = skinData.skinParams.w > 0.0f;
#		else
	const bool skinEnabled = SharedData::skinData.skinParams.w > 0.0f;
#		endif
#		if defined(CS_SKIN_SHADING)
	float skinRoughness = 1;
	float skinSpecular = 1;
	float skinFuzzMask = 1;
	float skinWetMask = 1;
	float skinAO = 1;
#		endif
#	endif

	float4 rawRMAOS = 0;

	float4 glintParameters = 0;

#	if defined(LANDSCAPE)
#		if defined(EM_TERRAIN_VT_LAND)
	// The layers are blended once per page (TerrainVTBakePS) and sampled here at the displaced point. The
	// footprint is that of the undisplaced position, which shares the pixel's derivatives.
	const float2 vtDX = ddx(input.WorldPosition.xy);
	const float2 vtDY = ddy(input.WorldPosition.xy);
	float2 vtWorld = input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy;
	[branch] if (LANDSCAPE_PARALLAX_ENABLED && ExtendedMaterials::terrainParallax.valid)
	{
		vtWorld = ExtendedMaterials::TerrainParallaxWorld(uv);
	}
	const TerrainVT::Result vt = TerrainVT::Sample(vtWorld, vtDX, vtDY);
	// Nothing resident yet: neutral grey with the vertex normal; vertex colour applies below as always.
	blendedRGB = TerrainVT::DecodeAlbedo(vt.hit ? vt.albedo.rgb + (1.0 - vt.albedo.a) * 0.5 : 0.5);
	// A baked texel already carries the vertex tint (TerrainVTBakePS): keep only its brightness, the vertex AO.
	if (vt.hit && vt.albedo.a > 0.5)
		input.Color.rgb = max(max(input.Color.r, input.Color.g), input.Color.b);
	blendedAlpha = 1.0;
	const float4 vtNormal = vt.hit ? vt.normalGloss : float4(0.5, 0.5, 0.5, 0.0);
	const float2 vtNormalXY = vtNormal.xy * 2.0 - 1.0;
	blendedNormalRGB = float3(vtNormal.xy, sqrt(saturate(1.0 - dot(vtNormalXY, vtNormalXY))) * 0.5 + 0.5);
	blendedNormalAlpha = vtNormal.w;
#			if defined(TRUE_PBR)
	blendedRMAOS = vt.hit ? vt.rmaos : float4(1.0, 0.0, 1.0, 0.04);
#			endif
#		else
	{
		const LandscapeBlend landBlend = BlendLandscapeLayers(input, uv, landscapeSeams LANDSCAPE_OFFSET_ARG);
		blendedRGB = landBlend.rgb;
		blendedAlpha = landBlend.alpha;
		blendedNormalRGB = landBlend.normalRGB;
		blendedNormalAlpha = landBlend.normalAlpha;
#			if defined(TRUE_PBR)
		blendedRMAOS = landBlend.rmaos;
		glintParameters = landBlend.glint;
#			endif
	}
#		endif

	float4 sampledBaseColor = float4(blendedRGB, blendedAlpha);
	baseColor = float4(Color::Albedo(blendedRGB), blendedAlpha);
	normal = float4(blendedNormalRGB, blendedNormalAlpha);
#		if defined(TRUE_PBR)
	rawRMAOS = blendedRMAOS;
#		endif
#	else  // Non-landscape code
	float4 sampledBaseColor;
	MESH_TV_SAMPLE_BIAS(sampledBaseColor, TexColorSampler, SampColorSampler, diffuseUv);
#		if defined(FUR_SHELLS)
	if (input.FurShell > 0.0 && FurShells::ShellColor > 0.0) {
		float3 furColor = furSample.rgb;
		if (FurShells::ShellEncoding > 0.0)
			furColor = TransferFunctions::LinearToSRGB(furColor);
		else if (FurShells::ShellEncoding < 0.0)
			furColor = TransferFunctions::SRGBToLinear(furColor);
		sampledBaseColor.rgb = lerp(sampledBaseColor.rgb, furColor, FurShells::ShellColor);
	}
#		endif
#		if defined(ENABLE_LL) && defined(FACEGEN)
	sampledBaseColor.rgb = GetFacegenBaseColor(sampledBaseColor.rgb, uv);
#		elif defined(ENABLE_LL) && defined(FACEGEN_RGB_TINT)
	sampledBaseColor.rgb = GetFacegenRGBTintBaseColor(sampledBaseColor.rgb, uv);
#		endif
#		if defined(LODLANDNOISE) && defined(SNOW_COVER)
	float3 lodLandNoiseScale = 1.0;  // Applied after Snow Cover, so snow stays free of the noise
#		endif
#		if defined(LODLANDNOISE) && defined(ENABLE_LL)
	// Multiplied before the decode: on linear colour the same factor would darken far less.
	baseColor = ColorManagement::DiffuseToWorking(float4(sampledBaseColor.rgb * GetLodLandNoiseMultiplier(sampledBaseColor.rgb, uv), sampledBaseColor.a));
#			if defined(SNOW_COVER)
	if (SnowCover::IsActive()) {
		const float3 noisyBaseColor = baseColor.rgb;
		baseColor = ColorManagement::DiffuseToWorking(sampledBaseColor);
		lodLandNoiseScale = Color::EnbColorPow(noisyBaseColor / max(baseColor.rgb, EPSILON_DIVISION));
	}
#			endif
#		else
	baseColor = Permutation::BaseTextureIsWorking ? sampledBaseColor : ColorManagement::DiffuseToWorking(sampledBaseColor, PBRTextures);
#		endif
	baseColor.rgb = Color::Albedo(baseColor.rgb);
	float4 normalColor;
	MESH_TV_SAMPLE_BIAS(normalColor, TexNormalSampler, SampNormalSampler, uv);
#		if (defined(TRUE_PBR) || defined(CS_SKIN_SHADING)) && !defined(MODELSPACENORMALS)
	normalColor.xyz = Math::ReconstructTwoChannelNormal(normalColor.xyz);
#		endif
#		if defined(CS_HAIR_SHADING)
	if (hairNormalFlow) {
		packedHairFlow = normalColor.zw;
		normalColor.xyz = Math::ReconstructTwoChannelNormal(float3(normalColor.xy, 0.0f));
		normalColor.w = 0.0f;  // A holds flow y, not a specular or reflection mask
	}
#		endif
	normal = normalColor;
#		if defined(TRUE_PBR)
	MESH_TV_SAMPLE_BIAS(rawRMAOS, TexRMAOSSampler, SampRMAOSSampler, diffuseUv);
	rawRMAOS *= float4(PBRParams1.x, 1, 1, PBRParams1.z);
	if ((PBRFlags & PBR::Flags::Glint) != 0) {
		glintParameters = MultiLayerParallaxData;
	}
#		endif
#	endif

#	if defined(LOD_BLENDING)
#		if defined(LODOBJECTS) || defined(LODOBJECTSHD)
	baseColor.xyz = pow(abs(baseColor.xyz), SharedData::lodBlendingSettings.LODObjectGamma) * SharedData::lodBlendingSettings.LODObjectBrightness;
#		elif defined(LODLANDSCAPE)
	baseColor.xyz = pow(abs(baseColor.xyz), SharedData::lodBlendingSettings.LODTerrainGamma) * SharedData::lodBlendingSettings.LODTerrainBrightness;
#		endif
#	endif  // LOD_BLENDING

#	if defined(CS_SKIN_SHADING)
	float4 skinsk = 0;
	float4 skinExtra = 1;
	float4 skinWetnessSample = 0;
	bool hasSkinExtra = Skin::skinMaterialFlags.x > 0.5f;
	bool hasSkinWetness = Skin::skinMaterialFlags.y > 0.5f;
	if (skinEnabled && Skin::skinMaterialFlags.w > 0.5f) {
		skinsk = TexSkinSkSampler.Sample(SampColorSampler, uv);
	}
	float4 skinWetnessNormal = float4(0.5f, 0.5f, 1.f, 1.f);

	if (hasSkinExtra && skinEnabled) {
		skinExtra = TexSkinExtraSampler.Sample(SampColorSampler, uv);
		skinRoughness = skinExtra.x;
		skinFuzzMask = skinExtra.y;
		skinAO = skinExtra.z;
		skinSpecular = skinExtra.w;
	}
	if (hasSkinWetness && skinEnabled) {
		skinWetnessSample = TexSkinWetnessSampler.Sample(SampColorSampler, uv);
		skinWetnessNormal.xyz = skinWetnessSample.xyz;
		skinWetMask = saturate(skinWetnessSample.w);
	} else {
		skinWetMask = 1.0;
	}
#	endif

#	if defined(MODELSPACENORMALS)
#		if defined(LODLANDNOISE)
	normal.xyz = normal.xzy - 0.5.xxx;
#			if !defined(ENABLE_LL)
	const float lodLandNoiseMultiplier = GetLodLandNoiseMultiplier(baseColor.xyz, uv);
#				if defined(SNOW_COVER)
	[flatten] if (SnowCover::IsActive())
		lodLandNoiseScale = lodLandNoiseMultiplier;
	else
#				endif
		baseColor.xyz *= lodLandNoiseMultiplier;
#			endif
	normal.xyz *= 2;
	normal.w = 1;
	glossiness = 0;
#		elif defined(LODLANDSCAPE)
	normal.xyz = 2.0.xxx * (-0.5.xxx + normal.xzy);
	normal.w = 1;
	glossiness = 0;
#		else
	normal.xyz = normal.xzy * 2.0.xxx + -1.0.xxx;
	normal.w = 1;
	glossiness = TexSpecularSampler.Sample(SampSpecularSampler, uv).x;
#		endif  // LODLANDNOISE
#	else
	normal.xyz = TransformNormal(normal.xyz);
	glossiness = normal.w;
#	endif  // MODELSPACENORMALS

#	if defined(EM_LOD_TERRAIN) && !defined(TRUE_PBR)
	// LOD land never runs the TruePBR permutation; where its page was baked from TruePBR land, it shades its
	// specular as PBR from the page's RMAOS (weight: that page's coverage) so it matches the loaded land.
	float4 lodPbrRmaos = 0;
	float lodPbrWeight = 0;
#	endif
#	if defined(EM_LOD_TERRAIN)
	{
		// Pages baked from the real landscape layers replace the LOD diffuse (and its noise) where resident.
		// The page albedo is premultiplied by its coverage, which is 0 where no layers were baked.
		const TerrainVT::Result lodTerrain = TerrainVT::Sample(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy, ddx(input.WorldPosition.xy), ddy(input.WorldPosition.xy));
		const float coverage = lodTerrain.hit ? lodTerrain.albedo.a : 0.0;
		if (coverage > 0.0) {
			baseColor.rgb = lerp(baseColor.rgb, Color::Albedo(TerrainVT::DecodeAlbedo(lodTerrain.albedo.rgb / coverage)), coverage);
			// The page albedo carries the land's vertex tint; the LOD mesh's own vertex colour would darken it twice.
			input.Color.rgb = lerp(input.Color.rgb, 1.0, coverage);
#		if defined(LODLANDNOISE) && defined(SNOW_COVER)
			lodLandNoiseScale = lerp(lodLandNoiseScale, 1.0, coverage);
#		endif
			// The page normal is tangent space on loaded land's basis (tangent +x, bitangent +y), here
			// rebuilt around the LOD land's model-space normal.
			const float3 lodNormal = normalize(normal.xyz);
			const float3 tangent = normalize(float3(1.0, 0.0, 0.0) - lodNormal * lodNormal.x);
			const float3 bitangent = cross(lodNormal, tangent);
			const float2 detailXY = lodTerrain.normalGloss.xy * 2.0 - 1.0;
			const float3 detail = tangent * detailXY.x + bitangent * detailXY.y + lodNormal * sqrt(saturate(1.0 - dot(detailXY, detailXY)));
			normal.xyz = lerp(normal.xyz, normalize(detail) * length(normal.xyz), coverage);
#		if !defined(TRUE_PBR)
			// Specular as loaded land.
			float pageShininess, pageGloss;
			TerrainVT::LegacySpecular(lodTerrain, pageShininess, pageGloss);
			shininess = lerp(shininess, pageShininess, coverage);
			glossiness = lerp(glossiness, pageGloss, coverage);
			// A legacy page stores its specular power in normalGloss.z; a TruePBR page leaves it 0 (TerrainVT::PbrShare).
			lodPbrRmaos = lodTerrain.rmaos;
			lodPbrWeight = TerrainVT::PbrShare(lodTerrain.normalGloss.z) * coverage;
#		endif
		}
	}
#	endif

#	if defined(WORLD_MAP)
	normal.xyz = GetWorldMapNormal(input, normal.xyz, sampledBaseColor.xyz);
#	endif  // WORLD_MAP

#	if defined(EMAT_ENVMAP)
	complexMaterial = complexMaterial && complexMaterialColor.y > (4.0 / 255.0);
	shininess = lerp(shininess, shininess * complexMaterialColor.y, complexMaterial);
	if (complexMaterial) {
		complexSpecular = lerp(1.0, Color::UndoEnbColorPow(baseColor.xyz), complexMaterialColor.z);
#		if defined(VANILLA_FRESNEL)
		complexSpecular = saturate(complexSpecular * (SharedData::vanillaFresnelSettings.Enable ? SharedData::vanillaFresnelSettings.ComplexMaterialF0Multiplier : 1.0));
#		endif
		baseColor.xyz = lerp(baseColor.xyz, 0.0, complexMaterialColor.z);
	}
#	endif  // defined (EMAT) && defined(ENVMAP)

#	if defined(FACEGEN) && !defined(ENABLE_LL)
	baseColor.xyz = GetFacegenBaseColor(baseColor.xyz, uv);
#	elif defined(FACEGEN_RGB_TINT) && !defined(ENABLE_LL)
	baseColor.xyz = GetFacegenRGBTintBaseColor(baseColor.xyz, uv);
#	endif  // FACEGEN

#	if defined(FUR_SHELLS)
	float furOcclusion = 1.0;
	if (input.FurShell > 0.0) {
#		if defined(MODELSPACENORMALS) && defined(SKINNED)
		// The model-space normal map is smooth across triangles; screen derivatives of the shell would show its facets.
		float furFacing = abs(dot(normalize(mul(tbn, normal.xyz)), viewDirection));
#		endif
		furOcclusion = FurShells::GetDarkening(input.FurShell, furFacing);
		baseColor.xyz *= furOcclusion;
	}
#	endif

#	if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		baseColor.xyz = baseColor.xyz * skinData.skinParams2.w;
	}
#	endif  // CS_SKIN

#	if defined(EYE) && !defined(EYE_SHADING)
	// Lids and lashes shade the eyeball: most under the upper lid, a little above the lower one.
	// EyeNormal points out from the centre of the eye, so its height tells how close a pixel is to either lid.
	const float3 eyeBallNormal = normalize(input.EyeNormal);
	// A closing lid brings its shadow down with it; a squint raises the lower one as well.
#		if defined(CS_SKIN)
	const float eyeBlink = max(Skin::skinFaceWeights[1].z, Skin::skinFaceWeights[1].w);
	const float eyeSquint = max(Skin::skinFaceWeights[1].x, Skin::skinFaceWeights[1].y);
#		else
	const float eyeBlink = 0, eyeSquint = 0;
#		endif
	const float eyeUpperLid = 0.5f * eyeBlink + 0.2f * eyeSquint;
	const float eyeLowerLid = 0.3f * eyeSquint;
	const float eyeLidShade = smoothstep(-0.05f - eyeUpperLid, 0.5f - eyeUpperLid, eyeBallNormal.z) + 0.35f * smoothstep(0.15f - eyeLowerLid, 0.5f - eyeLowerLid, -eyeBallNormal.z);
	const float eyeOcclusion = 1.0f - SharedData::skinData.eyeParams.x * saturate(eyeLidShade);
	baseColor.xyz *= eyeOcclusion;
#	endif

#	if defined(CS_HAIR_SHADING)
	// Vertex RGB is an ordinary colour over the NPC hair colour; black marks an accessory that takes neither.
	const float hairTintWeight = Hair::GetTintWeight(input.Color.xyz);
	const float3 hairTint = ColorManagement::SRGBToWorking(lerp(1, TintColor.xyz, hairTintWeight));
	const float3 hairVertexColor = ColorManagement::SRGBToWorking(lerp(1, input.Color.xyz, hairTintWeight));

	if (SharedData::hairSpecularSettings.Enabled) {
		// Before the mode step, so the vertex colour gets the same Marschner compensation as the texture and tint.
		baseColor.xyz *= ColorManagement::SRGBToWorking(lerp(1, Color::EnbColorPow(TintColor.xyz), hairTintWeight)) * hairVertexColor;
		baseColor.xyz = Hair::GetHairBaseColor(baseColor.xyz);
	}

	float3 sampledHairFlow = 0;
	bool useHairFlowMap = false;
	if (hairNormalFlow) {
		sampledHairFlow = float3(packedHairFlow * 2.0f - 1.0f, 0.0f);
		useHairFlowMap = true;
	} else if (HasBackLighting() && SharedData::hairSpecularSettings.Enabled) {
		// Without the marker, a back light texture larger than 32 px with nonzero RG is read as the flow map.
		uint2 hairFlowDimensions = uint2(0, 0);
		sampledHairFlow = float3(TexBackLightSampler.Sample(SampBackLightSampler, uv).xy, 0.5f);
		TexBackLightSampler.GetDimensions(hairFlowDimensions.x, hairFlowDimensions.y);
		useHairFlowMap = (sampledHairFlow.x > 0.0 || sampledHairFlow.y > 0.0) && hairFlowDimensions.x > 32 && hairFlowDimensions.y > 32;
		sampledHairFlow = useHairFlowMap ? sampledHairFlow * 2.0f - 1.0f : float3(0.5f, 0.5f, 0.5f);
	}
#	endif

#	if defined(PHYSICAL_WATER_FALLS)
	// A waterfall shape: Physical Water draws its water, which the shape's texture only shapes
	const bool isWaterfall = Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::Waterfall;
	PhysicalWater::Waterfall::Water waterfall = (PhysicalWater::Waterfall::Water)0;
	[branch] if (isWaterfall)
	{
#		if defined(SKINNED) || !defined(MODELSPACENORMALS)
		const float3 waterfallNormal = tbnTr[2];
#		else
		const float3 waterfallNormal = normalize(cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
#		endif
		waterfall = PhysicalWater::Waterfall::Describe(input.WorldPosition.xyz, uv, waterfallNormal, baseColor.xyz, Permutation::WaterfallData, SharedData::physicalWaterSettings.FlowClock);
#		if defined(DO_ALPHA_TEST)
		// A foam layer: its streaks and lace shape it, and its vertex alpha still fades it
		waterfall.lace = PhysicalWater::Waterfall::Lace(TexColorSampler, SampColorSampler, uv);
		baseColor.w = 1.0;
#		endif
	}
#	endif

#	if defined(DO_ALPHA_TEST) && !defined(SPARKLE) && !defined(LANDSCAPE)
	float alpha = baseColor.w;
#		if defined(EMAT) && !defined(LANDSCAPE)
#			if defined(PARALLAX)
	alpha = TexColorSampler.SampleBias(SampColorSampler, uvOriginal, SharedData::MipBias).w;
#			elif defined(TRUE_PBR)
	[branch] if (PBRParallax)
	{
		alpha = TexColorSampler.SampleBias(SampColorSampler, uvOriginal, SharedData::MipBias).w;
	}
#			endif
#		endif
#		if defined(DO_ALPHA_TEST)
	[branch] if ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::AdditionalAlphaMask) != 0)
	{
		uint2 alphaMask = input.Position.xy;
		alphaMask.x = ((alphaMask.x << 2) & 12);
		alphaMask.x = (alphaMask.y & 3) | (alphaMask.x & ~3);
		const float maskValues[16] = {
			0.003922,
			0.533333,
			0.133333,
			0.666667,
			0.800000,
			0.266667,
			0.933333,
			0.400000,
			0.200000,
			0.733333,
			0.066667,
			0.600000,
			0.996078,
			0.466667,
			0.866667,
			0.333333,
		};

		float testTmp = 0;
		if (MaterialData.z - maskValues[alphaMask.x] < 0) {
			discard;
		}
	}
	else
#		endif  // defined(DO_ALPHA_TEST)
	{
		alpha *= MaterialData.z;
	}
#		if !(defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS))
	alpha *= input.Color.w;
#		endif  // !(defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS))
#		if defined(PHYSICAL_WATER)
	// Rapids foam the flow simulation draws instead
	[branch] if (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::ShallowWaterMesh)
		alpha *= 1.0 - PhysicalWater::GetMeshCover(input.WorldPosition.xyz);
#		endif
#		if defined(PHYSICAL_WATER_FALLS) && defined(DO_ALPHA_TEST)
	// A foam layer draws only the white water
	[branch] if (isWaterfall)
		alpha = PhysicalWater::Waterfall::Coverage(waterfall, alpha, AlphaTestRefRS);
#		endif
#		if defined(DO_ALPHA_TEST)
#			if defined(DEPTH_WRITE_DECALS)
	if (alpha - 0.0156862754 < 0) {
		discard;
	}
	alpha = saturate(1.05 * alpha);
#			endif  // DEPTH_WRITE_DECALS
	if (alpha - AlphaTestRefRS < 0) {
		discard;
	}
#		endif  // DO_ALPHA_TEST
#	endif

	float4 backLightColor = 0.0;
	float4 rimSoftLightColor = 0.0;
#	if !defined(LANDSCAPE)
	[branch] if (HasBackLighting())
	{
		backLightColor = TexBackLightSampler.Sample(SampBackLightSampler, uv);
#		if defined(CS_HAIR_SHADING)
		// The back light texture was the flow map; a marked mesh takes flow from its normal map instead.
		if (useHairFlowMap && !hairNormalFlow) {
			backLightColor = 0.0f;
		}
#		endif
	}

	[branch] if (HasRimLighting() || HasSoftLighting())
	{
		rimSoftLightColor = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, uv);
	}
#	endif

	uint numLights = min(7, uint(NumLightNumShadowLight.x));
	uint numShadowLights = min(4, uint(NumLightNumShadowLight.y));

#	if defined(CS_SKIN_SHADING) && defined(MODELSPACENORMALS)
	// Where this pixel sits on the unposed mesh, from the shape's baked map; the scale is zero where there is none.
	float4 skinMeshPosition = 0;
	float skinMeshScale = 0;
#	endif
#	if defined(CS_SKIN_SHADING) && defined(MODELSPACENORMALS) && defined(SKINNED)
	const float3x3 skinMeshToWorld = tbn;
	// A body with a body map: w is not 0, and negative when detail is not projected from it.
	const bool skinBodyMap = skinEnabled && Skin::skinWrinkleParams.w != 0.0f;
	float3 skinShapeDelta = 0;
	[branch] if (skinBodyMap)
	{
		[branch] if (Skin::skinWrinkleParams.w > 0.0f)
		{
			skinMeshPosition = Skin::SampleMeshPosition(uv, SampNormalSampler);
			skinMeshScale = Skin::skinWrinkleParams.w;
		}
		// The normal map was sculpted on one body shape; turn it to the shape this mesh has.
		[branch] if (Skin::skinWrinkleParams.x > 0.0f)
		{
			skinShapeDelta = Skin::SampleShapeCorrection(uv, SampNormalSampler) * Skin::skinWrinkleParams.x;
			normal.xyz = normalize(normalize(normal.xyz) + skinShapeDelta);
		}
	}
	// Expression wrinkles: turn the model-space normal the way the current expression turns the surface.
	// The sculpted normal map stays the base, so scars and veins keep their detail.
	float3 skinWrinkleDelta = 0;
	float2 skinCompression = 0;
	float skinCreaseCavity = 0;
	[branch] if (skinEnabled && !skinBodyMap && Skin::skinWrinkleParams.x > 0.0f)
	{
		const Skin::Wrinkles skinWrinkles = Skin::SampleWrinkles(uv, SampNormalSampler);
		skinWrinkleDelta = skinWrinkles.normalDelta;
		skinCompression = skinWrinkles.compression;
		[branch] if (Skin::skinDebugParams.y > 0.0f)
			baseColor.xyz = Skin::ApplyBloodFlow(baseColor.xyz, skinWrinkles.areaChange, skinWrinkles.compression);
		normal.xyz = normalize(normal.xyz + skinWrinkleDelta);
	}
	const float3 skinMeshNormal = normalize(normal.xyz);
#	endif

#	if defined(MODELSPACENORMALS) && !defined(SKINNED)
	float3 worldNormal = normal.xyz;
	float3x3 tbnTr = ReconstructTBN(input.WorldPosition.xyz, worldNormal, screenUV);
#	else
	float3 worldNormal = normalize(mul(tbn, normal.xyz));
#		if defined(TREE_ANIM) && !defined(TRUE_PBR)
#			if defined(SNOW_COVER)
#				define TREE_SNOW_COVERAGE_NORMAL
	float3 treeSnowCoverageNormal = frontFace ? worldNormal : -worldNormal;
#			endif
	float3 viewNormal = normalize(FrameBuffer::WorldToView(worldNormal, false));
	viewNormal = float3(viewNormal.xy, -abs(viewNormal.z));
	worldNormal = normalize(FrameBuffer::ViewToWorld(viewNormal, false));
#		endif

#		if defined(SPARKLE)
	float3 projectedNormal = normalize(mul(tbn, float3(ProjectedUVParams2.xx * normal.xy, normal.z)));
#		endif  // SPARKLE
#	endif      // defined (MODELSPACENORMALS) && !defined (SKINNED)

#	if defined(EYE) && !defined(EYE_SHADING)
	// A low-poly eye mesh and its normal map break up the highlight; the eye is a wet sphere.
	worldNormal.xyz = normalize(lerp(worldNormal.xyz, eyeBallNormal, SharedData::skinData.eyeParams.y));
#	endif

#	if defined(CS_SKIN_SHADING)
#		if defined(WETNESS_EFFECTS)
	float3 skinWetNormal = worldNormal.xyz;
	float skinWetness = 0.0f;
#		endif
	const float3 skinShadowNormal = worldNormal.xyz;
	float3x3 skinShadowFrame = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
	float skinWorldPerUV = 1.0;
	float skinUVFootprint = 0.0;
	[branch] if (skinEnabled)
	{
		{
			const float3 skinPositionDX = ddx(input.WorldPosition.xyz);
			const float3 skinPositionDY = ddy(input.WorldPosition.xyz);
			const float2 skinUVDX = ddx(uv);
			const float2 skinUVDY = ddy(uv);
			const float skinUVArea = abs(skinUVDX.x * skinUVDY.y - skinUVDX.y * skinUVDY.x);
			skinWorldPerUV = sqrt(length(cross(skinPositionDX, skinPositionDY)) / max(skinUVArea, 1e-12));
			skinUVFootprint = max(length(skinUVDX), length(skinUVDY));
		}
#		if defined(WETNESS_EFFECTS)
#			if defined(FACEGEN)
		float2 wetUV = uv;
#			else
		float2 wetUV = uv * skinData.skinDetailParams.y;
#			endif
		float2 dynamicWet = Skin::GetWetness(input.WorldPosition.z + worldEyePosition.z, worldNormal.xyz);
		skinWetness = Skin::PerlinNoise(wetUV, skinData.wetParams.x, skinData.wetParams.y, skinData.wetParams.z, clamp(dynamicWet.x + dynamicWet.y + skinData.skinParams2.y, 0.f, 2.f)) * skinWetMask * skinData.physicalParams.w;
		float3 heightWetNormal = CalculateNormalFromHeight(skinWetness, skinData.wetParams.w * 0.0005, uv);
#		endif
		float2 detailUV = uv * skinData.skinDetailParams.x;
#		if defined(MODELSPACENORMALS)
		const float3x3 tbnTr = Skin::SurfaceBasis(input.WorldPosition.xyz, worldNormal, uv);
		const float3x3 tbn = transpose(tbnTr);
		const float3 tangentNormal = mul(tbnTr, worldNormal.xyz);
		skinShadowFrame = tbnTr;
#		else
		const float3 tangentNormal = normal.xyz;
		skinShadowFrame = Skin::SurfaceBasis(input.WorldPosition.xyz, worldNormal.xyz, uv);
#		endif  // MODELSPACENORMALS
		float3 combinedTangentNormal = tangentNormal;
		if (skinData.skinDetailParams.w > 0.0f) {
			bool normalOnly = Skin::skinMaterialFlags.z > 0.5f;
			float detailMask = normalOnly ? 1.0f : saturate(Skin::TexSkinDetailNormal.SampleBias(SampNormalSampler, uv, SharedData::MipBias).a);
			float detailWeight = skinData.skinDetailParams.z * detailMask;
			bool detailProjected = false;
#		if defined(MODELSPACENORMALS) && defined(SKINNED)
			// Projected from the unposed mesh, the pattern runs unbroken across cuts in the texture layout.
			[branch] if (detailWeight != 0.0f && skinMeshScale > 0.0f)
			{
				const float detailScale = skinData.skinDetailParams.x * skinMeshScale;
				const float detailFootprint = skinWorldPerUV * skinUVFootprint * detailScale * exp2(SharedData::MipBias);
				// Where the layout is squeezed the position is unusable, and UV detail would smear there too: no detail.
				const float3 meshNormal = Skin::ProjectedDetailNormal(skinMeshPosition.xyz * detailScale, skinMeshNormal, detailWeight * skinMeshPosition.w, normalOnly, detailFootprint);
				worldNormal.xyz = normalize(mul(skinMeshToWorld, meshNormal));
				combinedTangentNormal = normalize(mul(tbnTr, worldNormal.xyz));
				detailProjected = true;
			}
#		endif
			if (detailWeight != 0.0f && !detailProjected) {
				float3 detailNormal = Skin::TexSkinDetailNormal.SampleBias(Skin::DetailSampler, detailUV, SharedData::MipBias).rgb * 2.0f - 1.0f;
				if (normalOnly)
					detailNormal.z = sqrt(saturate(1.0f - dot(detailNormal.xy, detailNormal.xy)));
				detailNormal = normalize(float3(detailNormal.xy * detailWeight, max(detailNormal.z, 1e-4f)));
				combinedTangentNormal = normalize(ReorientNormal(tangentNormal, detailNormal));
				worldNormal.xyz = normalize(mul(tbn, combinedTangentNormal));
			}
		}
#		if defined(MODELSPACENORMALS) && defined(SKINNED)
		// Fine creases where the current expression squeezes the skin.
		[branch] if (dot(skinCompression, skinCompression) > 0.0036f && Skin::skinWrinkleParams.y > 0.0f)
		{
			const float3 creaseNormal = Skin::CreaseNormal(uv, skinCompression, skinUVFootprint, skinCreaseCavity);
			combinedTangentNormal = normalize(ReorientNormal(combinedTangentNormal, creaseNormal));
			worldNormal.xyz = normalize(mul(tbn, combinedTangentNormal));
		}
#		endif
#		if defined(WETNESS_EFFECTS)
		if (skinWetness > 0.0f) {
			float3 wetNormal = heightWetNormal;
			if (hasSkinWetness) {
				float3 wetMaskNormal = (skinWetnessNormal.xyz * 2.0 - 1.0);
				wetNormal = ReorientNormal(wetMaskNormal, wetNormal);
			}
			if (skinData.skinParams2.y > 1.0f) {
				wetNormal = lerp(wetNormal, tangentNormal, saturate(skinData.skinParams2.y - 1.0f));
			}
			float3 combinedWetNormal = normalize(ReorientNormal(combinedTangentNormal, wetNormal));
			skinWetNormal = normalize(lerp(worldNormal.xyz, mul(tbn, combinedWetNormal), saturate(skinWetness)));
		}
#		endif
	}
#	endif  // CS_SKIN

	float2 baseShadowUV = 1.0.xx;
	float4 shadowColor = 1.0;
	if ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) && ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::ShadowDir) || inWorld) || numShadowLights > 0) {
		baseShadowUV = input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy;
		float2 adjustedShadowUV = baseShadowUV * VPOSOffset.xy + VPOSOffset.zw;
		float2 shadowUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(adjustedShadowUV);
		shadowColor = TexShadowMaskSampler.Sample(SampShadowMaskSampler, shadowUV);
	}

	float projectedMaterialWeight = 0;

#	if defined(PBR_MATO)
	ProjectedLayer projection = (ProjectedLayer)0;
	projection.normal = worldNormal;
	float3 baseWorldNormal = worldNormal;

	// Terrain replaces part of the base layer; the projection keeps the mesh tint and vertex AO.
	const float3 projectedVertexColor = input.Color.rgb;
#	endif

	float projWeight = 0;

#	if defined(PROJECTED_UV)
#		if defined(PROJECTED_MLP)
	// Project onto the combined surface so the inner layer cannot show through full MATO coverage.
	baseColor.xyz = BlendMultilayerParallax(baseColor, uv, normalColor.xyz, viewDirection, tbn, dot(worldNormal, viewDirection));
#		endif
	float3 projWorldPos = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
	float3 triFaceNormal = normalize(-cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
	float3 triWeights = Triplanar::GetWeights(tbnTr[2], triFaceNormal);
	float projNoise = Triplanar::Sample(TexCharacterLightProjNoiseSampler, SampCharacterLightProjNoiseSampler, projWorldPos, triWeights, ProjectedUVParams.z).x;
	float3 texProj = normalize(input.TexProj);
#		if defined(TREE_ANIM) || defined(LODOBJECTSHD)
	float vertexAlpha = 1;
#		else
	float vertexAlpha = input.Color.w;
#		endif  // defined (TREE_ANIM) || defined (LODOBJECTSHD)
	projWeight = -ProjectedUVParams.x * projNoise + (dot(worldNormal.xyz, texProj) * vertexAlpha - ProjectedUVParams.w);
#		if defined(LODOBJECTSHD)
	projWeight += (-0.5 + input.Color.w) * 2.5;
#		endif  // LODOBJECTSHD
#		if defined(TREE_SNOW_COVERAGE_NORMAL)
	const float treeSnowProjWeight = projWeight + (dot(treeSnowCoverageNormal, texProj) - dot(worldNormal.xyz, texProj)) * vertexAlpha;
#		endif
#		if defined(SPARKLE)
	if (projWeight < 0)
		discard;

	sampledBaseColor = Triplanar::SampleStochasticBias(TexColorSampler, SampColorSampler, projWorldPos, triWeights, ProjectedUVParams2.y, SharedData::MipBias, screenNoise);
	baseColor = Permutation::BaseTextureIsWorking ? sampledBaseColor : ColorManagement::DiffuseToWorking(sampledBaseColor, PBRTextures);
	baseColor.rgb = Color::Albedo(baseColor.rgb);
	worldNormal.xyz = projectedNormal;
#		elif !defined(FACEGEN) && !defined(PARALLAX) && (!defined(MULTI_LAYER_PARALLAX) || defined(PROJECTED_MLP))
	if (ProjectedUVParams3.w > 0.5) {
		float diffuseNormalScale = ProjectedUVParams3.x * ProjectedUVParams.z;
		float3 projNormal = TransformNormal(Triplanar::SampleStochastic(TexProjNormalSampler, SampProjNormalSampler, projWorldPos, triWeights, diffuseNormalScale, screenNoise).xyz);
		float detailNormalScale = ProjectedUVParams3.y * ProjectedUVParams.z;
		float3 projDetailNormal = Triplanar::SampleStochastic(TexProjDetail, SampProjDetailSampler, projWorldPos, triWeights, detailNormalScale, screenNoise).xyz;
		float3 finalProjNormal = normalize(TransformNormal(projDetailNormal) * float3(1, 1, projNormal.z) + float3(projNormal.xy, 0));

		float3 projBaseColor = Triplanar::SampleStochastic(TexProjDiffuseSampler, SampProjDiffuseSampler, projWorldPos, triWeights, diffuseNormalScale, screenNoise).xyz;
#			if defined(ENABLE_LL)
		bool projectedTextureIsSRGB = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::ProjectedTextureIsSRGB) != 0;
#				if defined(TRUE_PBR) || defined(PBR_MATO)
		projBaseColor = projectedTextureIsSRGB ? projBaseColor : TransferFunctions::SRGBToLinear(projBaseColor);
#				else
		projBaseColor = ColorManagement::DiffuseToWorking(projBaseColor, projectedTextureIsSRGB);
#				endif
#			endif
#			if defined(TRUE_PBR) || defined(PBR_MATO)
#				if defined(TRUE_PBR)
		float3 projectedScale = MaterialObjectRGBScale.xyz;
#				else
		float3 projectedScale = ProjectedColorScale;
#				endif
#				if defined(ENABLE_LL)
		projBaseColor *= ProjectedUVParams2.xyz * TransferFunctions::Gamma22ToLinear(max(0, projectedScale));
		projBaseColor = Color::LinearSRGBToWorking(max(0, projBaseColor));
#				else
		projBaseColor *= Color::LinearSRGBToWorking(ProjectedUVParams2.xyz);
		projBaseColor = max(0, projBaseColor.xyz * projectedScale);
#				endif
#			else
		projBaseColor *= ColorManagement::SRGBToWorking(ProjectedUVParams2.xyz);
#			endif

		projectedMaterialWeight = smoothstep(0, 1, 5 * (0.1 + projWeight));
#			if defined(TRUE_PBR)
		rawRMAOS.xyw = lerp(rawRMAOS.xyw, float3(ParallaxOccData.x, 0, ParallaxOccData.y), projectedMaterialWeight);
		float4 projectedGlintParameters = 0;
		if ((PBRFlags & PBR::Flags::ProjectedGlint) != 0) {
			projectedGlintParameters = SparkleParams;
		}
		glintParameters = lerp(glintParameters, projectedGlintParameters, projectedMaterialWeight);
#			endif  // TRUE_PBR
#			if defined(LOD_BLENDING) && (defined(LODOBJECTS) || defined(LODOBJECTSHD))
		projBaseColor.xyz = pow(abs(projBaseColor.xyz), SharedData::lodBlendingSettings.LODObjectSnowGamma) * SharedData::lodBlendingSettings.LODObjectSnowBrightness;
#			endif  // LOD_BLENDING

		float3 projectedWorldNormal = normalize(mul(transpose(tbnTr), finalProjNormal));
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
		treeSnowCoverageNormal = normalize(lerp(treeSnowCoverageNormal, projectedWorldNormal, smoothstep(0, 1, 5 * (0.1 + treeSnowProjWeight))));
#			endif
		worldNormal = normalize(lerp(worldNormal, projectedWorldNormal, projectedMaterialWeight));

#			if defined(PBR_MATO)
		projection.normal = projectedWorldNormal;
		projection.material.BaseColor = projBaseColor;
#			else
		baseColor.xyz = lerp(baseColor.xyz, projBaseColor, projectedMaterialWeight);
#			endif
	} else {
		if (projWeight > 0) {
#			if defined(TRUE_PBR)
			baseColor.xyz = Color::Albedo(Color::LinearSRGBToWorking(ProjectedUVParams2.xyz));
#			elif defined(PBR_MATO)
			// The color-only projection uses a hard mask and the underlying normal.
			projectedMaterialWeight = 1;
			float3 tint = Color::LinearSRGBToWorking(ProjectedUVParams2.xyz * max(0, ProjectedColorScale));
			projection.material.BaseColor = Color::LinearToPBRMaterial(Color::EnbColorPow(tint));
#			else
			baseColor.xyz = Color::Albedo(ColorManagement::SRGBToWorking(ProjectedUVParams2.xyz));
#			endif
		}
	}

#			if defined(PBR_MATO)
	projection.weight = projectedMaterialWeight;
#			endif
#		endif  // SPARKLE

#	endif  // PROJECTED_UV

#	if defined(WORLD_MAP)
	baseColor.xyz = GetWorldMapBaseColor(sampledBaseColor.xyz, baseColor.xyz, projWeight);
#	endif  // WORLD_MAP

#	if defined(FUR_SHELLS)
	if (input.FurShell > 0.0) {
		worldNormal = FurShells::GetStrandNormal(worldNormal, input.WorldPosition.xyz, input.TexCoord0.xy, furCoverage.StrandOffset);
		worldNormal = normalize(worldNormal - viewDirection * (min(dot(worldNormal, viewDirection), 0.0) - 1e-3));
	}
#	endif

#	if defined(DEFERRED) && defined(LIGHT_LIMIT_FIX)
	const float visibleRawDepth = SharedData::DepthTexture.Load(int3(input.Position.xy, 0)).x;
	const float visibleSceneDepth = SharedData::GetScreenDepth(visibleRawDepth);
#	endif
#	if defined(EM_TERRAIN_VT_OBJECTS)
	// The last units above the ground (LAND heights) take the ground's material from the terrain virtual texture, so
	// the contact shows no seam; noise makes the edge wander rather than trace a contour line.
#		if defined(MODELSPACENORMALS)
	const float3 surfaceNormal = worldNormal;
#		else
	const float3 surfaceNormal = tbnTr[2];
#		endif
	// Steep faces sample the ground unfolded about the contact line: a point h above the ground reads the ground
	// h * tan(slope / 2) further in (h along the face from the contact), so the texture climbs the face unstretched.
	const float2 groundFold = -surfaceNormal.xy / (1.0 + saturate(surfaceNormal.z));
	const float2 groundDX = ddx(input.WorldPosition.xy) + groundFold * ddx(input.WorldPosition.z);
	const float2 groundDY = ddy(input.WorldPosition.xy) + groundFold * ddy(input.WorldPosition.z);
	// Menu models are not placed in the world, so CameraPosAdjust gives them no absolute position to find the ground with.
	[branch] if ((inWorld || inReflection) && SharedData::terrainBlendingSettings.Enabled && (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::TerrainNoBlend) == 0)
	{
		const float3 absolutePosition = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
		float groundZ;
		float3 groundNormal;
		[branch] if (!LodTerrainHidden(absolutePosition.xy) && LodTerrainElevation(absolutePosition.xy, groundZ, groundNormal))
		{
			// A face parallel to the ground meets it along its edges, not across its area: measured by height, a full
			// band would cover a flat rock lying on the ground, so faces within ~8 degrees of the ground get a quarter of
			// it. Embedded rocks meet the ground on shallow faces (20-30 degrees), which keep the full band.
			const float band = EM_TERRAIN_OBJECT_BLEND * lerp(1.0, 0.25, smoothstep(0.95, 0.99, dot(surfaceNormal, groundNormal)));
#		if defined(SNOW_COVER)
			const float snowRaise = SnowBlanketRaise(absolutePosition.xy);
			groundZ += snowRaise;
#		endif
			const float height = absolutePosition.z - groundZ;
			const float edgeNoise = Random::ValueNoise2D(absolutePosition.xy * (1.0 / 24.0)) * 0.67 + Random::ValueNoise2D(absolutePosition.xy * (1.0 / 6.0)) * 0.33;
			const float aboveGround = height - (edgeNoise - 0.5) * band;
			[branch] if (aboveGround < band)
			{
				const TerrainVT::Result ground = TerrainVT::Sample(absolutePosition.xy + groundFold * clamp(height, 0.0, band), groundDX, groundDY);
				// Height blend with the object's luminance against its local mean (a coarse mip) as height: bright relief
				// stands above the ground and dark crevices fill first, so high-contrast surfaces keep their shapes.
				const float localMean = Color::RGBToLuminance(TexColorSampler.SampleBias(SampColorSampler, diffuseUv, 6.0).rgb);
				const float relief = clamp(Color::RGBToLuminance(sampledBaseColor.rgb) / max(localMean, 1e-3) - 1.0, -1.0, 1.0);
				const float blend = (1.0 - smoothstep(0.0, band, aboveGround + relief * band * 0.5)) * (ground.hit ? ground.albedo.a : 0.0);
				[branch] if (blend > 0.0)
				{
#		if defined(PBR_MATO)
					// Terrain covers both layers. Normalize its share of the base before the final projection blend.
					projection.weight *= 1.0 - blend;
					const float baseBlend = blend / max(blend, 1.0 - projection.weight);
#		else
					const float baseBlend = blend;
#		endif
					baseColor.rgb = lerp(baseColor.rgb, Color::Albedo(TerrainVT::DecodeAlbedo(ground.albedo.rgb / ground.albedo.a)), baseBlend);
					// The page albedo carries the land's vertex tint in place of the object's.
					input.Color.rgb = lerp(input.Color.rgb, 1.0, baseBlend);
#		if defined(SNOW_COVER)
					snowBuried = blend * saturate(snowRaise * 0.5);  // SnowBuryDepth (SnowDeformationDS.hlsl)
#		endif
					// The page normal is tangent space on the land's basis (tangent +x, bitangent +y), rebuilt around the ground normal.
					const float3 groundTangent = normalize(float3(1.0, 0.0, 0.0) - groundNormal * groundNormal.x);
					const float2 detailXY = ground.normalGloss.xy * 2.0 - 1.0;
					const float3 detail = groundTangent * detailXY.x + cross(groundNormal, groundTangent) * detailXY.y + groundNormal * sqrt(saturate(1.0 - dot(detailXY, detailXY)));
					worldNormal = normalize(lerp(worldNormal, detail, blend));
#		if defined(PBR_MATO)
					baseWorldNormal = normalize(lerp(baseWorldNormal, detail, baseBlend));
#		endif
#		if defined(TRUE_PBR)
					rawRMAOS = lerp(rawRMAOS, TerrainVT::PbrRmaos(ground), blend);
#		else
					float groundShininess, groundGloss;
					TerrainVT::LegacySpecular(ground, groundShininess, groundGloss);
					shininess = lerp(shininess, groundShininess, baseBlend);
					glossiness = lerp(glossiness, groundGloss, baseBlend);
#		endif
				}
			}
		}
	}
#	elif defined(DEFERRED) && !defined(LANDSCAPE) && defined(TERRAIN_BLENDING_OBJECTS)
	// Terrain Blending fades terrain over the part of an object below the terrain surface, where the scene
	// depth holds the terrain. Light that part like the terrain it fades into by bending its normal up.
	[branch] if (SharedData::terrainBlendingSettings.Enabled)
	{
#		if defined(LIGHT_LIMIT_FIX)
		const float visibleDepth = visibleSceneDepth;
#		else
		const float visibleRawDepth = SharedData::DepthTexture.Load(int3(input.Position.xy, 0)).x;
		const float visibleDepth = SharedData::GetScreenDepth(visibleRawDepth);
#		endif
#		if defined(REVERSE_Z)
		const float buriedDepth = max(SharedData::GetScreenDepth(input.Position.z) - visibleDepth, 0.0);
#		else
		// Objects read the 16-bit blended depth, so ignore differences within one of its steps.
		const float depthStep = SharedData::GetScreenDepth(visibleRawDepth + 1.0 / 65535.0) - visibleDepth;
		const float pixelDepth = SharedData::GetScreenDepth(input.Position.z);
		const float buriedDepth = max(pixelDepth - visibleDepth - depthStep, 0.0);
#		endif
		[branch] if (buriedDepth > 0.0)
		{
			// A downward normal passes through zero halfway, so fall back to up there instead of normalizing it
			const float normalBlend = saturate(buriedDepth / 10.0);
			const float3 blendedNormal = lerp(worldNormal, float3(0, 0, 1), normalBlend);
			worldNormal = dot(blendedNormal, blendedNormal) > 1e-6 ? normalize(blendedNormal) : float3(0, 0, 1);
#		if defined(TREE_SNOW_COVERAGE_NORMAL)
			const float3 treeSnowBlendedNormal = lerp(treeSnowCoverageNormal, float3(0, 0, 1), normalBlend);
			treeSnowCoverageNormal = dot(treeSnowBlendedNormal, treeSnowBlendedNormal) > 1e-6 ? normalize(treeSnowBlendedNormal) : float3(0, 0, 1);
#		endif
#		if defined(PBR_MATO)
			baseWorldNormal = projection.normal = worldNormal;
#		endif
		}
	}
#	endif

#	if defined(MODELSPACENORMALS)
	float3 vertexNormal = worldNormal;
#	endif

#	if defined(PHYSICAL_WATER_FALLS)
	// The falling water's own colour and gloss replace the shape's; its relief tilts the shape's normal
	[branch] if (isWaterfall)
	{
		worldNormal = PhysicalWater::Waterfall::Perturb(worldNormal, waterfall);
		baseColor.xyz = Color::Albedo(ColorManagement::SRGBToWorking(waterfall.albedo));
		glossiness = waterfall.glossiness;
		shininess = waterfall.shininess;
	}
#	endif

	// Landscape waits until its layers are blended: their weights and mips are live before that.
#	if defined(WETNESS_EFFECTS) && (defined(MODELSPACENORMALS) || defined(LANDSCAPE))
	WetnessEffects::WallRainState wetnessRainFlow = EvaluateWallRain(input, vertexNormal, inWorld, nearFactor, wetnessParallaxOffset);
#	endif

	float3 screenSpaceNormal = normalize(FrameBuffer::WorldToView(worldNormal, false));
#	if defined(TRUE_PBR)
	// Lighting uses the face-oriented normal. Deferred reflections need it facing the camera.
	if (thinSurfaceNormals)
		screenSpaceNormal = normalize(FrameBuffer::WorldToView(PBR::GetThinSurfaceNormal(worldNormal, viewDirection), false));
#	endif

#	if defined(CS_HAIR_SHADING)
	float3 Bitangent = normalize(float3(input.TBN0.y, input.TBN1.y, input.TBN2.y));
	float3 hairT = 0;
	const float3 flowDirection = mul(tbn, sampledHairFlow);
	hairT = useHairFlowMap && dot(flowDirection, flowDirection) > EPSILON_LENGTH_SQ ? normalize(flowDirection) : Bitangent;
	hairT = Hair::ReorientTangent(hairT, worldNormal);

	if (SharedData::hairSpecularSettings.Enabled) {
		if (SharedData::hairSpecularSettings.EnableTangentShift && SharedData::hairSpecularSettings.HairMode != 1) {
			float3 shiftedNormal = Hair::ShiftWorldNormal(hairT, worldNormal, 0, uv);
			screenSpaceNormal = normalize(FrameBuffer::WorldToView(shiftedNormal, false));
		}
	}
#	endif

#	if defined(SOFT_BODY) && defined(SKINNED)
	// Skin as Subsurface Scattering finds it: the face and skin tint techniques keep the skin mask in the
	// diffuse alpha. Beast races' fur and scales do not blanch.
	float contactSkin = 0.0;
#		if defined(SKIN)
	if (!(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsBeastRace))
		contactSkin = saturate(baseColor.a);
#		endif
	SoftBody::ShadeContact(baseColor.xyz, input.SoftBodyContact, contactSkin);
#	endif

	MaterialProperties material = (MaterialProperties)0;

	material.F0 = 0;
	material.Roughness = 1;
#	if !defined(TRUE_PBR)
	material.AO = 1;
#	endif

#	if defined(TRUE_PBR)
	material.Roughness = clamp(rawRMAOS.x, PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
	material.ThinSurfaceSpecularWeight = 1.0f;
	if (isThinSurface) {
		material.ThinSurfaceSpecularWeight = saturate(frontFace ? LightingEffectParams.y : LightingEffectParams.z);
		material.Roughness = clamp(rawRMAOS.x * (frontFace ? 1.0f : LightingEffectParams.w), PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
	}
	if (foliageNormals)
		material.Roughness = PBR::FilterFoliageRoughness(material.Roughness, ddx(worldNormal), ddy(worldNormal));
	material.Metallic = saturate(rawRMAOS.y);
	material.AO = rawRMAOS.z;

	// Apply vertex color to base color so PBR metals use it. On LANDSCAPE,
	// honor DisableTerrainVertexColors (as the non-PBR path does) by
	// neutralizing the source color so terrain vertex colors don't tint PBR;
	// a white source yields VertexAO == 1, i.e. no AO darkening either.
	float3 pbrVertexColorSrc = input.Color.xyz;
#		if defined(LANDSCAPE)
	if (SharedData::lodBlendingSettings.DisableTerrainVertexColors)
		pbrVertexColorSrc = 1;
#		endif
	float3 pbrVertexColor = GetPBRVertexColor(pbrVertexColorSrc);

	float3 linearBaseColor = Color::PBRMaterialToLinear(baseColor.xyz);
	baseColor.xyz = linearBaseColor * pbrVertexColor;
	material.F0 = lerp(rawRMAOS.w, Color::PBRColorPow(Color::UndoEnbColorPow(linearBaseColor)) * pbrVertexColor, material.Metallic);
	baseColor.xyz = Color::LinearToPBRMaterial(baseColor.xyz);

#		if defined(GLINT)
	material.Noise = screenNoise;
	material.GlintScreenSpaceScale = max(1, glintParameters.x);
#			if defined(SNOW_COVER_GLINT)
	material.GlintLogMicrofacetDensity = SnowCover::DisabledGlintDensity;
#			else
	material.GlintLogMicrofacetDensity = clamp(PBR::Constants::MaxGlintDensity - glintParameters.y, PBR::Constants::MinGlintDensity, PBR::Constants::MaxGlintDensity);
#			endif
	material.GlintMicrofacetRoughness = clamp(glintParameters.z, PBR::Constants::MinGlintRoughness, PBR::Constants::MaxGlintRoughness);
	material.GlintDensityRandomization = clamp(glintParameters.w, PBR::Constants::MinGlintDensityRandomization, PBR::Constants::MaxGlintDensityRandomization);
#		endif

	baseColor.xyz *= 1 - material.Metallic;

	material.BaseColor = baseColor.xyz;

	float3 coatWorldNormal = worldNormal;

#		if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::Subsurface) != 0)
	{
		material.SubsurfaceColor = Color::EnbColorPow(PBRParams2.xyz);
		material.Thickness = PBRParams2.w;
		material.SubsurfaceBalance = LightingEffectParams.x;
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture0) != 0)
		{
			float4 sampledSubsurfaceProperties = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, uv);

			material.SubsurfaceColor *= Color::Albedo(Color::LinearSRGBToWorking(sampledSubsurfaceProperties.xyz));
			material.SubsurfaceColor *= Color::LinearToPBRMaterial(pbrVertexColor);

			material.Thickness *= sampledSubsurfaceProperties.w;
		}
		else if (isThinSurface)
			material.SubsurfaceColor *= material.BaseColor;
		material.Thickness = lerp(material.Thickness, 1, projectedMaterialWeight);
	}
	else if ((PBRFlags & PBR::Flags::TwoLayer) != 0)
	{
		material.CoatColor = sampledCoatColor.xyz;
		material.CoatStrength = sampledCoatColor.w;
		material.CoatRoughness = MultiLayerParallaxData.x;
		material.CoatF0 = MultiLayerParallaxData.y;

		float2 coatUv = uv;
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			coatUv = uvOriginal;
		}
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture1) != 0)
		{
			float4 sampledCoatProperties = TexBackLightSampler.Sample(SampBackLightSampler, coatUv);
			material.CoatRoughness *= sampledCoatProperties.w;
#			if defined(SKINNED) || !defined(MODELSPACENORMALS)
			[branch] if ((PBRFlags & PBR::Flags::CoatNormal) != 0)
			{
				coatWorldNormal = normalize(mul(tbn, TransformNormal(sampledCoatProperties.xyz)));
			}
#			endif
		}
		material.CoatRoughness = clamp(material.CoatRoughness, PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
		material.CoatStrength = lerp(material.CoatStrength, 0, projectedMaterialWeight);
	}

	[branch] if ((PBRFlags & PBR::Flags::Fuzz) != 0)
	{
		material.FuzzColor = Color::LinearSRGBToWorking(MultiLayerParallaxData.xyz);
		material.FuzzWeight = MultiLayerParallaxData.w;
		material.FuzzRoughness = MaterialObjectRGBScale.w;
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture1) != 0)
		{
			float4 sampledFuzzProperties = TexBackLightSampler.Sample(SampBackLightSampler, uv);
			material.FuzzColor *= Color::LinearSRGBToWorking(sampledFuzzProperties.xyz);
			material.FuzzWeight *= sampledFuzzProperties.w;
		}
		[branch] if ((PBRFlags & PBR::Flags::HasFuzzRoughnessTexture) != 0)
		{
			material.FuzzRoughness = TexParallaxSampler.Sample(SampParallaxSampler, uv).g;
		}
		material.FuzzWeight = lerp(material.FuzzWeight, 0, projectedMaterialWeight);
	}
#		endif
#	else
	material.BaseColor = baseColor.xyz;
#		if defined(PHYSICAL_WATER_FALLS)
	const bool hasSpecular = HasSpecular() || isWaterfall;
#		else
	const bool hasSpecular = HasSpecular();
#		endif
	material.Shininess = hasSpecular ? shininess : 0;
	material.Glossiness = hasSpecular ? glossiness : 0;
#		if defined(EM_LOD_TERRAIN)
	// shortcut: loaded land's specular colour is taken as white (the landscape material's); bake it if a land material differs.
	material.SpecularColor = 1.0;
	// PBR pages: GetIndirectLobeWeights runs EnvBRDF where F0 > 0, and the G-buffer gloss is 1 - roughness, so
	// image-based and deferred reflections follow the page like TruePBR land (min roughness: PBR::Constants).
	const float3 lodPbrF0 = lerp(lodPbrRmaos.w, baseColor.xyz, lodPbrRmaos.y);
	const float lodPbrRoughness = clamp(lodPbrRmaos.x, 0.04, 1.0);
	material.F0 = lodPbrF0 * lodPbrWeight;
	material.Roughness = lerp(1.0, lodPbrRoughness, lodPbrWeight);
	material.AO = lerp(1.0, lodPbrRmaos.z, lodPbrWeight);
#		else
	material.SpecularColor = hasSpecular ? SpecularColor.xyz : 0;
#			if defined(PHYSICAL_WATER_FALLS)
	// Water reflects light white, however the shape's material was set up
	if (isWaterfall)
		material.SpecularColor = 1.0;
#			endif
#		endif
	material.rimSoftLightColor = ColorManagement::TextureToWorking(rimSoftLightColor.xyz);
	material.backLightColor = ColorManagement::TextureToWorking(backLightColor.xyz);

#		if defined(VANILLA_FRESNEL)
	// The conversion would turn the whole eye, lashes included, into a mirror.
	const bool enableVanillaFresnel = SharedData::vanillaFresnelSettings.Enable && !IsEyeMaterial();
	bool vanillaFresnelRoughness = false;
	material.F0 = enableVanillaFresnel ? SharedData::vanillaFresnelSettings.MinF0 : 0.0;
	if (hasSpecular && enableVanillaFresnel) {
		material.F0 = saturate(glossiness * material.SpecularColor / Math::PI);
		float roughnessFromSpecular = (1.0 - glossiness) * (1.0 - glossiness);
		float roughnessFromShininess = ShininessToRoughness(material.Shininess);
		material.Roughness = lerp(roughnessFromShininess, roughnessFromSpecular, SharedData::vanillaFresnelSettings.SpecularRoughnessBlend * (1.0 - glossiness));
		vanillaFresnelRoughness = true;
	}
	material.F0 = max((enableVanillaFresnel ? SharedData::vanillaFresnelSettings.MinF0 : 0.0), material.F0 * SharedData::vanillaFresnelSettings.BaseF0Multiplier);
#			if defined(EM_LOD_TERRAIN)
	// TruePBR pages keep their own F0 and roughness, as TruePBR land skips this conversion.
	material.F0 = lerp(material.F0, lodPbrF0, lodPbrWeight);
	if (enableVanillaFresnel)
		material.Roughness = lerp(material.Roughness, lodPbrRoughness, lodPbrWeight);
#			endif
	const float3 baseF0 = material.F0;
#		endif  // VANILLA_FRESNEL
#	endif      // TRUE_PBR

#	if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		const float extraRoughness = BRDF::F_Schlick(0.04f, saturate(dot(worldNormal.xyz, viewDirection))) * skinData.fuzzParams.w;
		material.Roughness = saturate(skinData.skinParams.x - skinData.skinParams.z * material.Glossiness);
		material.RoughnessSecondary = skinData.skinParams.y;
		if (hasSkinExtra) {
			material.Roughness = skinRoughness * skinData.physicalParams.x;
			material.RoughnessSecondary = skinRoughness * skinData.physicalParams.y;
		}
		const float3 skinNormalDx = ddx(worldNormal.xyz);
		const float3 skinNormalDy = ddy(worldNormal.xyz);
		material.Roughness = Skin::FilterRoughness(clamp(material.Roughness + extraRoughness, 0.02f, 1.0f), skinNormalDx, skinNormalDy);
		material.RoughnessSecondary = Skin::FilterRoughness(clamp(material.RoughnessSecondary + extraRoughness, 0.02f, 1.0f), skinNormalDx, skinNormalDy);
		material.SecondarySpecIntensity = skinData.skinParams2.x;
		material.Thickness = 1.0f - saturate(skinsk.x);
		material.F0 = hasSkinExtra ? 0.08f * skinSpecular * skinData.physicalParams.z : skinData.skinParams2.zzz;
		material.AO = saturate(skinAO);
		[branch] if (dot(Skin::skinCondition.xyz, 1.0f) > 0.0f)
		{
#		if defined(FACEGEN)
			const float skinIsFace = 1.0f;
#		else
			const float skinIsFace = 0.0f;
#		endif
			material.BaseColor = Skin::ApplyCondition(material.BaseColor, saturate(skinsk.x), skinIsFace);
		}
#		if defined(MODELSPACENORMALS) && defined(SKINNED)
		// The bottom of a crease sees less light and holds no sheen.
		material.AO *= 1.0f - 0.6f * skinCreaseCavity;
		material.BaseColor *= 1.0f - 0.25f * skinCreaseCavity;
		material.Roughness = saturate(material.Roughness + 0.3f * skinCreaseCavity);
		material.RoughnessSecondary = saturate(material.RoughnessSecondary + 0.3f * skinCreaseCavity);
#		endif
		material.Curvature = Skin::CalculateCurvature(worldNormal.xyz);
		material.FuzzWeight = skinData.fuzzParams.x * skinFuzzMask;
		material.FuzzRoughness = skinData.fuzzParams.y;
		material.FuzzColor = skinData.fuzzParams.zzz;
	}
#	endif  // CS_SKIN

#	if defined(SKIN)
	material.BaseColor = max(material.BaseColor, EPSILON_SKIN_ALBEDO);
#	endif

#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		material.Shininess = SharedData::hairSpecularSettings.HairGlossiness;
		material.F0 = Hair::HairF0();
		if (SharedData::hairSpecularSettings.HairMode == 1) {
			material.Roughness = 1;
		} else {
			material.Roughness = ShininessToRoughness(material.Shininess * 0.75);
		}
	}
#	endif

	bool dynamicCubemap = false;

#	if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float envMask = EnvmapData.x * MaterialData.x;

#		if defined(PBR_MATO)
	float3 envNormal = baseWorldNormal;
#		else
	float3 envNormal = worldNormal;
#		endif
	float viewNormalAngle = dot(envNormal, viewDirection);
	float3 envSamplingPoint = (viewNormalAngle * 2) * envNormal - viewDirection;

	if (envMask > 0.0) {
		if (EnvmapData.y) {
			envMask *= envMaskBase;
		} else {
			envMask *= glossiness;
		}
	}
#		if defined(PHYSICAL_WATER_FALLS)
	// The falling water's reflection fades as it whitens, in place of the shape's env mask
	[branch] if (isWaterfall)
		envMask = EnvmapData.x * MaterialData.x * waterfall.reflectance;
#		endif

	float3 envColor = 0.0;

	if (envMask > 0.0) {
#		if defined(DYNAMIC_CUBEMAPS)
		uint2 envSize;
		TexEnvSampler.GetDimensions(envSize.x, envSize.y);

#			if defined(EMAT) && !defined(VANILLA_FRESNEL)
		if (envSize.x == 1 && envSize.y == 1 || complexMaterial) {
#			elif defined(VANILLA_FRESNEL)
		bool vfStartDynamicCubemapTest = (enableVanillaFresnel && SharedData::vanillaFresnelSettings.EnableDynamicCubemapsConversion);
#				if defined(EMAT)
		vfStartDynamicCubemapTest = complexMaterial || vfStartDynamicCubemapTest;
#				endif
		if (vfStartDynamicCubemapTest || (envSize.x == 1 && envSize.y == 1)) {
#			else
		if (envSize.x == 1 && envSize.y == 1) {
#			endif

			dynamicCubemap = true;

#			if defined(EMAT)
			if (!complexMaterial)
#			endif
			{
				// Dynamic Cubemap Creator sets this value to black, if it is anything but black it is wrong
				float3 envColorTest = TexEnvSampler.SampleLevel(SampEnvSampler, float3(0.0, 1.0, 0.0), 15).xyz;
				dynamicCubemap = all(envColorTest == 0.0);
			}

#			if defined(CREATOR)
			if (SharedData::cubemapCreatorSettings.Enabled) {
				dynamicCubemap = true;
			}
#			endif

#			if defined(VANILLA_FRESNEL)
			dynamicCubemap = dynamicCubemap || (SharedData::vanillaFresnelSettings.EnableDynamicCubemapsConversion && enableVanillaFresnel);
			const float originRoughness = material.Roughness;
#			endif

			if (dynamicCubemap) {
				float4 envColorBase = TexEnvSampler.SampleLevel(SampEnvSampler, float3(1.0, 0.0, 0.0), 15);
				bool usingDynamicCubemap = envColorBase.a < 1.0 && envSize.x == 1 && envSize.y == 1;

				if (usingDynamicCubemap) {
					material.F0 = TransferFunctions::GameGammaToLinear(envColorBase.rgb);
					material.Roughness = envColorBase.a;
				} else {
					material.F0 = 1.0;
					material.Roughness = 1.0 / 8.0;
#			if defined(VANILLA_FRESNEL)
					if (enableVanillaFresnel) {
						material.F0 = saturate(TransferFunctions::GameGammaToLinear(envColorBase.rgb) * Math::PI * SharedData::vanillaFresnelSettings.CubemapToF0Multiplier);
						if (vanillaFresnelRoughness)
							material.Roughness = originRoughness;
					}
#			endif
				}

#			if defined(CREATOR)
				if (SharedData::cubemapCreatorSettings.Enabled) {
					material.F0 = SharedData::cubemapCreatorSettings.CubemapColor.rgb;
					material.Roughness = SharedData::cubemapCreatorSettings.CubemapColor.a;
				}
#			endif

#			if defined(EMAT)
				float complexMaterialRoughness = 1.0 - complexMaterialColor.y;
				material.Roughness = lerp(material.Roughness, complexMaterialRoughness, complexMaterial);
				material.F0 = lerp(material.F0, complexSpecular, complexMaterial);
#			endif

#			if defined(VANILLA_FRESNEL)
				if (enableVanillaFresnel) {
					envMask = saturate(envMask);
#				if defined(EMAT)
					const float maskedF0 = envMask * dot(material.F0, 1.0);
#				endif
					material.F0 = max(lerp(HasSpecular() ? baseF0 : 0, material.F0, envMask), SharedData::vanillaFresnelSettings.MinF0);
#				if defined(EMAT)
					if (complexMaterial) {
						material.Roughness = lerp(originRoughness, material.Roughness, saturate(maskedF0 / max(dot(material.F0, 1.0), 1e-4)));
					} else {
#				endif
						material.Roughness = lerp(originRoughness, material.Roughness, envMask);
						if (!usingDynamicCubemap) {
							material.F0 = saturate(material.F0 + envMask * Color::UndoEnbColorPow(material.BaseColor));
							material.BaseColor = lerp(material.BaseColor, 0, envMask);
						}
#				if defined(EMAT)
					}
#				endif
				}
#			endif
			}
		}
#		endif

#		if defined(VANILLA_FRESNEL) && !defined(TRUE_PBR)
		vanillaFresnelRoughness = vanillaFresnelRoughness || enableVanillaFresnel;
#		endif

		if (!dynamicCubemap) {
			float3 envColorBase = TexEnvSampler.Sample(SampEnvSampler, envSamplingPoint).xyz;
#		if defined(ENABLE_LL)
			envColorBase = ColorManagement::TextureToWorking(envColorBase);
#		else
			envColorBase = TransferFunctions::GameGammaToLinear(envColorBase);
#		endif
			envColor = envColorBase.xyz * envMask;
		}
	}

#	endif  // defined (ENVMAP) || defined (MULTI_LAYER_PARALLAX) || defined(EYE)

#	if defined(VANILLA_FRESNEL) && !defined(TRUE_PBR)
#		if defined(CS_SKIN_SHADING)
	vanillaFresnelRoughness = vanillaFresnelRoughness && !skinEnabled;
#		endif
#		if defined(CS_HAIR_SHADING)
	vanillaFresnelRoughness = vanillaFresnelRoughness && !SharedData::hairSpecularSettings.Enabled;
#		endif
	if (vanillaFresnelRoughness)
		material.Roughness = clamp(material.Roughness * SharedData::vanillaFresnelSettings.RoughnessMultiplier, 0.04, 1.0);
#	endif

#	if defined(EYE_SHADING)
	EyeShading::ApplyCornea(material);
#	endif

	{
		const float specularAAKernel = GetSpecularAAKernel(ddx(vertexNormal), ddy(vertexNormal));
		bool specularAA = true;
#	if defined(TRUE_PBR)
		specularAA = !foliageNormals;
#	endif
#	if defined(CS_SKIN_SHADING)
		specularAA = specularAA && !skinEnabled;
#	endif
#	if defined(CS_HAIR_SHADING)
		specularAA = specularAA && !SharedData::hairSpecularSettings.Enabled;
#	endif
		if (specularAA) {
			material.Roughness = FilterSpecularRoughness(material.Roughness, specularAAKernel);
#	if defined(TRUE_PBR)
			material.CoatRoughness = FilterSpecularRoughness(material.CoatRoughness, specularAAKernel);
#	elif defined(EYE_SHADING)
			material.CorneaRoughness = FilterSpecularRoughness(material.CorneaRoughness, specularAAKernel);
#	else
			const float filteredShininess = FilterSpecularShininess(material.Shininess, specularAAKernel);
			material.Glossiness *= (filteredShininess + 2.0) / (material.Shininess + 2.0);
			material.Shininess = filteredShininess;
#	endif
		}
	}

	float porosity = 1.0;

#	if defined(SKYLIGHTING)
	float3 positionMSSkylight = input.WorldPosition.xyz;
	float skylightingShadowVisibility = 1.0;
#		if defined(DEFERRED)
#			if defined(SKYLIGHTING_SHADOW_VIS)
	// One probe pass serves both lookups when the height clamp leaves the position unchanged.
	const bool skylightingWantsShadowVis = inWorld && UseSkylightingShadowVisibility();
	const float3 positionMSShadowVis = Skylighting::ClampToArrayHeight(positionMSSkylight);
	const bool skylightingShadowVisShared = skylightingWantsShadowVis && positionMSShadowVis.z == positionMSSkylight.z;
	sh2 skylightingSH = Skylighting::Sample(positionMSSkylight, worldNormal, skylightingShadowVisibility, skylightingShadowVisShared);
	[branch] if (skylightingWantsShadowVis && !skylightingShadowVisShared)
		Skylighting::Sample(positionMSShadowVis, worldNormal, skylightingShadowVisibility);
#			else
	sh2 skylightingSH = Skylighting::Sample(positionMSSkylight, worldNormal);
#			endif
#		else
	sh2 skylightingSH = Skylighting::UNIT_SH;
	[branch] if (inWorld)
		skylightingSH = Skylighting::Sample(positionMSSkylight, worldNormal
#			if defined(SKYLIGHTING_SHADOW_VIS)
			,
			skylightingShadowVisibility,
			false
#			endif
		);
#		endif
#		if defined(SKYLIGHTING_SHADOW_VIS) && !defined(DEFERRED)
	// Height clamped so shadow visibility stays valid above the volume, unlike the diffuse SH fade
	[branch] if (inWorld && UseSkylightingShadowVisibility())
		Skylighting::Sample(Skylighting::ClampToArrayHeight(positionMSSkylight), worldNormal, skylightingShadowVisibility);
#		endif
	sh2 skylightingSpecularSH = inWorld ? Skylighting::SampleSpecular(skylightingSH, positionMSSkylight) : skylightingSH;
	float skylightingSpecularFadeOut = Skylighting::GetHorizontalFadeOutFactor(positionMSSkylight);
#	endif

	float4 waterData = SharedData::GetWaterData(input.WorldPosition.xyz);
	float waterHeight = waterData.w;

#	if defined(SNOW_COVER)
	bool snowActive = SnowCover::IsActive() && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowInactive);
	float snowFactor = 0;
	[branch] if (snowActive
#		if !defined(TREE_ANIM)
	             && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NoSnow)
#		endif
	)
	{
#		if defined(SKYLIGHTING)
		float snowSkyVisibility = (inWorld || inReflection) ? SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1)) : 0;
		float snowOcclusion = smoothstep(0, SnowCover::SkyVisibilityThreshold, snowSkyVisibility);
#		else
		float snowSkyVisibility = inWorld || inReflection;
		float snowOcclusion = inWorld || inReflection;
#		endif

#		if !defined(TREE_ANIM)
		bool snowBillboard = false;
#		endif
#		if defined(DO_ALPHA_TEST) && defined(LOD_BLENDING) && !defined(TREE_ANIM)  // should only match object lod trees (ultra trees), they have no special define
		float3 snowCardNormal = normalize(cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
		if (HasSoftLighting()) {
			float rx;
			float ry;
			TexColorSampler.GetDimensions(rx, ry);
			float2 snowCardUvDdx = ddx(uv);
			float2 snowCardUvDdy = ddy(uv);
			snowBillboard = abs(dot(snowCardNormal, vertexNormal)) < 0.5;
			float hasAlpha = 1 - TexColorSampler.SampleLevel(SampColorSampler, uv, 6).a;
			if (snowBillboard || hasAlpha > 0.001) {
				snowOcclusion = 1 - TexColorSampler.SampleGrad(SampColorSampler, uv - float2(0, 2. / ry), snowCardUvDdx, snowCardUvDdy).a;
			}
		}
#		endif

#		if defined(LANDSCAPE)
		float snowLandHeight = 0;  // Blended (raw - 0.5) * HeightScale
#			if defined(EMAT)
		[branch] if (LANDSCAPE_PARALLAX_ENABLED)
		{
			if (!COMPUTE_TERRAIN_SHADOW_BASE(snowLandHeight))
				snowLandHeight = 0;
		}
#			endif
#		endif

		float3 adjustedWorldPos = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
		float snowEnvironment = SnowCover::GetEnvironmentalMultiplier(adjustedWorldPos);
#		if defined(TRUE_PBR)
#			if defined(TREE_ANIM)
		float disp = 0;
#			elif defined(LANDSCAPE)
		float disp = snowLandHeight;
#			elif defined(EMAT)
		float disp = snowHeightSampled ? (sh0 - 0.5) * displacementParams.HeightScale : 0;
#			else
		float disp = 0;
#			endif
#		elif defined(LANDSCAPE) && defined(EMAT)
		float disp = snowLandHeight;
#		elif defined(EMAT) && !defined(TREE_ANIM)
		float disp = snowHeightSampled ? (sh0 - 0.5) : 0;
#		else
		float disp = 0;
#		endif
		float3 snowNormal = worldNormal;
#		if defined(TREE_ANIM)
		snowNormal = normalize(snowNormal + float3(0, 0, SnowCover::FoliageNormalBias));
		float3 treeSnowNormal = snowNormal;
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
		float3 treeCoverNormal = treeSnowCoverageNormal;
		float3 treeShapeNormal = frontFace ? vertexNormal : -vertexNormal;
#			else
		float3 treeCoverNormal = worldNormal;
		float3 treeShapeNormal = vertexNormal;
#			endif
		// Needle normal maps alias into speckle under partial cover, so snow follows the branch until the seasonal snow line saturates it
		snowNormal = normalize(lerp(treeShapeNormal, treeCoverNormal, saturate(snowEnvironment)) + float3(0, 0, SnowCover::FoliageNormalBias));
		if (SharedData::snowCoverSettings.AffectTreeTint && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NoFoliageTint)) {
			SnowCover::ApplyFoliageColor(material.BaseColor, snowEnvironment);
		}
#		elif defined(DO_ALPHA_TEST)
		const bool snowLODTree = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowLODTree) != 0;
		float3 treeSnowNormal = snowNormal;
		if (snowLODTree) {
			treeSnowNormal = normalize(snowNormal + float3(0, 0, SnowCover::FoliageNormalBias));
			snowNormal = normalize(lerp(vertexNormal, snowNormal, saturate(snowEnvironment)) + float3(0, 0, SnowCover::FoliageNormalBias));
			if (SharedData::snowCoverSettings.AffectTreeTint) {
				SnowCover::ApplyFoliageColor(material.BaseColor, snowEnvironment);
			}
		}
#		endif
#		if defined(DO_ALPHA_TEST) && defined(LOD_BLENDING) && !defined(TREE_ANIM)
		if (snowBillboard) {
			snowNormal = normalize(float3(snowCardNormal.xy, abs(snowCardNormal.z) + SnowCover::FoliageNormalBias));
		}
#		endif
#		if defined(LODLANDSCAPE) || defined(LODLANDNOISE)
		snowNormal = normalize(lerp(snowNormal, float3(0, 0, 1), 0.5));
#		endif
		float rooftopLift = 0;
#		if !defined(LANDSCAPE) && !defined(LOD) && !defined(TREE_ANIM) && !defined(LODLANDSCAPE) && !defined(LODLANDNOISE)
		if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowRooftop) {
			rooftopLift = SnowCover::GetRooftopLift(input.ModelPosition.z, snowSkyVisibility);
		}
#		endif
		// the cell water misses placed rivers and ponds, they are traced only where their bed lies under them so their snow fades from the waterline down, scaled into the cell water's fade
		const float snowPlacedWater = IceCover::GetPlacedWater(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust.xy, SampColorSampler) - FrameBuffer::CameraPosAdjust.z;
		const float snowWaterDist = min(input.WorldPosition.z - waterHeight, (input.WorldPosition.z - snowPlacedWater) * ((SnowCover::WaterFadeDepth + SnowCover::WaterFadeHeight) / SnowCover::WaterFadeHeight) + SnowCover::WaterFadeDepth);
#		if defined(TRUE_PBR)
		snowFactor = SnowCover::ApplySnowPBR(material, snowNormal, disp, adjustedWorldPos, snowEnvironment, snowOcclusion, snowWaterDist, length(viewPosition.xyz), rooftopLift, snowBuried);
#		else
		snowFactor = SnowCover::ApplySnow(material, snowNormal, disp, adjustedWorldPos, snowEnvironment, snowOcclusion, snowWaterDist, length(viewPosition.xyz), rooftopLift, snowBuried);
#		endif
		if (snowFactor > 0) {
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
			float3 snowShadingNormal = normalize(ReorientNormal(normalize(worldNormal), snowNormal));
			worldNormal = normalize(lerp(worldNormal, snowShadingNormal, snowFactor * SnowCover::NormalBlendStrength));
#		elif defined(TREE_ANIM)
			worldNormal = normalize(lerp(worldNormal, treeSnowNormal, snowFactor * SnowCover::NormalBlendStrength));
#		else
			if (!snowBillboard) {
#			if defined(DO_ALPHA_TEST)
				float3 snowShadingNormal = snowLODTree ? treeSnowNormal : normalize(mul(tbn, snowNormal));
#			else
				float3 snowShadingNormal = normalize(mul(tbn, snowNormal));
#			endif
				worldNormal = normalize(lerp(worldNormal, snowShadingNormal, snowFactor * lerp(SnowCover::NormalBlendStrength, 1.0, snowBuried)));
			}
#		endif
		}
	}
#		if defined(PBR_MATO)
	// Snow buries the projected layer, and its normal reaches the base layer's lighting.
	projection.weight *= 1.0 - snowFactor;
	baseWorldNormal = normalize(lerp(baseWorldNormal, worldNormal, snowFactor));
#		endif
#		if defined(LODLANDNOISE)
	if (SnowCover::IsActive()) {
		material.BaseColor *= lerp(lodLandNoiseScale, 1.0, snowFactor);
	}
#		endif
#	endif  // SNOW_COVER

#	if defined(LANDSCAPE)
	[branch] if (input.LandBlendWeights2.z > 0.0)
	{
		float packedSnow = saturate(input.LandBlendWeights2.z);
		material.BaseColor *= lerp(1.0, float3(0.86, 0.89, 0.93), packedSnow);
		material.Roughness *= lerp(1.0, 0.8, packedSnow);
#		if !defined(TRUE_PBR)
		material.Shininess *= lerp(1.0, 1.3, packedSnow);
#		endif
	}
	else if (input.LandBlendWeights2.z < 0.0)
	{
		float pressedWet = saturate(-input.LandBlendWeights2.z);
		material.BaseColor *= lerp(1.0, 0.72, pressedWet);
		material.Roughness *= lerp(1.0, 0.6, pressedWet);
#		if !defined(TRUE_PBR)
		material.Shininess *= lerp(1.0, 1.6, pressedWet);
#		endif
	}
#	endif


	// Deferred glint precompute (after Snow Cover so it can override glint params); skip when disabled (density<=1.1), matching the BRDF gate in Common/PBR.hlsli.
#	if defined(GLINT)
	if (material.GlintLogMicrofacetDensity > 1.1) {
		float glintNoise = Random::R1Modified(float(SharedData::FrameCount), (Random::pcg2d(uint2(input.Position.xy)) / 4294967296.0).x);
		Glints::PrecomputeGlints(glintNoise, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, material.GlintScreenSpaceScale, material.GlintCache);
	}
#	endif

	float waterRoughnessSpecular = 1;

#	if defined(WETNESS_EFFECTS)
#		if defined(SKYLIGHTING)
	float wetnessOcclusion = inWorld ? saturate(SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1))) : 0.0;
#		else
	float wetnessOcclusion = inWorld;
#		endif
	float rainWetnessOverride = -1.0;
	float rainWetnessAdd = 0.0;

#		if defined(SKIN) || defined(HAIR)
	rainWetnessOverride = SharedData::wetnessEffectsSettings.SkinWetness * SharedData::wetnessEffectsSettings.Wetness;
#		endif

#		if defined(CS_SKIN) && !defined(SKIN)
	if (skinEnabled) {
		float2 dynamicWetness = Skin::GetWetness(input.WorldPosition.z + worldEyePosition.z, worldNormal.xyz);
#			if defined(TRUE_PBR)
		dynamicWetness.x = lerp(dynamicWetness.x, 0.0f, material.Metallic);
#			endif
		float dynamicWetnessValue = clamp(dynamicWetness.x + dynamicWetness.y, 0.f, 2.f);
#			if defined(HAIR)
		dynamicWetnessValue = min(skinData.skinParams2.y + dynamicWetnessValue, 2.0f);
#			endif
		rainWetnessAdd = min(dynamicWetnessValue, 1.f);
	}
#		endif

	bool wetnessSkinned = (Permutation::VertexShaderDescriptor & Permutation::LightingFlags::Skinned) != 0;
#		if defined(SNOW_COVER)
	if (!wetnessSkinned)
		rainWetnessAdd = max(rainWetnessAdd, SnowCover::FireMeltWetness * SnowCover::FireMeltWetnessScale);
#		endif
#		if defined(DEFERRED)
	float3 wetnessRipplePosition = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
#		else
	float3 wetnessRipplePosition = !FrameBuffer::FrameParams.y ? input.ModelPosition.xyz : input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
#		endif
	if (IsWetnessAttachedToModel())
		wetnessRipplePosition = input.ModelPosition.xyz;
#		if defined(SKINNED) || defined(SKIN)
	static const bool enableWetnessPuddleEffects = false;
#		else
	bool enableWetnessPuddleEffects = !wetnessSkinned;
#		endif
#		if defined(WETNESS_RAIN_FLOW)
	static const bool enableWetnessRainFlowEffects = true;
#		else
	static const bool enableWetnessRainFlowEffects = false;
#		endif

	float3 wetnessPuddlePosition = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust.xyz;
	float3 wetnessBaseNormal = worldNormal.xyz;
#		if defined(CS_SKIN_SHADING)
	if (skinEnabled && skinWetness > 0.0f)
		wetnessBaseNormal = skinWetNormal;
#		endif
	WetnessEffects::SurfaceWetnessState wetnessState = WetnessEffects::GetSurfaceWetnessState(input.WorldPosition.xyz, wetnessRipplePosition, wetnessPuddlePosition, wetnessBaseNormal, vertexNormal.xyz, waterHeight, wetnessOcclusion, nearFactor, rainWetnessOverride, rainWetnessAdd, enableWetnessPuddleEffects, enableWetnessRainFlowEffects, wetnessRainFlow, parallaxSurfaceHeight);

#		if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		float wetResponse = saturate(skinData.physicalParams.w * skinWetMask);
		wetnessState.glossinessAlbedo *= wetResponse;
		wetnessState.glossinessSpecular *= wetResponse;
		wetnessState.roughness = WetnessEffects::GetSurfaceWetnessRoughness(wetnessState.glossinessSpecular);
		wetnessState.normal = normalize(lerp(worldNormal.xyz, wetnessState.normal, wetResponse));
	}
	if (skinEnabled && (skinWetness > 0.0f)) {
		wetnessState.glossinessSpecular = saturate(max(wetnessState.glossinessSpecular, skinWetness));
		wetnessState.roughness = WetnessEffects::GetSurfaceWetnessRoughness(wetnessState.glossinessSpecular);
	}
#		endif

#		if defined(CS_SKIN) && !defined(SKIN) && !defined(EYE)
	[branch] if (Skin::skinGearParams.w > 0.0 && !IsEyeMaterial())
	{
		float gearSoak = saturate(Skin::GetWetness(input.WorldPosition.z + worldEyePosition.z, worldNormal.xyz).y);
		[branch] if (gearSoak > 0.0)
		{
			float gearPatch = 0.7 * saturate(Random::perlinNoise(input.ModelPosition.xyz * Skin::skinGearParams.z) * 0.5 + 0.5);
			gearSoak = smoothstep(gearPatch, gearPatch + 0.3, gearSoak);
			wetnessState.glossinessAlbedo = max(wetnessState.glossinessAlbedo, gearSoak * Skin::skinGearParams.x);
			wetnessState.glossinessSpecular = max(wetnessState.glossinessSpecular, gearSoak * Skin::skinGearParams.y);
			wetnessState.roughness = WetnessEffects::GetSurfaceWetnessRoughness(wetnessState.glossinessSpecular);
		}
	}
#		endif

#		if defined(ENVMAP) || defined(GLOWMAP)
	if (IsEyeMaterial())  // no water film, as for the EYE technique
		wetnessState = WetnessEffects::InitSurfaceWetnessState(worldNormal.xyz, 1.0);
#		endif

	float3 wetnessNormal = wetnessState.normal;
	waterRoughnessSpecular = wetnessState.roughness;
	float wetnessFilmRoughness = waterRoughnessSpecular;

	float3 wetnessNormalDdx = ddx_coarse(wetnessNormal);
	float3 wetnessNormalDdy = ddy_coarse(wetnessNormal);
	// Thin lash and brow cards bend so fast that a widened highlight would whiten them.
	float wetnessKernelRoughness2 = IsEyeMaterial() ? 0.0 : min(Math::INV_PI * (dot(wetnessNormalDdx, wetnessNormalDdx) + dot(wetnessNormalDdy, wetnessNormalDdy)), 0.18);
	float wetnessAlpha = waterRoughnessSpecular * waterRoughnessSpecular;
	waterRoughnessSpecular = min(sqrt(sqrt(saturate(wetnessAlpha * wetnessAlpha + wetnessKernelRoughness2))), max(waterRoughnessSpecular, 0.99));

	float wetnessDarkeningMix = 0.5;
	float rippleShade = 1.0;
	if (enableWetnessPuddleEffects) {
		float wetnessPuddleMask = smoothstep(SharedData::wetnessEffectsSettings.PuddleMinWetness - 0.25, SharedData::wetnessEffectsSettings.PuddleMinWetness, wetnessState.glossinessSpecular);
		wetnessDarkeningMix = saturate(wetnessDarkeningMix + 0.25 * SharedData::wetnessEffectsSettings.TopDownVisibility * wetnessPuddleMask);
		float3 ripplePositionDdx = ddx_coarse(input.WorldPosition.xyz);
		float3 ripplePositionDdy = ddy_coarse(input.WorldPosition.xyz);
		float rippleBandPixels = SharedData::wetnessEffectsSettings.RippleBreadth / (SharedData::wetnessEffectsSettings.RaindropGridSizeRcp * sqrt(max(dot(ripplePositionDdx, ripplePositionDdx), dot(ripplePositionDdy, ripplePositionDdy))));
		rippleShade += 0.3 * SharedData::wetnessEffectsSettings.TopDownVisibility * clamp(wetnessState.rippleLens, -1.0, 1.0) * saturate(wetnessState.glossinessSpecular) * saturate(rippleBandPixels / 3.0 - 1.0);
	}
#	endif

	float3 dirLightColor = Color::DirectionalLight(DirLightColor.xyz);

#	if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled) {
		dirLightColor *= ExponentialHeightFog::GetSunlightFogAttenuation(input.WorldPosition.xyz, worldEyePosition);
	}
#	endif

#	if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled) {
		dirLightColor *= PhysSky::SampleDirLightTr(SampShadowMaskSampler);
		dirLightColor *= PhysSky::GetDirlightTransmittance(input.WorldPosition.xyz + worldEyePosition, SampColorSampler, true);
	}
#	endif

	float3 cloudScatterColor = dirLightColor;
	float cloudScatter = 0.0;

#	if defined(WATER_EFFECTS)
	if (inWorld || inReflection)
		dirLightColor *= WaterEffects::ComputeCaustics(waterData, input.WorldPosition.xyz, input.Position.xy);
#	endif

	// Apply world shadow (terrain shadows, cloud shadows) directly to light color
	if (inWorld || inReflection)
		dirLightColor *= ShadowSampling::GetWorldShadow(input.WorldPosition.xyz, worldEyePosition, cloudScatter);

	float dirLightAngle = dot(worldNormal.xyz, DirLightDirection.xyz);

	float3 refractedDirLightDirection = DirLightDirection;
#	if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
	{
		if (dot(DirLightDirection, coatWorldNormal) > 0)
			refractedDirLightDirection = -refract(-DirLightDirection, coatWorldNormal, eta);
	}
#	endif

	// Interior Sun mapped windows: the sun reaches a receiver only through an open pane
	// rasterized into the window entry map of its cascade.
	float windowVisibility = 1.0;
	const bool hasWindowShadows = SharedData::InInterior && SharedData::HasDirectionalShadows && WindowShadow::AnyActive();
	if (hasWindowShadows) {
		DirectionalShadowLightData sun = DirectionalShadowLights[0];
		float depth = SharedData::GetScreenDepth(FrameBuffer::GetShadowDepth(input.WorldPosition.xyz));
		float4 positionAbsWS = float4(input.WorldPosition.xyz + worldEyePosition, 1);
		windowVisibility = 0.0;
		[branch] if (depth < sun.EndSplitDistances.y)
		{
			uint cascade = uint(depth >= sun.EndSplitDistances.x);
			bool overlap = cascade == 0 && depth > sun.StartSplitDistances.y;
			// In the overlap a cascade without window entries yields to the other one.
			if (overlap && !WindowShadow::Active(0))
				cascade = 1;
			windowVisibility = WindowShadow::ActiveVisibility(cascade, mul(sun.ShadowProj[cascade], positionAbsWS).xyz);
			// Blend over the cascade overlap so the lattice does not jump as the camera moves.
			[branch] if (overlap && cascade == 0 && WindowShadow::Active(1))
			{
				float farVisibility = WindowShadow::Visibility(1, mul(sun.ShadowProj[1], positionAbsWS).xyz);
				float blend = smoothstep(sun.StartSplitDistances.y, sun.EndSplitDistances.x, depth);
				windowVisibility = lerp(windowVisibility, farVisibility, blend);
			}
		}
		else if (depth <= sun.DistantEndSplit)
			windowVisibility = WindowShadow::ActiveVisibility(2, mul(sun.DistantShadowProj, positionAbsWS).xyz);
	}

	// The window weights track which shadow terms still lack windowVisibility: the
	// engine shadowmask already includes it, the VSM and probe terms do not.
	float detailedWindowWeight = windowVisibility;
	float softWindowWeight = windowVisibility;

	float dirSoftShadow = 1.0;
	float dirVSMDetailedShadow = 1.0;

#	if defined(VOLUMETRIC_SHADOWS)
	if (inWorld && !inReflection && ShadowSampling::HasDirectionalShadows() && windowVisibility > 0)
		dirSoftShadow = ShadowSampling::GetLightingShadow(input.WorldPosition.xyz, dirVSMDetailedShadow);
#	endif

	float dirDetailedShadow = 1.0;
	float dirTransmissionContactShadow = 1.0;
#	if defined(TRUE_PBR)
	float dirFrontContactShadow = 1.0;
#	endif

	if ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) && (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::ShadowDir)) {
		dirDetailedShadow *= shadowColor.x;
		detailedWindowWeight = 1.0;

#	if !defined(VOLUMETRIC_SHADOWS)
		dirSoftShadow = dirDetailedShadow;
		softWindowWeight = detailedWindowWeight;
#	endif
	}
#	if !defined(DEFERRED)
	else {
		dirDetailedShadow = dirVSMDetailedShadow;
	}
#	elif defined(EYE) && defined(VOLUMETRIC_SHADOWS)
	dirDetailedShadow = min(dirDetailedShadow, dirVSMDetailedShadow);
	dirSoftShadow = min(dirSoftShadow, dirDetailedShadow);
#	endif

#	if defined(SCREEN_SPACE_SHADOWS) && defined(DEFERRED)
	if (!SharedData::InInterior) {
#		if defined(TRUE_PBR)
		if (thinSurfaceNormals) {
			float faceLightAngle = dot(thinSurfaceFaceNormal, DirLightDirection);
			float contactShadow = ScreenSpaceShadows::GetThinSurfaceScreenSpaceShadow(input.Position.xyz, screenUV, screenNoise, faceLightAngle);
			if (isFoliage) {
				// Keep the contact-shadow cap on transmitted sunlight through foliage.
				dirDetailedShadow *= contactShadow;
				float2 screenSpaceShadows = ScreenSpaceShadows::GetScreenSpaceShadows(input.Position.xyz, screenUV, screenNoise);
				dirTransmissionContactShadow = faceLightAngle >= 0.0 ? screenSpaceShadows.x : screenSpaceShadows.y;
			} else {
				dirFrontContactShadow = contactShadow;
			}
		} else
#		endif
		{
			float2 screenSpaceShadows = ScreenSpaceShadows::GetScreenSpaceShadows(input.Position.xyz, screenUV, screenNoise);
			float contactLightAngle = dirLightAngle;
			float contactStrength = 1.0;
#		if defined(CS_SKIN_SHADING)
			if (skinEnabled) {
				contactLightAngle = dot(skinShadowNormal, DirLightDirection.xyz);
				contactStrength = skinData.shadowParams.w;
			}
#		endif
#		if defined(SKINNED) || defined(SKIN) || defined(HAIR)
			screenSpaceShadows.x = lerp(1.0, screenSpaceShadows.x, saturate(4.0 * contactLightAngle) * contactStrength);
#		endif
			if (contactLightAngle >= 0.0)
				dirDetailedShadow *= screenSpaceShadows.x;
			dirTransmissionContactShadow = dirLightAngle >= 0.0 ? screenSpaceShadows.x : screenSpaceShadows.y;
		}
	}
#	endif

#	if defined(SCREEN_SPACE_SHADOWS) && !defined(DEFERRED) && defined(HAIR)
	if (!SharedData::InInterior && dirLightAngle > 0.0) {
		const float sceneDepth = SharedData::GetScreenDepth(SharedData::DepthTexture.Load(int3(input.Position.xy, 0)).x);
		const float fragmentDepth = SharedData::GetScreenDepth(input.Position.z);
		const float surfaceMatch = saturate(1.0 - abs(fragmentDepth - sceneDepth) / max(0.02 * sceneDepth, 1.0));
		const float screenSpaceShadow = ScreenSpaceShadows::GetScreenSpaceShadow(input.Position.xyz, screenUV, screenNoise);
		dirDetailedShadow *= lerp(1.0, screenSpaceShadow, saturate(4.0 * dirLightAngle) * surfaceMatch);
	}
#	endif

	float shadowMapDetailedShadow = dirDetailedShadow;

#	if defined(EMAT) && defined(LANDSCAPE)
	// The terrain parallax shadow base height (sh0) is read only by the directional shadow below and by
	// point-light shadows (hasTerrainParallaxShadow), so it is sampled here, once the directional light's
	// visibility is known: back-facing, already shadowed and reflection pixels skip the directional march.
	bool hasTerrainShadowBase = false;
	// No distance fade: the height mip follows the pixel footprint, so distant shadows coarsen with the resolution.
	const bool needsTerrainDirectionalShadow = inWorld && LANDSCAPE_PARALLAX_ENABLED && dirLightAngle > 0.0 && dirDetailedShadow > 0.0;
	[branch] if (LANDSCAPE_PARALLAX_ENABLED && SharedData::extendedMaterialSettings.EnableShadows && terrainDirectionalShadowQuality > 0.0 && (needsTerrainDirectionalShadow || hasTerrainParallaxShadow))
	{
		hasTerrainShadowBase = COMPUTE_TERRAIN_SHADOW_BASE(sh0);
	}
#	endif

#	if defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
#		if defined(SNOW_COVER)
	const float preParallaxDirShadow = dirDetailedShadow;
#		endif
	[branch] if (inWorld && SharedData::extendedMaterialSettings.EnableShadows && windowVisibility > 0)
	{
		float3 dirLightDirectionTS = mul(refractedDirLightDirection, tbn).xyz;
#		if defined(LANDSCAPE)
		[branch] if (needsTerrainDirectionalShadow && hasTerrainShadowBase)
			dirDetailedShadow *= EVAL_TERRAIN_DIR_SHADOW(sh0, dirLightDirectionTS);
#		elif defined(PARALLAX)
		[branch] if (SharedData::extendedMaterialSettings.EnableParallax)
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#		elif defined(EMAT_ENVMAP)
		[branch] if (complexMaterialParallax)
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexEnvMaskSampler, SampEnvMaskSampler, 3, ExtendedMaterials::HeightSourceMeshEnvMask, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#		elif defined(TRUE_PBR) && !defined(LODLANDSCAPE) && !defined(FACEGEN)
		[branch] if (PBRParallax)
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#		endif  // LANDSCAPE
	}
#		if defined(SNOW_COVER)
	// snow buries the height map, so its relief casts no shadow on the snow layer
	dirDetailedShadow = lerp(dirDetailedShadow, preParallaxDirShadow, snowFactor);
#		endif
#	endif  // defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

#	if defined(CS_SKIN_SHADING)
	[branch] if (skinEnabled && inWorld && !inReflection && skinData.shadowParams.x > 0.0 && dirDetailedShadow > 0.0 && dot(skinShadowNormal, DirLightDirection.xyz) > 0.0)
	{
		float4 skinShadowParams = skinData.shadowParams;
		skinShadowParams.x *= 1.0 - smoothstep(512.0, 1024.0, viewPosition.z);
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
		const float3x3 skinShadowDecode = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
#		else
		const float3x3 skinShadowDecode = tbn;
#		endif
		[branch] if (skinShadowParams.x > 0.0)
			dirDetailedShadow *= Skin::NormalMapShadow(TexNormalSampler, SampNormalSampler, uv, skinShadowDecode, skinShadowFrame, DirLightDirection.xyz, skinWorldPerUV, skinUVFootprint, skinShadowParams);
	}
#	endif

#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		vertexNormal.xyz = worldNormal.xyz;
		worldNormal.xyz = hairT;
	}
#	endif

#	if defined(SKYLIGHTING_SHADOW_VIS)
	// Probes are coarse and lagged, so the soft shadow caps them to keep shaded foliage from reading as lit.
	// Volumetric Shadows gives a stable cap; the shadow mask, which flickers on soft-lit surfaces, is only the fallback.
	// Probes never see windows, so each side takes its window weight before the min.
	if (UseSkylightingShadowVisibility()) {
		dirSoftShadow = min(skylightingShadowVisibility * windowVisibility, dirSoftShadow * softWindowWeight);
		softWindowWeight = 1.0;
	}
#	endif

#	if defined(TRUE_PBR)
	[branch] if (isFoliage && (PBRFlags & PBR::Flags::Subsurface) != 0)
	{
		// Probe sunlight visibility caps canopy transmission.
		float foliageLeakCap = 1.0;
#		if defined(SKYLIGHTING_SHADOW_VIS)
		foliageLeakCap = skylightingShadowVisibility;
#		endif
		dirDetailedShadow = PBR::GetFoliageShadowVisibility(dirDetailedShadow, material.Thickness, foliageLeakCap);
		shadowMapDetailedShadow = PBR::GetFoliageShadowVisibility(shadowMapDetailedShadow, material.Thickness, foliageLeakCap);
		// Once the soft shadow carries the window weight, its leak cap must carry it too.
		float softLeakCap = softWindowWeight < 1.0 ? foliageLeakCap : foliageLeakCap * windowVisibility;
		dirSoftShadow = PBR::GetFoliageShadowVisibility(dirSoftShadow, material.Thickness, softLeakCap);
	}
	dirDetailedShadow *= dirFrontContactShadow;
#	endif

	dirDetailedShadow = min(dirDetailedShadow * detailedWindowWeight, windowVisibility);
	// Filtered moments mix window bars with deeper casters and can leak light through both.
	dirSoftShadow = min(dirSoftShadow * softWindowWeight, hasWindowShadows ? min(shadowMapDetailedShadow * detailedWindowWeight, windowVisibility) : windowVisibility);

	float3 diffuseColor = 0.0.xxx;
	float3 specularColor = 0.0.xxx;
	float3 transmissionColor = 0.0.xxx;

	float3 lightsDiffuseColor = 0.0.xxx;
	float3 coatLightsDiffuseColor = 0.0.xxx;
	float3 lightsSpecularColor = 0.0.xxx;

#	if defined(PBR_MATO)
	// Shadows, wetness and the G-buffer share the coverage normal. Each BRDF uses its own normal.
	float3 coverageNormal = worldNormal;
	worldNormal = baseWorldNormal;
#	endif

	// Directional Lighting
	DirectContext dirLightContext;
	DirectLightingOutput dirLightOutput;
	const bool dirLightVisible = dirDetailedShadow != 0 || dirSoftShadow != 0;
#	if defined(TRUE_PBR)
	dirLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedDirLightDirection, DirLightDirection, dirLightColor, dirDetailedShadow, dirSoftShadow);
	dirLightContext.frontTransmissionVisibility = dirFrontContactShadow;
	float directNdotV = dot(dirLightContext.worldNormal, dirLightContext.viewDir);
	if (!isThinSurface)
		material.DirectSpecularEnergyCompensation = SharedData::truePBRSettings.EnableMultiScatter != 0 ? BRDF::GGXEnergyCompensation(material.Roughness, PBR::GetDirectSpecularNdotV(directNdotV), material.F0) : 1.0;
	float directFuzzNdotV = clamp(abs(directNdotV), isThinSurface ? 0.0f : EPSILON_DOT_CLAMP, 1.0f);
	material.Fuzz = PBR::CreateFuzzLayer(material, directFuzzNdotV);
	PBR::CacheFuzzLTC(material.Fuzz, dirLightContext.worldNormal, dirLightContext.viewDir, directFuzzNdotV);
	if (thinSurfaceNormals)
		dirLightContext.backTransmissionVisibility = PBR::GetThinSurfaceBackTransmissionVisibility(thinSurfaceFaceNormal, DirLightDirection);
#	else
	dirLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, DirLightDirection, dirLightColor, dirDetailedShadow, dirSoftShadow);
#		if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		float NdotV = saturate(abs(dot(dirLightContext.worldNormal, dirLightContext.viewDir)) + EPSILON_DOT_CLAMP);
		// Approximate the mixed GGX lobe with the roughness used by its visibility term.
		float averageRoughness = lerp(material.Roughness, material.RoughnessSecondary, material.SecondarySpecIntensity);
		material.DirectSpecularEnergyCompensation = BRDF::GGXEnergyCompensation(averageRoughness, NdotV, material.F0);
	}
#		endif
#		if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled && dirLightVisible) {
		float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, DirLightDirection, screenNoise);
		dirLightContext.hairShadow = hairShadow;
	}
#		endif
#	endif
	dirLightContext.lightDisk = LightDisk::DirectionalSource();
	dirLightOutput = (DirectLightingOutput)0;

#	if defined(PBR_MATO)
	[branch] if (projection.weight > 0)
	{
		float3 projectedAlbedo = Color::PBRMaterialToLinear(projection.material.BaseColor) * GetPBRVertexColor(projectedVertexColor);
		projection.material.BaseColor = Color::LinearToPBRMaterial(projectedAlbedo);
		projection.material.Roughness = clamp(ProjectedRoughness, PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
		projection.material.F0 = ProjectedSpecularLevel.xxx;
		projection.material.AO = 1;

		float ndotv = PBR::GetDirectSpecularNdotV(dot(projection.normal, viewDirection));
		projection.material.DirectSpecularEnergyCompensation = BRDF::GGXEnergyCompensation(projection.material.Roughness, ndotv, projection.material.F0);

#		if defined(GLINT)
		[branch] if (ProjectedGlintEnabled)
			PBR::PrepareGlints(projection.material, ProjectedGlintParameters, screenNoise, input.Position.xy, uvOriginal, uvOriginal_ddx, uvOriginal_ddy);
#		endif

#		if defined(WETNESS_EFFECTS)
		projection.wetNormal = wetnessNormal;
		projection.wetRoughness = waterRoughnessSpecular;
		projection.wetFilmRoughness = wetnessFilmRoughness;
		WetnessEffects::ApplySurfaceWetnessAlbedo(projection.material.BaseColor, wetnessState, 1.0);
#		endif
	}

	if (dirLightVisible)
		AccumulateProjectedLight(projection, dirLightContext, tbnTr, uvOriginal);

	[branch] if (dirLightVisible && projection.weight < 1)
#	else
	[branch] if (dirLightVisible)
#	endif
	{
		EvaluateLighting(dirLightContext, material,
			tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, dirLightOutput);
#	if defined(EM_LOD_TERRAIN) && !defined(TRUE_PBR)
		const float3 N = dirLightContext.worldNormal;
		const float3 V = dirLightContext.viewDir;
		// Vanilla Blinn-Phong has no N.L: on LOD land's broad normals a low sun lights wide areas of half-vector-aligned
		// texels it barely reaches, a fresnel-like glare that grows as the view steepens toward the sun.
#		if defined(VANILLA_FRESNEL)
		// Vanilla Fresnel's GGX already includes N.L.
		if (!(SharedData::vanillaFresnelSettings.Enable && SharedData::vanillaFresnelSettings.EnableGGX))
#		endif
			dirLightOutput.specular *= saturate(dot(N, dirLightContext.lightDir));
		[branch] if (lodPbrWeight > 0.0)
		{
			// TruePBR land's sun lighting (PBR::GetDirectLightInput without glints, fuzz or thin surfaces).
			const float roughness = material.Roughness;
			const float3 L = LightDisk::SpecularDirection(N, V, dirLightContext.lightDir, dirLightContext.lightDisk);
			const float3 H = normalize(V + L);
			const float NdotL = saturate(dot(N, L));
			const float NdotV = clamp(dot(N, V), EPSILON_DOT_CLAMP, 1.0);
			const float D = BRDF::D_GGX(roughness, saturate(dot(N, H))) * LightDisk::GGXNormalization(roughness, dirLightContext.lightDisk);
			const float visibility = BRDF::Vis_SmithJoint(roughness, NdotV, max(NdotL, EPSILON_DOT_CLAMP));
#		if defined(SNOW_COVER)
			const float3 pbrF0 = lerp(lodPbrF0, material.F0, snowFactor);
#		else
			const float3 pbrF0 = lodPbrF0;
#		endif
			const float3 F = BRDF::F_Schlick(pbrF0, saturate(dot(V, H)));
			// Legacy light units, scaled as EvaluateWetnessLighting scales its PBR lobe in legacy shaders.
			const float3 pbrSpecular = D * visibility * F * dirLightContext.lightColor * dirLightContext.detailedShadow * NdotL * Color::PBRLightingCompensation * Color::PBRLightingScale;
			const float microShadow = SharedData::truePBRSettings.EnableMicroShadows != 0 ? lerp(1.0, ApproximateDirectOcculusion(material.AO, dot(N, dirLightContext.lightDir)), SharedData::truePBRSettings.MicroShadowStrength) : 1.0;
			dirLightOutput.specular = lerp(dirLightOutput.specular, pbrSpecular * microShadow, lodPbrWeight);
			dirLightOutput.diffuse *= lerp(1.0, (1.0 - F) * microShadow, lodPbrWeight);
		}
#	endif
		dirLightOutput.transmission *= dirTransmissionContactShadow;
#	if defined(WETNESS_EFFECTS)
		if (waterRoughnessSpecular < 1)
			EvaluateWetnessLighting(wetnessNormal, dirLightContext, waterRoughnessSpecular, wetnessFilmRoughness, dirLightOutput);
#	endif
	}

	lightsDiffuseColor += dirLightOutput.diffuse;
	lightsSpecularColor += dirLightOutput.specular;
#	if defined(TRUE_PBR)
	coatLightsDiffuseColor += dirLightOutput.coatDiffuse;
#	endif
	transmissionColor += dirLightOutput.transmission;

#	if !defined(LOD) && !(defined(CUBEMAP_REFLECTIONS) && !defined(LANDSCAPE))
#		if !defined(LIGHT_LIMIT_FIX)
	[loop] for (uint lightIndex = 0; lightIndex < numLights; lightIndex++)
	{
		float3 lightDirection = PointLightPosition[lightIndex].xyz - input.WorldPosition.xyz;
		float lightDist = length(lightDirection);
		float intensityFactor = saturate(lightDist / PointLightPosition[lightIndex].w);
		if (intensityFactor == 1)
			continue;

		float intensityMultiplier = 1 - intensityFactor * intensityFactor;
#			if defined(ENABLE_LL)
		intensityMultiplier = pow(intensityMultiplier, TransferFunctions::GAME_GAMMA);
#			endif
		float3 lightColor = Color::PointLight(PointLightColor[lightIndex].xyz) * intensityMultiplier;
		float lightShadow = 1.f;
		if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) {
			if (lightIndex < numShadowLights) {
				lightShadow *= shadowColor[ShadowLightMaskSelect[lightIndex]];
			}
		}
		if (lightShadow == 0) {
			continue;
		}

		float3 normalizedLightDirection = normalize(lightDirection);

		DirectContext pointLightContext;
		DirectLightingOutput pointLightOutput;
#			if defined(TRUE_PBR)
		{
			float3 refractedLightDirection = normalizedLightDirection;
#				if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
			[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
			{
				if (dot(normalizedLightDirection, coatWorldNormal) > 0)
					refractedLightDirection = -refract(-normalizedLightDirection, coatWorldNormal, eta);
			}
#				endif
			pointLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedLightDirection, normalizedLightDirection, lightColor, lightShadow, lightShadow);
			if (thinSurfaceNormals)
				pointLightContext.backTransmissionVisibility = PBR::GetThinSurfaceBackTransmissionVisibility(thinSurfaceFaceNormal, normalizedLightDirection);
		}
#			else
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, normalizedLightDirection, lightColor, lightShadow, lightShadow);
#				if defined(CS_HAIR_SHADING)
		if (SharedData::hairSpecularSettings.Enabled) {
			float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, normalizedLightDirection, screenNoise);
			pointLightContext.hairShadow = hairShadow;
		}
#				endif
#			endif

#			if defined(PBR_MATO)
		pointLightOutput = (DirectLightingOutput)0;
		AccumulateProjectedLight(projection, pointLightContext, tbnTr, uvOriginal);

		[branch] if (projection.weight < 1)
#			endif
		{
			EvaluateLighting(pointLightContext, material,
				tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, pointLightOutput);
#			if defined(WETNESS_EFFECTS)
			if (waterRoughnessSpecular < 1)
				EvaluateWetnessLighting(wetnessNormal, pointLightContext, waterRoughnessSpecular, wetnessFilmRoughness, pointLightOutput);
#			endif
		}
		lightsDiffuseColor += pointLightOutput.diffuse;
		lightsSpecularColor += pointLightOutput.specular;
#			if defined(TRUE_PBR)
		coatLightsDiffuseColor += pointLightOutput.coatDiffuse;
#			endif
		transmissionColor += pointLightOutput.transmission;
	}

#		else

	uint numClusteredLights = 0;
	uint totalLightCount = LightLimitFix::NumStrictLights;
	uint clusterIndex = 0;
	uint lightOffset = 0;
	if (inWorld && LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex)) {
		numClusteredLights = LightLimitFix::lightGrid[clusterIndex].lightCount;
		totalLightCount += numClusteredLights;
		lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
	}

#			if defined(SKINNED)
	const bool localShadowSkinned = true;
#			else
	const bool localShadowSkinned = false;
#			endif
#			if defined(DEFERRED)
	const float3 visibleViewPosition = LightLimitFix::GetVisibleSurfacePositionFromDepth(viewPosition, visibleSceneDepth);
	const float3 localShadowPosition = input.WorldPosition.xyz + FrameBuffer::ViewToWorld(visibleViewPosition - viewPosition, false);
#			else
	const float3 localShadowPosition = input.WorldPosition.xyz;
#			endif
#			if defined(DEFERRED) && defined(LLF_CONTACT_SHADOWS)
	float contactShadowStrengthScale = 0.0;
	const uint contactShadowSteps = LightLimitFix::GetContactShadowSteps(viewPosition.z, contactShadowStrengthScale);
	const float contactShadowBackground = Color::RGBToLuminance(dirLightColor) * saturate(dirLightAngle) * dirDetailedShadow + Color::RGBToLuminance(Color::Ambient(max(0, mul(DirectionalAmbient, float4(worldNormal.xyz, 1.0)))));
#			endif

#			if defined(SCREEN_SPACE_SHADOWS) && defined(DEFERRED)
#				if defined(DO_ALPHA_TEST)
	// Leaves shade each other in slivers thinner than the trace can resolve, which shimmers.
	const float localContactVisibility = 1.0;
#				else
	const float localContactVisibility = numClusteredLights > 0 ? ScreenSpaceShadows::GetLocalContactShadow(input.Position.xy, viewPosition.z) : 1.0;
#				endif
	const float3 contactFaceNormal = normalize(-cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
#			endif

	[loop] for (uint lightIndex = 0; lightIndex < totalLightCount; lightIndex++)
	{
		LightLimitFix::Light light;
		float localContactShadow = 1.0;
		if (lightIndex < LightLimitFix::NumStrictLights) {
			light = LightLimitFix::StrictLights[lightIndex];
		} else {
			uint clusteredLightIndex = LightLimitFix::lightList[lightOffset + (lightIndex - LightLimitFix::NumStrictLights)];
			light = LightLimitFix::lights[clusteredLightIndex];

			if (LightLimitFix::IsLightIgnored(light))
				continue;
#			if defined(SCREEN_SPACE_SHADOWS) && defined(DEFERRED)
			if (light.lightFlags & LightLimitFix::LightFlags::ContactShadow)
				localContactShadow = localContactVisibility;
#			endif
		}

		float3 lightDirection = light.positionWS.xyz - input.WorldPosition.xyz;
		float lightDist = length(lightDirection);

		float intensityMultiplier = LightLimitFix::GetAttenuation(lightDist, light);
		if (intensityMultiplier < 1e-5)
			continue;

		float3 lightColor = Color::PointLight(light.color.xyz) * intensityMultiplier * light.fade;
		float lightShadow = localContactShadow;
		float3 normalizedLightDirection = normalize(lightDirection);

#			if defined(SKYLIGHTING)
		if (light.lightFlags & LightLimitFix::LightFlags::Lightning)
			lightColor *= Skylighting::EvaluateDiffuse(skylightingSH, normalizedLightDirection, Skylighting::GetFadeOutFactor(positionMSSkylight));
#			endif

		float shadowComponent = 1.0;
		[branch] if (light.lightFlags & LightLimitFix::LightFlags::LocalShadow)
		{
			shadowComponent = LightLimitFix::GetLocalShadow(LinearSampler, light.localShadowIndex, localShadowPosition, LightLimitFix::GetWorldEyePosition(), normalizedLightDirection, localShadowSkinned, screenNoise);
			lightShadow *= shadowComponent;
		}
		else if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow)
		{
			if (light.lightFlags & LightLimitFix::LightFlags::Shadow) {
				shadowComponent = shadowColor[light.shadowLightIndex];
				lightShadow *= shadowComponent;
			}
		}
		if (lightShadow == 0) {
			continue;
		}

#			if defined(LIGHT_BLEED_FIX)
		[branch] if (light.lightFlags & LightBleedFix::LightFlag)
		{
			const float lightBleedVisibility = LightBleedFix::GetVisibility(light.positionWS.xyz, input.WorldPosition.xyz, LightLimitFix::GetWorldEyePosition(), SampColorSampler);
			shadowComponent *= lightBleedVisibility;
			lightShadow *= lightBleedVisibility;
		}
#			endif

		float3 shadowGateNormal = worldNormal.xyz;
#			if defined(CS_HAIR_SHADING)
		if (SharedData::hairSpecularSettings.Enabled)
			shadowGateNormal = vertexNormal.xyz;
#			endif
		float lightAngle = dot(shadowGateNormal, normalizedLightDirection.xyz);

#			if defined(DEFERRED) && defined(LLF_CONTACT_SHADOWS)
		const float contactShadowWeight = LightLimitFix::GetContactShadowLightWeight(Color::RGBToLuminance(lightColor) * lightAngle, contactShadowBackground);
		[branch] if (contactShadowSteps > 0 && contactShadowWeight > 0.0 && shadowComponent > 0.0 && lightAngle > 0.0 && !(light.lightFlags & LightLimitFix::LightFlags::Simple))
		{
			float3 lightVectorVS = mul((float3x3)FrameBuffer::CameraView, lightDirection);
			float contactShadow = LightLimitFix::ContactShadows(LinearSampler, visibleViewPosition, screenNoise, lightVectorVS, lightDist, contactShadowSteps, contactShadowStrengthScale * contactShadowWeight);
			shadowComponent *= contactShadow;
			lightShadow *= contactShadow;
		}
#			endif

		float3 refractedLightDirection = normalizedLightDirection;
#			if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			if (dot(normalizedLightDirection, coatWorldNormal) > 0)
				refractedLightDirection = -refract(-normalizedLightDirection, coatWorldNormal, eta);
		}
#			endif

		float parallaxShadow = 1;

#			if defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
		[branch] if (
			SharedData::extendedMaterialSettings.EnableShadows &&
			!(light.lightFlags & LightLimitFix::LightFlags::Simple) &&
			lightAngle > 0.0 &&
			shadowComponent != 0.0)
		{
			float3 lightDirectionTS = normalize(mul(refractedLightDirection, tbn).xyz);
#				if defined(PARALLAX)
			[branch] if (SharedData::extendedMaterialSettings.EnableParallax)
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, parallaxShadowQuality * ExtendedMaterials::ParallaxPointShadowQualityScale, screenNoise, displacementParams, applyMeshTV, meshOffset);
#				elif defined(LANDSCAPE)
			[branch] if (hasTerrainParallaxShadow)
				parallaxShadow = lerp(ExtendedMaterials::GetParallaxSoftShadowMultiplierTerrain(input, uv, mipLevels, lightDirectionTS, sh0, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset), 1.0, parallaxFarFade);
#				elif defined(EMAT_ENVMAP)
			[branch] if (complexMaterialParallax)
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexEnvMaskSampler, SampEnvMaskSampler, 3, ExtendedMaterials::HeightSourceMeshEnvMask, parallaxShadowQuality * ExtendedMaterials::ParallaxPointShadowQualityScale, screenNoise, displacementParams, applyMeshTV, meshOffset);
#				elif defined(TRUE_PBR) && !defined(LODLANDSCAPE) && !defined(FACEGEN)
			[branch] if (PBRParallax)
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, ExtendedMaterials::HeightSourceMeshParallax, parallaxShadowQuality * ExtendedMaterials::ParallaxPointShadowQualityScale, screenNoise, displacementParams, applyMeshTV, meshOffset);
#				endif
		}
#				if defined(SNOW_COVER)
		parallaxShadow = lerp(parallaxShadow, 1.0, snowFactor);
#				endif
#			endif  // defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

		DirectContext pointLightContext;
		DirectLightingOutput pointLightOutput;
		float pointLightShadow = lightShadow * parallaxShadow;
		MaterialProperties pointLightMaterial = material;
		pointLightMaterial.Roughness = LightLimitFix::GetSphereLightRoughness(material.Roughness, light.sourceRadius, lightDist);
		// Transmission and other soft light keep pointLightShadow: they are lit from behind.
		float pointLightDetailedShadow = pointLightShadow;
#			if defined(SCREEN_SPACE_SHADOWS) && defined(DEFERRED)
		if (lightIndex >= LightLimitFix::NumStrictLights && (light.lightFlags & LightLimitFix::LightFlags::ContactShadow))
			pointLightDetailedShadow *= ScreenSpaceShadows::GetLocalContactFaceShadow(contactFaceNormal, normalizedLightDirection);
#			endif
#			if defined(TRUE_PBR)
		pointLightMaterial.CoatRoughness = LightLimitFix::GetSphereLightRoughness(material.CoatRoughness, light.sourceRadius, lightDist);
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedLightDirection, normalizedLightDirection, lightColor, pointLightDetailedShadow, pointLightShadow);
		if (thinSurfaceNormals)
			pointLightContext.backTransmissionVisibility = PBR::GetThinSurfaceBackTransmissionVisibility(thinSurfaceFaceNormal, normalizedLightDirection);
#			else
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, normalizedLightDirection, lightColor, pointLightDetailedShadow, pointLightShadow);
#				if defined(CS_HAIR_SHADING)
		if (SharedData::hairSpecularSettings.Enabled) {
			float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, normalizedLightDirection, screenNoise);
			pointLightContext.hairShadow = hairShadow;
		}
#				endif
#			endif

#			if defined(PBR_MATO)
		pointLightOutput = (DirectLightingOutput)0;
		AccumulateProjectedLight(projection, pointLightContext, tbnTr, uvOriginal);

		[branch] if (projection.weight < 1)
#			endif
		{
			EvaluateLighting(pointLightContext, pointLightMaterial,
				tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, pointLightOutput);
#			if defined(WETNESS_EFFECTS)
			if (waterRoughnessSpecular < 1)
				EvaluateWetnessLighting(wetnessNormal, pointLightContext, LightLimitFix::GetSphereLightRoughness(waterRoughnessSpecular, light.sourceRadius, lightDist), wetnessFilmRoughness, pointLightOutput);
#			endif
		}

		lightsDiffuseColor += pointLightOutput.diffuse;
		lightsSpecularColor += pointLightOutput.specular;
#			if defined(TRUE_PBR)
		coatLightsDiffuseColor += pointLightOutput.coatDiffuse;
#			endif
		transmissionColor += pointLightOutput.transmission;
	}
#		endif
#	endif

	diffuseColor += lightsDiffuseColor;
	specularColor += lightsSpecularColor;

#	if !defined(LANDSCAPE)
	if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::CharacterLight) {
		float charLightMul = saturate(dot(viewDirection, worldNormal.xyz)) * CharacterLightParams.x + CharacterLightParams.y * saturate(dot(float2(0.164398998, -0.986393988), worldNormal.yz));
		float charLightColor = min(CharacterLightParams.w, max(0, CharacterLightParams.z));
		diffuseColor += (charLightMul * charLightColor).xxx;
	}
#	endif

#	if defined(EYE) && defined(VANILLA_EYE_NORMAL)
	worldNormal.xyz = input.EyeNormal;
#	endif  // EYE

	// sRGB by default, linear if LL on
	float3 emitColor = EmitColor * Permutation::MaterialEmissiveMultiplier;
#	if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	bool hasEmissive = (0x3F & (Permutation::PixelShaderDescriptor >> 24)) == Permutation::LightingTechnique::Glowmap;
#		if defined(TRUE_PBR)
	hasEmissive = hasEmissive || ((PBRFlags & PBR::Flags::HasEmissive) != 0);
#		endif
	[branch] if (hasEmissive)
	{
		float3 glowColor = ColorManagement::TextureToWorking(TexGlowSampler.Sample(SampGlowSampler, uv).xyz, PBRTextures) * SharedData::linearLightingSettings.glowmapMult;

#		if defined(TRUE_PBR)
		float3 emitVertexColor = GetPBRVertexColor(input.Color.xyz);
		emitColor = emitColor * Color::LinearToPBRMaterial(glowColor) * Color::LinearToPBRMaterial(emitVertexColor);
#		else
		emitColor *= glowColor;
#		endif  // TRUE_PBR
	}
#	endif

#	if !defined(TRUE_PBR)
	diffuseColor += emitColor.xyz;
#	endif

	IndirectContext indirectContext = (IndirectContext)0;
	IndirectLobeWeights indirectLobeWeights;

#	if defined(MULTI_LAYER_PARALLAX) && !defined(PROJECTED_MLP)
	material.BaseColor = BlendMultilayerParallax(float4(material.BaseColor, baseColor.w), uv, normalColor.xyz, viewDirection, tbn, viewNormalAngle);
#	endif

	float3 ambientNormal = worldNormal.xyz;
#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		if (SharedData::hairSpecularSettings.HairMode == 1)
			ambientNormal = Hair::GetHairFacingNormal(hairT, viewDirection);
		else
			ambientNormal = vertexNormal.xyz;
		screenSpaceNormal = normalize(FrameBuffer::WorldToView(ambientNormal, false));
	}
#	endif

	float3 directionalAmbientColor = 0;
#	if defined(PBR_MATO)
	[branch] if (projection.weight < 1)
#	endif
		directionalAmbientColor = GetAmbientLighting(ambientNormal, input.WorldPosition.xyz, inWorld, inReflection);

#	if defined(LANDSCAPE)
	if (SharedData::lodBlendingSettings.DisableTerrainVertexColors)
		input.Color.xyz = 1;
	else
		input.Color.xyz /= max(max(max(input.Color.x, input.Color.y), input.Color.z), EPSILON_DIVISION);
#	endif

#	if defined(HAIR)
#		if defined(CS_HAIR_SHADING)
	float3 vertexColor = SharedData::hairSpecularSettings.Enabled ? 1 : hairTint * hairVertexColor;
#		else
	float3 vertexColor = ColorManagement::SRGBToWorking(lerp(1, TintColor.xyz, input.Color.y));
#		endif
	float vertexAO = 1;
#		if defined(SKYLIGHTING)
	float skylightingDiffuse = Skylighting::GetSkylightingDiffuse(skylightingSH, input.WorldPosition.xyz, ambientNormal);
#		endif
#	else
	float encodedVertexAO = max(max(input.Color.r, input.Color.g), input.Color.b);
#		if defined(TRUE_PBR)
	float3 vertexColor = 1;
#		else
	float3 vertexColor = ColorManagement::SRGBToWorking(input.Color.xyz);
#		endif
#		if defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)
	float vertexAO = 1;
#		else
	float vertexAO = ColorManagement::SRGBToWorking(encodedVertexAO);
#		endif
#		if defined(SKYLIGHTING)
#			if defined(TRUE_PBR)
	vertexAO = lerp(1, vertexAO, SharedData::truePBRSettings.VertexAOStrength);
#			endif
	float skylightingDiffuse = Skylighting::GetSkylightingDiffuse(skylightingSH, input.WorldPosition.xyz, ambientNormal, vertexAO);
#			if defined(TRUE_PBR)
	[branch] if (isFoliage && (PBRFlags & PBR::Flags::Subsurface) != 0)
		skylightingDiffuse = PBR::GetFoliageSkyVisibility(skylightingDiffuse, material.Thickness);
#			endif
#		endif
#	endif  // defined (HAIR)

#	if defined(SNOW_COVER) && !defined(MODELSPACENORMALS)
	vertexColor.rgb = snowFactor + (1 - snowFactor) * vertexColor.rgb;
#	endif

#	if defined(IBL)
	// Outside the world eyes keep the game's ambient: IBL there makes them glow or go dark against the skin.
	if (SharedData::iblSettings.EnableIBL && IsEyeball() && !inWorld)
		directionalAmbientColor = Color::Ambient(max(0, mul(DirectionalAmbient, float4(ambientNormal, 1.0))));
#	endif

	float ambientKept = 1.0;
#	if !defined(DEFERRED)
	// Eyes are alpha blended, so they draw after the composite that gives way to Radiance Cascades' traced light.
	// Outdoors they keep it whole: skin gets the cut back as traced light, which eyes never receive.
	if (IsEyeMaterial() && SharedData::InInterior && inWorld && !inReflection && SharedData::radianceCascadesSettings.ReplaceAmbient)
		ambientKept = SharedData::GetAmbientKept(input.WorldPosition.xyz);
#	endif

	directionalAmbientColor *= ambientKept;

	directionalAmbientColor += ShadowSampling::GetCloudScatterLighting(cloudScatterColor, cloudScatter, ambientNormal);

	float3 reflectionDiffuseColor = diffuseColor + directionalAmbientColor;

	float2 screenMotionVector = MotionBlur::GetSSMotionVector(float4(input.WorldPosition.xyz, 1.0), input.PreviousWorldPosition);

#	if defined(WETNESS_EFFECTS)
#		if !(defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)) || defined(TREE_ANIM)
#			if defined(TRUE_PBR)
#				if !defined(LANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::TwoLayer) != 0)
	{
		porosity = 0;
	}
	else
#				endif
	{
		porosity = lerp(porosity, 0.0, saturate(sqrt(material.Metallic)));
	}
#			elif defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX)
	porosity = lerp(porosity, 0.0, saturate(sqrt(envMask)));
#			endif
	WetnessEffects::ApplySurfaceWetnessAlbedo(material.BaseColor, wetnessState, porosity, wetnessDarkeningMix);
	material.BaseColor = ColorManagement::SceneColor::ScaleByLinear(material.BaseColor, rippleShade);
#		endif
#	endif

	float4 color = 0;

	indirectContext = CreateIndirectLightingContext(ambientNormal, vertexNormal.xyz, viewDirection);

#	if defined(TRUE_PBR)
	float indirectFuzzNdotV = clamp(abs(dot(indirectContext.worldNormal, indirectContext.viewDir)), isThinSurface ? 0.0f : EPSILON_DOT_CLAMP, 1.0f);
	// Ambient uses its own normal and the unrefracted view, so rebuild the layer only if that changes NdotV.
	[branch] if (indirectFuzzNdotV != directFuzzNdotV)
		material.Fuzz = PBR::CreateFuzzLayer(material, indirectFuzzNdotV);
#	endif

#	if defined(PBR_MATO)
	indirectLobeWeights = (IndirectLobeWeights)0;
	[branch] if (projection.weight < 1)
#	endif
		GetIndirectLobeWeights(indirectLobeWeights, indirectContext, material,
			uvOriginal);

#	if defined(EM_LOD_TERRAIN) && !defined(TRUE_PBR)
	// Ambient occlusion as PBR::GetIndirectLobeWeights applies it; a legacy page's AO is 1, which changes nothing.
	indirectLobeWeights.diffuse *= MultiBounceAO(material.BaseColor, material.AO);
	indirectLobeWeights.specular *= SpecularOcclusion(saturate(dot(indirectContext.worldNormal, indirectContext.viewDir)), material.Roughness * material.Roughness, material.AO);
#	endif

#	if defined(CS_SKIN_SHADING) && defined(SSS) && defined(SKIN) && defined(DEFERRED)
	const float skinDiffuseAO = skinEnabled ? saturate(Skin::DiffuseAO(material).y) : 1.0;
#	endif

#	if defined(WETNESS_EFFECTS)
#		if defined(DYNAMIC_CUBEMAPS)
	float3 wetnessReflectance = 0.0;
	[branch] if (waterRoughnessSpecular < 1)
	{
		wetnessReflectance = GetWetnessIndirectLobeWeights(indirectLobeWeights, wetnessNormal, wetnessFilmRoughness, indirectContext);
#			if defined(TRUE_PBR)
		wetnessReflectance *= SpecularOcclusion(saturate(dot(wetnessNormal, viewDirection)), waterRoughnessSpecular * waterRoughnessSpecular, material.AO);
#			endif
	}
#		else
	float3 wetnessReflectance = 0.0;
#		endif
#	endif
#	if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
#		if defined(VANILLA_FRESNEL)
	if (!enableVanillaFresnel)
#		endif
		indirectLobeWeights.specular *= envMask;
#	endif

#	if !defined(TRUE_PBR) && !defined(EM_LOD_TERRAIN)  // LOD land leaves MaterialData at the previous draw's
	if (HasSpecular()) {
		indirectLobeWeights.specular *= MaterialData.yyy;
		specularColor *= MaterialData.yyy;
	}
#	endif

#	if defined(TRUE_PBR)
	{
		float3 directLightsDiffuseInput = diffuseColor * material.BaseColor;
		[branch] if ((PBRFlags & PBR::Flags::ColoredCoat) != 0)
		{
			directLightsDiffuseInput = lerp(directLightsDiffuseInput, material.CoatColor * coatLightsDiffuseColor, material.CoatStrength);
		}

		color.xyz += directLightsDiffuseInput;
	}

	[branch] if ((PBRFlags & PBR::Flags::HasEmissive) != 0)
	{
		color.xyz += emitColor.xyz;
	}
#	else
	color.xyz += diffuseColor * material.BaseColor;
#		if defined(EFFECTS11)
	color.xyz += emitColor * (Color::UndoEnbColorPow(material.BaseColor) - material.BaseColor);
#		endif
#	endif

	color.xyz += indirectLobeWeights.diffuse * directionalAmbientColor;
	color.xyz += transmissionColor;

#	if defined(TRUE_PBR)
	float3 transmittedAmbientColor = 0.0f;
	float3 backAmbientColor = 0.0f;
	[unroll] for (uint side = 0; side < 2; ++side)
	{
		float3 transmissionWeight = side == 0 ? indirectLobeWeights.frontTransmission : indirectLobeWeights.backTransmission;
		[branch] if (any(transmissionWeight > 0.0f))
		{
			float3 transmissionNormal = side == 0 ? ambientNormal : -ambientNormal;
			float3 ambientColor = GetAmbientLighting(transmissionNormal, input.WorldPosition.xyz, inWorld, inReflection);
			float3 transmittedAmbient = GetThinSurfaceTransmissionLighting(ambientColor, transmissionWeight, transmissionNormal,
				input.WorldPosition.xyz, vertexAO, isFoliage ? material.Thickness : 1.0f
#		if defined(SKYLIGHTING)
				,
				skylightingSH
#		endif
			);
			if (side == 0) {
				color.xyz += transmittedAmbient;
				transmittedAmbientColor = transmittedAmbient;
			} else {
				backAmbientColor = transmittedAmbient;
			}
		}
	}
#	endif

	color.xyz *= vertexColor;

	diffuseColor = reflectionDiffuseColor;

#	if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE))
#		if defined(DYNAMIC_CUBEMAPS)
	if (!dynamicCubemap)
#		endif
#		if defined(VANILLA_FRESNEL)
		if (!(enableVanillaFresnel && SharedData::vanillaFresnelSettings.EnableDynamicCubemapsConversion))
#		endif
			specularColor += envColor * ColorManagement::SceneToLinear(diffuseColor);
	indirectLobeWeights.diffuse += envColor;
#	endif

#	if defined(EMAT_ENVMAP)
#		if defined(VANILLA_FRESNEL)
	if (!(enableVanillaFresnel && SharedData::vanillaFresnelSettings.EnableGGX))
#		endif
		specularColor *= complexSpecular;
#	endif  // defined (EMAT) && defined(ENVMAP)

#	if defined(TRUE_PBR)
	{
		color.xyz *= Color::PBRLightingScale;
		specularColor *= Color::PBRLightingScale;
		indirectLobeWeights.diffuse *= Color::PBRLightingScale;
	}
#	elif defined(EM_LOD_TERRAIN)
	// The PBR sun specular above already carries the scale.
	const float lodPbrScale = lerp(1.0, Color::PBRLightingScale, lodPbrWeight);
	color.xyz *= lodPbrScale;
	indirectLobeWeights.diffuse *= lodPbrScale;
#	endif

#	if defined(FUR_SHELLS)
	// Strands shade each other's sheen as well as their color: occlude specular toward the roots too.
	specularColor *= furOcclusion;
	indirectLobeWeights.specular *= furOcclusion;
#	endif

#	if defined(EYE_SHADING)
	const float eyeOcclusion = EyeShading::GetLidOcclusion(uvOriginal);
	color.xyz = ColorManagement::SceneColor::ScaleByLinear(color.xyz, eyeOcclusion);
	specularColor *= eyeOcclusion;
	indirectLobeWeights.diffuse *= eyeOcclusion;
#	elif defined(EYE)
	specularColor *= eyeOcclusion;
#	endif
#	if defined(EYE_SHADING) || defined(EYE)
	indirectLobeWeights.specular *= eyeOcclusion;
#	endif

#	if defined(NIGHT_EYE) && !defined(LANDSCAPE)  // land uses the eyeshine mask's slot for Landscape Seams
#		include "NightEye/LightingPS.hlsli"
#	endif

	float3 outputAlbedo = indirectLobeWeights.diffuse * vertexColor.xyz;

	const float3 ambientIrradiance = directionalAmbientColor;
	directionalAmbientColor *= outputAlbedo;

#	if defined(SKYLIGHTING)
	float3 skylightingAlbedo = outputAlbedo;
#		if defined(TRUE_PBR)
	skylightingAlbedo /= Color::PBRLightingScale;
#		elif defined(EM_LOD_TERRAIN)
	skylightingAlbedo /= lodPbrScale;
#		endif
	Skylighting::ApplySkylighting(color.xyz, directionalAmbientColor, skylightingAlbedo, skylightingDiffuse);
#	endif

#	if defined(TRUE_PBR)
	// Add back-face transmission after Skylighting has occluded the reflected ambient.
	transmittedAmbientColor *= Color::PBRLightingScale * vertexColor;
	[branch] if (any(backAmbientColor > 0.0f))
	{
		backAmbientColor = PBR::GetThinSurfaceBackAmbient(directionalAmbientColor + transmittedAmbientColor, backAmbientColor * Color::PBRLightingScale * vertexColor);
		color.xyz += backAmbientColor;
		transmittedAmbientColor += backAmbientColor;
	}
#	endif

#	if !defined(DEFERRED)
	color.xyz = ColorManagement::SceneToLinear(color.xyz);
	color.xyz += specularColor;
	float3 specularNormal = worldNormal;
#		if defined(TRUE_PBR)
	if (thinSurfaceNormals)
		specularNormal = PBR::GetThinSurfaceNormal(specularNormal, viewDirection);
#		endif

	if (any(indirectLobeWeights.specular > 0)
#		if defined(WETNESS_EFFECTS) && !defined(PBR_MATO)
	    || any(wetnessReflectance > 0)
#		endif
	)
#		if defined(DYNAMIC_CUBEMAPS)
#			if defined(SKYLIGHTING)
		color.xyz += indirectLobeWeights.specular * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(specularNormal, viewDirection, material.Roughness, input.WorldPosition.xyz, skylightingSpecularSH, skylightingSpecularFadeOut, IsEyeMaterial());
#			else
		color.xyz += indirectLobeWeights.specular * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(specularNormal, viewDirection, material.Roughness, input.WorldPosition.xyz, IsEyeMaterial());
#			endif
#		else
		color.xyz += indirectLobeWeights.specular * ambientIrradiance;
#		endif
#	endif

#	if defined(PBR_MATO)
	worldNormal = coverageNormal;
	[branch] if (projection.weight > 0)
	{
		IndirectContext projectedContext = CreateIndirectLightingContext(projection.normal, vertexNormal.xyz, viewDirection);
		IndirectLobeWeights projectedLobes;
		PBR::GetIndirectLobeWeights(projectedLobes, projectedContext, projection.material);

#		if defined(WETNESS_EFFECTS) && defined(DYNAMIC_CUBEMAPS)
		// Both layers share one water film, including its reflection lobe.
		GetWetnessIndirectLobeWeights(projectedLobes, wetnessNormal, waterRoughnessSpecular, projectedContext);
#		endif

		float3 projectedAmbient = GetAmbientLighting(projection.normal, input.WorldPosition.xyz, inWorld, inReflection) * projectedLobes.diffuse;
		float3 projectedColor = (projection.diffuse * projection.material.BaseColor + projectedAmbient) * Color::PBRLightingScale;
		projectedAmbient *= Color::PBRLightingScale;

#		if defined(DEFERRED) || defined(SKYLIGHTING)
#			if defined(EM_TERRAIN_VT_OBJECTS)
		float projectedVertexAO = ColorManagement::SRGBToWorking(max3(projectedVertexColor));
#			else
		float projectedVertexAO = vertexAO;
#			endif
		// Deferred SSGI also compensates for the AO baked into the projected albedo via Masks2.x.
		projectedVertexAO = lerp(1, projectedVertexAO, SharedData::truePBRSettings.VertexAOStrength);

#			if defined(SKYLIGHTING)
		float projectedVisibility = Skylighting::GetSkylightingDiffuse(skylightingSH, input.WorldPosition.xyz, projection.normal, projectedVertexAO);
		Skylighting::ApplySkylighting(projectedColor, projectedAmbient, projectedLobes.diffuse, projectedVisibility);
#			endif
		vertexAO = lerp(vertexAO, projectedVertexAO, projection.weight);
#		endif

#		if defined(DEFERRED)
		// The G-buffer has one reflection lobe. Store its coverage-weighted parameters.
		specularColor = lerp(specularColor, projection.specular, projection.weight);
		directionalAmbientColor = lerp(directionalAmbientColor, projectedAmbient, projection.weight);
		outputAlbedo = lerp(outputAlbedo, projectedLobes.diffuse * Color::PBRLightingScale, projection.weight);
		indirectLobeWeights.specular = lerp(indirectLobeWeights.specular, projectedLobes.specular, projection.weight);
		material.Roughness = lerp(material.Roughness, projection.material.Roughness, projection.weight);
#		else
		// Forward can resolve each reflection with its own normal and roughness before mixing radiance.
		projectedColor = ColorManagement::SceneToLinear(projectedColor) + projection.specular;

#			if defined(DYNAMIC_CUBEMAPS)
#				if defined(SKYLIGHTING)
		projectedColor += projectedLobes.specular * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(projection.normal, viewDirection, projection.material.Roughness, input.WorldPosition.xyz, skylightingSpecularSH, skylightingSpecularFadeOut);
#				else
		projectedColor += projectedLobes.specular * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(projection.normal, viewDirection, projection.material.Roughness, input.WorldPosition.xyz);
#				endif
#			else
		projectedColor += projectedLobes.specular * projectedAmbient;
#			endif
#		endif

		color.xyz = lerp(color.xyz, projectedColor, projection.weight);
	}
#	endif

#	if !defined(DEFERRED)
#		if defined(DYNAMIC_CUBEMAPS) && defined(WETNESS_EFFECTS)
	if (waterRoughnessSpecular < 1)
#			if defined(SKYLIGHTING)
		color.xyz += wetnessReflectance * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(wetnessNormal, viewDirection, waterRoughnessSpecular, input.WorldPosition.xyz, skylightingSpecularSH, skylightingSpecularFadeOut, IsEyeMaterial());
#			else
		color.xyz += wetnessReflectance * DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(wetnessNormal, viewDirection, waterRoughnessSpecular, input.WorldPosition.xyz, IsEyeMaterial());
#			endif
#		endif

	color.xyz = ColorManagement::LinearToScene(color.xyz);
#		if defined(PHYSICAL_SKY)
	// CompositeAerialPerspective is a no-op in world while the view atmosphere composites; skip before paying for the shared sky coordinate.
	if (SharedData::physSkyData.enabled && (inReflection || (inWorld && !ViewAtmosphere::Enabled()))) {
		const float3 physSkyViewDir = normalize(input.WorldPosition.xyz);
		const float2 physSkyCoord = PhysSky::SkyViewCoord(physSkyViewDir);
		if (inReflection && ViewAtmosphere::ReflectionEnabled() && (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting)) {
			const ViewAtmosphere::Medium medium = PhysSky::SampleReflectionMedium(physSkyViewDir, physSkyCoord, length(input.WorldPosition.xyz), SampColorSampler, false);
			color.xyz = ColorManagement::SceneColor::ScaleByLinear(color.xyz, medium.transmittance);
		} else if (inReflection)
			color.xyz = PhysSky::CompositeAerialPerspectiveReflection(color.xyz, physSkyViewDir, physSkyCoord, length(input.WorldPosition.xyz), SampColorSampler);
		else
			color.xyz = PhysSky::CompositeAerialPerspective(color.xyz, physSkyCoord, input.Position.xy, screenUV, length(input.WorldPosition.xyz), SampColorSampler);
	}
#		endif

#		if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
	if (SharedData::PostWaterComposite && inWorld && !inReflection) {
		const ViewAtmosphere::Medium medium = ViewMedium::SampleViewMedium(input.WorldPosition.xyz, screenUV, SampColorSampler);
		const bool additive = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting) != 0;
		color.xyz = ColorManagement::SceneColor::ScaleAndAddLinear(color.xyz, medium.transmittance, additive ? 0.0.xxx : medium.luminance);
	} else
#		endif
	{
		float3 fogColor = input.FogParam.xyz;
		float fogFactor = input.FogParam.w;
#		if defined(IBL)
		if (SharedData::iblSettings.EnableIBL) {
			fogColor = ImageBasedLighting::GetFogIBLColor(fogColor, input.WorldPosition.xyz);
		}
#		endif
#		if defined(EXP_HEIGHT_FOG)
		float3 vanillaFogColor = fogColor;
		float vanillaFogFactor = fogFactor;
		if (SharedData::exponentialHeightFogSettings.enabled) {
			float4 exponentialHeightFog = ExponentialHeightFog::GetExponentialHeightFogInternal(input.WorldPosition.xyz, SharedData::GetWorldEyePosition(), fogColor, true, float4(input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy, input.Position.z, 1), !inReflection);
			fogColor = exponentialHeightFog.xyz;
			fogFactor = exponentialHeightFog.w;
		}
#		endif
		if ((Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting) != 0) {
#		if defined(EXP_HEIGHT_FOG)
			vanillaFogColor = 0.0;
#		endif
			fogColor = 0.0;
		}
		if ((FrameBuffer::FrameParams.y && FrameBuffer::FrameParams.z) || inReflection) {
			// ISSAOComposite's fade (FogColor.w = 1 / frame buffer range); reflections skip the composite.
			float fogFade = inReflection ? 1.0 : FogColor.w;
#		if defined(EXP_HEIGHT_FOG)
			if (SharedData::exponentialHeightFogSettings.enabled) {
				fogFade = ExponentialHeightFog::GetVanillaFogFade(fogFade);
				if (!ExponentialHeightFog::ShouldDisableVanillaFog()) {
					color.xyz = lerp(color.xyz, vanillaFogColor, vanillaFogFactor);
				}
				color.xyz = lerp(color.xyz, fogColor, fogFactor);
			} else {
				color.xyz = lerp(color.xyz, fogColor, fogFactor);
			}
#		else
			color.xyz = lerp(color.xyz, fogColor, fogFactor);
#		endif
			color.xyz *= fogFade;
		}
	}
#	endif

#	if defined(TESTCUBEMAP) && defined(ENVMAP) && defined(DYNAMIC_CUBEMAPS)
	baseColor.xyz = 0.0;
	specularColor = 0.0;
	diffuseColor = 0.0;
	dynamicCubemap = true;
	envColor = 1.0;
	material.Roughness = 0.0;
	color.xyz = 0;
#	endif

#	if defined(LANDSCAPE)
	psout.Diffuse.w = 0;
#	else
	{
#		if !defined(DO_ALPHA_TEST) || defined(SPARKLE)
		float alpha = baseColor.w;
#			if defined(EMAT) && !defined(LANDSCAPE)
#				if defined(PARALLAX)
		alpha = TexColorSampler.SampleBias(SampColorSampler, uvOriginal, SharedData::MipBias).w;
#				elif defined(TRUE_PBR)
		[branch] if (PBRParallax)
		{
			alpha = TexColorSampler.SampleBias(SampColorSampler, uvOriginal, SharedData::MipBias).w;
		}
#				endif
#			endif
#			if defined(DO_ALPHA_TEST)
		[branch] if ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::AdditionalAlphaMask) != 0)
		{
			uint2 alphaMask = input.Position.xy;
			alphaMask.x = ((alphaMask.x << 2) & 12);
			alphaMask.x = (alphaMask.y & 3) | (alphaMask.x & ~3);
			const float maskValues[16] = {
				0.003922,
				0.533333,
				0.133333,
				0.666667,
				0.800000,
				0.266667,
				0.933333,
				0.400000,
				0.200000,
				0.733333,
				0.066667,
				0.600000,
				0.996078,
				0.466667,
				0.866667,
				0.333333,
			};

			float testTmp = 0;
			if (MaterialData.z - maskValues[alphaMask.x] < 0) {
				discard;
			}
		}
		else
#			endif  // defined(DO_ALPHA_TEST)
		{
			alpha *= MaterialData.z;
		}
#			if !(defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS))
		alpha *= input.Color.w;
#			endif  // !(defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS))
#			if defined(PHYSICAL_WATER)
	// Rapids foam and water the flow simulation draws instead
	[branch] if (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::ShallowWaterMesh)
	{
		const float meshCover = PhysicalWater::GetMeshCover(input.WorldPosition.xyz);
		alpha *= 1.0 - meshCover;
#				if !defined(DO_ALPHA_TEST)
		// A water sheet drawn opaque ignores its alpha, so it gives way pixel by pixel
		if (meshCover > screenNoise)
			discard;
#				endif
	}
#			endif
#			if defined(DO_ALPHA_TEST)
#				if defined(DEPTH_WRITE_DECALS)
		if (alpha - 0.0156862754 < 0) {
			discard;
		}
		alpha = saturate(1.05 * alpha);
#				endif  // DEPTH_WRITE_DECALS
		if (alpha - AlphaTestRefRS < 0) {
			discard;
		}
#			endif      // DO_ALPHA_TEST
#		endif

#		if defined(ANISOTROPIC_ALPHA)
		// Uniform alpha material settings
		uint AlphaMaterialModel = ExtendedTranslucency::GetMaterialModelFromDescriptor(Permutation::ExtraFeatureDescriptor);
		float AlphaMaterialReduction = 0.f;
		float AlphaMaterialSoftness = 0.f;
		float AlphaMaterialStrength = 0.f;
		[branch] if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::Default)
		{
			AlphaMaterialModel = SharedData::extendedTranslucencySettings.MaterialModel;
			AlphaMaterialReduction = SharedData::extendedTranslucencySettings.Reduction;
			AlphaMaterialSoftness = SharedData::extendedTranslucencySettings.Softness;
			AlphaMaterialStrength = SharedData::extendedTranslucencySettings.Strength;
		}

		[branch] if (ExtendedTranslucency::IsValidMaterial(AlphaMaterialModel))
		{
			if (alpha >= 0.0156862754 && alpha < 1.0) {
				float originalAlpha = alpha;
				alpha = alpha * (1.0 - AlphaMaterialReduction);
				[branch] if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::AnisotropicFabric)
				{
#			if defined(SKINNED) || !defined(MODELSPACENORMALS)
					alpha = ExtendedTranslucency::GetViewDependentAlphaFabric2D(alpha, viewDirection, tbnTr);
#			else
					alpha = ExtendedTranslucency::GetViewDependentAlphaFabric1D(alpha, viewDirection, worldNormal.xyz);
#			endif
				}
				else if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::IsotropicFabric)
				{
					alpha = ExtendedTranslucency::GetViewDependentAlphaFabric1D(alpha, viewDirection, worldNormal.xyz);
				}
				else
				{
					alpha = ExtendedTranslucency::GetViewDependentAlphaNaive(alpha, viewDirection, worldNormal.xyz);
				}
				alpha = saturate(ExtendedTranslucency::SoftClamp(alpha, 2.0f - AlphaMaterialSoftness));
				alpha = lerp(alpha, originalAlpha, AlphaMaterialStrength);
			}
		}
#		endif  // ANISOTROPIC_ALPHA

		psout.Diffuse.w = alpha;
	}
#	endif

#	if defined(LIGHT_LIMIT_FIX) && defined(LLFDEBUG)
	if (SharedData::lightLimitFixSettings.EnableLightsVisualisation) {
		if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 0) {
			psout.Diffuse.xyz = Color::TurboColormap(LightLimitFix::NumStrictLights >= 7.0);
		} else if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 1) {
			psout.Diffuse.xyz = Color::TurboColormap((float)LightLimitFix::NumStrictLights / 15.0);
		} else if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 2) {
			psout.Diffuse.xyz = Color::TurboColormap((float)numClusteredLights / MAX_CLUSTER_LIGHTS);
		} else {
			psout.Diffuse.xyz = shadowColor.xyz;
		}
		baseColor.xyz = 0.0;
	} else {
		psout.Diffuse.xyz = color.xyz;
	}
#	else
	psout.Diffuse.xyz = color.xyz;
#	endif  // defined(LIGHT_LIMIT_FIX)

#	if defined(DEFERRED)
	psout.MotionVectors.xy = screenMotionVector.xy;
	psout.MotionVectors.zw = float2(0, psout.Diffuse.w);

#		if defined(TERRAIN_BLENDING)
	[flatten] if (SharedData::terrainBlendingSettings.Enabled)
	{
		psout.Diffuse.w = blendFactorTerrain;
	}
#		endif

	psout.MotionVectors.zw = float2(0.0, psout.Diffuse.w);
	psout.Specular = float4(specularColor, psout.Diffuse.w);
	psout.Albedo = float4(outputAlbedo, psout.Diffuse.w);

#		if defined(SKIN) && defined(CS_SKIN_SHADING)
	// Advanced Skin debug view: replace head shading with the actor's face weights
	if (skinEnabled && Skin::skinDebugParams.x > 0.5f) {
		psout.Diffuse.xyz = Skin::FaceWeightsDebugColor();
#			if defined(MODELSPACENORMALS) && defined(SKINNED)
		if (Skin::skinDebugParams.x > 1.5f)
			psout.Diffuse.xyz = saturate(abs(skinWrinkleDelta) * 4.0f);
		if (Skin::skinDebugParams.x > 2.5f)
			psout.Diffuse.xyz = Skin::CreaseAmount(skinCompression);
		if (Skin::skinDebugParams.x > 3.5f)
			psout.Diffuse.xyz = frac(skinMeshPosition.xyz * 0.125f) * skinMeshPosition.w;
		if (Skin::skinDebugParams.x > 4.5f)
			psout.Diffuse.xyz = saturate(abs(skinShapeDelta) * 2.0f);
#			endif
		psout.Specular.xyz = 0;
	}
#		endif

#		if defined(WETNESS_EFFECTS)
	indirectLobeWeights.specular += wetnessReflectance;
	// The G-buffer holds one reflection lobe, so only let the water film take over when it is the smoother surface.
	if (waterRoughnessSpecular < material.Roughness) {
		screenSpaceNormal = normalize(FrameBuffer::WorldToView(wetnessNormal, false));
		material.Roughness = waterRoughnessSpecular;
	}
#		endif

	psout.Reflectance = float4(indirectLobeWeights.specular, psout.Diffuse.w);
	psout.NormalGlossiness = float4(GBuffer::EncodeNormal(screenSpaceNormal), saturate(1.0 - material.Roughness), psout.Diffuse.w);

#		if defined(TRUE_PBR)
	float masksZ = Color::RGBToYCoCg(directionalAmbientColor + transmittedAmbientColor).x;
#		else
	float masksZ = Color::RGBToYCoCg(directionalAmbientColor).x;
#		endif

#		if defined(SSS) && defined(SKIN)
	float skinSSSAmount = baseColor.a;
#			if defined(CS_SKIN_SHADING)
	if (skinEnabled)
		skinSSSAmount *= skinData.sssParams.z;
#			endif
	// Snapped below the smallest normal R11G11B10_FLOAT value, so the stored amount is nonzero exactly where the AO comes out of the albedo.
	skinSSSAmount = skinSSSAmount < 6.103515625e-5 ? 0.0 : saturate(skinSSSAmount);
	psout.Masks = float4(skinSSSAmount, !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsBeastRace), masksZ, psout.Diffuse.w);
#			if defined(FUR_SHELLS)
	if (input.FurShell > 0.0)
		psout.Masks.x = 0;
#			endif
#		elif defined(SSS) && defined(TRUE_PBR)
	psout.Masks = float4(0, 0, masksZ, psout.Diffuse.w);
	[branch] if ((PBRFlags & PBR::Flags::Subsurface) != 0 && (isFoliage || !isThinSurface))
	{
		float3 subsurfaceMask = saturate(material.SubsurfaceColor) * saturate(1.0 - material.Thickness);
		psout.Masks.xy = float2(max(subsurfaceMask.r, max(subsurfaceMask.g, subsurfaceMask.b)), isFoliage ? 2.0 : 3.0);
	}
#		else
	psout.Masks = float4(0, 0, masksZ, psout.Diffuse.w);
#		endif
	// Profile 4 marks eyes for the composite, which keeps its interior reflection floor off them; no SSS profile reads it.
	if (IsEyeMaterial())
		psout.Masks.xy = float2(0.0, 4.0);

	// Stored as 1 - vertexAO so the cleared default (0) means no occlusion
	// for pixels that do not write to this RT (sky, water, grass, effects).
	float masks2AO = vertexAO;
#		if defined(SSS) && defined(SKIN)
	[branch] if (psout.Masks.x > 0.0 && psout.Masks.y < 1.5)
	{
		// SSS divides the lit colour by this albedo and direct light never got the skin AO, so it comes out here; Masks2.x carries it back.
		masks2AO = 1.0;
#			if defined(CS_SKIN_SHADING)
		masks2AO = saturate(max(skinDiffuseAO, max(psout.Albedo.x, max(psout.Albedo.y, psout.Albedo.z))));
		psout.Albedo.xyz /= max(masks2AO, EPSILON_DIVISION);
#			endif
	}
#		endif


	// Additive layers (e.g. weapon blood sheen) only add light, so keep the normals and glossiness beneath them
	const bool additiveLighting = Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting;
	float stochasticBlend = !additiveLighting && (screenNoise * screenNoise) < psout.Diffuse.w ? 1.0 : 0.0;
	psout.NormalGlossiness.w = stochasticBlend;
#	endif  // defined(DEFERRED)

	// Material category and object group, packed into the low bits of Masks2 next to vertex AO (stored as 1 - vertexAO so
	// the cleared 0 means no occlusion). Runs for every lighting draw: forward-sorted geometry such as
	// hair writes it through the Masks2 binding set up by NeuralRendering.
	uint neuralRenderingCategory = NeuralRenderingCategories::EverythingElse;
#	if defined(FACEGEN) || defined(FACEGEN_RGB_TINT)
	neuralRenderingCategory = NeuralRenderingCategories::Skin;
#	elif defined(HAIR)
	neuralRenderingCategory = NeuralRenderingCategories::Hair;
#	elif defined(EYE)
	neuralRenderingCategory = NeuralRenderingCategories::Eyes;
#	elif defined(TREE_ANIM)
	neuralRenderingCategory = NeuralRenderingCategories::Foliage;
#	elif defined(LANDSCAPE) || defined(LODLANDSCAPE) || defined(LODLANDNOISE)
	neuralRenderingCategory = NeuralRenderingCategories::Landscape;
#	else
	// Most eyes render through ENVMAP rather than EYE and are only identifiable at runtime;
	// State::UpdateLightingShaderPermutation resolves them into ExtraFlags::IsEye.
	if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsEye) {
		neuralRenderingCategory = NeuralRenderingCategories::Eyes;
	} else if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsHumanoidActor) {
		// Whatever a humanoid actor's earlier branches did not claim is Equipment: armor, clothing and
		// weapons, including rigid (non-SKINNED) ones. IsHumanoidActor is set by
		// NeuralRendering::SetupGeometryCategory.
		neuralRenderingCategory = NeuralRenderingCategories::Equipment;
	}
#		if defined(SKINNED)
	else {
		neuralRenderingCategory = NeuralRenderingCategories::Skin;  // creature bodies
	}
#		endif
#	endif
#	if !defined(HAIR)
	// Hairlines, braids and strands are often not authored with the hair-tint shader type, and wigs carry
	// it without a head part. NeuralRendering resolves both at runtime (SetupGeometryCategory) and that
	// wins over the technique above.
	if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsHair)
		neuralRenderingCategory = NeuralRenderingCategories::Hair;
#	endif
	// Masks2 follows the draw's alpha blend, and lerping packed values scrambles the category bits. Write
	// a stochastic 0/1 coverage instead, so a pixel holds one surface's AO and category; DecodeColorCS's
	// tent filter recovers a coverage-weighted mix. Additive layers keep the surface beneath.
	// The noise is drawn per layer (seeded by depth), not the shared screenNoise: each translucent layer
	// must pass with its own alpha for stacked layers such as hair cards to own a pixel in proportion to
	// their composited opacity, 1 - prod(1 - alpha). A noise value shared by every layer would let them win
	// only as often as their single most opaque layer, leaving dense hair with the background's category
	// and group in a large share of its pixels.
	const bool masks2Additive = Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting;
	const float masks2Noise = (Random::pcg3d(uint3(uint2(input.Position.xy), asuint(input.Position.z) ^ SharedData::FrameCount)).x >> 8) * (1.0 / 16777216.0);
	float masks2Coverage = !masks2Additive && masks2Noise < psout.Diffuse.w ? 1.0 : 0.0;
	// Object group (everything else, player, NPC, creature) is independent of the material above.
	uint neuralRenderingGroup = ((Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NeuralObjectGroupLow) ? 1u : 0u) |
	                            ((Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NeuralObjectGroupHigh) ? 2u : 0u);
	float neuralRenderingAO = vertexAO;
#	if defined(DEFERRED)
	neuralRenderingAO = masks2AO;
#	endif
	psout.Masks2 = float4(NeuralRenderingCategories::Pack(1.0 - neuralRenderingAO, neuralRenderingCategory, neuralRenderingGroup), 0, 0, masks2Coverage);

#	if defined(ENABLE_LL)
	if (Permutation::RenderToUI && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection))
		psout.Diffuse.xyz = ColorManagement::WorkingToUI(psout.Diffuse.xyz);
#	endif

#	if !defined(DEFERRED)
	float3 ssrNormal = screenSpaceNormal;
	ssrNormal.z = max(0.001, sqrt(8.0 - 8.0 * ssrNormal.z));
	ssrNormal.xy /= ssrNormal.zz;

	float4 normalAndSSR;
	normalAndSSR.xy = ssrNormal.xy + 0.5.xx;
	normalAndSSR.z = 0.0;
	normalAndSSR.w = SSRParams.w * smoothstep(SSRParams.x - 1e-5, SSRParams.y, normal.w);

	const bool outputColorToAuxiliaryTarget = SSRParams.z > 1e-5;
	psout.NormalGlossiness = outputColorToAuxiliaryTarget ? psout.Diffuse : normalAndSSR;
	psout.MotionVectors = outputColorToAuxiliaryTarget ? float4(1, 0, 0, 1) : float4(screenMotionVector, 0, 1);
#	endif

#	if defined(EMAT)
#		undef COMPUTE_TERRAIN_SHADOW_BASE
#		undef EVAL_TERRAIN_DIR_SHADOW
#		undef LANDSCAPE_PARALLAX_ENABLED
#	endif

	psout.Diffuse.rgb = PreExposure::EncodeScene(psout.Diffuse.rgb);
#	if defined(DEFERRED)
	psout.Specular.rgb = PreExposure::EncodeScene(psout.Specular.rgb);
#	else
	if (outputColorToAuxiliaryTarget)
		psout.NormalGlossiness.rgb = PreExposure::EncodeScene(psout.NormalGlossiness.rgb);
#	endif
#	if defined(FUR_SHELLS_DEPTH)
	psout = (PS_OUTPUT)0;
#	endif

	return psout;
}
#endif  // PSHADER
