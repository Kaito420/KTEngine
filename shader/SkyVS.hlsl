//=====================================================================================
// SkyVS.hlsl
// Author: KTEngine
// Description: Infinite-distance SkyDome Vertex Shader.
//              Centers the sky sphere on CameraPosition and locks clip depth to z = w (1.0)
//              so it renders strictly behind opaque geometry in both Game and Scene views.
//=====================================================================================

#include "Common.hlsl"

PS_IN main(VS_IN input)
{
    PS_IN output;

    // Apply SkyDome object rotation while ignoring translation/scale so dome stays centered on camera
    float3 localDir = normalize(input.Position);
    float3 worldDir = normalize(mul(float4(localDir, 0.0f), World).xyz);

    float4 worldPos = float4(CameraPosition.xyz + worldDir * 100.0f, 1.0f);
    float4 viewPos  = mul(worldPos, View);
    float4 clipPos  = mul(viewPos, Projection);

    // Lock NDC depth just inside 1.0 (far plane) -> avoids float rounding clipping > 1.0 while staying behind opaque geometry
    output.Position      = float4(clipPos.x, clipPos.y, clipPos.w * 0.999999f, clipPos.w);
    output.WorldPosition = float4(worldDir, 1.0f);
    output.Normal        = float4(-worldDir, 0.0f);
    output.Diffuse       = input.Diffuse;
    output.TexCoord      = input.TexCoord;

    return output;
}
