//=====================================================================================
// ProceduralMesh.cpp
// Author: KTEngine
// Description: Implementation of ProceduralMesh (Subdivided Plane, PNG Displacement
//              Mapping, Procedural Noise Field, and ColliderMesh synchronization).
//=====================================================================================

#include "ProceduralMesh.h"
#include "GameObject.h"
#include "Shader.h"
#include "ShaderManager.h"
#include "Texture.h"
#include "Collider.h"
#include "Manager.h"
#include "Profiler.h"
#include "imgui.h"
#include <DirectXTex.h>
#include <filesystem>
#include <algorithm>
#include <cmath>
#include <deque>

namespace {
	// Keep retired GPU buffers alive across frames when sliders are dragged in ImGui
	static std::deque<std::unique_ptr<VERTEX_BUFFER>> s_retiredVBs;
	static std::deque<std::unique_ptr<INDEX_BUFFER>>  s_retiredIBs;

	void RetireBuffers(std::unique_ptr<VERTEX_BUFFER>& vb, std::unique_ptr<INDEX_BUFFER>& ib) {
		if (vb) {
			s_retiredVBs.push_back(std::move(vb));
			while (s_retiredVBs.size() > 24) {
				s_retiredVBs.pop_front();
			}
		}
		if (ib) {
			s_retiredIBs.push_back(std::move(ib));
			while (s_retiredIBs.size() > 24) {
				s_retiredIBs.pop_front();
			}
		}
	}

	float FadePerlin(float t) {
		return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
	}

	float Hash2D(int x, int y, int seed) {
		uint32_t h = static_cast<uint32_t>(x) * 374761393u
		           + static_cast<uint32_t>(y) * 668265263u
		           + static_cast<uint32_t>(seed) * 1442695041u;
		h = (h ^ (h >> 13u)) * 1274126177u;
		h = h ^ (h >> 16u);
		return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x00FFFFFFu);
	}

	float GradientNoise2D(float x, float y, int seed) {
		int ix = static_cast<int>(std::floor(x));
		int iy = static_cast<int>(std::floor(y));
		float fx = x - static_cast<float>(ix);
		float fy = y - static_cast<float>(iy);

		float u = FadePerlin(fx);
		float v = FadePerlin(fy);

		auto gradDot = [&](int gx, int gy, float dx, float dy) -> float {
			float angle = Hash2D(gx, gy, seed) * 6.283185307f;
			return std::cos(angle) * dx + std::sin(angle) * dy;
		};

		float n00 = gradDot(ix,     iy,     fx,        fy);
		float n10 = gradDot(ix + 1, iy,     fx - 1.0f, fy);
		float n01 = gradDot(ix,     iy + 1, fx,        fy - 1.0f);
		float n11 = gradDot(ix + 1, iy + 1, fx - 1.0f, fy - 1.0f);

		float nx0 = n00 + (n10 - n00) * u;
		float nx1 = n01 + (n11 - n01) * u;
		return (nx0 + (nx1 - nx0) * v) * 0.7071f + 0.5f;
	}

	std::vector<std::string> GetProjectTextureFiles() {
		std::vector<std::string> files;
		namespace fs = std::filesystem;
		if (fs::exists("asset") && fs::is_directory("asset")) {
			std::error_code ec;
			for (const auto& entry : fs::recursive_directory_iterator("asset", fs::directory_options::skip_permission_denied, ec)) {
				if (entry.is_regular_file()) {
					std::string ext = entry.path().extension().string();
					std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
					if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".dds" || ext == ".bmp") {
						files.push_back(entry.path().generic_string());
					}
				}
			}
		}
		std::sort(files.begin(), files.end());
		return files;
	}
}

void ProceduralMesh::Awake() {
	_executeInEditor = true;
	if (!_displacementMapPath.empty()) {
		LoadDisplacementMapCPU(_displacementMapPath);
	}
	RebuildMesh();
}

void ProceduralMesh::OnDestroy() {
	RetireBuffers(_vertexBuffer, _indexBuffer);
	_indexCount = 0;
}

void ProceduralMesh::Update() {
	if (_vertices.empty() || !_vertexBuffer || !_indexBuffer) {
		RebuildMesh();
	}
}

bool ProceduralMesh::SetDisplacementMapPath(const std::string& path) {
	_displacementMapPath = path;
	if (_displacementMapPath.empty()) {
		_dispPixels.clear();
		_dispWidth = 0;
		_dispHeight = 0;
		_displacementPreviewTex = nullptr;
		RebuildMesh();
		return true;
	}

	bool ok = LoadDisplacementMapCPU(_displacementMapPath);
	RebuildMesh();
	return ok;
}

bool ProceduralMesh::LoadDisplacementMapCPU(const std::string& path) {
	_dispPixels.clear();
	_dispWidth = 0;
	_dispHeight = 0;
	_displacementPreviewTex = nullptr;

	if (path.empty()) return false;

	namespace fs = std::filesystem;
	std::string resolvedPath = path;
	std::replace(resolvedPath.begin(), resolvedPath.end(), '\\', '/');

	if (!fs::is_regular_file(resolvedPath)) {
		std::string filename = fs::path(resolvedPath).filename().string();
		std::vector<std::string> searchDirs = { "asset/texture", "asset/model", "asset" };
		bool found = false;
		for (const auto& dir : searchDirs) {
			if (fs::exists(dir) && fs::is_directory(dir)) {
				std::error_code ec;
				for (const auto& entry : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
					if (entry.is_regular_file() && entry.path().filename().string() == filename) {
						resolvedPath = entry.path().generic_string();
						found = true;
						break;
					}
				}
			}
			if (found) break;
		}
		if (!found) return false;
	}

	_displacementPreviewTex = Texture::Load(resolvedPath.c_str());

	DirectX::TexMetadata metadata = {};
	DirectX::ScratchImage rawImage;
	std::wstring wPath = fs::path(resolvedPath).wstring();
	std::string ext = fs::path(resolvedPath).extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

	HRESULT hr = E_FAIL;
	if (ext == ".tga") {
		hr = DirectX::LoadFromTGAFile(wPath.c_str(), &metadata, rawImage);
	} else if (ext == ".dds") {
		hr = DirectX::LoadFromDDSFile(wPath.c_str(), DirectX::DDS_FLAGS_NONE, &metadata, rawImage);
	} else {
		hr = DirectX::LoadFromWICFile(wPath.c_str(), DirectX::WIC_FLAGS_NONE, &metadata, rawImage);
	}
	if (FAILED(hr) || rawImage.GetImageCount() == 0) {
		return false;
	}

	const DirectX::Image* srcImg = rawImage.GetImage(0, 0, 0);
	DirectX::ScratchImage convertedImage;
	if (srcImg->format != DXGI_FORMAT_R8G8B8A8_UNORM && srcImg->format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
		hr = DirectX::Convert(
			*srcImg,
			DXGI_FORMAT_R8G8B8A8_UNORM,
			DirectX::TEX_FILTER_DEFAULT,
			DirectX::TEX_THRESHOLD_DEFAULT,
			convertedImage
		);
		if (FAILED(hr)) return false;
		srcImg = convertedImage.GetImage(0, 0, 0);
	}
	if (!srcImg || !srcImg->pixels) return false;

	_dispWidth  = static_cast<int>(srcImg->width);
	_dispHeight = static_cast<int>(srcImg->height);
	_dispPixels.resize(static_cast<size_t>(_dispWidth) * _dispHeight, 0.0f);

	for (int y = 0; y < _dispHeight; ++y) {
		const uint8_t* row = srcImg->pixels + y * srcImg->rowPitch;
		for (int x = 0; x < _dispWidth; ++x) {
			float r = static_cast<float>(row[x * 4 + 0]) / 255.0f;
			float g = static_cast<float>(row[x * 4 + 1]) / 255.0f;
			float b = static_cast<float>(row[x * 4 + 2]) / 255.0f;
			// Perceived luminance (Rec.709)
			float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
			_dispPixels[static_cast<size_t>(y) * _dispWidth + x] = lum;
		}
	}

	return true;
}

float ProceduralMesh::SampleDisplacementBilinear(float u, float v) const {
	if (_dispPixels.empty() || _dispWidth <= 0 || _dispHeight <= 0) {
		return 0.0f;
	}

	// Wrap UV into [0, 1)
	float wu = u - std::floor(u);
	float wv = v - std::floor(v);

	float fx = wu * static_cast<float>(_dispWidth  - 1);
	float fy = wv * static_cast<float>(_dispHeight - 1);

	int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, _dispWidth  - 1);
	int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, _dispHeight - 1);
	int x1 = (std::min)(x0 + 1, _dispWidth  - 1);
	int y1 = (std::min)(y0 + 1, _dispHeight - 1);

	float tx = fx - static_cast<float>(x0);
	float ty = fy - static_cast<float>(y0);

	float h00 = _dispPixels[static_cast<size_t>(y0) * _dispWidth + x0];
	float h10 = _dispPixels[static_cast<size_t>(y0) * _dispWidth + x1];
	float h01 = _dispPixels[static_cast<size_t>(y1) * _dispWidth + x0];
	float h11 = _dispPixels[static_cast<size_t>(y1) * _dispWidth + x1];

	float hx0 = h00 + (h10 - h00) * tx;
	float hx1 = h01 + (h11 - h01) * tx;
	return hx0 + (hx1 - hx0) * ty;
}

float ProceduralMesh::SampleDisplacementFiltered(float u, float v) const {
	if (_dispPixels.empty() || _dispWidth <= 0 || _dispHeight <= 0) {
		return 0.0f;
	}

	float su = u * _dispTiling.x + _dispOffset.x;
	float sv = v * _dispTiling.y + _dispOffset.y;

	int radius = std::clamp(_dispSmoothRadius, 0, 4);
	float val = 0.0f;
	if (radius <= 0) {
		val = SampleDisplacementBilinear(su, sv);
	} else {
		float du = 1.0f / static_cast<float>((std::max)(1, _dispWidth));
		float dv = 1.0f / static_cast<float>((std::max)(1, _dispHeight));
		float sum = 0.0f;
		float weightSum = 0.0f;
		for (int dy = -radius; dy <= radius; ++dy) {
			for (int dx = -radius; dx <= radius; ++dx) {
				float w = 1.0f / (1.0f + static_cast<float>(dx * dx + dy * dy));
				sum += SampleDisplacementBilinear(su + dx * du, sv + dy * dv) * w;
				weightSum += w;
			}
		}
		val = (weightSum > 0.0f) ? (sum / weightSum) : 0.0f;
	}

	if (_invertDisplacement) {
		val = 1.0f - val;
	}

	return (val - _displacementMidpoint) * _displacementScale;
}

float ProceduralMesh::EvaluateNoiseHeight(float u, float v) const {
	int octs = std::clamp(_noiseOctaves, 1, 8);
	float freq = (std::max)(0.01f, _noiseFrequency);
	float amp = 1.0f;
	float total = 0.0f;
	float norm = 0.0f;

	if (_noiseType == static_cast<int>(NoiseType::SineWaveRipples)) {
		float cx = (u - 0.5f) * freq * 6.2831853f;
		float cz = (v - 0.5f) * freq * 6.2831853f;
		float r  = std::sqrt(cx * cx + cz * cz);
		float wave = std::sin(cx) * std::cos(cz) * 0.5f + std::sin(r) * 0.5f;
		return wave * _noiseAmplitude;
	}

	for (int i = 0; i < octs; ++i) {
		float n = GradientNoise2D(u * freq, v * freq, _noiseSeed + i * 101);
		if (_noiseType == static_cast<int>(NoiseType::RidgedMountains)) {
			n = 1.0f - std::fabs(n * 2.0f - 1.0f);
			n = n * n;
		}
		total += n * amp;
		norm  += amp;
		amp   *= _noisePersistence;
		freq  *= _noiseLacunarity;
	}

	float h = (norm > 0.0f) ? (total / norm) : 0.0f;

	if (_noiseType == static_cast<int>(NoiseType::TerracedField)) {
		float steps = (std::max)(1.0f, _terraceSteps);
		float scaled = h * steps;
		float fl = std::floor(scaled);
		float fr = scaled - fl;
		// Smooth terrace edge
		float smoothEdge = std::clamp((fr - 0.7f) / 0.3f, 0.0f, 1.0f);
		smoothEdge = smoothEdge * smoothEdge * (3.0f - 2.0f * smoothEdge);
		h = (fl + smoothEdge) / steps;
	}

	// Center around [-0.5, +0.5] for PerlinFBM, or [0, 1] for Ridged/Terrace
	if (_noiseType == static_cast<int>(NoiseType::PerlinFBM)) {
		h = (h - 0.5f) * 2.0f;
	}

	return h * _noiseAmplitude;
}

float ProceduralMesh::EvaluateMacroHeightOnly(float normU, float normV) const {
	GeneratorMode mode = static_cast<GeneratorMode>(_generatorMode);
	if (mode == GeneratorMode::FlatPlane) {
		return 0.0f;
	}

	float height = 0.0f;
	if (mode == GeneratorMode::DisplacementMap || mode == GeneratorMode::CombinedMapAndNoise) {
		height += SampleDisplacementFiltered(normU, normV);
	}
	if (mode == GeneratorMode::ProceduralNoise || mode == GeneratorMode::CombinedMapAndNoise) {
		height += EvaluateNoiseHeight(normU, normV);
	}

	if (_useIslandFalloff) {
		float dx = (normU - 0.5f) * 2.0f;
		float dz = (normV - 0.5f) * 2.0f;
		float dist = (std::min)(1.0f, std::sqrt(dx * dx + dz * dz));
		float falloff = 1.0f - std::pow(dist, (std::max)(0.1f, _falloffStrength));
		falloff = falloff * falloff * (3.0f - 2.0f * falloff);
		height *= falloff;
	}

	return height;
}

float ProceduralMesh::EvaluateDetailLayer(float normU, float normV, float macroSlopeFactor) const {
	DetailMode dMode = static_cast<DetailMode>(_detailMode);
	if (dMode == DetailMode::None || std::fabs(_detailAmplitude) < 1e-6f) {
		return 0.0f;
	}

	float freq = (std::max)(0.5f, _detailFrequency);
	int seedBase = _noiseSeed + 7919;
	float detailVal = 0.0f;

	if (dMode == DetailMode::IsotropicGrit) {
		// Multi-octave fine soil / grassland / rocky grit
		float n0 = GradientNoise2D(normU * freq,        normV * freq,        seedBase) * 2.0f - 1.0f;
		float n1 = GradientNoise2D(normU * freq * 2.1f, normV * freq * 2.1f, seedBase + 101) * 2.0f - 1.0f;
		float n2 = GradientNoise2D(normU * freq * 4.3f, normV * freq * 4.3f, seedBase + 202) * 2.0f - 1.0f;
		detailVal = n0 * 0.55f + n1 * 0.30f + n2 * 0.15f;
	} else if (dMode == DetailMode::WindRipples) {
		// Directional Desert / Sand Dune Wind Ripples with organic phase warp
		float rad = _detailWindAngle * (3.1415926535f / 180.0f);
		float dirU = std::cos(rad);
		float dirV = std::sin(rad);
		float crossU = -dirV;
		float crossV =  dirU;

		float along = normU * dirU + normV * dirV;
		float across = normU * crossU + normV * crossV;

		float warp = (GradientNoise2D(along * freq * 0.25f, across * freq * 0.18f, seedBase) - 0.5f) * 0.85f;
		float phase = (along * freq + warp) * 6.283185307f;
		// Asymmetric sharp-crest sand ripple profile
		float s = std::sin(phase);
		float ripple = 1.0f - std::fabs(s);
		ripple = ripple * ripple * 2.0f - 0.85f;
		float fineGrit = (GradientNoise2D(normU * freq * 2.5f, normV * freq * 2.5f, seedBase + 303) - 0.5f) * 0.35f;
		detailVal = ripple * 0.8f + fineGrit;
	} else if (dMode == DetailMode::SlopeErosion) {
		// Mountain / Canyon Slope Erosion Ridges & gullies
		float warpU = (GradientNoise2D(normU * freq * 0.45f, normV * freq * 0.45f, seedBase) - 0.5f) * 0.35f;
		float warpV = (GradientNoise2D(normU * freq * 0.45f, normV * freq * 0.45f, seedBase + 55) - 0.5f) * 0.35f;

		float r0 = 1.0f - std::fabs(GradientNoise2D((normU + warpU) * freq, (normV + warpV) * freq, seedBase + 111) * 2.0f - 1.0f);
		float r1 = 1.0f - std::fabs(GradientNoise2D((normU - warpV) * freq * 2.2f, (normV + warpU) * freq * 2.2f, seedBase + 222) * 2.0f - 1.0f);
		detailVal = (r0 * r0 * 0.65f + r1 * r1 * 0.35f) * 2.0f - 1.0f;
	}

	// Slope masking based on _detailSlopeBias (-1 = flat areas only, 0 = everywhere, +1 = steep slopes only)
	float slopeMask = 1.0f;
	float clampedSlope = std::clamp(macroSlopeFactor, 0.0f, 1.0f);
	if (_detailSlopeBias > 0.01f) {
		slopeMask = (1.0f - _detailSlopeBias) + _detailSlopeBias * std::pow(clampedSlope, 0.75f);
	} else if (_detailSlopeBias < -0.01f) {
		float flatBias = -_detailSlopeBias;
		slopeMask = (1.0f - flatBias) + flatBias * (1.0f - std::pow(clampedSlope, 0.75f));
	}

	return detailVal * _detailAmplitude * slopeMask;
}

float ProceduralMesh::EvaluateHeightAt(float normU, float normV, float localX, float localZ) const {
	(void)localX;
	(void)localZ;

	float macroH = EvaluateMacroHeightOnly(normU, normV);

	DetailMode dMode = static_cast<DetailMode>(_detailMode);
	if (dMode == DetailMode::None || std::fabs(_detailAmplitude) < 1e-6f) {
		return macroH;
	}

	// Estimate local macro slope factor [0..1] for slope-aware detail modulation
	float eps = 0.004f;
	float hR = EvaluateMacroHeightOnly(std::clamp(normU + eps, 0.0f, 1.0f), normV);
	float hL = EvaluateMacroHeightOnly(std::clamp(normU - eps, 0.0f, 1.0f), normV);
	float hD = EvaluateMacroHeightOnly(normU, std::clamp(normV + eps, 0.0f, 1.0f));
	float hU = EvaluateMacroHeightOnly(normU, std::clamp(normV - eps, 0.0f, 1.0f));

	float dHdu = (hR - hL) / (2.0f * eps * (std::max)(0.1f, _width));
	float dHdv = (hD - hU) / (2.0f * eps * (std::max)(0.1f, _depth));
	float gradMag = std::sqrt(dHdu * dHdu + dHdv * dHdv);
	float macroSlopeFactor = std::clamp(gradMag / (1.0f + gradMag), 0.0f, 1.0f);

	return macroH + EvaluateDetailLayer(normU, normV, macroSlopeFactor);
}

void ProceduralMesh::RecalculateNormals() {
	int vertsX = _segmentsX + 1;
	int vertsZ = _segmentsZ + 1;
	float strength = (std::max)(0.01f, _normalStrength);

	// Mode 0: Smooth 8-Neighbor Sobel Height-Gradient Normals (Eliminates diagonal triangle bias on ridges/valleys)
	if (_normalMode == 0 && static_cast<int>(_vertices.size()) == vertsX * vertsZ) {
		float stepX = (std::max)(1e-5f, _width / static_cast<float>(_segmentsX));
		float stepZ = (std::max)(1e-5f, _depth / static_cast<float>(_segmentsZ));

		auto getH = [&](int ix, int iz) -> float {
			int cx = std::clamp(ix, 0, vertsX - 1);
			int cz = std::clamp(iz, 0, vertsZ - 1);
			return _vertices[static_cast<size_t>(cz) * vertsX + cx].position.y;
		};

		bool hasSubVertexDetail = (static_cast<DetailMode>(_detailMode) != DetailMode::None) && (std::fabs(_detailAmplitude) > 1e-6f);
		float subEpsU = 0.35f / static_cast<float>((std::max)(1, _segmentsX));
		float subEpsV = 0.35f / static_cast<float>((std::max)(1, _segmentsZ));

		for (int iz = 0; iz < vertsZ; ++iz) {
			float normV = static_cast<float>(iz) / static_cast<float>(_segmentsZ);
			for (int ix = 0; ix < vertsX; ++ix) {
				float normU = static_cast<float>(ix) / static_cast<float>(_segmentsX);

				// Sobel 3x3 kernel across (ix, iz) where +ix = +X and -iz = +Z
				float hTL = getH(ix - 1, iz - 1);
				float hT  = getH(ix,     iz - 1);
				float hTR = getH(ix + 1, iz - 1);
				float hL  = getH(ix - 1, iz);
				float hR  = getH(ix + 1, iz);
				float hBL = getH(ix - 1, iz + 1);
				float hB  = getH(ix,     iz + 1);
				float hBR = getH(ix + 1, iz + 1);

				float dh_dx = ((hTR + 2.0f * hR + hBR) - (hTL + 2.0f * hL + hBL)) / (8.0f * stepX);
				float dh_dz = ((hTL + 2.0f * hT + hTR) - (hBL + 2.0f * hB + hBR)) / (8.0f * stepZ);

				// Sub-vertex analytical detail gradient sampling so high-frequency detail modes produce crisp normal relief
				if (hasSubVertexDetail) {
					float macroGrad = std::sqrt(dh_dx * dh_dx + dh_dz * dh_dz);
					float slopeFactor = std::clamp(macroGrad / (1.0f + macroGrad), 0.0f, 1.0f);
					float dR = EvaluateDetailLayer(std::clamp(normU + subEpsU, 0.0f, 1.0f), normV, slopeFactor);
					float dL = EvaluateDetailLayer(std::clamp(normU - subEpsU, 0.0f, 1.0f), normV, slopeFactor);
					float dT = EvaluateDetailLayer(normU, std::clamp(normV - subEpsV, 0.0f, 1.0f), slopeFactor);
					float dB = EvaluateDetailLayer(normU, std::clamp(normV + subEpsV, 0.0f, 1.0f), slopeFactor);

					float subDx = (dR - dL) / (2.0f * subEpsU * _width);
					float subDz = (dT - dB) / (2.0f * subEpsV * _depth);
					dh_dx += subDx * 0.65f;
					dh_dz += subDz * 0.65f;
				}

				KTVECTOR3 n(-dh_dx * strength, 1.0f, -dh_dz * strength);
				if (n.MagnitudeSqr() > 1e-10f) {
					n = n.Normalize();
				} else {
					n = KTVECTOR3(0.0f, 1.0f, 0.0f);
				}
				_vertices[static_cast<size_t>(iz) * vertsX + ix].normal = XMFLOAT3(n.x, n.y, n.z);
			}
		}
		return;
	}

	// Mode 1 (Area-Weighted Triangle Normals) & Mode 2 (Sharp / Enhanced Triangle Normals)
	for (auto& v : _vertices) {
		v.normal = XMFLOAT3(0.0f, 0.0f, 0.0f);
	}

	size_t triCount = _indices.size() / 3;
	for (size_t t = 0; t < triCount; ++t) {
		unsigned int i0 = _indices[t * 3 + 0];
		unsigned int i1 = _indices[t * 3 + 1];
		unsigned int i2 = _indices[t * 3 + 2];
		if (i0 >= _vertices.size() || i1 >= _vertices.size() || i2 >= _vertices.size()) continue;

		KTVECTOR3 p0(_vertices[i0].position.x, _vertices[i0].position.y, _vertices[i0].position.z);
		KTVECTOR3 p1(_vertices[i1].position.x, _vertices[i1].position.y, _vertices[i1].position.z);
		KTVECTOR3 p2(_vertices[i2].position.x, _vertices[i2].position.y, _vertices[i2].position.z);

		// Area-weighted face normal (Cross in LH coordinate system: (p1 - p0) x (p2 - p0))
		KTVECTOR3 fn = Cross(p1 - p0, p2 - p0);
		if (_normalMode == 2 && fn.MagnitudeSqr() > 1e-10f) {
			fn = fn.Normalize();
		}
		_vertices[i0].normal.x += fn.x; _vertices[i0].normal.y += fn.y; _vertices[i0].normal.z += fn.z;
		_vertices[i1].normal.x += fn.x; _vertices[i1].normal.y += fn.y; _vertices[i1].normal.z += fn.z;
		_vertices[i2].normal.x += fn.x; _vertices[i2].normal.y += fn.y; _vertices[i2].normal.z += fn.z;
	}

	for (auto& v : _vertices) {
		KTVECTOR3 n(v.normal.x * strength, v.normal.y, v.normal.z * strength);
		if (n.MagnitudeSqr() > 1e-10f) {
			n = n.Normalize();
			v.normal = XMFLOAT3(n.x, n.y, n.z);
		} else {
			v.normal = XMFLOAT3(0.0f, 1.0f, 0.0f);
		}
	}
}

void ProceduralMesh::EvaluateTerrainVertexColors() {
	int vertsX = _segmentsX + 1;
	int vertsZ = _segmentsZ + 1;
	if (static_cast<int>(_vertices.size()) != vertsX * vertsZ) return;

	if (!_useTerrainColorLayers) {
		for (auto& v : _vertices) {
			v.color = XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
		}
		return;
	}

	auto getH = [&](int ix, int iz) -> float {
		int cx = std::clamp(ix, 0, vertsX - 1);
		int cz = std::clamp(iz, 0, vertsZ - 1);
		return _vertices[static_cast<size_t>(cz) * vertsX + cx].position.y;
	};

	auto smoothstep01 = [](float edge0, float edge1, float x) -> float {
		float denom = (std::max)(1e-5f, edge1 - edge0);
		float t = std::clamp((x - edge0) / denom, 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};

	auto lerpColor = [](const XMFLOAT3& a, const XMFLOAT3& b, float t) -> XMFLOAT3 {
		return XMFLOAT3(
			a.x + (b.x - a.x) * t,
			a.y + (b.y - a.y) * t,
			a.z + (b.z - a.z) * t
		);
	};

	float hSpan = (std::max)(0.01f, _colorHeightMax - _colorHeightMin);
	float midH  = _colorHeightMin + hSpan * 0.35f;

	for (int iz = 0; iz < vertsZ; ++iz) {
		for (int ix = 0; ix < vertsX; ++ix) {
			Vertex& v = _vertices[static_cast<size_t>(iz) * vertsX + ix];
			float h = v.position.y;

			// 1. Elevation blending: Low Valley -> Flat Base -> High Peak
			float lowToBase = smoothstep01(_colorHeightMin, midH, h);
			float baseToHigh = smoothstep01(midH, _colorHeightMax, h);

			XMFLOAT3 col = lerpColor(_colorLowValley, _colorFlatBase, lowToBase);
			col = lerpColor(col, _colorHighPeak, baseToHigh);

			// 2. Slope blending: Steep slopes reveal rock / cliff / talus layer
			float slope = std::clamp(1.0f - std::fabs(v.normal.y), 0.0f, 1.0f);
			float slopeBlend = smoothstep01(_colorSlopeStart, (std::max)(_colorSlopeStart + 0.01f, _colorSlopeFull), slope);
			col = lerpColor(col, _colorSteepSlope, slopeBlend);

			// 3. Local Curvature / Cavity shading (Concave gullies darken toward valley color, convex ridges brighten slightly)
			if (std::fabs(_colorCavityStrength) > 1e-4f) {
				float avgNeighbors = 0.25f * (getH(ix - 1, iz) + getH(ix + 1, iz) + getH(ix, iz - 1) + getH(ix, iz + 1));
				float laplacian = h - avgNeighbors; // > 0 on ridge crests, < 0 in concave gullies
				float stepScale = (std::max)(0.01f, (_width / static_cast<float>(_segmentsX) + _depth / static_cast<float>(_segmentsZ)) * 0.5f);
				float normCurv = std::clamp((laplacian / stepScale) * 4.0f, -1.0f, 1.0f) * _colorCavityStrength;

				if (normCurv < 0.0f) {
					float gullyT = std::clamp(-normCurv, 0.0f, 0.75f);
					col = lerpColor(col, _colorLowValley, gullyT * 0.55f);
					col.x *= (1.0f - gullyT * 0.28f);
					col.y *= (1.0f - gullyT * 0.28f);
					col.z *= (1.0f - gullyT * 0.28f);
				} else {
					float ridgeT = std::clamp(normCurv, 0.0f, 0.65f);
					col.x = (std::min)(1.0f, col.x * (1.0f + ridgeT * 0.18f));
					col.y = (std::min)(1.0f, col.y * (1.0f + ridgeT * 0.18f));
					col.z = (std::min)(1.0f, col.z * (1.0f + ridgeT * 0.18f));
				}
			}

			v.color = XMFLOAT4(
				std::clamp(col.x, 0.0f, 1.0f),
				std::clamp(col.y, 0.0f, 1.0f),
				std::clamp(col.z, 0.0f, 1.0f),
				1.0f
			);
		}
	}
}

void ProceduralMesh::UploadBuffersToGPU() {
	if (!Renderer::GetDeviceDX12() || _vertices.empty() || _indices.empty()) {
		return;
	}

	RetireBuffers(_vertexBuffer, _indexBuffer);

	_vertexBuffer = Renderer::CreateVertexBuffer(sizeof(Vertex), static_cast<unsigned int>(_vertices.size()));
	if (_vertexBuffer && _vertexBuffer->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_vertexBuffer->Resource->Map(0, nullptr, &data))) {
			memcpy(data, _vertices.data(), sizeof(Vertex) * _vertices.size());
			_vertexBuffer->Resource->Unmap(0, nullptr);
		}
	}

	_indexCount = static_cast<unsigned int>(_indices.size());
	_indexBuffer = Renderer::CreateIndexBuffer(_indexCount);
	if (_indexBuffer && _indexBuffer->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_indexBuffer->Resource->Map(0, nullptr, &data))) {
			memcpy(data, _indices.data(), sizeof(unsigned int) * _indices.size());
			_indexBuffer->Resource->Unmap(0, nullptr);
		}
	}
}

void ProceduralMesh::RebuildMesh() {
	_segmentsX = std::clamp(_segmentsX, 1, 512);
	_segmentsZ = std::clamp(_segmentsZ, 1, 512);
	_width     = (std::max)(0.05f, _width);
	_depth     = (std::max)(0.05f, _depth);

	if ((_generatorMode == static_cast<int>(GeneratorMode::DisplacementMap) ||
	     _generatorMode == static_cast<int>(GeneratorMode::CombinedMapAndNoise)) &&
	    !_displacementMapPath.empty() && _dispPixels.empty()) {
		LoadDisplacementMapCPU(_displacementMapPath);
	}

	int vertsX = _segmentsX + 1;
	int vertsZ = _segmentsZ + 1;

	_vertices.resize(static_cast<size_t>(vertsX) * vertsZ);
	_indices.clear();
	_indices.reserve(static_cast<size_t>(_segmentsX) * _segmentsZ * 6);

	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;
	float quadStep = (std::max)(0.05f, _uvQuadStep);

	for (int iz = 0; iz < vertsZ; ++iz) {
		float v = static_cast<float>(iz) / static_cast<float>(_segmentsZ); // [0..1] from +Z to -Z
		float localZ = halfD - v * _depth;
		for (int ix = 0; ix < vertsX; ++ix) {
			float u = static_cast<float>(ix) / static_cast<float>(_segmentsX); // [0..1] from -X to +X
			float localX = -halfW + u * _width;

			float localY = EvaluateHeightAt(u, v, localX, localZ);

			float texU = u * _meshUvTiling.x;
			float texV = v * _meshUvTiling.y;
			if (_uvMode == 1) {
				// Mode 1: Per Grid Quad (1.0 UV repeat per quadStep quads)
				texU = (static_cast<float>(ix) / quadStep) * _meshUvTiling.x;
				texV = (static_cast<float>(iz) / quadStep) * _meshUvTiling.y;
			} else if (_uvMode == 2) {
				// Mode 2: Local Metric Size (Independent of Subdivision count)
				texU = (localX + halfW) * _meshUvTiling.x;
				texV = (halfD - localZ) * _meshUvTiling.y;
			}

			Vertex& vert = _vertices[static_cast<size_t>(iz) * vertsX + ix];
			vert.position = XMFLOAT3(localX, localY, localZ);
			vert.normal   = XMFLOAT3(0.0f, 1.0f, 0.0f);
			vert.color    = XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
			vert.uv       = XMFLOAT2(texU, texV);
		}
	}

	for (int iz = 0; iz < _segmentsZ; ++iz) {
		for (int ix = 0; ix < _segmentsX; ++ix) {
			unsigned int topLeft     = static_cast<unsigned int>(iz * vertsX + ix);
			unsigned int topRight    = topLeft + 1;
			unsigned int bottomLeft  = static_cast<unsigned int>((iz + 1) * vertsX + ix);
			unsigned int bottomRight = bottomLeft + 1;

			// Alternate quad diagonal split in a checkerboard pattern for symmetric ridge triangulation
			if (((ix + iz) & 1) == 0) {
				_indices.push_back(topLeft);
				_indices.push_back(topRight);
				_indices.push_back(bottomLeft);

				_indices.push_back(bottomLeft);
				_indices.push_back(topRight);
				_indices.push_back(bottomRight);
			} else {
				_indices.push_back(topLeft);
				_indices.push_back(topRight);
				_indices.push_back(bottomRight);

				_indices.push_back(topLeft);
				_indices.push_back(bottomRight);
				_indices.push_back(bottomLeft);
			}
		}
	}

	RecalculateNormals();
	EvaluateTerrainVertexColors();
	OnPostGenerateVertices(_vertices, vertsX, vertsZ);
	UploadBuffersToGPU();

	_meshRevision++;

	// Notify attached ColliderMesh on the same GameObject if present
	if (_owner) {
		ColliderMesh* colMesh = _owner->GetComponent<ColliderMesh>();
		if (colMesh) {
			colMesh->RebuildMesh();
			colMesh->SyncTransform();
		}
	}
}

float ProceduralMesh::SampleHeightAtLocalXZ(float localX, float localZ) const {
	if (_vertices.empty() || _segmentsX < 1 || _segmentsZ < 1) return 0.0f;

	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;
	float u = std::clamp((localX + halfW) / _width, 0.0f, 1.0f);
	float v = std::clamp((halfD - localZ) / _depth, 0.0f, 1.0f);

	int vertsX = _segmentsX + 1;
	float fx = u * static_cast<float>(_segmentsX);
	float fz = v * static_cast<float>(_segmentsZ);

	int ix0 = std::clamp(static_cast<int>(std::floor(fx)), 0, _segmentsX - 1);
	int iz0 = std::clamp(static_cast<int>(std::floor(fz)), 0, _segmentsZ - 1);
	int ix1 = ix0 + 1;
	int iz1 = iz0 + 1;

	float tx = fx - static_cast<float>(ix0);
	float tz = fz - static_cast<float>(iz0);

	float h00 = _vertices[static_cast<size_t>(iz0) * vertsX + ix0].position.y;
	float h10 = _vertices[static_cast<size_t>(iz0) * vertsX + ix1].position.y;
	float h01 = _vertices[static_cast<size_t>(iz1) * vertsX + ix0].position.y;
	float h11 = _vertices[static_cast<size_t>(iz1) * vertsX + ix1].position.y;

	float hx0 = h00 + (h10 - h00) * tx;
	float hx1 = h01 + (h11 - h01) * tx;
	return hx0 + (hx1 - hx0) * tz;
}

void ProceduralMesh::Render() const {
	if (!_owner || !_vertexBuffer || !_indexBuffer || _indexCount == 0) return;

	auto cmdList = Renderer::GetCommandListDX12();
	if (!cmdList) return;

	XMMATRIX worldMatrix = _owner->GetWorldMatrix();

	// 0. Shadow Pass
	if (Renderer::IsShadowPass()) {
		ID3D12PipelineState* shadowPSO = Renderer::GetShadowPipelineState();
		if (!shadowPSO) return;
		cmdList->SetPipelineState(shadowPSO);

		D3D12_VERTEX_BUFFER_VIEW vbView = {};
		vbView.BufferLocation = _vertexBuffer->Resource->GetGPUVirtualAddress();
		vbView.StrideInBytes  = _vertexBuffer->Stride;
		vbView.SizeInBytes    = _vertexBuffer->Stride * _vertexBuffer->Size;
		cmdList->IASetVertexBuffers(0, 1, &vbView);

		D3D12_INDEX_BUFFER_VIEW ibView = {};
		ibView.BufferLocation = _indexBuffer->Resource->GetGPUVirtualAddress();
		ibView.SizeInBytes    = sizeof(unsigned int) * _indexBuffer->Size;
		ibView.Format         = DXGI_FORMAT_R32_UINT;
		cmdList->IASetIndexBuffer(&ibView);

		cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		Renderer::SetWorldMatrix(worldMatrix);
		cmdList->DrawIndexedInstanced(_indexCount, 1, 0, 0, 0);
		Profiler::RecordDrawCall(static_cast<int>(_vertices.size()), static_cast<int>(_indexCount));
		return;
	}

	int blendMode = 0;
	if (Renderer::IsGeometryPass() && blendMode != 0) return;
	if (!Renderer::IsGeometryPass() && blendMode == 0) return;

	D3D12_VERTEX_BUFFER_VIEW vbView = {};
	vbView.BufferLocation = _vertexBuffer->Resource->GetGPUVirtualAddress();
	vbView.StrideInBytes  = _vertexBuffer->Stride;
	vbView.SizeInBytes    = _vertexBuffer->Stride * _vertexBuffer->Size;
	cmdList->IASetVertexBuffers(0, 1, &vbView);

	D3D12_INDEX_BUFFER_VIEW ibView = {};
	ibView.BufferLocation = _indexBuffer->Resource->GetGPUVirtualAddress();
	ibView.SizeInBytes    = sizeof(unsigned int) * _indexBuffer->Size;
	ibView.Format         = DXGI_FORMAT_R32_UINT;
	cmdList->IASetIndexBuffer(&ibView);

	cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	auto shaderComp = _owner->GetComponent<Shader>();
	{
		std::string vsId = "FieldVS";
		std::string psId = "FieldPS";
		if (shaderComp) {
			const std::string& customPs = shaderComp->GetPixelShaderID();
			if (customPs.size() >= 4 && _strnicmp(customPs.c_str(), "Proc", 4) == 0) {
				psId = customPs;
			}
		}
		ID3D12PipelineState* pso = ShaderManager::Instance().GetPipelineState(
			vsId, psId, 0,
			Renderer::GetCullModeDX12(),
			Renderer::GetDepthEnableDX12(),
			Renderer::GetDepthWriteDX12(),
			D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
		);
		if (!pso) return;
		cmdList->SetPipelineState(pso);
	}

	Renderer::SetWorldMatrix(worldMatrix);

	MATERIAL material = {};
	material.Diffuse  = { 1.0f, 1.0f, 1.0f, 1.0f };
	material.Ambient  = { 1.0f, 1.0f, 0.0f, 0.0f };
	material.Specular = { 0.0f, 0.0f, 1.0f, 1337.0f };

	const TEXTURE* tex = shaderComp ? shaderComp->GetTexture() : nullptr;
	material.TextureEnable = (tex != nullptr);

	if (shaderComp) {
		XMFLOAT4 scColor = shaderComp->GetBaseColor();
		if (tex && scColor.x == 0.0f && scColor.y == 0.0f && scColor.z == 0.0f) {
			scColor = { 1.0f, 1.0f, 1.0f, 1.0f };
		}
		material.BaseColor = scColor;
		shaderComp->FillMaterialStruct(material);
	} else {
		material.BaseColor      = { 0.78f, 0.80f, 0.82f, 1.0f };
		material.EmissionColor  = { 0.0f, 0.0f, 0.0f, 0.0f };
		material.Metallic       = 0.0f;
		material.SpecularPbr    = 0.5f;
		material.Roughness      = 0.65f;
		material.NormalWeight   = 1.0f;
		material.ShadingModelID = 0;
		material.HasNormalMap   = 0;
		material.HasMetallicMap = 0;
		material.HasRoughnessMap = 0;
	}

	// Pass Plan A (Per-Pixel 3D Micro-Grain) and Plan C (Terrain Vertex Color Enable) via material.Emission
	material.Emission = {
		_microGrainStrength,
		_microGrainDensity,
		_microGrainAnisotropy,
		_useTerrainColorLayers ? 1.0f : 0.0f
	};

	Renderer::SetConstant(3, &material, sizeof(material));

	if (tex) {
		Renderer::SetTexture(6, tex);
	}
	if (shaderComp && shaderComp->GetNormalMap()) {
		Renderer::SetTexture(7, shaderComp->GetNormalMap());
	}
	if (shaderComp) {
		Renderer::SetTexture(8, shaderComp->GetARMMap());
	} else {
		Renderer::SetTexture(8, nullptr);
	}

	cmdList->DrawIndexedInstanced(_indexCount, 1, 0, 0, 0);
	Profiler::RecordDrawCall(static_cast<int>(_vertices.size()), static_cast<int>(_indexCount));
}

void ProceduralMesh::ShowUI() {
	bool dirty = false;

	ImGui::TextColored(ImVec4(0.45f, 0.88f, 1.0f, 1.0f), "Procedural Mesh / Universal Terrain Generator");
	ImGui::Text("Vertices: %d | Triangles: %d", (int)_vertices.size(), (int)(_indices.size() / 3));

	// 1-Click Biome & Field Presets (Plan A + Plan B + Plan C)
	ImGui::TextColored(ImVec4(0.98f, 0.88f, 0.45f, 1.0f), "1-Click Field & Biome Presets:");
	if (ImGui::SmallButton("Flat Plane")) {
		_generatorMode = static_cast<int>(GeneratorMode::FlatPlane);
		_detailMode    = static_cast<int>(DetailMode::None);
		_microGrainStrength = 0.0f;
		_useTerrainColorLayers = false;
		dirty = true;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Grassland Plains")) {
		_generatorMode      = static_cast<int>(GeneratorMode::ProceduralNoise);
		_noiseType          = static_cast<int>(NoiseType::PerlinFBM);
		_noiseAmplitude     = 0.14f;
		_noiseFrequency     = 1.8f;
		_noiseOctaves       = 4;
		_noisePersistence   = 0.45f;
		_noiseLacunarity    = 2.0f;
		_detailMode         = static_cast<int>(DetailMode::IsotropicGrit);
		_detailAmplitude    = 0.012f;
		_detailFrequency    = 22.0f;
		_detailSlopeBias    = 0.0f;
		_normalMode         = 0;
		_normalStrength     = 1.35f;
		_microGrainStrength   = 0.45f;
		_microGrainDensity    = 28.0f;
		_microGrainAnisotropy = 0.0f;
		_useTerrainColorLayers = true;
		_colorLowValley     = { 0.22f, 0.30f, 0.15f };
		_colorFlatBase      = { 0.35f, 0.50f, 0.23f };
		_colorSteepSlope    = { 0.44f, 0.38f, 0.29f };
		_colorHighPeak      = { 0.48f, 0.56f, 0.28f };
		_colorHeightMin     = -0.15f;
		_colorHeightMax     = 0.18f;
		_colorSlopeStart    = 0.15f;
		_colorSlopeFull     = 0.42f;
		_colorCavityStrength = 0.30f;
		dirty = true;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Desert Dunes")) {
		_generatorMode      = static_cast<int>(GeneratorMode::ProceduralNoise);
		_noiseType          = static_cast<int>(NoiseType::RidgedMountains);
		_noiseAmplitude     = 0.28f;
		_noiseFrequency     = 2.0f;
		_noiseOctaves       = 3;
		_noisePersistence   = 0.38f;
		_noiseLacunarity    = 1.9f;
		_detailMode         = static_cast<int>(DetailMode::WindRipples);
		_detailAmplitude    = 0.015f;
		_detailFrequency    = 26.0f;
		_detailWindAngle    = 32.0f;
		_detailSlopeBias    = -0.25f;
		_normalMode         = 0;
		_normalStrength     = 1.45f;
		_microGrainStrength   = 0.50f;
		_microGrainDensity    = 36.0f;
		_microGrainAnisotropy = 0.65f;
		_useTerrainColorLayers = true;
		_colorLowValley     = { 0.64f, 0.50f, 0.33f };
		_colorFlatBase      = { 0.82f, 0.69f, 0.46f };
		_colorSteepSlope    = { 0.72f, 0.57f, 0.38f };
		_colorHighPeak      = { 0.91f, 0.80f, 0.58f };
		_colorHeightMin     = -0.05f;
		_colorHeightMax     = 0.28f;
		_colorSlopeStart    = 0.20f;
		_colorSlopeFull     = 0.55f;
		_colorCavityStrength = 0.25f;
		dirty = true;
	}
	if (ImGui::SmallButton("Alpine Mountains")) {
		_generatorMode      = static_cast<int>(GeneratorMode::ProceduralNoise);
		_noiseType          = static_cast<int>(NoiseType::RidgedMountains);
		_noiseAmplitude     = 0.60f;
		_noiseFrequency     = 2.6f;
		_noiseOctaves       = 6;
		_noisePersistence   = 0.52f;
		_noiseLacunarity    = 2.1f;
		_detailMode         = static_cast<int>(DetailMode::SlopeErosion);
		_detailAmplitude    = 0.028f;
		_detailFrequency    = 18.0f;
		_detailSlopeBias    = 0.55f;
		_normalMode         = 0;
		_normalStrength     = 1.65f;
		_microGrainStrength   = 0.75f;
		_microGrainDensity    = 26.0f;
		_microGrainAnisotropy = -0.35f;
		_useTerrainColorLayers = true;
		_colorLowValley     = { 0.22f, 0.29f, 0.18f };
		_colorFlatBase      = { 0.32f, 0.42f, 0.25f };
		_colorSteepSlope    = { 0.38f, 0.37f, 0.36f };
		_colorHighPeak      = { 0.86f, 0.88f, 0.92f };
		_colorHeightMin     = 0.0f;
		_colorHeightMax     = 0.52f;
		_colorSlopeStart    = 0.14f;
		_colorSlopeFull     = 0.44f;
		_colorCavityStrength = 0.45f;
		dirty = true;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Deep Canyon / Valley")) {
		_generatorMode      = static_cast<int>(GeneratorMode::ProceduralNoise);
		_noiseType          = static_cast<int>(NoiseType::TerracedField);
		_noiseAmplitude     = 0.52f;
		_noiseFrequency     = 2.2f;
		_noiseOctaves       = 5;
		_noisePersistence   = 0.50f;
		_noiseLacunarity    = 2.05f;
		_terraceSteps       = 7.0f;
		_detailMode         = static_cast<int>(DetailMode::SlopeErosion);
		_detailAmplitude    = 0.024f;
		_detailFrequency    = 20.0f;
		_detailSlopeBias    = 0.65f;
		_normalMode         = 0;
		_normalStrength     = 1.75f;
		_microGrainStrength   = 0.80f;
		_microGrainDensity    = 24.0f;
		_microGrainAnisotropy = 0.75f; // Horizontal strata layers
		_useTerrainColorLayers = true;
		_colorLowValley     = { 0.36f, 0.22f, 0.15f };
		_colorFlatBase      = { 0.62f, 0.37f, 0.23f };
		_colorSteepSlope    = { 0.48f, 0.26f, 0.17f };
		_colorHighPeak      = { 0.76f, 0.52f, 0.34f };
		_colorHeightMin     = 0.0f;
		_colorHeightMax     = 0.48f;
		_colorSlopeStart    = 0.12f;
		_colorSlopeFull     = 0.38f;
		_colorCavityStrength = 0.50f;
		dirty = true;
	}

	ImGui::Separator();
	ImGui::Text("Base Plane Grid:");
	float dims[2] = { _width, _depth };
	if (ImGui::DragFloat2("Size (Width, Depth)", dims, 0.05f, 0.1f, 500.0f, "%.2f")) {
		_width = (std::max)(0.1f, dims[0]);
		_depth = (std::max)(0.1f, dims[1]);
		dirty = true;
	}
	int segs[2] = { _segmentsX, _segmentsZ };
	if (ImGui::SliderInt2("Subdivisions (X, Z)", segs, 1, 512)) {
		_segmentsX = std::clamp(segs[0], 1, 512);
		_segmentsZ = std::clamp(segs[1], 1, 512);
		dirty = true;
	}

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.65f, 0.85f, 1.0f, 1.0f), "Normals & UV Mapping:");
	const char* normalModes[] = {
		"Smooth Sobel 8-Neighbor (Terrain Best)",
		"Area-Weighted Triangle Normals",
		"Sharp / Faceted Normals"
	};
	if (ImGui::Combo("Normal Calculation", &_normalMode, normalModes, IM_ARRAYSIZE(normalModes))) {
		dirty = true;
	}
	if (ImGui::SliderFloat("Normal Relief Strength", &_normalStrength, 0.1f, 5.0f, "%.2f")) {
		dirty = true;
	}

	const char* uvModes[] = {
		"Normalized [0..1] (Whole Field)",
		"Per Grid Quad (1 Tile per Mesh Quad)",
		"Local Metric Size (Resolution Independent)"
	};
	if (ImGui::Combo("Mesh UV Mode", &_uvMode, uvModes, IM_ARRAYSIZE(uvModes))) {
		dirty = true;
	}
	if (_uvMode == 1) {
		if (ImGui::SliderFloat("Quads per UV Tile", &_uvQuadStep, 0.25f, 16.0f, "%.2f")) {
			dirty = true;
		}
	}
	float mTiling[2] = { _meshUvTiling.x, _meshUvTiling.y };
	if (ImGui::DragFloat2("Mesh UV Multiplier", mTiling, 0.05f, 0.01f, 100.0f, "%.2f")) {
		_meshUvTiling = { mTiling[0], mTiling[1] };
		dirty = true;
	}

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.75f, 1.0f), "Layer 1: Macro Terrain Shape (Base Height):");
	const char* genModes[] = {
		"Flat Plane (Default)",
		"Displacement Map (PNG / Texture)",
		"Procedural Noise (Perlin / Ridged / Terrace)",
		"Combined (PNG Displacement + Procedural Noise)"
	};
	if (ImGui::Combo("Height Mode", &_generatorMode, genModes, IM_ARRAYSIZE(genModes))) {
		dirty = true;
	}

	bool showDispUI  = (_generatorMode == 1 || _generatorMode == 3);
	bool showNoiseUI = (_generatorMode == 2 || _generatorMode == 3);

	if (showDispUI) {
		ImGui::Separator();
		ImGui::TextColored(ImVec4(0.95f, 0.82f, 0.35f, 1.0f), "Displacement Map (PNG Luminance -> Height):");

		std::string currentLabel = _displacementMapPath.empty()
			? "(None)"
			: std::filesystem::path(_displacementMapPath).filename().string();

		if (ImGui::BeginCombo("Displacement PNG", currentLabel.c_str())) {
			if (ImGui::Selectable("(None)", _displacementMapPath.empty())) {
				SetDisplacementMapPath("");
			}
			auto texFiles = GetProjectTextureFiles();
			for (const auto& f : texFiles) {
				bool isSelected = (_displacementMapPath == f);
				std::string itemLabel = std::filesystem::path(f).filename().string() + " (" + f + ")";
				if (ImGui::Selectable(itemLabel.c_str(), isSelected)) {
					SetDisplacementMapPath(f);
				}
				if (isSelected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}

		if (_displacementPreviewTex) {
			void* srv = Renderer::GetTextureSRV(_displacementPreviewTex);
			if (srv) {
				ImGui::Image(srv, ImVec2(64.0f, 64.0f));
				ImGui::SameLine();
				ImGui::BeginGroup();
				ImGui::Text("Loaded: %d x %d px", _dispWidth, _dispHeight);
				if (ImGui::SmallButton("Reload PNG")) {
					LoadDisplacementMapCPU(_displacementMapPath);
					dirty = true;
				}
				ImGui::EndGroup();
			}
		}

		if (ImGui::DragFloat("Displacement Scale", &_displacementScale, 0.01f, -50.0f, 50.0f, "%.3f")) dirty = true;
		if (ImGui::SliderFloat("Midpoint Offset", &_displacementMidpoint, 0.0f, 1.0f, "%.2f")) dirty = true;
		if (ImGui::SliderInt("Smooth Filter Radius", &_dispSmoothRadius, 0, 4)) dirty = true;
		if (ImGui::Checkbox("Invert Luminance (Black=High)", &_invertDisplacement)) dirty = true;

		float tiling[2] = { _dispTiling.x, _dispTiling.y };
		if (ImGui::DragFloat2("Map UV Tiling", tiling, 0.02f, 0.01f, 50.0f, "%.2f")) {
			_dispTiling = { tiling[0], tiling[1] };
			dirty = true;
		}
		float offset[2] = { _dispOffset.x, _dispOffset.y };
		if (ImGui::DragFloat2("Map UV Offset", offset, 0.01f, -20.0f, 20.0f, "%.2f")) {
			_dispOffset = { offset[0], offset[1] };
			dirty = true;
		}

		if (ImGui::SmallButton("Open Procedural Texture Editor...")) {
			Manager::GetShowProceduralTextureEditor() = true;
		}
	}

	if (showNoiseUI) {
		ImGui::Separator();
		ImGui::TextColored(ImVec4(0.55f, 0.92f, 0.62f, 1.0f), "Procedural Field Noise:");
		const char* noiseTypes[] = {
			"Perlin FBM Hills",
			"Ridged Mountains",
			"Terraced Canyon / Steps",
			"Sine Wave Ripples"
		};
		if (ImGui::Combo("Noise Type", &_noiseType, noiseTypes, IM_ARRAYSIZE(noiseTypes))) dirty = true;
		if (ImGui::DragFloat("Noise Amplitude", &_noiseAmplitude, 0.01f, -50.0f, 50.0f, "%.3f")) dirty = true;
		if (ImGui::DragFloat("Noise Frequency", &_noiseFrequency, 0.05f, 0.05f, 50.0f, "%.2f")) dirty = true;
		if (_noiseType != static_cast<int>(NoiseType::SineWaveRipples)) {
			if (ImGui::SliderInt("Octaves", &_noiseOctaves, 1, 8)) dirty = true;
			if (ImGui::SliderFloat("Persistence", &_noisePersistence, 0.1f, 0.95f, "%.2f")) dirty = true;
			if (ImGui::SliderFloat("Lacunarity", &_noiseLacunarity, 1.1f, 4.0f, "%.2f")) dirty = true;
			if (ImGui::DragInt("Noise Seed", &_noiseSeed, 1.0f, 1, 999999)) dirty = true;
		}
		if (_noiseType == static_cast<int>(NoiseType::TerracedField)) {
			if (ImGui::SliderFloat("Terrace Steps", &_terraceSteps, 2.0f, 24.0f, "%.1f")) dirty = true;
		}
	}

	if (_generatorMode != 0) {
		ImGui::Separator();
		if (ImGui::Checkbox("Apply Island Edge Falloff", &_useIslandFalloff)) dirty = true;
		if (_useIslandFalloff) {
			if (ImGui::SliderFloat("Falloff Curve", &_falloffStrength, 0.2f, 5.0f, "%.2f")) dirty = true;
		}
	}

	// Plan B: Layer 2 - Secondary Surface Detail Layer (Mesh + Sub-Vertex Analytical Normal)
	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.42f, 1.0f), "Layer 2: Secondary Surface Detail (Mesh & Normal Relief):");
	const char* detailModes[] = {
		"None (Macro Shape Only)",
		"Isotropic Soil / Grassland Grit (Plains & Hills)",
		"Directional Wind Ripples (Desert & Sand Dunes)",
		"Slope Erosion Ridges & Gullies (Mountains & Canyons)"
	};
	if (ImGui::Combo("Detail Mode", &_detailMode, detailModes, IM_ARRAYSIZE(detailModes))) {
		dirty = true;
	}
	if (_detailMode != static_cast<int>(DetailMode::None)) {
		if (ImGui::SliderFloat("Detail Amplitude", &_detailAmplitude, 0.0f, 0.25f, "%.4f")) dirty = true;
		if (ImGui::SliderFloat("Detail Frequency", &_detailFrequency, 1.0f, 80.0f, "%.1f")) dirty = true;
		if (_detailMode == static_cast<int>(DetailMode::WindRipples)) {
			if (ImGui::SliderFloat("Wind Ripple Angle", &_detailWindAngle, -180.0f, 180.0f, "%.1f deg")) dirty = true;
		}
		if (ImGui::SliderFloat("Slope Mask Bias (-1:Flat .. +1:Slope)", &_detailSlopeBias, -1.0f, 1.0f, "%.2f")) dirty = true;
	}

	// Plan A: Layer 3 - Shader Per-Pixel 3D Micro-Surface Grain Bump
	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.55f, 0.90f, 1.0f, 1.0f), "Layer 3: Per-Pixel 3D Micro-Grain Bump (Shader Fine Texture):");
	ImGui::SliderFloat("Micro-Grain Strength", &_microGrainStrength, 0.0f, 2.0f, "%.2f");
	if (_microGrainStrength > 0.001f) {
		ImGui::SliderFloat("Micro-Grain Density", &_microGrainDensity, 2.0f, 120.0f, "%.1f");
		ImGui::SliderFloat("Anisotropy (-1:Erosion .. 0:Grit .. +1:Strata)", &_microGrainAnisotropy, -1.0f, 1.0f, "%.2f");
	}

	// Plan C: Layer 4 - Customizable 4-Layer Terrain Vertex Coloring
	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.75f, 0.95f, 0.55f, 1.0f), "Layer 4: Terrain Color Layers (Height / Slope / Cavity):");
	if (ImGui::Checkbox("Use Terrain Color Layers", &_useTerrainColorLayers)) {
		dirty = true;
	}
	if (_useTerrainColorLayers) {
		if (ImGui::ColorEdit3("Low / Valley Color", &_colorLowValley.x)) dirty = true;
		if (ImGui::ColorEdit3("Flat Base Color", &_colorFlatBase.x)) dirty = true;
		if (ImGui::ColorEdit3("Steep Slope Color", &_colorSteepSlope.x)) dirty = true;
		if (ImGui::ColorEdit3("High Peak Color", &_colorHighPeak.x)) dirty = true;
		if (ImGui::DragFloatRange2("Elevation Range (Min / Max)", &_colorHeightMin, &_colorHeightMax, 0.01f, -50.0f, 50.0f, "Min: %.2f", "Max: %.2f")) {
			dirty = true;
		}
		if (ImGui::DragFloatRange2("Slope Transition (Start / Full)", &_colorSlopeStart, &_colorSlopeFull, 0.01f, 0.0f, 1.0f, "Start: %.2f", "Full: %.2f")) {
			dirty = true;
		}
		if (ImGui::SliderFloat("Gully Cavity Contrast", &_colorCavityStrength, 0.0f, 1.5f, "%.2f")) {
			dirty = true;
		}
	}

	ImGui::Separator();
	if (ImGui::Button("Rebuild Mesh & Collider")) {
		dirty = true;
	}

	if (dirty) {
		RebuildMesh();
	}
}
