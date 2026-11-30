//=====================================================================================
// WaterField.h
// Author: KTEngine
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

	// CPU Mesh & GPU Buffers
	std::vector<Vertex>            _vertices;
	std::vector<unsigned int>      _indices;
	std::unique_ptr<VERTEX_BUFFER> _vertexBuffer;
	std::unique_ptr<INDEX_BUFFER>  _indexBuffer;
	unsigned int                   _indexCount = 0;

	// Tracking for automatic ProceduralMesh terrain depth synchronization
	uint32_t _lastSyncedTerrainRevision = 0;
	XMFLOAT3 _lastSyncedOwnerPos        = { 0.0f, 0.0f, 0.0f };
	XMFLOAT3 _lastSyncedOwnerScale      = { 1.0f, 1.0f, 1.0f };

	void UpdateTerrainDepthBake(bool uploadIfChanged);
	void UploadBuffersToGPU();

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

	// Evaluates the analytical wave surface world Y height at (worldX, worldZ) at current _time (for buoyancy / gameplay)
	float SampleWaterHeightAtWorldXZ(float worldX, float worldZ) const;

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
	}
};

#endif // !_WATER_FIELD_H_
