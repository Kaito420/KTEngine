//=====================================================================================
// Common.hlsl
// Author:Kaito Aoki
// Date:2025/07/15
//=====================================================================================

cbuffer WorldBuffer : register(b0){
    matrix World;
}

cbuffer ViewBuffer : register(b1){
    matrix View;
}

cbuffer ProjectionBuffer : register(b2){
    matrix Projection;
}

struct MATERIAL
{
    // [新しいマテリアルメンバ] (PBR / G-Buffer 用)
    float4 BaseColor;
    float4 EmissionColor;
    float Metallic;
    float Specular;
    float Roughness;
    float NormalWeight;
    int ShadingModelID;
    int FlipU;
    int FlipV;
    int HasNormalMap;
    
    // [古いマテリアルメンバ / 拡張UV・3Dプロシージャル制御パラメータ]
    // Ambient     : (TilingU, TilingV, OffsetU, OffsetV)
    // SpecularOld : (UVWrapMode, UVScaleMode, Scale3D, Seed3D)
    // HasRoughnessMap : MappingMode (0: 2D Standard, 1: 3D Solid PNG, 2: 3D World Triplanar PNG, 3: 3D Procedural HLSL)
    float4 Ambient;
    float4 Diffuse;
    float4 SpecularOld;
    float4 Emission;
    float Shininess;
    bool TextureEnable;
    int HasMetallicMap;
    int HasRoughnessMap;
};

cbuffer MaterialBuffer : register(b3)
{
    MATERIAL Material;
}

struct LIGHT
{
    bool Enable;
    int DiffuseModel;   // 0:Lambert, 1:half-Lambert, 2:normalized-Lambert
    int ShadingModel;   // 0:Smooth, 1:Toon
    int SpecularModel;  // 0:off, 1:Phong
    
    float4 Direction;
    float4 Diffuse;
    float4 Ambient;
    float4 Position;
    float4 Parameter;   // 予備パラメータ
    
    float4 RimColor;
    float RimPower;
    int RimLightModel;
    float Intensity;
    float AmbientIntensity;
    
    float Exposure;
    float3 DummyLight;
    matrix LightVP;
};

cbuffer LightBuffer : register(b4)
{
    LIGHT Light;
}

cbuffer CameraBuffer : register(b5)
{
    float4 CameraPosition;
}

#define MAX_BONES 128
cbuffer BoneBuffer : register(b6)
{
    matrix BoneMatrices[MAX_BONES];
    int    HasSkinning;
    float3 PaddingBone;
}

struct SKY_PARAMS
{
    int    SkyMode;           // 0: Texture SkyDome / Inactive, 1: Procedural Sky
    int    EnableClouds;      // 0: Off, 1: On
    int    EnableAtmosphere;  // 0: Gradient Sky (Phase 1), 1: Rayleigh + Mie + Sun (Phase 2)
    float  Time;

    float4 SkyBaseColor;      // rgb: Zenith Sky Color, a: Horizon Fog Density
    float4 HorizonColor;      // rgb: Horizon / Fog Color, a: Horizon Fog Strength
    float4 CloudColor;        // rgb: Cloud Lit Color, a: Cloud Opacity Multiplier
    float4 CloudShadowColor;  // rgb: Cloud Shadow / Underside Tint, a: Shadow Contrast

    float4 CloudParams;       // x: Altitude, y: Noise Scale, z: Domain Warp Strength, w: Time Speed
    float4 CloudWindDir;      // x: WindDirX, y: WindDirZ, z: Cloud Gain/Contrast, w: Cloud Coverage Bias

    float4 AtmosphereParams;  // x: ThicknessRatio, y: RayleighScale, z: MieG, w: MieStrength
    float4 SunParams;         // x: SunDiskCosThreshold, y: SunDiskIntensity, z: IBLStrength, w: ExposureScale
    float4 IblAndFogParams;   // x: SkyAmbientStrength, y: AerialFogDensity (0=Off), z: AerialFogMaxOpacity, w: HasSkyTexture (t4)
};

cbuffer SkyBuffer : register(b7)
{
    SKY_PARAMS Sky;
}

struct VS_IN{
    float3 Position    : POSITION0;
    float3 Normal      : NORMAL0;
    float4 Diffuse     : COLOR0;
    float2 TexCoord    : TEXCOORD0;
    uint4  BoneIndices : BLENDINDICES0;
    float4 BoneWeights : BLENDWEIGHT0;
};

void ApplySkinning(inout float4 pos, inout float4 norm, uint4 indices, float4 weights)
{
    float weightSum = weights.x + weights.y + weights.z + weights.w;
    if (HasSkinning != 0 && weightSum > 0.0001f)
    {
        matrix skinMat =
            BoneMatrices[indices.x] * weights.x +
            BoneMatrices[indices.y] * weights.y +
            BoneMatrices[indices.z] * weights.z +
            BoneMatrices[indices.w] * weights.w;
        pos = mul(pos, skinMat);
        norm = float4(mul(norm.xyz, (float3x3)skinMat), 0.0f);
    }
}

struct PS_IN{
    float4 Position : SV_POSITION;
    float4 WorldPosition : POSITION0;
    float4 Normal : NORMAL0;
    float4 Diffuse : COLOR0;
    float2 TexCoord : TEXCOORD0;
};

struct PS_OUTPUT
{
    float4 Color : SV_TARGET0;
};

struct PS_OUTPUT_GEOMETRY
{
    float4 Color : SV_TARGET0;
    float4 Normal : SV_TARGET1;
    float4 Position : SV_TARGET2;
    float4 MaterialARM : SV_TARGET3;
};

Texture2D<float4> TextureBaseColor : register(t0);
Texture2D<float4> TextureNormal : register(t1);
Texture2D<float4> TexturePosition : register(t2);
Texture2D<float4> TextureMaterialARM : register(t3);
Texture2D<float4> TextureSkyEnv : register(t4);

Texture2DArray<float> TextureShadowMap : register(t7);

SamplerState Sampler : register(s0);
SamplerState SamplerClamp : register(s1);
SamplerComparisonState ShadowSampler : register(s2);
