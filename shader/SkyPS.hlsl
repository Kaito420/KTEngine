//=====================================================================================
// SkyPS.hlsl
// Author: KTEngine
// Description: SkyDome Pixel Shader supporting both Texture SkyDome (SkyMode == 0)
//              and Procedural Sky with Rayleigh/Mie Atmosphere, Sun & Clouds (SkyMode == 1).
//=====================================================================================

#include "Common.hlsl"
#include "SkyCommon.hlsl"

PS_OUTPUT main(PS_IN input)
{
    PS_OUTPUT output;

    // Mode 0: Texture SkyDome (Traditional panoramic/equirectangular sky texture)
    if (Sky.SkyMode == 0)
    {
        float2 uv = input.TexCoord;
        if (Material.FlipU != 0) uv.x = 1.0f - uv.x;
        if (Material.FlipV != 0) uv.y = 1.0f - uv.y;

        float2 tiling = Material.Ambient.xy;
        if (abs(tiling.x) < 0.0001f && abs(tiling.y) < 0.0001f)
        {
            tiling = float2(1.0f, 1.0f);
        }
        uv = uv * tiling + Material.Ambient.zw;

        float4 col = Material.BaseColor;
        if (Material.TextureEnable)
        {
            col *= TextureBaseColor.Sample(Sampler, uv);
        }
        output.Color = float4(saturate(col.rgb * max(0.1f, Light.Exposure * max(0.05f, Sky.SunParams.w))), 1.0f);
        return output;
    }

    // Mode 1: Procedural Sky (Clouds + Horizon Fog; Phase 2 adds Rayleigh/Mie/Sun)
    float3 eyeDir = normalize(input.WorldPosition.xyz);
    // Light.Direction points from sun toward scene -> invert to get vector pointing toward the sun
    float3 sunDir = (dot(Light.Direction.xyz, Light.Direction.xyz) > 1e-6f)
        ? -normalize(Light.Direction.xyz)
        : normalize(float3(0.0f, 1.0f, 1.0f));

    float3 finalColor = EvaluateProceduralSky(eyeDir, sunDir);

    // Exposure & ACES Tone Mapping (consistent with DeferredPS.hlsl & WaterPS.hlsl)
    finalColor *= max(0.1f, Light.Exposure * max(0.05f, Sky.SunParams.w));
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    finalColor = saturate((finalColor * (a * finalColor + b)) / (finalColor * (c * finalColor + d) + e));

    output.Color = float4(finalColor, 1.0f);
    return output;
}
