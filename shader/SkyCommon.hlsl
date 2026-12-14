//=====================================================================================
// SkyCommon.hlsl
// Author: KTEngine
// Description: Shared Procedural Sky library.
//              - Phase 1: Domain-Warped FBM Procedural Clouds & Horizon Fog
//              - Phase 2: Physical Atmospheric Scattering (Rayleigh + Mie + Sun Disk)
//                         linked to scene directional Light.Direction
//              - Phase 3 Ready: Callable from DeferredPS.hlsl & WaterPS.hlsl via b7
//=====================================================================================

#ifndef _SKY_COMMON_HLSL_
#define _SKY_COMMON_HLSL_

// 2D hash returning pseudo-random unit gradient vector
float2 SkyHash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031f, 0.1030f, 0.0973f));
    p3 += dot(p3, p3.yzx + 33.33f);
    float2 h = frac((p3.xx + p3.yz) * p3.zy);
    float angle = h.x * 6.28318530718f;
    return float2(cos(angle), sin(angle));
}

// Smooth 2D gradient noise in approximately [-1, +1]
float SkyGradNoise2D(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);

    float n00 = dot(SkyHash22(i + float2(0.0f, 0.0f)), f - float2(0.0f, 0.0f));
    float n10 = dot(SkyHash22(i + float2(1.0f, 0.0f)), f - float2(1.0f, 0.0f));
    float n01 = dot(SkyHash22(i + float2(0.0f, 1.0f)), f - float2(0.0f, 1.0f));
    float n11 = dot(SkyHash22(i + float2(1.0f, 1.0f)), f - float2(1.0f, 1.0f));

    float nx0 = lerp(n00, n10, u.x);
    float nx1 = lerp(n01, n11, u.x);
    return lerp(nx0, nx1, u.y) * 1.41421356f;
}

// Multi-octave 2D FBM with per-octave rotation (prevents grid artifacts) and wind drift
float SkyFbm2(float2 p, int octaves, float timeOffset, float2 windDir)
{
    static const float2x2 rotMat = float2x2(0.80f, -0.60f, 0.60f, 0.80f);

    float value = 0.0f;
    float amp = 0.5f;
    float2 pos = p;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        if (i >= octaves) break;
        float layerSpeed = 1.0f + (float)i * 0.12f;
        value += amp * SkyGradNoise2D(pos - windDir * (timeOffset * layerSpeed));
        pos = mul(pos, rotMat) * 2.02f + float2(13.7f, 27.3f);
        amp *= 0.5f;
    }
    return value;
}

// Direct sunlight transmittance through atmosphere (warm white at noon -> golden/red at sunset)
float3 GetSunTransmittanceColor(float3 sunDir)
{
    float3 sDir = normalize(sunDir);
    float  sunY = saturate(sDir.y);

    float3 wavelength     = float3(0.630f, 0.532f, 0.467f);
    float3 wavelength4inv = 1.0f / pow(wavelength, 4.0f);

    float atomThicknessRatio = clamp(Sky.AtmosphereParams.x, 0.005f, 0.5f);
    float sunOpticalDepth    = atomThicknessRatio + pow(1.0f - sunY, 10.0f) * (1.0f - atomThicknessRatio);

    return exp(-sunOpticalDepth * wavelength4inv * 0.22f);
}

// =====================================================================================
// Phase 2: Rayleigh Atmospheric Scattering (RGB wavelength lambda^-4 approximation)
// =====================================================================================
float3 GetAtmosphereColor(float3 eyeDir, float3 sunDir)
{
    float3 dir = normalize(eyeDir);
    float3 sDir = normalize(sunDir);

    float eyeY = saturate(dir.y);
    float sunY = saturate(sDir.y);

    // Smooth twilight-to-night fade when sun dips below horizon
    float dayFade = smoothstep(-0.18f, 0.08f, sDir.y);

    float3 sunLight = float3(1.0f, 1.0f, 1.0f);
    // RGB physical wavelengths (R: 630nm, G: 532nm, B: 467nm) -> inverse 4th power scattering
    float3 wavelength     = float3(0.630f, 0.532f, 0.467f);
    float3 wavelength4inv = 1.0f / pow(wavelength, 4.0f);

    float dle = dot(sDir, dir);

    float atomThicknessRatio = clamp(Sky.AtmosphereParams.x, 0.005f, 0.5f);
    float rayleighScale      = max(0.0f, Sky.AtmosphereParams.y);

    float atomDensityEye   = atomThicknessRatio + pow(1.0f - eyeY, 10.0f) * (1.0f - atomThicknessRatio);
    float atomDensityLight = atomThicknessRatio + pow(1.0f - sunY, 10.0f) * (1.0f - atomThicknessRatio);

    float3 scatteringLight = sunLight * exp(-atomDensityLight * atomDensityEye * wavelength4inv * 0.5f);
    float  rayleighPhase   = 0.5f + dle * dle;

    float3 atomColor = scatteringLight * atomDensityEye * wavelength4inv * rayleighPhase * rayleighScale * dayFade;

    // Subtle deep-indigo night sky ambient when sun is below horizon
    float3 nightZenith  = float3(0.005f, 0.009f, 0.025f);
    float3 nightHorizon = float3(0.015f, 0.022f, 0.045f);
    float3 nightSky = lerp(nightZenith, nightHorizon, pow(1.0f - eyeY, 3.0f));
    atomColor += nightSky * (1.0f - dayFade * 0.85f);

    // Below horizon: smoothly darken toward ground/lower hemisphere bounce
    if (dir.y < 0.0f)
    {
        float3 groundTint = atomColor * 0.28f;
        float downBlend = pow(saturate(-dir.y), 0.55f);
        atomColor = lerp(atomColor, groundTint, downBlend);
    }

    return atomColor;
}

// Phase 1 simple base sky gradient (used when Sky.EnableAtmosphere == 0)
float3 EvaluateBaseSkyGradient(float3 eyeDir)
{
    float3 zenithCol  = Sky.SkyBaseColor.rgb;
    float3 horizonCol = Sky.HorizonColor.rgb;

    if (eyeDir.y >= 0.0f)
    {
        float horizonBlend = pow(saturate(1.0f - eyeDir.y), 2.4f);
        return lerp(zenithCol, horizonCol, horizonBlend);
    }
    else
    {
        float3 lowerCol = horizonCol * 0.42f + zenithCol * 0.12f;
        float downBlend = pow(saturate(-eyeDir.y), 0.55f);
        return lerp(horizonCol, lowerCol, downBlend);
    }
}

// =====================================================================================
// Unified Procedural Sky Evaluation (Rayleigh + Mie + Sun Disk + Domain-Warped Clouds)
// =====================================================================================
float3 EvaluateProceduralSky(float3 eyeDir, float3 sunDir)
{
    float3 dir  = normalize(eyeDir);
    float3 sDir = normalize(sunDir);
    float  dle  = dot(sDir, dir);

    bool useAtmosphere = (Sky.EnableAtmosphere != 0);

    // 1. Base Sky Color (Rayleigh Atmospheric Scattering or Phase 1 Gradient)
    float3 skyColor = useAtmosphere ? GetAtmosphereColor(dir, sDir) : EvaluateBaseSkyGradient(dir);

    // Compute direct sun transmittance color & horizon atmospheric color when atmosphere is active
    float  sunDayFade = smoothstep(-0.08f, 0.06f, sDir.y);
    float3 sunColor   = float3(1.0f, 1.0f, 1.0f);
    float3 horizonFogCol = Sky.HorizonColor.rgb;
    if (useAtmosphere)
    {
        sunColor = GetSunTransmittanceColor(sDir);
        float3 horizDir = normalize(float3(dir.x, 0.02f, dir.z));
        horizonFogCol = GetAtmosphereColor(horizDir, sDir);
    }

    // 2. Procedural Domain-Warped FBM Clouds
    float cloudMask = 0.0f;
    if (Sky.EnableClouds != 0 && dir.y > 0.001f)
    {
        float cloudAltitude  = max(50.0f, Sky.CloudParams.x);
        float cloudScale     = max(0.0001f, Sky.CloudParams.y);
        float warpStrength   = Sky.CloudParams.z;
        float cloudSpeed     = Sky.CloudParams.w;

        float2 windDir = Sky.CloudWindDir.xy;
        float windLen  = length(windDir);
        windDir = (windLen > 1e-4f) ? (windDir / windLen) : float2(1.0f, 0.0f);

        float cloudGain      = max(0.1f, Sky.CloudWindDir.z);
        float cloudBias      = Sky.CloudWindDir.w;
        float cloudOpacity   = saturate(Sky.CloudColor.a);
        float shadowContrast = saturate(Sky.CloudShadowColor.a);

        float safeY = max(dir.y, 0.035f);
        float2 relPlaneXZ    = dir.xz * (cloudAltitude / safeY);
        float2 cloudPosition = CameraPosition.xz + relPlaneXZ;

        float cloudTime = Sky.Time * cloudSpeed;
        float2 baseUV   = cloudPosition * cloudScale;

        // Domain Warping
        float2 warp;
        warp.x = SkyFbm2(baseUV, 3, cloudTime * 0.20f, windDir);
        warp.y = SkyFbm2(baseUV + float2(5.2f, 1.3f), 3, cloudTime * 0.20f, windDir);

        float2 warpedUV = baseUV + warp * warpStrength;
        float rawNoise  = SkyFbm2(warpedUV, 6, cloudTime * 0.55f, windDir);
        cloudMask = saturate(rawNoise * cloudGain + cloudBias) * cloudOpacity;

        // Directional self-shadowing sample toward sun
        float2 sunOffsetUV  = normalize(sDir.xz + float2(1e-4f, 0.0f)) * 0.22f;
        float shadowSample  = SkyFbm2(warpedUV + sunOffsetUV, 3, cloudTime * 0.55f, windDir);
        float sunLitFactor  = saturate(1.0f - (shadowSample - rawNoise) * 2.2f);
        float thicknessShade = lerp(1.0f, saturate(1.0f - cloudMask * 0.55f), shadowContrast);
        float lightMix      = saturate(lerp(thicknessShade, sunLitFactor, 0.5f));

        float3 cloudLit    = Sky.CloudColor.rgb;
        float3 cloudShadow = Sky.CloudShadowColor.rgb;

        if (useAtmosphere)
        {
            // Tint clouds organically by direct sun transmittance & ambient zenith atmosphere
            float3 zenithAmb = GetAtmosphereColor(float3(0.0f, 1.0f, 0.0f), sDir);
            float3 litTint   = sunColor * (1.05f * sunDayFade) + zenithAmb * 0.45f;
            float3 shdTint   = zenithAmb * 0.90f + sunColor * (0.18f * sunDayFade) + float3(0.04f, 0.05f, 0.08f);

            cloudLit    = Sky.CloudColor.rgb * litTint;
            cloudShadow = Sky.CloudShadowColor.rgb * shdTint;

            // Silver-lining forward scatter highlight on cloud edges near the sun
            float silverLining = pow(saturate(dle), 10.0f) * (1.0f - cloudMask * 0.55f) * sunDayFade;
            cloudLit += sunColor * silverLining * 0.65f;
        }

        float3 litCloudColor = lerp(cloudShadow, cloudLit, lightMix);

        float horizonFade = smoothstep(0.01f, 0.14f, dir.y);
        cloudMask *= horizonFade;

        // Distance exponential fog along cloud plane
        float dist        = length(relPlaneXZ);
        float fogDensity  = max(0.0f, Sky.SkyBaseColor.a);
        float fogStrength = saturate(Sky.HorizonColor.a);
        float fog         = (1.0f - exp(-dist * fogDensity)) * fogStrength;

        float3 foggedCloud = lerp(litCloudColor, horizonFogCol, fog);
        skyColor = lerp(skyColor, foggedCloud, cloudMask);
    }

    // 3. Phase 2: Mie Scattering (Sun Halo) & Direct Sun Disk (occluded softly by clouds)
    if (useAtmosphere && sunDayFade > 0.001f)
    {
        float g           = clamp(Sky.AtmosphereParams.z, 0.0f, 0.999f);
        float mieStrength = max(0.0f, Sky.AtmosphereParams.w);
        float g2          = g * g;
        float denom       = max(0.0001f, 1.0f + g2 - 2.0f * g * dle);

        // Cornette-Shanks / Mie forward-scattering phase (exponent 0.5 tuned for g ~ 0.990 solar halo)
        float miePhase = 1.5f * ((1.0f - g2) / (2.0f + g2)) * (1.0f + dle * dle) / pow(denom, 0.5f);

        // Clouds attenuate direct solar halo & sun disk naturally
        float cloudTransmittance = saturate(1.0f - cloudMask * 0.85f);
        float horizonVis = smoothstep(-0.02f, 0.03f, dir.y);

        skyColor += miePhase * mieStrength * sunColor * sunDayFade * (0.25f + 0.75f * cloudTransmittance) * horizonVis;

        // Direct Sun Disk (smoothly anti-aliased edge)
        float sunCosThresh  = clamp(Sky.SunParams.x, 0.990f, 0.99999f);
        float sunIntensity  = max(0.0f, Sky.SunParams.y);
        float sunEdgeWidth  = max(0.00004f, (1.0f - sunCosThresh) * 0.45f);
        float sunDisk       = smoothstep(sunCosThresh - sunEdgeWidth, sunCosThresh + sunEdgeWidth * 0.35f, dle);

        skyColor += sunDisk * sunIntensity * sunColor * sunDayFade * cloudTransmittance * horizonVis;
    }

    return skyColor;
}

// =====================================================================================
// Phase 3: Environment Mapping (IBL Specular / Diffuse Irradiance) & Aerial Distance Fog
//          Supports both Procedural Sky (SkyMode == 1) and Texture SkyDome (t4, SkyMode == 0)
// =====================================================================================
#define SKY_PI     3.14159265359f
#define SKY_TWO_PI 6.28318530718f

float2 DirToEquirectangularUV(float3 dir)
{
    float3 d = normalize(dir);
    float theta = atan2(d.z, d.x);
    if (theta < 0.0f) theta += SKY_TWO_PI;
    float phi = acos(clamp(d.y, -1.0f, 1.0f));
    return float2(theta / SKY_TWO_PI, phi / SKY_PI);
}

// Roughness-aware equirectangular sky texture sampling (5-tap cross filter for smooth rough blur)
float3 SampleTextureSkyEnv(float3 dir, float roughness)
{
    float2 uv = DirToEquirectangularUV(dir);
    float mip = saturate(roughness) * 5.0f;

    if (roughness < 0.12f)
    {
        return TextureSkyEnv.SampleLevel(Sampler, uv, mip).rgb;
    }

    float blurStep = saturate(roughness) * 0.035f;
    float3 c0 = TextureSkyEnv.SampleLevel(Sampler, uv, mip).rgb;
    float3 c1 = TextureSkyEnv.SampleLevel(Sampler, frac(uv + float2( blurStep, 0.0f)), mip).rgb;
    float3 c2 = TextureSkyEnv.SampleLevel(Sampler, frac(uv + float2(-blurStep, 0.0f)), mip).rgb;
    float3 c3 = TextureSkyEnv.SampleLevel(Sampler, float2(uv.x, saturate(uv.y + blurStep)), mip).rgb;
    float3 c4 = TextureSkyEnv.SampleLevel(Sampler, float2(uv.x, saturate(uv.y - blurStep)), mip).rgb;
    return (c0 * 0.36f + (c1 + c2 + c3 + c4) * 0.16f);
}

// Checks whether any sky environment source (Procedural or Texture) is active
bool HasActiveSkyEnvironment()
{
    return (Sky.SkyMode == 1) || (Sky.IblAndFogParams.w > 0.5f);
}

// Evaluates Specular IBL reflection color for a given reflection vector & surface roughness
float3 EvaluateSkyEnvironmentReflection(float3 reflDir, float3 sunDir, float roughness)
{
    float3 rDir = normalize(reflDir);
    float3 sDir = normalize(sunDir);
    float  r    = saturate(roughness);

    if (Sky.SkyMode == 1)
    {
        bool useAtmosphere = (Sky.EnableAtmosphere != 0);
        // Rougher surfaces average over a broader upper-hemisphere lobe
        float3 effDir = normalize(lerp(rDir, float3(0.0f, 0.55f, 0.0f), r * r * 0.45f));

        float3 envCol = useAtmosphere ? GetAtmosphereColor(effDir, sDir) : EvaluateBaseSkyGradient(effDir);

        float  sunDayFade = smoothstep(-0.08f, 0.06f, sDir.y);
        float3 sunColor   = useAtmosphere ? GetSunTransmittanceColor(sDir) : float3(1.0f, 1.0f, 1.0f);

        // Lightweight cloud reflection on smooth-to-medium surfaces (fades out cleanly on rough surfaces)
        float cloudReflFade = (1.0f - smoothstep(0.15f, 0.72f, r));
        float cloudMask = 0.0f;
        if (Sky.EnableClouds != 0 && rDir.y > 0.015f && cloudReflFade > 0.01f)
        {
            float cloudAltitude = max(50.0f, Sky.CloudParams.x);
            float cloudScale    = max(0.0001f, Sky.CloudParams.y);
            float warpStrength  = Sky.CloudParams.z;
            float cloudSpeed    = Sky.CloudParams.w;

            float2 windDir = Sky.CloudWindDir.xy;
            float windLen  = length(windDir);
            windDir = (windLen > 1e-4f) ? (windDir / windLen) : float2(1.0f, 0.0f);

            float safeY = max(rDir.y, 0.05f);
            float2 relPlaneXZ = rDir.xz * (cloudAltitude / safeY);
            float2 baseUV = (CameraPosition.xz + relPlaneXZ) * cloudScale;
            float cloudTime = Sky.Time * cloudSpeed;

            // Fast 2+3 octave domain-warped FBM for real-time reflection
            float2 warp;
            warp.x = SkyFbm2(baseUV, 2, cloudTime * 0.20f, windDir);
            warp.y = SkyFbm2(baseUV + float2(5.2f, 1.3f), 2, cloudTime * 0.20f, windDir);
            float rawNoise = SkyFbm2(baseUV + warp * warpStrength, 3, cloudTime * 0.55f, windDir);

            cloudMask = saturate(rawNoise * max(0.1f, Sky.CloudWindDir.z) + Sky.CloudWindDir.w) * saturate(Sky.CloudColor.a);
            cloudMask *= smoothstep(0.015f, 0.16f, rDir.y) * cloudReflFade;

            float3 cloudCol = Sky.CloudColor.rgb;
            if (useAtmosphere)
            {
                float3 zenithAmb = GetAtmosphereColor(float3(0.0f, 1.0f, 0.0f), sDir);
                cloudCol = Sky.CloudColor.rgb * (sunColor * (0.95f * sunDayFade) + zenithAmb * 0.45f);
            }

            float dist = length(relPlaneXZ);
            float fog  = (1.0f - exp(-dist * max(0.0f, Sky.SkyBaseColor.a))) * saturate(Sky.HorizonColor.a);
            float3 fogTarget = useAtmosphere ? GetAtmosphereColor(normalize(float3(rDir.x, 0.02f, rDir.z)), sDir) : Sky.HorizonColor.rgb;
            cloudCol = lerp(cloudCol, fogTarget, fog);

            envCol = lerp(envCol, cloudCol, cloudMask);
        }

        // Roughness-broadened Mie solar halo & smooth specular sun highlight
        if (useAtmosphere && sunDayFade > 0.001f)
        {
            float dle = dot(sDir, rDir);
            float gBase = clamp(Sky.AtmosphereParams.z, 0.0f, 0.999f);
            float gEff  = lerp(gBase, 0.55f, r);
            float g2    = gEff * gEff;
            float denom = max(0.0005f, 1.0f + g2 - 2.0f * gEff * dle);
            float miePhase = 1.5f * ((1.0f - g2) / (2.0f + g2)) * (1.0f + dle * dle) / pow(denom, 0.5f);

            float cloudTrans = saturate(1.0f - cloudMask * 0.80f);
            float horizonVis = smoothstep(-0.04f, 0.04f, rDir.y);
            envCol += miePhase * max(0.0f, Sky.AtmosphereParams.w) * sunColor * sunDayFade * cloudTrans * horizonVis * (1.0f - r * 0.5f);

            // Soft sun reflection glint for glossy surfaces
            float glintPower = lerp(256.0f, 12.0f, r * r);
            float sunGlint = pow(saturate(dle), glintPower) * lerp(2.5f, 0.15f, r);
            envCol += sunGlint * sunColor * sunDayFade * cloudTrans * horizonVis;
        }

        return envCol * max(0.05f, Sky.SunParams.w);
    }
    else if (Sky.IblAndFogParams.w > 0.5f)
    {
        return SampleTextureSkyEnv(rDir, r) * max(0.05f, Sky.SunParams.w);
    }

    return float3(0.0f, 0.0f, 0.0f);
}

// Evaluates Diffuse IBL hemisphere irradiance for a given surface normal
float3 EvaluateSkyEnvironmentIrradiance(float3 normal, float3 sunDir)
{
    float3 n    = normalize(normal);
    float3 sDir = normalize(sunDir);

    if (Sky.SkyMode == 1)
    {
        bool useAtmosphere = (Sky.EnableAtmosphere != 0);
        float3 horizDir = (dot(n.xz, n.xz) > 1e-4f) ? normalize(float3(n.x, 0.05f, n.z)) : float3(1.0f, 0.05f, 0.0f);

        float3 zenithCol  = useAtmosphere ? GetAtmosphereColor(float3(0.0f, 1.0f, 0.0f), sDir) : Sky.SkyBaseColor.rgb;
        float3 horizonCol = useAtmosphere ? GetAtmosphereColor(horizDir, sDir)                 : Sky.HorizonColor.rgb;
        float3 groundCol  = horizonCol * 0.30f + zenithCol * 0.08f;

        float3 irr = (n.y >= 0.0f)
            ? lerp(horizonCol, zenithCol, pow(saturate(n.y), 0.7f))
            : lerp(horizonCol, groundCol, pow(saturate(-n.y), 0.6f));
        return irr * max(0.05f, Sky.SunParams.w);
    }
    else if (Sky.IblAndFogParams.w > 0.5f)
    {
        return SampleTextureSkyEnv(n, 0.85f) * max(0.05f, Sky.SunParams.w);
    }

    return Light.Ambient.rgb;
}

// Applies atmospheric / sky-tinted exponential distance fog (aerial perspective)
float3 ApplySkyAerialFog(float3 color, float3 worldPos, float3 sunDir)
{
    float fogDensity = Sky.IblAndFogParams.y;
    if (fogDensity <= 1e-6f)
    {
        return color;
    }

    float3 toPos = worldPos - CameraPosition.xyz;
    float  dist  = length(toPos);
    float3 viewDir = (dist > 1e-4f) ? (toPos / dist) : float3(0.0f, 0.0f, 1.0f);

    float fogFactor = saturate((1.0f - exp(-dist * fogDensity)) * saturate(Sky.IblAndFogParams.z));
    if (fogFactor <= 1e-5f)
    {
        return color;
    }

    float3 fogDir = normalize(float3(viewDir.x, max(viewDir.y, 0.02f), viewDir.z));
    float3 fogColor = Light.Ambient.rgb;
    if (Sky.SkyMode == 1)
    {
        fogColor = (Sky.EnableAtmosphere != 0)
            ? GetAtmosphereColor(fogDir, normalize(sunDir))
            : Sky.HorizonColor.rgb;
        fogColor *= max(0.05f, Sky.SunParams.w);
    }
    else if (Sky.IblAndFogParams.w > 0.5f)
    {
        fogColor = SampleTextureSkyEnv(fogDir, 0.85f) * max(0.05f, Sky.SunParams.w);
    }

    return lerp(color, fogColor, fogFactor);
}

#endif // _SKY_COMMON_HLSL_
