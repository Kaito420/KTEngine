#include "SkyDome.h"
#include "GameObject.h"
#include "Light.h"
#include "Manager.h"
#include "Scene.h"
#include "Texture.h"
#include "Shader.h"
#include "ShaderManager.h"
#include "Profiler.h"
#include "imgui.h"
#include <vector>
#include <cmath>
#include <algorithm>

void SkyDome::BuildSphereMesh() {
	if (!Renderer::GetDeviceDX12()) return;

	constexpr int stackCount = 32;
	constexpr int sliceCount = 32;
	constexpr float radius   = 1.0f;

	std::vector<Vertex> vertices;
	std::vector<unsigned int> indices;

	vertices.push_back({
		XMFLOAT3(0.0f, radius, 0.0f),
		XMFLOAT3(0.0f, 1.0f, 0.0f),
		XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f),
		XMFLOAT2(0.5f, 0.0f)
	});

	float phiStep   = XM_PI / static_cast<float>(stackCount);
	float thetaStep = XM_2PI / static_cast<float>(sliceCount);

	for (int i = 1; i <= stackCount - 1; ++i) {
		float phi = i * phiStep;
		for (int j = 0; j <= sliceCount; ++j) {
			float theta = j * thetaStep;
			XMFLOAT3 pos(
				radius * std::sinf(phi) * std::cosf(theta),
				radius * std::cosf(phi),
				radius * std::sinf(phi) * std::sinf(theta)
			);
			XMFLOAT3 normal = pos;
			XMFLOAT2 uv(theta / XM_2PI, phi / XM_PI);
			vertices.push_back({ pos, normal, XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f), uv });
		}
	}

	vertices.push_back({
		XMFLOAT3(0.0f, -radius, 0.0f),
		XMFLOAT3(0.0f, -1.0f, 0.0f),
		XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f),
		XMFLOAT2(0.5f, 1.0f)
	});

	for (unsigned int i = 0; i < static_cast<unsigned int>(sliceCount); ++i) {
		indices.push_back(0);
		indices.push_back((i + 1) % sliceCount + 1);
		indices.push_back(i + 1);
	}

	unsigned int baseIndex = 1;
	unsigned int ringVertexCount = static_cast<unsigned int>(sliceCount + 1);
	for (unsigned int i = 0; i < static_cast<unsigned int>(stackCount - 2); ++i) {
		for (unsigned int j = 0; j < static_cast<unsigned int>(sliceCount); ++j) {
			indices.push_back(baseIndex + i * ringVertexCount + j);
			indices.push_back(baseIndex + i * ringVertexCount + j + 1);
			indices.push_back(baseIndex + (i + 1) * ringVertexCount + j);

			indices.push_back(baseIndex + (i + 1) * ringVertexCount + j);
			indices.push_back(baseIndex + i * ringVertexCount + j + 1);
			indices.push_back(baseIndex + (i + 1) * ringVertexCount + j + 1);
		}
	}

	unsigned int southPoleIndex = static_cast<unsigned int>(vertices.size()) - 1;
	baseIndex = southPoleIndex - ringVertexCount;
	for (unsigned int i = 0; i < static_cast<unsigned int>(sliceCount); ++i) {
		indices.push_back(southPoleIndex);
		indices.push_back(baseIndex + i);
		indices.push_back(baseIndex + i + 1);
	}

	_vertexCount = static_cast<unsigned int>(vertices.size());
	_indexCount  = static_cast<unsigned int>(indices.size());

	_vertexBuffer = Renderer::CreateVertexBuffer(sizeof(Vertex), _vertexCount);
	if (_vertexBuffer && _vertexBuffer->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_vertexBuffer->Resource->Map(0, nullptr, &data))) {
			memcpy(data, vertices.data(), sizeof(Vertex) * vertices.size());
			_vertexBuffer->Resource->Unmap(0, nullptr);
		}
	}

	_indexBuffer = Renderer::CreateIndexBuffer(_indexCount);
	if (_indexBuffer && _indexBuffer->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_indexBuffer->Resource->Map(0, nullptr, &data))) {
			memcpy(data, indices.data(), sizeof(unsigned int) * indices.size());
			_indexBuffer->Resource->Unmap(0, nullptr);
		}
	}
}

Light* SkyDome::FindSceneLight() const {
	auto scene = Manager::GetCurrentScene();
	if (!scene) return nullptr;
	for (const auto& obj : scene->GetGameObjects()) {
		if (!obj || !obj->GetActive()) continue;
		if (auto* light = dynamic_cast<Light*>(obj.get())) {
			return light;
		}
	}
	return nullptr;
}

void SkyDome::SyncSunAnglesFromLight() {
	Light* light = FindSceneLight();
	if (!light) return;

	// Light.Direction points from sun toward ground -> negate to obtain sun direction
	float sx = -light->_lightData.Direction.x;
	float sy = -light->_lightData.Direction.y;
	float sz = -light->_lightData.Direction.z;
	float len = std::sqrt(sx * sx + sy * sy + sz * sz);
	if (len < 1e-5f) return;

	sx /= len;
	sy /= len;
	sz /= len;

	constexpr float RAD2DEG = 180.0f / 3.1415926535f;
	_sunElevationDeg = std::asin(std::clamp(sy, -1.0f, 1.0f)) * RAD2DEG;
	if (std::fabs(sx) > 1e-4f || std::fabs(sz) > 1e-4f) {
		_sunAzimuthDeg = std::atan2(sx, sz) * RAD2DEG;
	}
}

void SkyDome::ApplySunAnglesToLight() {
	Light* light = FindSceneLight();
	if (!light) return;

	constexpr float DEG2RAD = 3.1415926535f / 180.0f;
	float el = _sunElevationDeg * DEG2RAD;
	float az = _sunAzimuthDeg   * DEG2RAD;

	float cosEl = std::cos(el);
	float sunX = cosEl * std::sin(az);
	float sunY = std::sin(el);
	float sunZ = cosEl * std::cos(az);

	// Light.Direction points from sun toward scene (opposite of sun direction)
	light->_lightData.Direction = XMFLOAT4(-sunX, -sunY, -sunZ, 0.0f);
	if (_skyMode == static_cast<int>(SkyMode::Procedural) && _enableAtmosphere && _autoSyncLightColor) {
		SyncLightColorsFromSun();
	}
	Renderer::SetLight(light->_lightData);
}

void SkyDome::SyncLightColorsFromSun() {
	Light* light = FindSceneLight();
	if (!light) return;

	constexpr float DEG2RAD = 3.1415926535f / 180.0f;
	float sunY = std::sin(_sunElevationDeg * DEG2RAD);
	float clampedSunY = std::clamp(sunY, 0.0f, 1.0f);

	// Match SkyCommon.hlsl GetSunTransmittanceColor() RGB wavelength attenuation
	float thickness = std::clamp(_atmosphereThickness, 0.005f, 0.5f);
	float opticalDepth = thickness + std::pow(1.0f - clampedSunY, 10.0f) * (1.0f - thickness);

	// 1 / pow((0.630, 0.532, 0.467), 4) = (6.348, 12.482, 21.023)
	float trR = std::exp(-opticalDepth * 6.348f  * 0.22f);
	float trG = std::exp(-opticalDepth * 12.482f * 0.22f);
	float trB = std::exp(-opticalDepth * 21.023f * 0.22f);

	// Smooth day-to-night factor matching shader
	auto smoothstep = [](float edge0, float edge1, float x) -> float {
		float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	float dayFade    = smoothstep(-0.12f, 0.08f, sunY);
	float sunsetFade = smoothstep(-0.02f, 0.30f, sunY);

	// Normalize transmittance slightly so sunset stays luminous while keeping rich warm tint
	float maxTr = (std::max)({ trR, trG, trB, 0.001f });
	float normFactor = 1.0f / (0.35f + 0.65f * maxTr);
	float sunR = std::clamp(trR * normFactor, 0.0f, 1.0f);
	float sunG = std::clamp(trG * normFactor, 0.0f, 1.0f);
	float sunB = std::clamp(trB * normFactor, 0.0f, 1.0f);

	// Blend between cool dim moonlight at night and physical sun transmittance during day/sunset
	float nightDiffR = 0.14f, nightDiffG = 0.18f, nightDiffB = 0.32f;
	light->_lightData.Diffuse = XMFLOAT4(
		nightDiffR + (sunR - nightDiffR) * dayFade,
		nightDiffG + (sunG - nightDiffG) * dayFade,
		nightDiffB + (sunB - nightDiffB) * dayFade,
		1.0f
	);

	// Ambient shifts from cool blue sky (noon) -> warm twilight mauve (sunset) -> dark indigo (night)
	float noonAmbR = 0.34f, noonAmbG = 0.44f, noonAmbB = 0.60f;
	float duskAmbR = 0.36f, duskAmbG = 0.24f, duskAmbB = 0.28f;
	float dayAmbR  = duskAmbR + (noonAmbR - duskAmbR) * sunsetFade;
	float dayAmbG  = duskAmbG + (noonAmbG - duskAmbG) * sunsetFade;
	float dayAmbB  = duskAmbB + (noonAmbB - duskAmbB) * sunsetFade;

	float nightAmbR = 0.06f, nightAmbG = 0.08f, nightAmbB = 0.15f;
	light->_lightData.Ambient = XMFLOAT4(
		nightAmbR + (dayAmbR - nightAmbR) * dayFade,
		nightAmbG + (dayAmbG - nightAmbG) * dayFade,
		nightAmbB + (dayAmbB - nightAmbB) * dayFade,
		1.0f
	);

	Renderer::SetLight(light->_lightData);
}

SKY_BUFFER SkyDome::BuildSkyBuffer() const {
	constexpr float DEG2RAD = 3.1415926535f / 180.0f;
	float windRad   = _cloudWindDirDeg * DEG2RAD;
	float sunRad    = std::clamp(_sunAngularRadiusDeg, 0.15f, 6.0f) * DEG2RAD;
	float sunCosThr = std::cos(sunRad);

	auto shaderComp = _owner ? _owner->GetComponent<Shader>() : nullptr;
	const TEXTURE* skyTex = shaderComp ? shaderComp->GetTexture() : nullptr;

	SKY_BUFFER buf = {};
	buf.SkyMode          = _skyMode;
	buf.EnableClouds     = _enableClouds ? 1 : 0;
	buf.EnableAtmosphere = _enableAtmosphere ? 1 : 0;
	buf.Time             = _time;

	buf.SkyBaseColor     = { _skyBaseColor.x, _skyBaseColor.y, _skyBaseColor.z, _horizonFogDensity };
	buf.HorizonColor     = { _horizonColor.x, _horizonColor.y, _horizonColor.z, _horizonFogStrength };
	buf.CloudColor       = { _cloudColor.x, _cloudColor.y, _cloudColor.z, _cloudOpacity };
	buf.CloudShadowColor = { _cloudShadowColor.x, _cloudShadowColor.y, _cloudShadowColor.z, _cloudShadowContrast };

	buf.CloudParams      = { _cloudAltitude, _cloudScale, _cloudWarpStrength, _cloudSpeed };
	buf.CloudWindDir     = { std::cos(windRad), std::sin(windRad), _cloudGain, _cloudBias };

	buf.AtmosphereParams = { _atmosphereThickness, _rayleighStrength, _mieG, _mieStrength };
	buf.SunParams        = { sunCosThr, _sunDiskIntensity, _iblStrength, _skyExposureScale };
	buf.IblAndFogParams  = {
		_skyAmbientStrength,
		_enableAerialFog ? _aerialFogDensity : 0.0f,
		_aerialFogMaxOpacity,
		(skyTex != nullptr) ? 1.0f : 0.0f
	};
	return buf;
}

void SkyDome::Awake() {
	_executeInEditor = true;

	if (_owner) {
		auto shaderComp = _owner->GetComponent<Shader>();
		if (!shaderComp) {
			shaderComp = _owner->AddComponent<Shader>();
			if (shaderComp) shaderComp->SetShadingModelID(3); // Unlit
		} else if (shaderComp->GetShadingModelID() == 0) {
			shaderComp->SetShadingModelID(3);
		}
		if (shaderComp && shaderComp->GetTexturePath().empty()) {
			shaderComp->SetTexturePath("asset/texture/Space.jpg");
		}
	}

	BuildSphereMesh();
	SyncSunAnglesFromLight();
}

void SkyDome::OnDestroy() {
	_vertexBuffer.reset();
	_indexBuffer.reset();
	_vertexCount = 0;
	_indexCount  = 0;
}

void SkyDome::Update() {
	if (!_vertexBuffer || !_indexBuffer || _indexCount == 0) {
		BuildSphereMesh();
	}

	// Keep SkyDome's elevation/azimuth display in sync when user edits the Light component directly
	SyncSunAnglesFromLight();

	// Phase 3: Automatically sync directional Light Diffuse/Ambient tint with sun altitude
	if (_skyMode == static_cast<int>(SkyMode::Procedural) && _enableAtmosphere && _autoSyncLightColor) {
		SyncLightColorsFromSun();
	}

	bool shouldAdvance = (Manager::GetMode() == EngineMode::Runtime) || _animateInEditor;
	if (shouldAdvance && _skyMode == static_cast<int>(SkyMode::Procedural)) {
		float dt = Profiler::GetLastFrameTime() * 0.001f;
		if (dt <= 0.0f || dt > 0.1f) {
			dt = 1.0f / 60.0f;
		}
		_time += dt;
		if (_time > 100000.0f) {
			_time -= 100000.0f;
		}
	}

	// Publish shared SkyBuffer (b7) & Sky Environment Texture (t4) every frame for SkyPS, DeferredPS & WaterPS
	auto shaderComp = _owner ? _owner->GetComponent<Shader>() : nullptr;
	Renderer::SetSkyEnvironmentTexture(shaderComp ? shaderComp->GetTexture() : nullptr);
	Renderer::SetSkyBuffer(BuildSkyBuffer());
}

void SkyDome::Render() const {
	// Rendered in the dedicated background pass (RenderActiveSky) right after Deferred Lighting
	// so SkyDome never pollutes G-Buffer depth/world-position and always draws behind WaterField.
}

void SkyDome::RenderSky() const {
	if (!_owner || !_vertexBuffer || !_indexBuffer || _indexCount == 0) return;

	auto cmdList = Renderer::GetCommandListDX12();
	if (!cmdList) return;

	// Ensure shared SkyBuffer (b7) & Sky Environment Texture (t4) are bound with latest values for this view
	auto envShaderComp = _owner->GetComponent<Shader>();
	Renderer::SetSkyEnvironmentTexture(envShaderComp ? envShaderComp->GetTexture() : nullptr);
	Renderer::SetSkyBuffer(BuildSkyBuffer());

	// DepthEnable = true (LESS_EQUAL), DepthWrite = false, CullMode = FRONT (inside unit sphere)
	// blendMode = 1 (Forward pass convention; SkyPS outputs alpha = 1.0f for full opaque background replacement)
	ID3D12PipelineState* pso = ShaderManager::Instance().GetPipelineState(
		"SkyVS", "SkyPS",
		1,
		D3D12_CULL_MODE_FRONT,
		true,
		false,
		D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
	);
	if (!pso) return;
	cmdList->SetPipelineState(pso);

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

	XMMATRIX worldMatrix = _owner->GetWorldMatrix();
	Renderer::SetWorldMatrix(worldMatrix);

	// Bind Material & Sky Texture for Texture SkyDome mode (SkyMode == 0)
	auto shaderComp = _owner->GetComponent<Shader>();
	const TEXTURE* skyTex = shaderComp ? shaderComp->GetTexture() : nullptr;

	MATERIAL material = {};
	material.BaseColor     = { 1.0f, 1.0f, 1.0f, 1.0f };
	material.Ambient       = { 1.0f, 1.0f, 0.0f, 0.0f };
	material.TextureEnable = (skyTex != nullptr);
	if (shaderComp) {
		XMFLOAT4 scColor = shaderComp->GetBaseColor();
		if (skyTex && scColor.x == 0.0f && scColor.y == 0.0f && scColor.z == 0.0f) {
			scColor = { 1.0f, 1.0f, 1.0f, 1.0f };
		}
		material.BaseColor = scColor;
		shaderComp->FillMaterialStruct(material);
	}
	Renderer::SetConstant(3, &material, sizeof(material));

	if (skyTex) {
		Renderer::SetTexture(6, skyTex);
	}

	cmdList->DrawIndexedInstanced(_indexCount, 1, 0, 0, 0);
	Profiler::RecordDrawCall(static_cast<int>(_vertexCount), static_cast<int>(_indexCount));
}

void SkyDome::RenderActiveSky() {
	auto scene = Manager::GetCurrentScene();
	if (!scene) return;

	for (const auto& obj : scene->GetGameObjects()) {
		if (!obj || !obj->GetActive()) continue;
		if (auto* skyDome = obj->GetComponent<SkyDome>()) {
			if (skyDome->GetActive()) {
				skyDome->RenderSky();
				return;
			}
		}
	}

	// No active SkyDome in scene -> keep shared SkyBuffer & environment texture inactive
	SKY_BUFFER inactiveBuf = {};
	inactiveBuf.SkyMode = 0;
	Renderer::SetSkyEnvironmentTexture(nullptr);
	Renderer::SetSkyBuffer(inactiveBuf);
}

void SkyDome::ShowUI() {
	ImGui::TextColored(ImVec4(0.45f, 0.88f, 1.0f, 1.0f), "SkyDome (Texture / Procedural Sky)");

	const char* skyModes[] = {
		"Texture SkyDome",
		"Procedural Sky (Atmosphere & Clouds)"
	};
	ImGui::Combo("Sky Mode", &_skyMode, skyModes, IM_ARRAYSIZE(skyModes));

	auto drawIblAndFogUI = [&]() {
		ImGui::Separator();
		ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.85f, 1.0f), "Environment Mapping (IBL) & Scene Aerial Fog:");
		ImGui::SliderFloat("IBL Specular Reflection Strength", &_iblStrength, 0.0f, 2.5f, "%.2f");
		ImGui::SliderFloat("Diffuse Sky Ambient Blend", &_skyAmbientStrength, 0.0f, 1.0f, "%.2f");
		ImGui::Checkbox("Enable Scene Distance Fog (Aerial)", &_enableAerialFog);
		if (_enableAerialFog) {
			ImGui::SliderFloat("Aerial Fog Density", &_aerialFogDensity, 0.0001f, 0.03f, "%.4f");
			ImGui::SliderFloat("Aerial Fog Max Opacity", &_aerialFogMaxOpacity, 0.0f, 1.0f, "%.2f");
		}
	};

	if (_skyMode == static_cast<int>(SkyMode::Texture)) {
		ImGui::TextWrapped("Using equirectangular texture from the attached Shader component (also bound to t4 for IBL & Water reflection).");
		if (_owner) {
			auto shaderComp = _owner->GetComponent<Shader>();
			if (shaderComp) {
				std::string texPath = shaderComp->GetTexturePath();
				ImGui::Text("Current Texture: %s", texPath.empty() ? "(None)" : texPath.c_str());
			}
		}
		ImGui::SliderFloat("Sky Exposure Scale", &_skyExposureScale, 0.1f, 3.0f, "%.2f");
		drawIblAndFogUI();
		return;
	}

	// 1-Click Time-of-Day & Sky Presets (updates Atmosphere, Clouds, and Directional Light Sun Angle)
	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.98f, 0.88f, 0.45f, 1.0f), "1-Click Time of Day & Weather Presets:");
	if (ImGui::SmallButton("Clear Noon")) {
		_enableAtmosphere    = true;
		_enableClouds        = true;
		_atmosphereThickness = 0.05f;
		_rayleighStrength    = 0.28f;
		_mieG                = 0.990f;
		_mieStrength         = 0.55f;
		_sunAngularRadiusDeg = 1.0f;
		_sunDiskIntensity    = 10.0f;
		_sunElevationDeg     = 58.0f;
		_cloudColor          = { 1.00f, 1.00f, 1.00f };
		_cloudShadowColor    = { 0.48f, 0.56f, 0.72f };
		_cloudOpacity        = 0.90f;
		_cloudShadowContrast = 0.42f;
		_cloudGain           = 2.3f;
		_cloudBias           = -0.25f;
		ApplySunAnglesToLight();
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Golden Hour")) {
		_enableAtmosphere    = true;
		_enableClouds        = true;
		_atmosphereThickness = 0.055f;
		_rayleighStrength    = 0.32f;
		_mieG                = 0.988f;
		_mieStrength         = 0.85f;
		_sunAngularRadiusDeg = 1.25f;
		_sunDiskIntensity    = 12.0f;
		_sunElevationDeg     = 11.0f;
		_cloudColor          = { 1.00f, 0.96f, 0.90f };
		_cloudShadowColor    = { 0.45f, 0.44f, 0.58f };
		_cloudOpacity        = 0.95f;
		_cloudShadowContrast = 0.50f;
		_cloudGain           = 2.5f;
		_cloudBias           = -0.08f;
		ApplySunAnglesToLight();
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Sunset")) {
		_enableAtmosphere    = true;
		_enableClouds        = true;
		_atmosphereThickness = 0.06f;
		_rayleighStrength    = 0.36f;
		_mieG                = 0.985f;
		_mieStrength         = 1.15f;
		_sunAngularRadiusDeg = 1.45f;
		_sunDiskIntensity    = 14.0f;
		_sunElevationDeg     = 3.0f;
		_cloudColor          = { 1.00f, 0.92f, 0.84f };
		_cloudShadowColor    = { 0.38f, 0.34f, 0.50f };
		_cloudOpacity        = 0.95f;
		_cloudShadowContrast = 0.55f;
		_cloudGain           = 2.5f;
		_cloudBias           = -0.02f;
		ApplySunAnglesToLight();
	}
	if (ImGui::SmallButton("Overcast")) {
		_enableAtmosphere    = true;
		_enableClouds        = true;
		_atmosphereThickness = 0.08f;
		_rayleighStrength    = 0.22f;
		_mieG                = 0.960f;
		_mieStrength         = 0.35f;
		_sunElevationDeg     = 35.0f;
		_cloudColor          = { 0.85f, 0.88f, 0.92f };
		_cloudShadowColor    = { 0.36f, 0.40f, 0.48f };
		_cloudOpacity        = 0.96f;
		_cloudShadowContrast = 0.62f;
		_cloudGain           = 2.8f;
		_cloudBias           = 0.35f;
		ApplySunAnglesToLight();
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Night / Dusk")) {
		_enableAtmosphere    = true;
		_enableClouds        = true;
		_atmosphereThickness = 0.05f;
		_rayleighStrength    = 0.28f;
		_mieG                = 0.990f;
		_mieStrength         = 0.60f;
		_sunElevationDeg     = -8.0f;
		_cloudColor          = { 0.70f, 0.78f, 0.92f };
		_cloudShadowColor    = { 0.18f, 0.22f, 0.32f };
		_cloudOpacity        = 0.75f;
		_cloudShadowContrast = 0.45f;
		_cloudGain           = 2.2f;
		_cloudBias           = -0.15f;
		ApplySunAnglesToLight();
	}

	// Phase 2: Atmospheric Scattering & Sun Direction Sync
	ImGui::Separator();
	ImGui::TextColored(ImVec4(1.00f, 0.78f, 0.42f, 1.0f), "Atmosphere Scattering & Sun (Directional Light Sync):");
	ImGui::Checkbox("Enable Rayleigh + Mie Atmosphere", &_enableAtmosphere);

	if (_enableAtmosphere) {
		Light* sceneLight = FindSceneLight();
		if (sceneLight) {
			bool sunAngleChanged = false;
			if (ImGui::SliderFloat("Sun Elevation (Time of Day)", &_sunElevationDeg, -15.0f, 90.0f, "%.1f deg")) {
				sunAngleChanged = true;
			}
			if (ImGui::SliderFloat("Sun Azimuth (Compass)", &_sunAzimuthDeg, -180.0f, 180.0f, "%.1f deg")) {
				sunAngleChanged = true;
			}
			if (sunAngleChanged) {
				ApplySunAnglesToLight();
			}
			if (ImGui::Checkbox("Auto-Sync Light Color with Sun", &_autoSyncLightColor) && _autoSyncLightColor) {
				SyncLightColorsFromSun();
			}
		} else {
			ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "No active Light found in scene (using default sun direction).");
		}

		ImGui::SliderFloat("Atmosphere Thickness", &_atmosphereThickness, 0.01f, 0.30f, "%.3f");
		ImGui::SliderFloat("Rayleigh Scattering Strength", &_rayleighStrength, 0.02f, 1.00f, "%.3f");
		ImGui::SliderFloat("Mie Anisotropy (g)", &_mieG, 0.700f, 0.998f, "%.3f");
		ImGui::SliderFloat("Mie Sun Halo Strength", &_mieStrength, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("Sun Disk Size (deg)", &_sunAngularRadiusDeg, 0.20f, 5.00f, "%.2f deg");
		ImGui::SliderFloat("Sun Disk Brightness", &_sunDiskIntensity, 0.0f, 30.0f, "%.1f");
		ImGui::SliderFloat("Sky Exposure Scale", &_skyExposureScale, 0.1f, 3.0f, "%.2f");
		ImGui::SliderFloat("Cloud Horizon Fog Density", &_horizonFogDensity, 0.0f, 0.0002f, "%.6f");
		ImGui::SliderFloat("Cloud Horizon Fog Strength", &_horizonFogStrength, 0.0f, 1.0f, "%.2f");
	} else {
		ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "Simple Gradient Sky & Horizon Fog:");
		ImGui::ColorEdit3("Zenith Sky Color", &_skyBaseColor.x);
		ImGui::ColorEdit3("Horizon / Fog Color", &_horizonColor.x);
		ImGui::SliderFloat("Horizon Fog Density", &_horizonFogDensity, 0.0f, 0.0002f, "%.6f");
		ImGui::SliderFloat("Horizon Fog Strength", &_horizonFogStrength, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Sky Exposure Scale", &_skyExposureScale, 0.1f, 3.0f, "%.2f");
	}

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.90f, 0.95f, 1.0f, 1.0f), "Procedural Clouds (Domain-Warped FBM):");
	ImGui::Checkbox("Enable Clouds", &_enableClouds);
	if (_enableClouds) {
		ImGui::ColorEdit3("Cloud Lit Color", &_cloudColor.x);
		ImGui::ColorEdit3("Cloud Shadow Color", &_cloudShadowColor.x);
		ImGui::SliderFloat("Cloud Opacity", &_cloudOpacity, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Cloud Shadow Contrast", &_cloudShadowContrast, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Cloud Altitude", &_cloudAltitude, 100.0f, 2500.0f, "%.0f");
		ImGui::SliderFloat("Cloud Scale", &_cloudScale, 0.0003f, 0.01f, "%.4f");
		ImGui::SliderFloat("Domain Warp Strength", &_cloudWarpStrength, 0.0f, 6.0f, "%.2f");
		ImGui::SliderFloat("Cloud Gain (Contrast)", &_cloudGain, 0.5f, 6.0f, "%.2f");
		ImGui::SliderFloat("Cloud Coverage Bias", &_cloudBias, -1.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Cloud Speed", &_cloudSpeed, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("Cloud Wind Direction", &_cloudWindDirDeg, -180.0f, 180.0f, "%.1f deg");
		ImGui::Checkbox("Animate Clouds in Editor View", &_animateInEditor);
		ImGui::SameLine();
		if (ImGui::SmallButton("Reset Time")) {
			_time = 0.0f;
		}
	}

	drawIblAndFogUI();
}
