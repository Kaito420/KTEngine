//=====================================================================================
// WaterVS.hlsl
// Author: KaitoAoki
// Description: GPU Gerstner Wave (Trochoidal Wave) & Multi-Mode Water Surface Vertex Shader.
//              Computes 3D wave displacement, analytical surface normal, and crest factor
//              (Jacobian compression) on the GPU for WaterField.
//=====================================================================================

#include "Common.hlsl"

// Evaluates a single directional Gerstner Wave and accumulates displacement, normal derivatives, and crest Jacobian
void AccumulateGerstnerWave(
    float2 xz,
    float2 dir,
    float steepness,
    float amplitude,
    float frequency,
    float speed,
    float time,
    inout float3 outDisp,
    inout float3 outTangentX,
    inout float3 outTangentZ,
    inout float  outCrestFactor)
{
    float2 d = normalize(dir);
    float k = max(0.001f, frequency);
    // Deep-water dispersion relation blended with user speed control
    float phase = k * dot(d, xz) - speed * time;

    float s, c;
    sincos(phase, s, c);

    // Prevent loop-over by clamping Q * k * A
    float q = saturate(steepness) / max(0.001f, k * max(abs(amplitude), 0.001f) * 4.0f);
    float qa = q * amplitude;

    // Horizontal (X, Z) and vertical (Y) trochoidal displacement
    outDisp.x += d.x * (qa * c);
    outDisp.y += amplitude * s;
    outDisp.z += d.y * (qa * c);

    // Partial derivatives for exact analytical normal
    float wa = k * amplitude;
    float qwa = q * wa;

    outTangentX.x -= d.x * d.x * qwa * s;
    outTangentX.y += d.x * wa * c;
    outTangentX.z -= d.x * d.y * qwa * s;

    outTangentZ.x -= d.x * d.y * qwa * s;
    outTangentZ.y += d.y * wa * c;
    outTangentZ.z -= d.y * d.y * qwa * s;

    // Crest factor (peaks where s -> 1 and horizontal compression is highest)
    outCrestFactor += saturate(s * 0.5f + 0.5f) * saturate(qwa * 1.35f + 0.25f);
}

PS_IN main(VS_IN input)
{
    PS_IN output;

    // Unpack WaterField wave parameters from Material constant buffer
    // Material.Ambient : (Time, WaveAmplitude, WaveFrequency, WaveSpeed)
    // Material.Diffuse : (WaveSteepness, WindDirectionRad, RippleDensity, RippleStrength)
    // Material.ShadingModelID : WaveMode (0: Ocean Gerstner, 1: Calm Lake, 2: Directional River, 3: Radial Ripples)
    float time          = Material.Ambient.x;
    float baseAmp       = Material.Ambient.y;
    float baseFreq      = max(0.01f, Material.Ambient.z);
    float baseSpeed     = Material.Ambient.w;

    float steepness     = saturate(Material.Diffuse.x);
    float windAngleRad  = Material.Diffuse.y;
    int   waveMode      = Material.ShadingModelID;

    // Transform base vertex to world space first so waves are coherent in world/field scale
    float4 localPos = float4(input.Position, 1.0f);
    float4 worldPos = mul(localPos, World);
    float unperturbedWaterY = worldPos.y;

    float2 sampleXZ = worldPos.xz;
    float2 primaryDir = float2(cos(windAngleRad), sin(windAngleRad));

    float3 disp = float3(0.0f, 0.0f, 0.0f);
    float3 tangentX = float3(1.0f, 0.0f, 0.0f);
    float3 tangentZ = float3(0.0f, 0.0f, 1.0f);
    float crestFactor = 0.0f;

    if (abs(baseAmp) > 1e-5f)
    {
        if (waveMode == 3)
        {
            // Mode 3: Radial Pond / Oasis Concentric Ripples from object center
            float3 centerWorld = mul(float4(0.0f, 0.0f, 0.0f, 1.0f), World).xyz;
            float2 relXZ = worldPos.xz - centerWorld.xz;
            float dist = length(relXZ);
            float2 radDir = (dist > 1e-4f) ? (relXZ / dist) : float2(1.0f, 0.0f);

            float phase1 = dist * baseFreq * 2.5f - time * baseSpeed * 2.2f;
            float phase2 = dist * baseFreq * 5.2f - time * baseSpeed * 3.1f + 1.3f;
            float s1, c1, s2, c2;
            sincos(phase1, s1, c1);
            sincos(phase2, s2, c2);

            float h = (s1 * 0.7f + s2 * 0.3f) * baseAmp;
            float dh_dr = (c1 * 0.7f * baseFreq * 2.5f + c2 * 0.3f * baseFreq * 5.2f) * baseAmp;

            disp.y = h;
            tangentX.y = radDir.x * dh_dr;
            tangentZ.y = radDir.y * dh_dr;
            crestFactor = saturate((s1 * 0.7f + s2 * 0.3f) * 0.5f + 0.5f);
        }
        else
        {
            // Modes 0 (Ocean 4-Wave Gerstner), 1 (Calm Lake), 2 (Directional River)
            float2 dir0 = primaryDir;
            float2 dir1 = float2(cos(windAngleRad + 0.42f), sin(windAngleRad + 0.42f));
            float2 dir2 = float2(cos(windAngleRad - 0.58f), sin(windAngleRad - 0.58f));
            float2 dir3 = float2(cos(windAngleRad + 1.15f), sin(windAngleRad + 1.15f));

            float modeSteep = (waveMode == 1) ? (steepness * 0.45f) : steepness;
            float crossSpread = (waveMode == 2) ? 0.35f : 1.0f; // River keeps waves more aligned with flow
            if (waveMode == 2)
            {
                dir1 = normalize(lerp(dir0, dir1, crossSpread));
                dir2 = normalize(lerp(dir0, dir2, crossSpread));
                dir3 = normalize(lerp(dir0, dir3, crossSpread));
            }

            // Wave 1: Primary swell
            AccumulateGerstnerWave(sampleXZ, dir0, modeSteep,        baseAmp * 0.50f, baseFreq * 1.00f, baseSpeed * 1.00f, time, disp, tangentX, tangentZ, crestFactor);
            // Wave 2: Secondary oblique swell
            AccumulateGerstnerWave(sampleXZ, dir1, modeSteep * 0.9f, baseAmp * 0.26f, baseFreq * 1.72f, baseSpeed * 1.34f, time + 1.7f, disp, tangentX, tangentZ, crestFactor);
            // Wave 3: Counter-oblique chop
            AccumulateGerstnerWave(sampleXZ, dir2, modeSteep * 0.8f, baseAmp * 0.15f, baseFreq * 2.85f, baseSpeed * 1.78f, time + 3.4f, disp, tangentX, tangentZ, crestFactor);
            // Wave 4: High-frequency cross wave
            AccumulateGerstnerWave(sampleXZ, dir3, modeSteep * 0.7f, baseAmp * 0.09f, baseFreq * 4.40f, baseSpeed * 2.25f, time + 5.1f, disp, tangentX, tangentZ, crestFactor);

            crestFactor = saturate(crestFactor * 0.35f);
        }
    }

    // Superimpose Plan C 2D Shallow-Water Fluid Simulation height (input.Diffuse.g),
    // analytical fluid gradient (input.Normal.xz), and splash/wake foam (input.Diffuse.b)
    float simHeight     = input.Diffuse.g;
    float simSplashFoam = saturate(input.Diffuse.b);
    float2 simGradXZ    = input.Normal.xz;

    disp.y      += simHeight;
    tangentX.y  += simGradXZ.x;
    tangentZ.y  += simGradXZ.y;
    crestFactor  = saturate(crestFactor + simSplashFoam * 0.75f + saturate(simHeight * 2.5f) * 0.45f);

    worldPos.xyz += disp;

    // Compute analytical world-space normal from tangent vectors (LH coordinate system: tangentZ x tangentX)
    float3 worldNormal = normalize(cross(tangentZ, tangentX));
    if (worldNormal.y < 0.0f)
    {
        worldNormal = -worldNormal;
    }

    matrix wvp = mul(View, Projection);
    output.Position = mul(worldPos, wvp);

    // Pack displaced world position and unperturbed baseline water Y
    output.WorldPosition = float4(worldPos.xyz, unperturbedWaterY);

    // Pack analytical world normal and wave crest factor (for whitecaps/foam & SSS)
    output.Normal = float4(worldNormal, crestFactor);

    // Pass vertex color:
    // output.Diffuse.r = Baked terrain depth from ProceduralMesh (Plan B fallback / mesh-level depth)
    // output.Diffuse.g = Normalized vertical displacement (Gerstner + Fluid Sim)
    // output.Diffuse.b = Interactive Fluid Splash / Wake Foam intensity [0..1]
    float totalAmpRef = max(abs(baseAmp) + abs(simHeight), 0.05f);
    output.Diffuse = float4(
        input.Diffuse.r,
        saturate(disp.y / totalAmpRef * 0.5f + 0.5f),
        simSplashFoam,
        input.Diffuse.a
    );

    output.TexCoord = input.TexCoord;
    return output;
}
