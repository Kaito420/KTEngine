//=====================================================================================
// ProceduralMesh.h
// Author: KTEngine
// Description: Base & Field Procedural Mesh Component.
//              Defaults to a subdivided Flat Plane and supports PNG Displacement Mapping,
//              3D/2D Procedural Noise (Perlin FBM / Ridged / Terrace), and virtual hooks
//              for derived procedural field classes. Fully integrated with ColliderMesh.
//=====================================================================================

#ifndef _PROCEDURAL_MESH_H_
#define _PROCEDURAL_MESH_H_

#include "Component.h"
#include "Renderer.h"
#include "ktvector.hpp"
#include <vector>
#include <string>
#include <cstdint>
#include <cereal/types/base_class.hpp>
#include <cereal/types/polymorphic.hpp>
#include <cereal/types/string.hpp>

class ProceduralMesh : public Component {
	friend class cereal::access;

public:
	enum class GeneratorMode : int {
		FlatPlane           = 0, // Default flat subdivided plane
		DisplacementMap     = 1, // Height driven by attached PNG/TGA/DDS grayscale luminance
		ProceduralNoise     = 2, // Height driven by mathematical noise (Perlin FBM / Ridged / Terrace)
		CombinedMapAndNoise = 3  // Macro PNG Displacement + Micro Procedural Noise
	};

	enum class NoiseType : int {
		PerlinFBM         = 0,
		RidgedMountains   = 1,
		TerracedField     = 2,
		SineWaveRipples   = 3
	};

	enum class DetailMode : int {
		None          = 0,
		IsotropicGrit = 1, // Fine soil/grassland surface irregularities
		WindRipples   = 2, // Directional sand dune / desert wind ripples
		SlopeErosion  = 3  // Steep slope water/talus erosion ridges
	};

protected:
	// Base Grid / Plane Dimensions
	float _width     = 1.0f;
	float _depth     = 1.0f;
	int   _segmentsX = 32;
	int   _segmentsZ = 32;

	// Generation Mode
	int _generatorMode = static_cast<int>(GeneratorMode::FlatPlane);

	// Displacement Map (PNG / TGA / DDS) Parameters
	std::string _displacementMapPath = "";
	const TEXTURE* _displacementPreviewTex = nullptr;
	std::vector<float> _dispPixels; // Normalized [0..1] luminance cache on CPU
	int   _dispWidth  = 0;
	int   _dispHeight = 0;

	float _displacementScale    = 0.5f;
	float _displacementMidpoint = 0.0f; // 0.0 = black is base, 0.5 = mid-gray is base
	bool  _invertDisplacement   = false;
	int   _dispSmoothRadius     = 1;    // 0 = bilinear only, 1..4 = box/gaussian smoothing
	XMFLOAT2 _dispTiling        = { 1.0f, 1.0f };
	XMFLOAT2 _dispOffset        = { 0.0f, 0.0f };

	// Procedural Noise Parameters
	int   _noiseType        = static_cast<int>(NoiseType::PerlinFBM);
	float _noiseAmplitude   = 0.35f;
	float _noiseFrequency   = 3.0f;
	int   _noiseOctaves     = 4;
	float _noisePersistence = 0.5f;
	float _noiseLacunarity  = 2.0f;
	int   _noiseSeed        = 1337;
	float _terraceSteps     = 6.0f;
	bool  _useIslandFalloff = false;
	float _falloffStrength  = 1.5f;

	// Normal & UV Mapping Controls
	// _normalMode: 0 = Smooth Sobel 8-Neighbor (Terrain Recommended), 1 = Area-Weighted Triangle, 2 = Flat / Faceted
	int   _normalMode     = 0;
	float _normalStrength = 1.0f;

	// _uvMode: 0 = Normalized [0..1] (Whole Field), 1 = Per Grid Quad (1 Tile per Quad), 2 = Local Metric Size
	int      _uvMode       = 0;
	float    _uvQuadStep   = 1.0f; // Quads per UV repeat in Per-Quad mode (1.0 = 1 tile per quad)
	XMFLOAT2 _meshUvTiling = { 1.0f, 1.0f };

	// Plan B: Secondary Surface Detail Layer (Mesh-level fine terrain relief + analytical sub-vertex normal)
	int   _detailMode      = static_cast<int>(DetailMode::None);
	float _detailAmplitude = 0.025f;
	float _detailFrequency = 18.0f;
	float _detailWindAngle = 35.0f; // Degrees for directional wind ripples
	float _detailSlopeBias = 0.0f;  // -1 = prefer flat plains, 0 = uniform, +1 = prefer steep slopes

	// Plan A: Shader-level Per-Pixel 3D Micro-Surface Grain Bump (Evaluated in GeometryPS.hlsl)
	float _microGrainStrength   = 0.45f; // 0 = off, 0.3..1.5 = fine terrain micro-grain bump
	float _microGrainDensity    = 24.0f; // Spatial frequency in local/world space
	float _microGrainAnisotropy = 0.0f;  // -1 = vertical erosion, 0 = isotropic grit/sand, +1 = horizontal strata/ripples

	// Plan C: Customizable 4-Layer Terrain Vertex Coloring (Height / Slope / Cavity)
	bool     _useTerrainColorLayers = false;
	XMFLOAT3 _colorLowValley        = { 0.24f, 0.22f, 0.18f }; // Valley / Lowland / Wet Sand
	XMFLOAT3 _colorFlatBase         = { 0.34f, 0.46f, 0.24f }; // Plains / Grass / Dry Sand
	XMFLOAT3 _colorSteepSlope       = { 0.42f, 0.39f, 0.35f }; // Cliff / Rock / Exposed Talus
	XMFLOAT3 _colorHighPeak         = { 0.82f, 0.83f, 0.85f }; // Alpine Peak / Snow / Ridge Crest
	float    _colorHeightMin        = -0.25f;
	float    _colorHeightMax        = 0.45f;
	float    _colorSlopeStart       = 0.12f;
	float    _colorSlopeFull        = 0.48f;
	float    _colorCavityStrength   = 0.35f;

	// CPU Mesh Data (Shared with ColliderMesh)
	std::vector<Vertex>       _vertices;
	std::vector<unsigned int> _indices;
	uint32_t                  _meshRevision = 0;

	// GPU Buffers
	std::unique_ptr<VERTEX_BUFFER> _vertexBuffer;
	std::unique_ptr<INDEX_BUFFER>  _indexBuffer;
	unsigned int _indexCount = 0;

	// Internal Helpers
	bool LoadDisplacementMapCPU(const std::string& path);
	float SampleDisplacementBilinear(float u, float v) const;
	float SampleDisplacementFiltered(float u, float v) const;
	float EvaluateNoiseHeight(float u, float v) const;
	float EvaluateMacroHeightOnly(float normU, float normV) const;
	float EvaluateDetailLayer(float normU, float normV, float macroSlopeFactor) const;
	void RecalculateNormals();
	void EvaluateTerrainVertexColors();
	void UploadBuffersToGPU();

	// Virtual extension hooks for derived Procedural Field classes
	virtual float EvaluateHeightAt(float normU, float normV, float localX, float localZ) const;
	virtual void OnPostGenerateVertices(std::vector<Vertex>& vertices, int vertsX, int vertsZ) {}

public:
	ProceduralMesh() = default;
	virtual ~ProceduralMesh() = default;

	void Awake() override;
	void OnDestroy() override;
	void Update() override;
	void Render() const override;
	void ShowUI() override;

	std::string GetComponentName() override { return "ProceduralMesh"; }

	// Core Rebuild API
	void RebuildMesh();
	bool SetDisplacementMapPath(const std::string& path);
	const std::string& GetDisplacementMapPath() const { return _displacementMapPath; }

	// Accessors for ColliderMesh & Gameplay
	const std::vector<Vertex>& GetVertices() const { return _vertices; }
	const std::vector<unsigned int>& GetIndices() const { return _indices; }
	uint32_t GetMeshRevision() const { return _meshRevision; }
	int GetSegmentsX() const { return _segmentsX; }
	int GetSegmentsZ() const { return _segmentsZ; }
	float GetWidth() const { return _width; }
	float GetDepth() const { return _depth; }
	int GetGeneratorMode() const { return _generatorMode; }
	void SetGeneratorMode(int mode) { _generatorMode = mode; RebuildMesh(); }

	// Samples the interpolated mesh height in local space at (localX, localZ)
	float SampleHeightAtLocalXZ(float localX, float localZ) const;

	template <class Archive>
	void serialize(Archive& ar) {
		ar(cereal::base_class<Component>(this));
		try { ar(cereal::make_nvp("Width", _width)); } catch (...) {}
		try { ar(cereal::make_nvp("Depth", _depth)); } catch (...) {}
		try { ar(cereal::make_nvp("SegmentsX", _segmentsX)); } catch (...) {}
		try { ar(cereal::make_nvp("SegmentsZ", _segmentsZ)); } catch (...) {}
		try { ar(cereal::make_nvp("GeneratorMode", _generatorMode)); } catch (...) {}
		try { ar(cereal::make_nvp("DisplacementMapPath", _displacementMapPath)); } catch (...) {}
		try { ar(cereal::make_nvp("DisplacementScale", _displacementScale)); } catch (...) {}
		try { ar(cereal::make_nvp("DisplacementMidpoint", _displacementMidpoint)); } catch (...) {}
		try { ar(cereal::make_nvp("InvertDisplacement", _invertDisplacement)); } catch (...) {}
		try { ar(cereal::make_nvp("DispSmoothRadius", _dispSmoothRadius)); } catch (...) {}
		try {
			ar(cereal::make_nvp("DispTilingX", _dispTiling.x));
			ar(cereal::make_nvp("DispTilingY", _dispTiling.y));
			ar(cereal::make_nvp("DispOffsetX", _dispOffset.x));
			ar(cereal::make_nvp("DispOffsetY", _dispOffset.y));
		} catch (...) {}
		try { ar(cereal::make_nvp("NoiseType", _noiseType)); } catch (...) {}
		try { ar(cereal::make_nvp("NoiseAmplitude", _noiseAmplitude)); } catch (...) {}
		try { ar(cereal::make_nvp("NoiseFrequency", _noiseFrequency)); } catch (...) {}
		try { ar(cereal::make_nvp("NoiseOctaves", _noiseOctaves)); } catch (...) {}
		try { ar(cereal::make_nvp("NoisePersistence", _noisePersistence)); } catch (...) {}
		try { ar(cereal::make_nvp("NoiseLacunarity", _noiseLacunarity)); } catch (...) {}
		try { ar(cereal::make_nvp("NoiseSeed", _noiseSeed)); } catch (...) {}
		try { ar(cereal::make_nvp("TerraceSteps", _terraceSteps)); } catch (...) {}
		try { ar(cereal::make_nvp("UseIslandFalloff", _useIslandFalloff)); } catch (...) {}
		try { ar(cereal::make_nvp("FalloffStrength", _falloffStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("NormalMode", _normalMode)); } catch (...) {}
		try { ar(cereal::make_nvp("NormalStrength", _normalStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("UVMode", _uvMode)); } catch (...) {}
		try { ar(cereal::make_nvp("UVQuadStep", _uvQuadStep)); } catch (...) {}
		try {
			ar(cereal::make_nvp("MeshUVTilingX", _meshUvTiling.x));
			ar(cereal::make_nvp("MeshUVTilingY", _meshUvTiling.y));
		} catch (...) {}
		try { ar(cereal::make_nvp("DetailMode", _detailMode)); } catch (...) {}
		try { ar(cereal::make_nvp("DetailAmplitude", _detailAmplitude)); } catch (...) {}
		try { ar(cereal::make_nvp("DetailFrequency", _detailFrequency)); } catch (...) {}
		try { ar(cereal::make_nvp("DetailWindAngle", _detailWindAngle)); } catch (...) {}
		try { ar(cereal::make_nvp("DetailSlopeBias", _detailSlopeBias)); } catch (...) {}
		try { ar(cereal::make_nvp("MicroGrainStrength", _microGrainStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("MicroGrainDensity", _microGrainDensity)); } catch (...) {}
		try { ar(cereal::make_nvp("MicroGrainAnisotropy", _microGrainAnisotropy)); } catch (...) {}
		try { ar(cereal::make_nvp("UseTerrainColorLayers", _useTerrainColorLayers)); } catch (...) {}
		try {
			ar(cereal::make_nvp("ColorLowValleyR", _colorLowValley.x));
			ar(cereal::make_nvp("ColorLowValleyG", _colorLowValley.y));
			ar(cereal::make_nvp("ColorLowValleyB", _colorLowValley.z));
			ar(cereal::make_nvp("ColorFlatBaseR", _colorFlatBase.x));
			ar(cereal::make_nvp("ColorFlatBaseG", _colorFlatBase.y));
			ar(cereal::make_nvp("ColorFlatBaseB", _colorFlatBase.z));
			ar(cereal::make_nvp("ColorSteepSlopeR", _colorSteepSlope.x));
			ar(cereal::make_nvp("ColorSteepSlopeG", _colorSteepSlope.y));
			ar(cereal::make_nvp("ColorSteepSlopeB", _colorSteepSlope.z));
			ar(cereal::make_nvp("ColorHighPeakR", _colorHighPeak.x));
			ar(cereal::make_nvp("ColorHighPeakG", _colorHighPeak.y));
			ar(cereal::make_nvp("ColorHighPeakB", _colorHighPeak.z));
		} catch (...) {}
		try { ar(cereal::make_nvp("ColorHeightMin", _colorHeightMin)); } catch (...) {}
		try { ar(cereal::make_nvp("ColorHeightMax", _colorHeightMax)); } catch (...) {}
		try { ar(cereal::make_nvp("ColorSlopeStart", _colorSlopeStart)); } catch (...) {}
		try { ar(cereal::make_nvp("ColorSlopeFull", _colorSlopeFull)); } catch (...) {}
		try { ar(cereal::make_nvp("ColorCavityStrength", _colorCavityStrength)); } catch (...) {}
	}
};

#endif // !_PROCEDURAL_MESH_H_
