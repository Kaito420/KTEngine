//=====================================================================================
// WaterField.cpp
// Author: KTEngine
// Description: Implementation of WaterField Component (Plan A + Plan B).
//=====================================================================================

#include "WaterField.h"
#include "ProceduralMesh.h"
#include "GameObject.h"
#include "Scene.h"
#include "Manager.h"
#include "Shader.h"
#include "ShaderManager.h"
#include "Texture.h"
#include "Profiler.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <deque>

namespace {
	static std::deque<std::unique_ptr<VERTEX_BUFFER>> s_retiredWaterVBs;
	static std::deque<std::unique_ptr<INDEX_BUFFER>>  s_retiredWaterIBs;

	void RetireWaterBuffers(std::unique_ptr<VERTEX_BUFFER>& vb, std::unique_ptr<INDEX_BUFFER>& ib) {
		if (vb) {
			s_retiredWaterVBs.push_back(std::move(vb));
			while (s_retiredWaterVBs.size() > 24) {
				s_retiredWaterVBs.pop_front();
			}
		}
		if (ib) {
			s_retiredWaterIBs.push_back(std::move(ib));
			while (s_retiredWaterIBs.size() > 24) {
				s_retiredWaterIBs.pop_front();
			}
		}
	}
}

void WaterField::Awake() {
	_executeInEditor = true;
	RebuildMesh();
}

void WaterField::OnDestroy() {
	RetireWaterBuffers(_vertexBuffer, _indexBuffer);
	_indexCount = 0;
}

void WaterField::Update() {
	if (_vertices.empty() || !_vertexBuffer || !_indexBuffer) {
		RebuildMesh();
	}

	bool shouldAdvanceTime = (Manager::GetMode() == EngineMode::Runtime) || _animateInEditor;
	if (shouldAdvanceTime) {
		float dt = Profiler::GetLastFrameTime() * 0.001f;
		if (dt <= 0.0f || dt > 0.1f) {
			dt = 1.0f / 60.0f;
		}
		_time += dt;
		if (_time > 100000.0f) {
			_time -= 100000.0f;
		}
	}

	// Automatically re-sync baked shoreline depth if the water object moved or the scene's ProceduralMesh changed
	if (_syncWithProceduralTerrain && _owner) {
		bool needSync = false;
		KTVECTOR3 pos = _owner->GetWorldPosition();
		KTVECTOR3 scl = _owner->GetWorldScale();
		if (std::fabs(pos.x - _lastSyncedOwnerPos.x) > 1e-3f ||
		    std::fabs(pos.y - _lastSyncedOwnerPos.y) > 1e-3f ||
		    std::fabs(pos.z - _lastSyncedOwnerPos.z) > 1e-3f ||
		    std::fabs(scl.x - _lastSyncedOwnerScale.x) > 1e-3f ||
		    std::fabs(scl.y - _lastSyncedOwnerScale.y) > 1e-3f ||
		    std::fabs(scl.z - _lastSyncedOwnerScale.z) > 1e-3f) {
			needSync = true;
		}

		auto scene = Manager::GetCurrentScene();
		if (scene) {
			for (const auto& obj : scene->GetGameObjects()) {
				if (!obj || !obj->GetActive()) continue;
				if (auto* procMesh = obj->GetComponent<ProceduralMesh>()) {
					if (procMesh->GetMeshRevision() != _lastSyncedTerrainRevision) {
						needSync = true;
					}
					break;
				}
			}
		}

		if (needSync) {
			UpdateTerrainDepthBake(true);
		}
	}
}

void WaterField::UpdateTerrainDepthBake(bool uploadIfChanged) {
	if (_vertices.empty()) return;

	if (!_syncWithProceduralTerrain || !_owner) {
		for (auto& v : _vertices) {
			v.color.x = 999.0f;
		}
		if (uploadIfChanged) {
			UploadBuffersToGPU();
		}
		return;
	}

	KTVECTOR3 wPos = _owner->GetWorldPosition();
	KTVECTOR3 wScl = _owner->GetWorldScale();
	_lastSyncedOwnerPos   = { wPos.x, wPos.y, wPos.z };
	_lastSyncedOwnerScale = { wScl.x, wScl.y, wScl.z };

	ProceduralMesh* targetTerrain = nullptr;
	GameObject* terrainOwner = nullptr;
	auto scene = Manager::GetCurrentScene();
	if (scene) {
		for (const auto& obj : scene->GetGameObjects()) {
			if (!obj || !obj->GetActive() || obj.get() == _owner) continue;
			if (auto* pm = obj->GetComponent<ProceduralMesh>()) {
				targetTerrain = pm;
				terrainOwner = obj.get();
				break;
			}
		}
	}

	if (!targetTerrain || !terrainOwner) {
		for (auto& v : _vertices) {
			v.color.x = 999.0f;
		}
		_lastSyncedTerrainRevision = 0;
		if (uploadIfChanged) {
			UploadBuffersToGPU();
		}
		return;
	}

	_lastSyncedTerrainRevision = targetTerrain->GetMeshRevision();

	XMMATRIX waterWorld = _owner->GetWorldMatrix();
	XMMATRIX terrainWorld = terrainOwner->GetWorldMatrix();
	XMVECTOR det = XMMatrixDeterminant(terrainWorld);
	XMMATRIX terrainInvWorld = XMMatrixInverse(&det, terrainWorld);

	float terrainHalfW = targetTerrain->GetWidth() * 0.5f;
	float terrainHalfD = targetTerrain->GetDepth() * 0.5f;

	for (auto& v : _vertices) {
		XMVECTOR localWaterPt = XMVectorSet(v.position.x, v.position.y, v.position.z, 1.0f);
		XMVECTOR worldWaterPt = XMVector3TransformCoord(localWaterPt, waterWorld);
		float waterWorldY = XMVectorGetY(worldWaterPt);

		XMVECTOR terrainLocalPt = XMVector3TransformCoord(worldWaterPt, terrainInvWorld);
		float tx = XMVectorGetX(terrainLocalPt);
		float tz = XMVectorGetZ(terrainLocalPt);

		if (tx >= -terrainHalfW && tx <= terrainHalfW && tz >= -terrainHalfD && tz <= terrainHalfD) {
			float terrainLocalY = targetTerrain->SampleHeightAtLocalXZ(tx, tz);
			XMVECTOR terrainSurfaceLocal = XMVectorSet(tx, terrainLocalY, tz, 1.0f);
			XMVECTOR terrainSurfaceWorld = XMVector3TransformCoord(terrainSurfaceLocal, terrainWorld);
			float terrainWorldY = XMVectorGetY(terrainSurfaceWorld);

			float waterDepth = waterWorldY - terrainWorldY;
			v.color.x = (std::max)(0.0f, waterDepth);
		} else {
			v.color.x = 999.0f;
		}
	}

	if (uploadIfChanged) {
		UploadBuffersToGPU();
	}
}

void WaterField::UploadBuffersToGPU() {
	if (!Renderer::GetDeviceDX12() || _vertices.empty() || _indices.empty()) {
		return;
	}

	RetireWaterBuffers(_vertexBuffer, _indexBuffer);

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

void WaterField::RebuildMesh() {
	_segmentsX = std::clamp(_segmentsX, 1, 512);
	_segmentsZ = std::clamp(_segmentsZ, 1, 512);
	_width     = (std::max)(0.1f, _width);
	_depth     = (std::max)(0.1f, _depth);

	int vertsX = _segmentsX + 1;
	int vertsZ = _segmentsZ + 1;

	_vertices.resize(static_cast<size_t>(vertsX) * vertsZ);
	_indices.clear();
	_indices.reserve(static_cast<size_t>(_segmentsX) * _segmentsZ * 6);

	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;

	for (int iz = 0; iz < vertsZ; ++iz) {
		float v = static_cast<float>(iz) / static_cast<float>(_segmentsZ);
		float localZ = halfD - v * _depth;
		for (int ix = 0; ix < vertsX; ++ix) {
			float u = static_cast<float>(ix) / static_cast<float>(_segmentsX);
			float localX = -halfW + u * _width;

			Vertex& vert = _vertices[static_cast<size_t>(iz) * vertsX + ix];
			vert.position = XMFLOAT3(localX, 0.0f, localZ);
			vert.normal   = XMFLOAT3(0.0f, 1.0f, 0.0f);
			vert.color    = XMFLOAT4(999.0f, 0.5f, 1.0f, 1.0f);
			vert.uv       = XMFLOAT2(u * _uvTiling.x, v * _uvTiling.y);
		}
	}

	for (int iz = 0; iz < _segmentsZ; ++iz) {
		for (int ix = 0; ix < _segmentsX; ++ix) {
			unsigned int topLeft     = static_cast<unsigned int>(iz * vertsX + ix);
			unsigned int topRight    = topLeft + 1;
			unsigned int bottomLeft  = static_cast<unsigned int>((iz + 1) * vertsX + ix);
			unsigned int bottomRight = bottomLeft + 1;

			// Alternating checkerboard quad split for symmetric wave crests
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

	UpdateTerrainDepthBake(false);
	UploadBuffersToGPU();
}

float WaterField::SampleWaterHeightAtWorldXZ(float worldX, float worldZ) const {
	KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
	float baseWorldY = ownerPos.y;
	if (std::fabs(_waveAmplitude) < 1e-5f) {
		return baseWorldY;
	}

	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);
	float baseFreq = (std::max)(0.01f, _waveFrequency);

	if (_waveMode == static_cast<int>(WaveMode::RadialRipples)) {
		float cx = ownerPos.x;
		float cz = ownerPos.z;
		float dx = worldX - cx;
		float dz = worldZ - cz;
		float dist = std::sqrt(dx * dx + dz * dz);
		float s1 = std::sin(dist * baseFreq * 2.5f - _time * _waveSpeed * 2.2f);
		float s2 = std::sin(dist * baseFreq * 5.2f - _time * _waveSpeed * 3.1f + 1.3f);
		return baseWorldY + (s1 * 0.7f + s2 * 0.3f) * _waveAmplitude;
	}

	auto evalWaveY = [&](float angleRad, float ampScale, float freqScale, float speedScale, float timeOffset) -> float {
		float dx = std::cos(angleRad);
		float dz = std::sin(angleRad);
		float k = baseFreq * freqScale;
		float phase = k * (dx * worldX + dz * worldZ) - (_waveSpeed * speedScale) * (_time + timeOffset);
		return (_waveAmplitude * ampScale) * std::sin(phase);
	};

	float spread = (_waveMode == static_cast<int>(WaveMode::DirectionalRiver)) ? 0.35f : 1.0f;
	float h = 0.0f;
	h += evalWaveY(windRad,                       0.50f, 1.00f, 1.00f, 0.0f);
	h += evalWaveY(windRad + 0.42f * spread,      0.26f, 1.72f, 1.34f, 1.7f);
	h += evalWaveY(windRad - 0.58f * spread,      0.15f, 2.85f, 1.78f, 3.4f);
	h += evalWaveY(windRad + 1.15f * spread,      0.09f, 4.40f, 2.25f, 5.1f);
	return baseWorldY + h;
}

void WaterField::Render() const {
	if (!_owner || !_vertexBuffer || !_indexBuffer || _indexCount == 0) return;

	// WaterField is a translucent surface rendered in the Forward Pass after Deferred Lighting
	if (Renderer::IsShadowPass()) return;
	if (Renderer::IsGeometryPass()) return;

	auto cmdList = Renderer::GetCommandListDX12();
	if (!cmdList) return;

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
	std::string vsId = "WaterVS";
	std::string psId = "WaterPS";
	if (shaderComp) {
		const std::string& customVs = shaderComp->GetVertexShaderID();
		const std::string& customPs = shaderComp->GetPixelShaderID();
		if (!customVs.empty() && customVs != "VertexDirectionalLightingVS" && customVs != "Geometry") {
			vsId = customVs;
		}
		if (!customPs.empty() && customPs != "VertexDirectionalLightingPS" && customPs != "Geometry") {
			psId = customPs;
		}
	}

	// blendMode = 1 (AlphaBlend), cullMode = NONE so water is visible from above and below
	ID3D12PipelineState* pso = ShaderManager::Instance().GetPipelineState(
		vsId, psId, 1,
		D3D12_CULL_MODE_NONE,
		Renderer::GetDepthEnableDX12(),
		_writeDepth,
		D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
	);
	if (!pso) return;
	cmdList->SetPipelineState(pso);

	XMMATRIX worldMatrix = _owner->GetWorldMatrix();
	Renderer::SetWorldMatrix(worldMatrix);

	const TEXTURE* albedoTex = shaderComp ? shaderComp->GetTexture() : nullptr;
	const TEXTURE* normalTex = shaderComp ? shaderComp->GetNormalMap() : nullptr;

	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);

	MATERIAL material = {};
	// Pack DeepColor + BaseOpacity
	material.BaseColor     = { _deepColor.x, _deepColor.y, _deepColor.z, _baseOpacity };
	// Pack ShallowColor + FresnelPower
	material.EmissionColor = { _shallowColor.x, _shallowColor.y, _shallowColor.z, _fresnelPower };
	// Pack Wave Animation Parameters
	material.Ambient       = { _time, _waveAmplitude, _waveFrequency, _waveSpeed };
	// Pack Steepness, WindDirection, RippleDensity, RippleStrength
	material.Diffuse       = { _waveSteepness, windRad, _rippleDensity, _rippleStrength };
	// Pack Foam & Plan B Shoreline Parameters
	material.Specular      = { _foamThreshold, _foamStrength, _shoreFadeDistance, _shoreFoamWidth };
	// Pack SkyHorizonColor + SubsurfaceScattering Strength
	material.Emission      = { _skyHorizonColor.x, _skyHorizonColor.y, _skyHorizonColor.z, _subsurfaceStrength };

	material.Metallic        = _sunSpecularIntensity;
	material.SpecularPbr     = _skyReflectionStrength;
	material.Roughness       = _waterRoughness;
	material.NormalWeight    = shaderComp ? shaderComp->GetNormalWeight() : 1.0f;
	material.Shininess       = _flowNoiseSpeed;
	material.ShadingModelID  = _waveMode;
	material.TextureEnable   = (albedoTex != nullptr);
	material.HasNormalMap    = (normalTex != nullptr) ? 1 : 0;
	material.HasMetallicMap  = _useScreenSpaceShoreline ? 1 : 0;
	material.HasRoughnessMap = (std::max)(1, static_cast<int>(_foamPatternScale * 10.0f + 0.5f));

	Renderer::SetConstant(3, &material, sizeof(material));

	if (albedoTex) {
		Renderer::SetTexture(6, albedoTex);
	}
	if (normalTex) {
		Renderer::SetTexture(7, normalTex);
	}
	if (_useScreenSpaceShoreline) {
		// Bind G-Buffer WorldPosition to t2 (Root slot 8) for pixel-accurate shoreline depth & foam
		Renderer::BindCurrentGBufferPositionSRV(8);
	}

	cmdList->DrawIndexedInstanced(_indexCount, 1, 0, 0, 0);
	Profiler::RecordDrawCall(static_cast<int>(_vertices.size()), static_cast<int>(_indexCount));
}

void WaterField::ShowUI() {
	bool dirtyMesh = false;

	ImGui::TextColored(ImVec4(0.35f, 0.88f, 1.0f, 1.0f), "WaterField (GPU Gerstner Wave & Optical Water)");
	ImGui::Text("Vertices: %d | Triangles: %d", (int)_vertices.size(), (int)(_indices.size() / 3));

	// 1-Click Water Presets
	ImGui::TextColored(ImVec4(0.98f, 0.88f, 0.45f, 1.0f), "1-Click Water Presets:");
	if (ImGui::SmallButton("Calm Lake")) {
		_waveMode              = static_cast<int>(WaveMode::CalmLake);
		_waveAmplitude         = 0.035f;
		_waveFrequency         = 1.4f;
		_waveSpeed             = 1.1f;
		_waveSteepness         = 0.35f;
		_rippleDensity         = 10.0f;
		_rippleStrength        = 0.55f;
		_flowNoiseSpeed        = 0.75f;
		_shallowColor          = { 0.16f, 0.58f, 0.56f };
		_deepColor             = { 0.04f, 0.18f, 0.32f };
		_skyHorizonColor       = { 0.65f, 0.82f, 0.96f };
		_baseOpacity           = 0.72f;
		_fresnelPower          = 4.2f;
		_skyReflectionStrength = 0.88f;
		_sunSpecularIntensity  = 1.8f;
		_waterRoughness        = 0.06f;
		_subsurfaceStrength    = 0.40f;
		_foamThreshold         = 0.72f;
		_foamStrength          = 0.45f;
		_shoreFadeDistance     = 0.22f;
		_shoreFoamWidth        = 0.45f;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Ocean Waves")) {
		_waveMode              = static_cast<int>(WaveMode::OceanGerstner);
		_waveAmplitude         = 0.22f;
		_waveFrequency         = 0.95f;
		_waveSpeed             = 1.85f;
		_waveSteepness         = 0.68f;
		_rippleDensity         = 8.0f;
		_rippleStrength        = 0.75f;
		_flowNoiseSpeed        = 1.2f;
		_shallowColor          = { 0.10f, 0.62f, 0.60f };
		_deepColor             = { 0.02f, 0.11f, 0.28f };
		_skyHorizonColor       = { 0.58f, 0.76f, 0.94f };
		_baseOpacity           = 0.80f;
		_fresnelPower          = 3.8f;
		_skyReflectionStrength = 0.82f;
		_sunSpecularIntensity  = 1.65f;
		_waterRoughness        = 0.09f;
		_subsurfaceStrength    = 0.70f;
		_foamThreshold         = 0.46f;
		_foamStrength          = 0.88f;
		_shoreFadeDistance     = 0.30f;
		_shoreFoamWidth        = 0.85f;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Tropical Lagoon")) {
		_waveMode              = static_cast<int>(WaveMode::OceanGerstner);
		_waveAmplitude         = 0.075f;
		_waveFrequency         = 1.3f;
		_waveSpeed             = 1.35f;
		_waveSteepness         = 0.50f;
		_rippleDensity         = 11.0f;
		_rippleStrength        = 0.60f;
		_flowNoiseSpeed        = 0.9f;
		_shallowColor          = { 0.18f, 0.88f, 0.80f };
		_deepColor             = { 0.04f, 0.32f, 0.58f };
		_skyHorizonColor       = { 0.68f, 0.88f, 1.00f };
		_baseOpacity           = 0.62f;
		_fresnelPower          = 4.5f;
		_skyReflectionStrength = 0.78f;
		_sunSpecularIntensity  = 2.1f;
		_waterRoughness        = 0.06f;
		_subsurfaceStrength    = 0.80f;
		_foamThreshold         = 0.55f;
		_foamStrength          = 0.75f;
		_shoreFadeDistance     = 0.35f;
		_shoreFoamWidth        = 0.75f;
	}
	if (ImGui::SmallButton("Flowing River")) {
		_waveMode              = static_cast<int>(WaveMode::DirectionalRiver);
		_waveAmplitude         = 0.065f;
		_waveFrequency         = 1.8f;
		_waveSpeed             = 2.6f;
		_waveSteepness         = 0.52f;
		_rippleDensity         = 12.0f;
		_rippleStrength        = 0.82f;
		_flowNoiseSpeed        = 1.85f;
		_shallowColor          = { 0.18f, 0.60f, 0.52f };
		_deepColor             = { 0.06f, 0.24f, 0.28f };
		_skyHorizonColor       = { 0.62f, 0.80f, 0.94f };
		_baseOpacity           = 0.74f;
		_fresnelPower          = 3.6f;
		_skyReflectionStrength = 0.75f;
		_sunSpecularIntensity  = 1.5f;
		_waterRoughness        = 0.11f;
		_subsurfaceStrength    = 0.45f;
		_foamThreshold         = 0.48f;
		_foamStrength          = 0.82f;
		_shoreFadeDistance     = 0.20f;
		_shoreFoamWidth        = 0.60f;
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Oasis / Pond Ripples")) {
		_waveMode              = static_cast<int>(WaveMode::RadialRipples);
		_waveAmplitude         = 0.045f;
		_waveFrequency         = 1.6f;
		_waveSpeed             = 1.4f;
		_waveSteepness         = 0.40f;
		_rippleDensity         = 9.5f;
		_rippleStrength        = 0.48f;
		_flowNoiseSpeed        = 0.7f;
		_shallowColor          = { 0.20f, 0.82f, 0.72f };
		_deepColor             = { 0.05f, 0.28f, 0.44f };
		_skyHorizonColor       = { 0.75f, 0.86f, 0.98f };
		_baseOpacity           = 0.66f;
		_fresnelPower          = 4.2f;
		_skyReflectionStrength = 0.85f;
		_sunSpecularIntensity  = 1.9f;
		_waterRoughness        = 0.06f;
		_subsurfaceStrength    = 0.55f;
		_foamThreshold         = 0.62f;
		_foamStrength          = 0.60f;
		_shoreFadeDistance     = 0.25f;
		_shoreFoamWidth        = 0.50f;
	}

	ImGui::Separator();
	ImGui::Text("Water Mesh Grid:");
	float dims[2] = { _width, _depth };
	if (ImGui::DragFloat2("Size (Width, Depth)", dims, 0.1f, 0.1f, 1000.0f, "%.2f")) {
		_width = (std::max)(0.1f, dims[0]);
		_depth = (std::max)(0.1f, dims[1]);
		dirtyMesh = true;
	}
	int segs[2] = { _segmentsX, _segmentsZ };
	if (ImGui::SliderInt2("Subdivisions (X, Z)", segs, 1, 512)) {
		_segmentsX = std::clamp(segs[0], 1, 512);
		_segmentsZ = std::clamp(segs[1], 1, 512);
		dirtyMesh = true;
	}
	float tiling[2] = { _uvTiling.x, _uvTiling.y };
	if (ImGui::DragFloat2("UV Tiling", tiling, 0.05f, 0.01f, 100.0f, "%.2f")) {
		_uvTiling = { tiling[0], tiling[1] };
		dirtyMesh = true;
	}

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.75f, 1.0f), "Layer 1: GPU Gerstner Waves (WaterVS):");
	const char* waveModes[] = {
		"Ocean Gerstner (4-Wave Swell & Chop)",
		"Calm Lake / Gentle Pond",
		"Directional River Current",
		"Radial Ripples (From Center)"
	};
	ImGui::Combo("Wave Mode", &_waveMode, waveModes, IM_ARRAYSIZE(waveModes));
	ImGui::SliderFloat("Wave Amplitude (Height)", &_waveAmplitude, 0.0f, 2.5f, "%.3f");
	ImGui::SliderFloat("Wave Frequency", &_waveFrequency, 0.05f, 10.0f, "%.2f");
	ImGui::SliderFloat("Wave Speed", &_waveSpeed, 0.0f, 8.0f, "%.2f");
	if (_waveMode != static_cast<int>(WaveMode::RadialRipples)) {
		ImGui::SliderFloat("Gerstner Steepness (Crest Sharpness)", &_waveSteepness, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Wind / Flow Direction", &_windDirectionDeg, -180.0f, 180.0f, "%.1f deg");
	}
	ImGui::Checkbox("Animate Waves in Editor View", &_animateInEditor);
	ImGui::SameLine();
	if (ImGui::SmallButton("Reset Time")) {
		_time = 0.0f;
	}

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.55f, 0.90f, 1.0f, 1.0f), "Layer 2: Per-Pixel Dual-Scroll Micro-Ripples (WaterPS):");
	ImGui::SliderFloat("Ripple Density", &_rippleDensity, 0.5f, 40.0f, "%.1f");
	ImGui::SliderFloat("Ripple Bump Strength", &_rippleStrength, 0.0f, 2.0f, "%.2f");
	ImGui::SliderFloat("Ripple Scroll Speed", &_flowNoiseSpeed, 0.0f, 4.0f, "%.2f");

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.65f, 0.85f, 1.0f, 1.0f), "Layer 3: Optical Water Colors, Fresnel & Sun Glitter:");
	ImGui::ColorEdit3("Shallow Water Color", &_shallowColor.x);
	ImGui::ColorEdit3("Deep Water Color", &_deepColor.x);
	ImGui::ColorEdit3("Sky Reflection Tint", &_skyHorizonColor.x);
	ImGui::SliderFloat("Base Opacity", &_baseOpacity, 0.05f, 1.0f, "%.2f");
	ImGui::SliderFloat("Fresnel Power", &_fresnelPower, 0.5f, 10.0f, "%.2f");
	ImGui::SliderFloat("Sky Reflection Strength", &_skyReflectionStrength, 0.0f, 1.0f, "%.2f");
	ImGui::SliderFloat("Sun Glitter Intensity", &_sunSpecularIntensity, 0.0f, 5.0f, "%.2f");
	ImGui::SliderFloat("Water Roughness (Glitter Size)", &_waterRoughness, 0.03f, 0.50f, "%.3f");
	ImGui::SliderFloat("Wave Crest SSS (Subsurface Glow)", &_subsurfaceStrength, 0.0f, 1.0f, "%.2f");
	ImGui::Checkbox("Write to Depth Buffer", &_writeDepth);

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.45f, 1.0f), "Layer 4: Crest Whitecaps & Shoreline Depth Foam (Plan B):");
	ImGui::SliderFloat("Crest Foam Threshold", &_foamThreshold, 0.05f, 0.95f, "%.2f");
	ImGui::SliderFloat("Foam Brightness / Strength", &_foamStrength, 0.0f, 1.0f, "%.2f");
	ImGui::SliderFloat("Foam Pattern Scale", &_foamPatternScale, 0.2f, 10.0f, "%.1f");
	ImGui::Checkbox("Screen-Space G-Buffer Shoreline (Auto All Objects)", &_useScreenSpaceShoreline);
	if (ImGui::Checkbox("Sync Depth with ProceduralMesh Terrain", &_syncWithProceduralTerrain)) {
		UpdateTerrainDepthBake(true);
	}
	ImGui::SliderFloat("Shoreline Soft Fade Distance", &_shoreFadeDistance, 0.01f, 3.0f, "%.2f");
	ImGui::SliderFloat("Shoreline Foam Width", &_shoreFoamWidth, 0.0f, 4.0f, "%.2f");

	if (dirtyMesh) {
		RebuildMesh();
	}
}
