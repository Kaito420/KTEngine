//=====================================================================================
// WaterPS.hlsl
// Author: Kaito Aoki
// Description: Plan A + Plan B Universal Water Surface Pixel Shader.
//              Features:
//              - Dual-scroll 3D/2D procedural micro-ripple normals + optional Normal Map
//              - Fresnel Schlick sky/horizon reflection & GGX sun glitter specular
//              - Shallow-to-Deep water depth color absorption & wave crest Subsurface Scattering (SSS)
//              - Procedural cellular/FBM wave crest whitecaps (Foam)
//              - Plan B Hybrid Shoreline Depth Fade & Intersection Foam (Screen-Space G-Buffer
//                WorldPosition at t2 + Mesh-Space ProceduralMesh terrain depth fallback)
//=====================================================================================

#include "Common.hlsl"
#include "ProceduralCommon.hlsl"
#include "SkyCommon.hlsl"

#define WATER_PI 3.14159265359f

// Evaluates dual-scrolling procedural water ripples and returns a world-space perturbed normal and ripple height
float3 EvaluateWaterRipples(
    float2 worldXZ,
    float2 uv,
    float3 macroNormal,
    float  time,
    float  windAngleRad,
    float  rippleDensity,
    float  rippleStrength,
    float  flowSpeed,
    out float outRippleFoamMask)
{
    outRippleFoamMask = 0.0f;
    if (rippleStrength <= 0.001f)
    {
        return macroNormal;
    }

    float2 flowDir1 = float2(cos(windAngleRad), sin(windAngleRad));
    float2 flowDir2 = float2(cos(windAngleRad * 0.85f + 1.15f), sin(windAngleRad * 0.85f + 1.15f));

    float2 p = worldXZ * max(0.05f, rippleDensity * 0.25f);
    float2 scroll1 = flowDir1 * (time * flowSpeed * 0.65f);
    float2 scroll2 = flowDir2 * (time * flowSpeed * 0.48f);

    float3 posA = float3(p - scroll1, time * 0.25f);
    float3 posB = float3(p * 1.85f - scroll2 + float2(17.3f, 29.1f), time * 0.35f + 7.7f);

    float eps = 0.06f;
    float2 dummyUV = float2(0.0f, 0.0f);
    float hA_C = Node_PerlinFBM(dummyUV, posA, 2.0f, 2.0f, 3, 0.5f, 2.05f, 101, false);
    float hA_X = Node_PerlinFBM(dummyUV, posA + float3(eps, 0.0f, 0.0f), 2.0f, 2.0f, 3, 0.5f, 2.05f, 101, false);
    float hA_Z = Node_PerlinFBM(dummyUV, posA + float3(0.0f, eps, 0.0f), 2.0f, 2.0f, 3, 0.5f, 2.05f, 101, false);

    float hB_C = Node_PerlinFBM(dummyUV, posB, 2.0f, 2.0f, 2, 0.5f, 2.15f, 307, false);
    float hB_X = Node_PerlinFBM(dummyUV, posB + float3(eps, 0.0f, 0.0f), 2.0f, 2.0f, 2, 0.5f, 2.15f, 307, false);
    float hB_Z = Node_PerlinFBM(dummyUV, posB + float3(0.0f, eps, 0.0f), 2.0f, 2.0f, 2, 0.5f, 2.15f, 307, false);

    float dHdx = ((hA_X - hA_C) * 0.65f + (hB_X - hB_C) * 0.35f) / eps;
    float dHdz = ((hA_Z - hA_C) * 0.65f + (hB_Z - hB_C) * 0.35f) / eps;

    float foamVal = saturate((hA_C * 0.6f + hB_C * 0.4f));
    outRippleFoamMask = foamVal;

    float3 rippleN = normalize(float3(
        macroNormal.x - dHdx * rippleStrength * 0.42f,
        macroNormal.y,
        macroNormal.z - dHdz * rippleStrength * 0.42f
    ));
    return rippleN;
}

// Evaluates organic cellular/FBM water foam pattern in [0..1]
float EvaluateFoamPattern(float2 worldXZ, float time, float windAngleRad, float foamScale, float flowSpeed)
{
    float2 flowDir = float2(cos(windAngleRad), sin(windAngleRad));
    float2 p = worldXZ * max(0.1f, foamScale) - flowDir * (time * flowSpeed * 0.35f);
    float2 dummyUV = float2(0.0f, 0.0f);

    float f1 = Node_PerlinFBM(dummyUV, float3(p, time * 0.2f), 2.0f, 2.0f, 3, 0.52f, 2.1f, 911, false);
    float f2 = Node_PerlinFBM(dummyUV, float3(p * 1.6f + float2(11.4f, 5.7f), time * 0.25f), 2.0f, 2.0f, 2, 0.5f, 2.0f, 1423, true);
    // Combine FBM bubbles and ridged foam lace
    return saturate(f1 * 0.55f + f2 * 0.45f);
}

PS_OUTPUT main(PS_IN input)
{
    PS_OUTPUT output;

    // Unpack WaterField parameters from Material constant buffer
    // BaseColor     : (DeepColor.rgb, BaseOpacity)
    // EmissionColor : (ShallowColor.rgb, FresnelPower)
    // Ambient       : (Time, WaveAmplitude, WaveFrequency, WaveSpeed)
    // Diffuse       : (WaveSteepness, WindDirectionRad, RippleDensity, RippleStrength)
    // SpecularOld   : (FoamThreshold, FoamStrength, ShoreFadeDistance, ShoreFoamWidth)
    // Emission      : (SkyHorizonColor.rgb, SubsurfaceStrength)
    float3 deepColor          = Material.BaseColor.rgb;
    float  baseOpacity        = saturate(Material.BaseColor.a);
    float3 shallowColor       = Material.EmissionColor.rgb;
    float  fresnelPower       = max(0.5f, Material.EmissionColor.a);

    float  time               = Material.Ambient.x;
    float  waveAmp            = Material.Ambient.y;
    float  waveSpeed          = Material.Ambient.w;

    float  windAngleRad       = Material.Diffuse.y;
    float  rippleDensity      = Material.Diffuse.z;
    float  rippleStrength     = Material.Diffuse.w;

    float  foamThreshold      = saturate(Material.SpecularOld.x);
    float  foamStrength       = saturate(Material.SpecularOld.y);
    float  shoreFadeDist      = max(0.001f, Material.SpecularOld.z);
    float  shoreFoamWidth     = max(0.0f, Material.SpecularOld.w);

    float3 skyHorizonColor    = Material.Emission.rgb;
    float  sssStrength        = saturate(Material.Emission.a);

    float  sunSpecIntensity   = max(0.0f, Material.Metallic);
    float  skyReflectStrength = saturate(Material.Specular);
    float  waterRoughness     = clamp(Material.Roughness, 0.03f, 0.85f);
    float  flowSpeed          = max(0.0f, Material.Shininess);
    bool   useScreenDepth     = (Material.HasMetallicMap != 0);
    float  foamScale          = max(0.2f, (float)Material.HasRoughnessMap * 0.1f);

    float3 worldPos           = input.WorldPosition.xyz;
    float  baselineWaterY     = input.WorldPosition.w;
    float3 macroNormal        = normalize(input.Normal.xyz);
    float  crestFactor        = saturate(input.Normal.w);
    float  bakedTerrainDepth  = input.Diffuse.r;
    float  normWaveHeight     = input.Diffuse.g;
    float  simSplashFoam      = saturate(input.Diffuse.b);

    // 1. Evaluate Fine Dual-Scroll Ripple Normals (+ Optional Attached Normal Map / Albedo Texture)
    float rippleFoamMask = 0.0f;
    float3 N = EvaluateWaterRipples(
        worldPos.xz,
        input.TexCoord,
        macroNormal,
        time,
        windAngleRad,
        rippleDensity,
        rippleStrength,
        flowSpeed,
        rippleFoamMask
    );

    if (Material.HasNormalMap)
    {
        float2 flowDir = float2(cos(windAngleRad), sin(windAngleRad));
        float2 uv1 = input.TexCoord - flowDir * (time * flowSpeed * 0.08f);
        float2 uv2 = input.TexCoord * 1.73f + float2(-flowDir.y, flowDir.x) * (time * flowSpeed * 0.06f);
        float3 nm1 = TextureNormal.Sample(Sampler, uv1).rgb * 2.0f - 1.0f;
        float3 nm2 = TextureNormal.Sample(Sampler, uv2).rgb * 2.0f - 1.0f;
        float3 nm = normalize(nm1 + nm2);

        float3 T = normalize(cross(float3(0.0f, 0.0f, 1.0f), N));
        float3 B = cross(N, T);
        float3 mappedN = normalize(T * nm.x + B * nm.y + N * nm.z);
        N = normalize(lerp(N, mappedN, saturate(Material.NormalWeight)));
    }

    // 2. Plan B: Hybrid Shoreline & Water Depth Calculation (Screen-Space G-Buffer + Mesh-Space Terrain Depth)
    float waterColumnDepth = 100.0f;
    if (bakedTerrainDepth < 500.0f)
    {
        // Account for live wave height above baked baseline terrain depth
        waterColumnDepth = max(0.0f, bakedTerrainDepth + (worldPos.y - baselineWaterY));
    }

    if (useScreenDepth)
    {
        int2 pixelCoord = (int2)input.Position.xy;
        float4 gbufPos = TexturePosition.Load(int3(pixelCoord, 0));
        if (gbufPos.w > 0.5f)
        {
            // Valid opaque geometry pixel behind/under the water surface
            float verticalDepth = worldPos.y - gbufPos.y;
            float viewRayDist   = distance(worldPos.xyz, gbufPos.xyz);
            if (verticalDepth >= -0.05f)
            {
                float screenDepth = max(0.0f, min(verticalDepth, viewRayDist * 0.65f));
                waterColumnDepth = min(waterColumnDepth, screenDepth);
            }
        }
    }

    // 3. View & Light Vectors + Fresnel Schlick
    float3 V = normalize(CameraPosition.xyz - worldPos);
    float3 L = -normalize(Light.Direction.xyz);
    float3 H = normalize(L + V);

    float NdotV = saturate(dot(N, V));
    float NdotL = saturate(dot(N, L));
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    // Water IOR = 1.333 -> F0 = 0.02, boosted by user FresnelPower
    float F0 = 0.02f;
    float fresnel = F0 + (1.0f - F0) * pow(saturate(1.0f - NdotV), fresnelPower);
    fresnel = saturate(fresnel);

    // 4. Shallow-to-Deep Water Color Absorption & Wave Crest Subsurface Scattering (SSS)
    float depthAbsorption = 1.0f - exp(-waterColumnDepth / max(0.15f, shoreFadeDist * 2.5f));
    float angleDepthFactor = saturate(lerp(depthAbsorption, 1.0f, fresnel * 0.65f));
    float3 waterBodyColor = lerp(shallowColor, deepColor, angleDepthFactor);

    if (Material.TextureEnable)
    {
        float2 texUV = input.TexCoord - float2(cos(windAngleRad), sin(windAngleRad)) * (time * flowSpeed * 0.04f);
        float3 texSample = TextureBaseColor.Sample(Sampler, texUV).rgb;
        waterBodyColor *= texSample;
    }

    // Subsurface Scattering (Sun light passing through thin wave crests toward camera)
    float backSun = pow(saturate(dot(V, -L + N * 0.45f)), 3.0f);
    float crestThickness = saturate(crestFactor * 0.7f + normWaveHeight * 0.3f);
    float3 sssColor = shallowColor * Light.Diffuse.rgb * (backSun * crestThickness * sssStrength * 1.4f);
    // Ambient + diffuse illumination on water body
    float diffuseWrap = saturate(dot(N, L) * 0.65f + 0.35f);
    float3 litWaterBody = waterBodyColor * (Light.Diffuse.rgb * Light.Intensity * diffuseWrap * 0.65f + Light.Ambient.rgb * max(0.35f, Light.AmbientIntensity)) + sssColor;

    // 5. Sky Reflection (Phase 3: Real-time Procedural Sky / SkyDome Texture Reflection) & GGX Sun Glitter Specular
    float3 R = reflect(-V, N);
    float3 skyReflection;
    if (HasActiveSkyEnvironment())
    {
        skyReflection = EvaluateSkyEnvironmentReflection(R, L, waterRoughness);
    }
    else
    {
        float skyElev = saturate(R.y * 0.5f + 0.5f);
        float3 skyZenithColor = lerp(skyHorizonColor * 0.55f, float3(0.18f, 0.42f, 0.78f), 0.5f);
        skyReflection = lerp(skyHorizonColor, skyZenithColor, pow(skyElev, 0.65f)) * max(0.5f, Light.Intensity * 0.75f);
    }

    // Trowbridge-Reitz GGX Sun Specular Glitter
    float alpha = waterRoughness * waterRoughness;
    float alpha2 = max(0.0001f, alpha * alpha);
    float denom = (NdotH * NdotH) * (alpha2 - 1.0f) + 1.0f;
    float D = alpha2 / (WATER_PI * denom * denom);
    float3 sunSpecular = Light.Diffuse.rgb * Light.Intensity * (D * fresnel * sunSpecIntensity * NdotL * 0.25f);

    // Combine Refracted/Absorbed Water Body and Reflected Sky + Sun Glitter
    float3 finalColor = lerp(litWaterBody, skyReflection, fresnel * skyReflectStrength) + sunSpecular;

    // 6. Wave Crest Whitecaps & Shoreline Intersection Foam (Plan A + Plan B)
    float foamPattern = EvaluateFoamPattern(worldPos.xz, time, windAngleRad, foamScale, flowSpeed);

    // (a) Wave Crest Foam (driven by Gerstner Jacobian crestFactor & ripple peaks)
    float crestMask = smoothstep(foamThreshold, min(1.0f, foamThreshold + 0.28f), crestFactor * 0.8f + rippleFoamMask * 0.25f);
    float crestFoam = saturate(crestMask * smoothstep(0.28f, 0.78f, foamPattern) * foamStrength);

    // (b) Shoreline Foam (Plan B: animated lapping foam rings where waterColumnDepth < shoreFoamWidth)
    float shoreFoam = 0.0f;
    if (shoreFoamWidth > 0.001f && waterColumnDepth < shoreFoamWidth)
    {
        // Normalized shore proximity: 1.0 at water's edge (depth=0), 0.0 at outer foam boundary
        float shoreProx = saturate(1.0f - (waterColumnDepth / shoreFoamWidth));
        // Animated lapping wave bands along shoreline
        float lapWave = sin(waterColumnDepth * (18.0f / max(0.05f, shoreFoamWidth)) - time * (2.5f + waveSpeed)) * 0.5f + 0.5f;
        float foamBreakup = smoothstep(0.22f, 0.82f, foamPattern * 0.75f + lapWave * 0.45f);
        float edgeBoost = smoothstep(0.45f, 0.98f, shoreProx);
        shoreFoam = saturate((shoreProx * foamBreakup * 0.85f + edgeBoost * 0.65f) * max(0.35f, foamStrength));
    }

    // (c) Plan C: Interactive Fluid Simulation Splash & Wake Foam
    float splashFoam = saturate(simSplashFoam * smoothstep(0.15f, 0.78f, foamPattern * 0.8f + 0.25f) * max(0.55f, foamStrength));

    float totalFoam = saturate(max(max(crestFoam, shoreFoam), splashFoam));
    float3 foamLitColor = float3(0.95f, 0.98f, 1.0f) * max(0.45f, (NdotL * 0.6f + 0.4f) * Light.Intensity * 0.8f);
    finalColor = lerp(finalColor, foamLitColor, totalFoam);

    // 6.5. Phase 3: Scene Aerial Distance Exponential Fog (matches DeferredPS.hlsl seamlessly)
    finalColor = ApplySkyAerialFog(finalColor, worldPos, L);

    // 7. Exposure & Soft ACES Tone Mapping (Matches DeferredPS.hlsl so water integrates seamlessly)
    finalColor *= max(0.1f, Light.Exposure);
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    finalColor = saturate((finalColor * (a * finalColor + b)) / (finalColor * (c * finalColor + d) + e));

    // 8. Final Alpha (Base Opacity + Fresnel Reflection Opacity + Foam Opacity, softened at Shoreline Edge)
    float shoreAlphaFade = (shoreFadeDist > 0.001f) ? saturate(waterColumnDepth / shoreFadeDist) : 1.0f;
    // Smooth cubic curve at the very edge so polygon intersection never looks harsh
    shoreAlphaFade = shoreAlphaFade * shoreAlphaFade * (3.0f - 2.0f * shoreAlphaFade);

    float rawAlpha = saturate(lerp(baseOpacity, 0.96f, saturate(fresnel * 0.75f + depthAbsorption * 0.35f)));
    rawAlpha = max(rawAlpha, totalFoam * 0.92f);
    float finalAlpha = saturate(rawAlpha * shoreAlphaFade);

    output.Color = float4(finalColor, finalAlpha);
    return output;
}
