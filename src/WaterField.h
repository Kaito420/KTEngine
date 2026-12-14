//=====================================================================================
// WaterField.h
// Author: Kaito Aoki
// Description: Universal Water Surface Component (Plan A + Plan B).
//              Uses GPU Gerstner Waves (WaterVS.hlsl) and Optical Water Shading with
//              Fresnel, GGX Sun Glitter, Subsurface Scattering, Dual-Scroll Ripples,
//              and Hybrid Screen-Space + Terrain-Linked Shoreline Foam (WaterPS.hlsl).
//=====================================================================================

#ifndef _WATER_FIELD_H_
#define _WATER_FIELD_H_

#include "Component.h"
#include "Renderer.h"
#include "ktvector.hpp"
#include <vector>
#include <string>
#include <memory>
#include <cstdint>
#include <cereal/types/base_class.hpp>
#include <cereal/types/polymorphic.hpp>
#include <cereal/types/string.hpp>

class RigidBody;

class WaterField : public Component {
	friend class cereal::access;

public:
	enum class WaveMode : int {
		OceanGerstner    = 0, // 4-Wave directional Gerstner swell & chop
		CalmLake         = 1, // Gentle low-steepness lake / pond waves
		DirectionalRiver = 2, // Aligned directional river current waves
		RadialRipples    = 3  // Concentric ripples radiating from center
	};

protected:
	// Base Grid / Plane Dimensions
	float    _width     = 10.0f;
	float    _depth     = 10.0f;
	int      _segmentsX = 96;
	int      _segmentsZ = 96;
	XMFLOAT2 _uvTiling  = { 4.0f, 4.0f };

	// Plan A: Wave Animation Parameters (Evaluated on GPU in WaterVS.hlsl)
	int   _waveMode         = static_cast<int>(WaveMode::OceanGerstner);
	float _waveAmplitude    = 0.12f;
	float _waveFrequency    = 1.25f;
	float _waveSpeed        = 1.65f;
	float _waveSteepness    = 0.58f;
	float _windDirectionDeg = 28.0f;
	bool  _animateInEditor  = true;
	float _time             = 0.0f;

	// Plan A: Fine Pixel-Level Dual-Scroll Ripples (Evaluated in WaterPS.hlsl)
	float _rippleDensity    = 8.5f;
	float _rippleStrength   = 0.65f;
	float _flowNoiseSpeed   = 1.0f;

	// Plan A: Optical Water Material Parameters
	XMFLOAT3 _shallowColor          = { 0.14f, 0.72f, 0.65f }; // Turquoise / Emerald Shallow Water
	XMFLOAT3 _deepColor             = { 0.03f, 0.16f, 0.36f }; // Deep Navy / Ocean Water
	XMFLOAT3 _skyHorizonColor       = { 0.62f, 0.80f, 0.96f }; // Reflected Sky Horizon Tint
	float    _baseOpacity           = 0.74f;
	float    _fresnelPower          = 4.0f;
	float    _skyReflectionStrength = 0.82f;
	float    _sunSpecularIntensity  = 1.60f;
	float    _waterRoughness        = 0.08f;
	float    _subsurfaceStrength    = 0.55f;

	// Plan A + Plan B: Wave Crest Whitecaps & Shoreline Intersection Foam
	float _foamThreshold            = 0.52f;
	float _foamStrength             = 0.78f;
	float _foamPatternScale         = 1.8f;
	bool  _useScreenSpaceShoreline  = true;  // Plan B: Samples G-Buffer WorldPosition (t2) for pixel-exact shoreline
	bool  _syncWithProceduralTerrain = true; // Plan B: Also bakes water depth from scene ProceduralMesh into vertices
	float _shoreFadeDistance        = 0.25f; // Soft alpha fade width at water's edge
	float _shoreFoamWidth           = 0.65f; // Animated lapping shoreline foam width
	bool  _writeDepth               = true;

	// Plan C + Plan B: 2D Shallow-Water Fluid Simulation & Multi-Point Buoyancy Physics
	bool  _enableWaterPhysics       = true;
	float _waterVolumeDepth         = 15.0f; // Depth of underwater buoyancy volume below surface (meters)
	float _fluidBuoyancyMultiplier  = 1.0f;  // Global fluid density / buoyancy multiplier (1.0 = water)
	float _fluidDragCoefficient     = 3.2f;  // Linear water resistance & current advection strength
	float _fluidAngularDrag         = 1.8f;  // Angular damping in water
	float _buoyancyTorqueScale      = 0.85f; // Multi-point wave slope righting torque strength
	float _riverCurrentSpeed        = 0.0f;  // Horizontal flow velocity (m/s) along Wind/Flow Direction
	float _underwaterCurrentScale   = 0.75f; // Deep underwater current retention ratio [0..1] relative to surface
	float _waveDriftStrength        = 0.35f; // Surface Stokes drift from traveling Gerstner / radial waves
	float _currentTorqueScale       = 0.65f; // Rolling / yaw torque induced by fluid velocity shear & partial submersion
	float _flowTurbulence           = 0.15f; // Divergence-free 2D eddy/meander variation scaled by active flow speed

	// Plan C: 2D Shallow-Water Wave Equation Grid (Same world scale as WaterField)
	bool  _enableFluidWaveSim        = true;
	float _fluidWaveSpeed            = 2.8f;  // Propagation speed c (m/s) of interactive fluid waves
	float _fluidWaveDamping          = 1.25f; // Exponential energy decay rate (1/s)
	float _fluidInteractionStrength  = 1.0f;  // RigidBody -> Fluid wave displacement coupling scale
	float _fluidMaxWaveHeight        = 0.65f; // Safety clamp for interactive wave height (m)
	float _fluidWaveFlowStrength     = 1.0f;  // Phase 2: Strength of 2D wave horizontal velocity pushing objects
	bool  _advectFluidWavesByCurrent = true;  // Phase 2: Semi-Lagrangian advection of ripples & foam by river current

	int                _simGridX = 0;
	int                _simGridZ = 0;
	std::vector<float> _fluidHeightCurr;
	std::vector<float> _fluidHeightPrev;
	std::vector<float> _fluidHeightTemp;
	std::vector<float> _fluidSplashFoam;
	std::vector<float> _fluidVelX;       // Local +X horizontal fluid velocity (m/s)
	std::vector<float> _fluidVelZ;       // Local +Z horizontal fluid velocity (m/s)
	std::vector<float> _fluidVelTempX;
	std::vector<float> _fluidVelTempZ;
	std::vector<float> _fluidAdvectTemp; // Scratch buffer for zero-allocation Semi-Lagrangian advection
	float              _fluidSimAccumulator = 0.0f;
	float              _fluidMaxActivity    = 0.0f;
	bool               _fluidVerticesDirty  = false;

	struct PendingFluidDisturbance {
		RigidBody* body          = nullptr;
		float      worldX        = 0.0f;
		float      worldZ        = 0.0f;
		float      radius        = 0.3f;
		float      heightDelta   = 0.0f;
		float      splashFoam    = 0.0f;
		float      velDeltaX     = 0.0f; // World X wake velocity impulse
		float      velDeltaZ     = 0.0f; // World Z wake velocity impulse
		float      radialOutflow = 0.0f; // Radial outward push speed from vertical impact displacement
	};
	std::vector<PendingFluidDisturbance> _pendingDisturbances;

	// CPU Mesh & Double-Buffered GPU Vertex Buffers (for race-free dynamic fluid vertex updates)
	std::vector<Vertex>            _vertices;
	std::vector<unsigned int>      _indices;
	std::unique_ptr<VERTEX_BUFFER> _vertexBuffer;
	std::unique_ptr<VERTEX_BUFFER> _vertexBufferAlt;
	bool                           _useAltVertexBuffer = false;
	std::unique_ptr<INDEX_BUFFER>  _indexBuffer;
	unsigned int                   _indexCount = 0;

	// Tracking for automatic ProceduralMesh terrain depth synchronization
	uint32_t _lastSyncedTerrainRevision = 0;
	XMFLOAT3 _lastSyncedOwnerPos        = { 0.0f, 0.0f, 0.0f };
	XMFLOAT3 _lastSyncedOwnerScale      = { 1.0f, 1.0f, 1.0f };

	void InitFluidSimGrid();
	void StepShallowWaterGrid(float dt);
	void AdvectFluidGridByCurrent(float dt);
	void SyncFluidGridToVertices();
	float SampleFluidSimHeightAtLocalUV(float u, float v, float* outDhDx = nullptr, float* outDhDz = nullptr, float* outFoam = nullptr) const;
	float SampleSmoothedFluidSimHeightAtLocalUV(float u, float v) const;
	void SampleFluidSimVelocityAtLocalUV(float u, float v, float& outLocalVx, float& outLocalVz) const;
	float SampleGerstnerWaveOffsetAtWorldXZ(float worldX, float worldZ) const;
	float SampleWaterHeightForBuoyancyAtWorldXZ(float worldX, float worldZ, float* outSimH = nullptr) const;
	void UpdateTerrainDepthBake(bool uploadIfChanged);
	void UploadBuffersToGPU();
	void UploadDynamicVerticesToGPU();

public:
	WaterField() = default;
	virtual ~WaterField() = default;

	void Awake() override;
	void OnDestroy() override;
	void Update() override;
	void Render() const override;
	void ShowUI() override;

	std::string GetComponentName() override { return "WaterField"; }

	void RebuildMesh();
	void ClearFluidWaves();

	// Evaluates the analytical Gerstner wave + 2D Shallow-Water fluid simulation world Y height at (worldX, worldZ)
	float SampleWaterHeightAtWorldXZ(float worldX, float worldZ) const;

	// Evaluates unified 3D horizontal fluid velocity (River Current + Underwater Profile + Wave Drift + Turbulence)
	KTVECTOR3 SampleFluidVelocityAtWorldPos(const KTVECTOR3& worldPos, float waterY) const;

	// Injects an interactive wave impulse, wake velocity, radial outflow & splash foam into the 2D Shallow-Water fluid grid at (worldX, worldZ)
	void InjectFluidDisturbanceWorldXZ(float worldX, float worldZ, float worldRadius, float heightDelta, float splashFoam = 0.5f, float worldVelDeltaX = 0.0f, float worldVelDeltaZ = 0.0f, float radialOutflowSpeed = 0.0f);

	// Sub-step synchronized fluid buoyancy & wave coupling API called by PhysicsSystem
	void BeginFluidPhysicsStep();
	void StepFluidBuoyancySubStep(float subDt, const std::vector<RigidBody*>& rigidBodies);
	void StepFluidWaveGrid(float dt);

	// Legacy single-step wrapper
	void StepFluidPhysics(float dt, const std::vector<RigidBody*>& rigidBodies);

	bool IsWaterPhysicsEnabled() const { return _enableWaterPhysics; }

	template <class Archive>
	void serialize(Archive& ar) {
		ar(cereal::base_class<Component>(this));
		try { ar(cereal::make_nvp("Width", _width)); } catch (...) {}
		try { ar(cereal::make_nvp("Depth", _depth)); } catch (...) {}
		try { ar(cereal::make_nvp("SegmentsX", _segmentsX)); } catch (...) {}
		try { ar(cereal::make_nvp("SegmentsZ", _segmentsZ)); } catch (...) {}
		try {
			ar(cereal::make_nvp("UVTilingX", _uvTiling.x));
			ar(cereal::make_nvp("UVTilingY", _uvTiling.y));
		} catch (...) {}
		try { ar(cereal::make_nvp("WaveMode", _waveMode)); } catch (...) {}
		try { ar(cereal::make_nvp("WaveAmplitude", _waveAmplitude)); } catch (...) {}
		try { ar(cereal::make_nvp("WaveFrequency", _waveFrequency)); } catch (...) {}
		try { ar(cereal::make_nvp("WaveSpeed", _waveSpeed)); } catch (...) {}
		try { ar(cereal::make_nvp("WaveSteepness", _waveSteepness)); } catch (...) {}
		try { ar(cereal::make_nvp("WindDirectionDeg", _windDirectionDeg)); } catch (...) {}
		try { ar(cereal::make_nvp("AnimateInEditor", _animateInEditor)); } catch (...) {}
		try { ar(cereal::make_nvp("RippleDensity", _rippleDensity)); } catch (...) {}
		try { ar(cereal::make_nvp("RippleStrength", _rippleStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("FlowNoiseSpeed", _flowNoiseSpeed)); } catch (...) {}
		try {
			ar(cereal::make_nvp("ShallowColorR", _shallowColor.x));
			ar(cereal::make_nvp("ShallowColorG", _shallowColor.y));
			ar(cereal::make_nvp("ShallowColorB", _shallowColor.z));
			ar(cereal::make_nvp("DeepColorR", _deepColor.x));
			ar(cereal::make_nvp("DeepColorG", _deepColor.y));
			ar(cereal::make_nvp("DeepColorB", _deepColor.z));
			ar(cereal::make_nvp("SkyHorizonColorR", _skyHorizonColor.x));
			ar(cereal::make_nvp("SkyHorizonColorG", _skyHorizonColor.y));
			ar(cereal::make_nvp("SkyHorizonColorB", _skyHorizonColor.z));
		} catch (...) {}
		try { ar(cereal::make_nvp("BaseOpacity", _baseOpacity)); } catch (...) {}
		try { ar(cereal::make_nvp("FresnelPower", _fresnelPower)); } catch (...) {}
		try { ar(cereal::make_nvp("SkyReflectionStrength", _skyReflectionStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("SunSpecularIntensity", _sunSpecularIntensity)); } catch (...) {}
		try { ar(cereal::make_nvp("WaterRoughness", _waterRoughness)); } catch (...) {}
		try { ar(cereal::make_nvp("SubsurfaceStrength", _subsurfaceStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("FoamThreshold", _foamThreshold)); } catch (...) {}
		try { ar(cereal::make_nvp("FoamStrength", _foamStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("FoamPatternScale", _foamPatternScale)); } catch (...) {}
		try { ar(cereal::make_nvp("UseScreenSpaceShoreline", _useScreenSpaceShoreline)); } catch (...) {}
		try { ar(cereal::make_nvp("SyncWithProceduralTerrain", _syncWithProceduralTerrain)); } catch (...) {}
		try { ar(cereal::make_nvp("ShoreFadeDistance", _shoreFadeDistance)); } catch (...) {}
		try { ar(cereal::make_nvp("ShoreFoamWidth", _shoreFoamWidth)); } catch (...) {}
		try { ar(cereal::make_nvp("WriteDepth", _writeDepth)); } catch (...) {}
		try { ar(cereal::make_nvp("EnableWaterPhysics", _enableWaterPhysics)); } catch (...) {}
		try { ar(cereal::make_nvp("WaterVolumeDepth", _waterVolumeDepth)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidBuoyancyMultiplier", _fluidBuoyancyMultiplier)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidDragCoefficient", _fluidDragCoefficient)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidAngularDrag", _fluidAngularDrag)); } catch (...) {}
		try { ar(cereal::make_nvp("BuoyancyTorqueScale", _buoyancyTorqueScale)); } catch (...) {}
		try { ar(cereal::make_nvp("RiverCurrentSpeed", _riverCurrentSpeed)); } catch (...) {}
		try { ar(cereal::make_nvp("UnderwaterCurrentScale", _underwaterCurrentScale)); } catch (...) {}
		try { ar(cereal::make_nvp("WaveDriftStrength", _waveDriftStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("CurrentTorqueScale", _currentTorqueScale)); } catch (...) {}
		try { ar(cereal::make_nvp("FlowTurbulence", _flowTurbulence)); } catch (...) {}
		try { ar(cereal::make_nvp("EnableFluidWaveSim", _enableFluidWaveSim)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidWaveSpeed", _fluidWaveSpeed)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidWaveDamping", _fluidWaveDamping)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidInteractionStrength", _fluidInteractionStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidMaxWaveHeight", _fluidMaxWaveHeight)); } catch (...) {}
		try { ar(cereal::make_nvp("FluidWaveFlowStrength", _fluidWaveFlowStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("AdvectFluidWavesByCurrent", _advectFluidWavesByCurrent)); } catch (...) {}
	}
};

#endif // !_WATER_FIELD_H_
