//=====================================================================================
// WaterField.cpp
// Author: Kaito Aoki
// Description: Implementation of WaterField Component (Plan A + Plan B).
//=====================================================================================

#include "WaterField.h"
#include "ProceduralMesh.h"
#include "RigidBody.h"
#include "Collider.h"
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

	void RetireWaterBuffers(std::unique_ptr<VERTEX_BUFFER>& vb, std::unique_ptr<VERTEX_BUFFER>& vbAlt, std::unique_ptr<INDEX_BUFFER>& ib) {
		if (vb) {
			s_retiredWaterVBs.push_back(std::move(vb));
			while (s_retiredWaterVBs.size() > 24) {
				s_retiredWaterVBs.pop_front();
			}
		}
		if (vbAlt) {
			s_retiredWaterVBs.push_back(std::move(vbAlt));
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
	RetireWaterBuffers(_vertexBuffer, _vertexBufferAlt, _indexBuffer);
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

		// In Editor Mode (when PhysicsSystem::Step isn't running), still step the 2D Shallow-Water wave grid
		// so interactive test waves or editor disturbances propagate smoothly in real time
		if (Manager::GetMode() == EngineMode::Editor && _enableFluidWaveSim && _fluidMaxActivity > 1e-5f) {
			StepShallowWaterGrid(dt);
		}
	}

	if (_fluidVerticesDirty) {
		SyncFluidGridToVertices();
		UploadDynamicVerticesToGPU();
		_fluidVerticesDirty = false;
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

	RetireWaterBuffers(_vertexBuffer, _vertexBufferAlt, _indexBuffer);
	_useAltVertexBuffer = false;

	unsigned int vCount = static_cast<unsigned int>(_vertices.size());
	_vertexBuffer    = Renderer::CreateVertexBuffer(sizeof(Vertex), vCount);
	_vertexBufferAlt = Renderer::CreateVertexBuffer(sizeof(Vertex), vCount);

	if (_vertexBuffer && _vertexBuffer->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_vertexBuffer->Resource->Map(0, nullptr, &data))) {
			memcpy(data, _vertices.data(), sizeof(Vertex) * _vertices.size());
			_vertexBuffer->Resource->Unmap(0, nullptr);
		}
	}
	if (_vertexBufferAlt && _vertexBufferAlt->Resource) {
		void* data = nullptr;
		if (SUCCEEDED(_vertexBufferAlt->Resource->Map(0, nullptr, &data))) {
			memcpy(data, _vertices.data(), sizeof(Vertex) * _vertices.size());
			_vertexBufferAlt->Resource->Unmap(0, nullptr);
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

void WaterField::UploadDynamicVerticesToGPU() {
	if (_vertices.empty()) return;
	// Swap to the alternate upload vertex buffer so we never overwrite a buffer currently read by an in-flight command list
	_useAltVertexBuffer = !_useAltVertexBuffer;
	VERTEX_BUFFER* targetVB = _useAltVertexBuffer ? _vertexBufferAlt.get() : _vertexBuffer.get();
	if (targetVB && targetVB->Resource && targetVB->Size == static_cast<unsigned int>(_vertices.size())) {
		void* data = nullptr;
		if (SUCCEEDED(targetVB->Resource->Map(0, nullptr, &data))) {
			memcpy(data, _vertices.data(), sizeof(Vertex) * _vertices.size());
			targetVB->Resource->Unmap(0, nullptr);
		}
	}
}

void WaterField::InitFluidSimGrid() {
	_simGridX = std::clamp(_segmentsX, 16, 128) + 1;
	_simGridZ = std::clamp(_segmentsZ, 16, 128) + 1;
	size_t totalCells = static_cast<size_t>(_simGridX) * _simGridZ;
	_fluidHeightCurr.assign(totalCells, 0.0f);
	_fluidHeightPrev.assign(totalCells, 0.0f);
	_fluidHeightTemp.assign(totalCells, 0.0f);
	_fluidSplashFoam.assign(totalCells, 0.0f);
	_fluidSimAccumulator = 0.0f;
	_fluidMaxActivity    = 0.0f;
	_fluidVerticesDirty  = false;
}

void WaterField::ClearFluidWaves() {
	std::fill(_fluidHeightCurr.begin(), _fluidHeightCurr.end(), 0.0f);
	std::fill(_fluidHeightPrev.begin(), _fluidHeightPrev.end(), 0.0f);
	std::fill(_fluidHeightTemp.begin(), _fluidHeightTemp.end(), 0.0f);
	std::fill(_fluidSplashFoam.begin(), _fluidSplashFoam.end(), 0.0f);
	_fluidMaxActivity   = 0.0f;
	_fluidVerticesDirty = true;
}

float WaterField::SampleFluidSimHeightAtLocalUV(float u, float v, float* outDhDx, float* outDhDz, float* outFoam) const {
	if (outDhDx) *outDhDx = 0.0f;
	if (outDhDz) *outDhDz = 0.0f;
	if (outFoam) *outFoam = 0.0f;

	if (!_enableFluidWaveSim || _fluidHeightCurr.empty() || _simGridX < 2 || _simGridZ < 2 || _fluidMaxActivity < 1e-6f) {
		return 0.0f;
	}

	float cu = std::clamp(u, 0.0f, 1.0f);
	float cv = std::clamp(v, 0.0f, 1.0f);

	float fx = cu * static_cast<float>(_simGridX - 1);
	float fz = cv * static_cast<float>(_simGridZ - 1);

	int ix0 = std::clamp(static_cast<int>(std::floor(fx)), 0, _simGridX - 2);
	int iz0 = std::clamp(static_cast<int>(std::floor(fz)), 0, _simGridZ - 2);
	int ix1 = ix0 + 1;
	int iz1 = iz0 + 1;

	float tx = fx - static_cast<float>(ix0);
	float tz = fz - static_cast<float>(iz0);

	auto atH = [&](int x, int z) -> float {
		int cx = std::clamp(x, 0, _simGridX - 1);
		int cz = std::clamp(z, 0, _simGridZ - 1);
		return _fluidHeightCurr[static_cast<size_t>(cz) * _simGridX + cx];
	};

	float h00 = atH(ix0, iz0);
	float h10 = atH(ix1, iz0);
	float h01 = atH(ix0, iz1);
	float h11 = atH(ix1, iz1);

	float hx0 = h00 + (h10 - h00) * tx;
	float hx1 = h01 + (h11 - h01) * tx;
	float h   = hx0 + (hx1 - hx0) * tz;

	if (outFoam && !_fluidSplashFoam.empty()) {
		float f00 = _fluidSplashFoam[static_cast<size_t>(iz0) * _simGridX + ix0];
		float f10 = _fluidSplashFoam[static_cast<size_t>(iz0) * _simGridX + ix1];
		float f01 = _fluidSplashFoam[static_cast<size_t>(iz1) * _simGridX + ix0];
		float f11 = _fluidSplashFoam[static_cast<size_t>(iz1) * _simGridX + ix1];
		float fx0 = f00 + (f10 - f00) * tx;
		float fx1 = f01 + (f11 - f01) * tx;
		*outFoam  = fx0 + (fx1 - fx0) * tz;
	}

	if (outDhDx || outDhDz) {
		KTVECTOR3 wScale = _owner ? _owner->GetWorldScale() : KTVECTOR3(1.0f, 1.0f, 1.0f);
		float worldW = (std::max)(0.1f, _width * std::fabs(wScale.x));
		float worldD = (std::max)(0.1f, _depth * std::fabs(wScale.z));
		float cellW  = worldW / static_cast<float>(_simGridX - 1);
		float cellD  = worldD / static_cast<float>(_simGridZ - 1);

		int cx = std::clamp(static_cast<int>(std::round(fx)), 0, _simGridX - 1);
		int cz = std::clamp(static_cast<int>(std::round(fz)), 0, _simGridZ - 1);
		// Note: +u corresponds to +X, +v corresponds to -Z
		if (outDhDx) {
			*outDhDx = (atH(cx + 1, cz) - atH(cx - 1, cz)) / (2.0f * (std::max)(1e-4f, cellW));
		}
		if (outDhDz) {
			*outDhDz = (atH(cx, cz - 1) - atH(cx, cz + 1)) / (2.0f * (std::max)(1e-4f, cellD));
		}
	}

	return h;
}

void WaterField::InjectFluidDisturbanceWorldXZ(float worldX, float worldZ, float worldRadius, float heightDelta, float splashFoam) {
	if (!_enableFluidWaveSim || !_owner || _fluidHeightCurr.empty() || _simGridX < 3 || _simGridZ < 3) {
		return;
	}

	XMMATRIX waterWorld = _owner->GetWorldMatrix();
	XMVECTOR det = XMMatrixDeterminant(waterWorld);
	XMMATRIX waterInvWorld = XMMatrixInverse(&det, waterWorld);

	XMVECTOR worldPt = XMVectorSet(worldX, _owner->GetWorldPosition().y, worldZ, 1.0f);
	XMVECTOR localPt = XMVector3TransformCoord(worldPt, waterInvWorld);

	float lx = XMVectorGetX(localPt);
	float lz = XMVectorGetZ(localPt);
	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;

	if (lx < -halfW || lx > halfW || lz < -halfD || lz > halfD) {
		return;
	}

	float u = (lx + halfW) / _width;
	float v = (halfD - lz) / _depth;

	KTVECTOR3 wScale = _owner->GetWorldScale();
	float worldW = (std::max)(0.1f, _width * std::fabs(wScale.x));
	float worldD = (std::max)(0.1f, _depth * std::fabs(wScale.z));
	float cellW  = worldW / static_cast<float>(_simGridX - 1);
	float cellD  = worldD / static_cast<float>(_simGridZ - 1);

	int centerX = static_cast<int>(std::round(u * static_cast<float>(_simGridX - 1)));
	int centerZ = static_cast<int>(std::round(v * static_cast<float>(_simGridZ - 1)));

	float effRadius = (std::max)(worldRadius, (std::max)(cellW, cellD) * 1.25f);
	int radCellsX = std::clamp(static_cast<int>(std::ceil(effRadius / (std::max)(1e-4f, cellW))), 1, 16);
	int radCellsZ = std::clamp(static_cast<int>(std::ceil(effRadius / (std::max)(1e-4f, cellD))), 1, 16);

	float maxH = (std::max)(0.05f, _fluidMaxWaveHeight);

	for (int dz = -radCellsZ; dz <= radCellsZ; ++dz) {
		int iz = centerZ + dz;
		if (iz <= 0 || iz >= _simGridZ - 1) continue;
		for (int dx = -radCellsX; dx <= radCellsX; ++dx) {
			int ix = centerX + dx;
			if (ix <= 0 || ix >= _simGridX - 1) continue;

			float distWorld = std::sqrt((dx * cellW) * (dx * cellW) + (dz * cellD) * (dz * cellD));
			if (distWorld > effRadius) continue;

			// Smooth cosine bell kernel
			float t = distWorld / effRadius;
			float kernel = 0.5f * (1.0f + std::cos(t * 3.1415926535f));

			size_t idx = static_cast<size_t>(iz) * _simGridX + ix;
			_fluidHeightCurr[idx] = std::clamp(_fluidHeightCurr[idx] + heightDelta * kernel, -maxH, maxH);
			if (splashFoam > 0.0f) {
				_fluidSplashFoam[idx] = std::clamp(_fluidSplashFoam[idx] + splashFoam * kernel, 0.0f, 1.0f);
			}
			_fluidMaxActivity = (std::max)(_fluidMaxActivity, std::fabs(_fluidHeightCurr[idx]) + _fluidSplashFoam[idx]);
		}
	}

	_fluidVerticesDirty = true;
}

void WaterField::StepShallowWaterGrid(float dt) {
	if (!_enableFluidWaveSim || _fluidHeightCurr.empty() || _simGridX < 3 || _simGridZ < 3) {
		return;
	}
	if (_fluidMaxActivity < 1e-5f) {
		return;
	}

	KTVECTOR3 wScale = _owner ? _owner->GetWorldScale() : KTVECTOR3(1.0f, 1.0f, 1.0f);
	float worldW = (std::max)(0.1f, _width * std::fabs(wScale.x));
	float worldD = (std::max)(0.1f, _depth * std::fabs(wScale.z));
	float dx = (std::max)(1e-3f, (std::min)(worldW / static_cast<float>(_simGridX - 1), worldD / static_cast<float>(_simGridZ - 1)));

	// Fixed internal sub-step for unconditional 2D wave equation CFL stability
	constexpr float SIM_DT = 1.0f / 120.0f;
	_fluidSimAccumulator = (std::min)(0.05f, _fluidSimAccumulator + dt);

	float c = (std::max)(0.1f, _fluidWaveSpeed);
	// CFL Courant number squared: alpha = (c * dt / dx)^2, clamped to <= 0.38 for 9-point isotropic Laplacian stability
	float alpha = (c * SIM_DT / dx);
	alpha = (std::min)(0.38f, alpha * alpha);

	float dampingFactor = std::exp(-(std::max)(0.05f, _fluidWaveDamping) * SIM_DT);
	float foamDecay     = std::exp(-1.35f * SIM_DT);
	float maxH          = (std::max)(0.05f, _fluidMaxWaveHeight);

	bool stepped = false;
	while (_fluidSimAccumulator >= SIM_DT) {
		_fluidSimAccumulator -= SIM_DT;
		stepped = true;

		float maxAct = 0.0f;
		for (int iz = 1; iz < _simGridZ - 1; ++iz) {
			size_t row = static_cast<size_t>(iz) * _simGridX;
			size_t rowUp = static_cast<size_t>(iz - 1) * _simGridX;
			size_t rowDn = static_cast<size_t>(iz + 1) * _simGridX;
			for (int ix = 1; ix < _simGridX - 1; ++ix) {
				size_t idx = row + ix;
				float hC = _fluidHeightCurr[idx];
				float hP = _fluidHeightPrev[idx];

				// Isotropic 9-point Laplacian stencil so circular ripples propagate radially without square grid bias
				float orthoSum = _fluidHeightCurr[idx - 1] + _fluidHeightCurr[idx + 1]
				               + _fluidHeightCurr[rowUp + ix] + _fluidHeightCurr[rowDn + ix];
				float diagSum  = _fluidHeightCurr[rowUp + ix - 1] + _fluidHeightCurr[rowUp + ix + 1]
				               + _fluidHeightCurr[rowDn + ix - 1] + _fluidHeightCurr[rowDn + ix + 1];
				float laplacian = (orthoSum * 0.20f + diagSum * 0.05f) - hC;

				float velocityTerm = (hC - hP) * dampingFactor;
				float hNext = (hC + velocityTerm) + alpha * laplacian;
				hNext *= (0.9992f); // Gentle mean-level relaxation toward 0
				hNext = std::clamp(hNext, -maxH, maxH);

				_fluidHeightTemp[idx] = hNext;

				// Steep wave acceleration generates subtle additional crest foam
				float accel = std::fabs(laplacian);
				float foam = _fluidSplashFoam[idx] * foamDecay + std::clamp((accel - 0.02f) * 0.45f, 0.0f, 0.15f);
				foam = (foam < 1e-4f) ? 0.0f : std::clamp(foam, 0.0f, 1.0f);
				_fluidSplashFoam[idx] = foam;

				maxAct = (std::max)(maxAct, std::fabs(hNext) + foam);
			}
		}

		// Absorbing / soft zero-gradient boundary condition at the 4 edges
		for (int ix = 0; ix < _simGridX; ++ix) {
			_fluidHeightTemp[ix] = _fluidHeightTemp[_simGridX + ix] * 0.5f;
			_fluidHeightTemp[static_cast<size_t>(_simGridZ - 1) * _simGridX + ix] =
				_fluidHeightTemp[static_cast<size_t>(_simGridZ - 2) * _simGridX + ix] * 0.5f;
		}
		for (int iz = 0; iz < _simGridZ; ++iz) {
			_fluidHeightTemp[static_cast<size_t>(iz) * _simGridX] =
				_fluidHeightTemp[static_cast<size_t>(iz) * _simGridX + 1] * 0.5f;
			_fluidHeightTemp[static_cast<size_t>(iz) * _simGridX + (_simGridX - 1)] =
				_fluidHeightTemp[static_cast<size_t>(iz) * _simGridX + (_simGridX - 2)] * 0.5f;
		}

		_fluidHeightPrev.swap(_fluidHeightCurr);
		_fluidHeightCurr.swap(_fluidHeightTemp);
		_fluidMaxActivity = maxAct;

		if (_fluidMaxActivity < 1e-5f) {
			std::fill(_fluidHeightCurr.begin(), _fluidHeightCurr.end(), 0.0f);
			std::fill(_fluidHeightPrev.begin(), _fluidHeightPrev.end(), 0.0f);
			std::fill(_fluidSplashFoam.begin(), _fluidSplashFoam.end(), 0.0f);
			_fluidMaxActivity = 0.0f;
			break;
		}
	}

	if (stepped) {
		_fluidVerticesDirty = true;
	}
}

void WaterField::SyncFluidGridToVertices() {
	int vertsX = _segmentsX + 1;
	int vertsZ = _segmentsZ + 1;
	if (static_cast<int>(_vertices.size()) != vertsX * vertsZ) return;

	if (!_enableFluidWaveSim || _fluidMaxActivity < 1e-5f) {
		for (auto& vert : _vertices) {
			vert.normal  = XMFLOAT3(0.0f, 1.0f, 0.0f);
			vert.color.y = 0.0f;
			vert.color.z = 0.0f;
		}
		return;
	}

	for (int iz = 0; iz < vertsZ; ++iz) {
		float v = static_cast<float>(iz) / static_cast<float>(_segmentsZ);
		for (int ix = 0; ix < vertsX; ++ix) {
			float u = static_cast<float>(ix) / static_cast<float>(_segmentsX);
			float dhDx = 0.0f;
			float dhDz = 0.0f;
			float foam = 0.0f;
			float simH = SampleFluidSimHeightAtLocalUV(u, v, &dhDx, &dhDz, &foam);

			Vertex& vert = _vertices[static_cast<size_t>(iz) * vertsX + ix];
			vert.normal  = XMFLOAT3(dhDx, 1.0f, dhDz);
			vert.color.y = simH;
			vert.color.z = foam;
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
			vert.color    = XMFLOAT4(999.0f, 0.0f, 0.0f, 1.0f);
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

	InitFluidSimGrid();
	UpdateTerrainDepthBake(false);
	UploadBuffersToGPU();
}

float WaterField::SampleWaterHeightAtWorldXZ(float worldX, float worldZ) const {
	KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
	float baseWorldY = ownerPos.y;

	// Sample 2D Shallow-Water Fluid Simulation height at (worldX, worldZ)
	float simH = 0.0f;
	if (_enableFluidWaveSim && _owner && _fluidMaxActivity > 1e-6f) {
		XMMATRIX waterWorld = _owner->GetWorldMatrix();
		XMVECTOR det = XMMatrixDeterminant(waterWorld);
		XMMATRIX waterInvWorld = XMMatrixInverse(&det, waterWorld);
		XMVECTOR localPt = XMVector3TransformCoord(XMVectorSet(worldX, baseWorldY, worldZ, 1.0f), waterInvWorld);
		float lx = XMVectorGetX(localPt);
		float lz = XMVectorGetZ(localPt);
		float halfW = _width * 0.5f;
		float halfD = _depth * 0.5f;
		if (lx >= -halfW && lx <= halfW && lz >= -halfD && lz <= halfD) {
			float u = (lx + halfW) / _width;
			float v = (halfD - lz) / _depth;
			simH = SampleFluidSimHeightAtLocalUV(u, v);
		}
	}

	if (std::fabs(_waveAmplitude) < 1e-5f) {
		return baseWorldY + simH;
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
		return baseWorldY + (s1 * 0.7f + s2 * 0.3f) * _waveAmplitude + simH;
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
	return baseWorldY + h + simH;
}

void WaterField::StepFluidPhysics(float dt, const std::vector<RigidBody*>& rigidBodies) {
	if (!_enableWaterPhysics || !_owner || dt <= 0.0f) return;

	XMMATRIX waterWorld = _owner->GetWorldMatrix();
	XMVECTOR det = XMMatrixDeterminant(waterWorld);
	XMMATRIX waterInvWorld = XMMatrixInverse(&det, waterWorld);
	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;
	float baseWaterY = _owner->GetWorldPosition().y;

	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);
	KTVECTOR3 flowVel(std::cos(windRad) * _riverCurrentSpeed, 0.0f, std::sin(windRad) * _riverCurrentSpeed);

	struct BuoyancySamplePt {
		KTVECTOR3 worldPos;
		float     halfHeight;
		float     weight;
	};

	struct PendingFluidDisturbance {
		float worldX;
		float worldZ;
		float radius;
		float heightDelta;
		float splashFoam;
	};
	std::vector<PendingFluidDisturbance> pendingDisturbances;

	for (auto* rb : rigidBodies) {
		if (!rb || !rb->GetActive() || !rb->GetOwner() || !rb->GetOwner()->GetActive()) continue;
		GameObject* obj = rb->GetOwner();
		if (obj == _owner) continue;

		KTVECTOR3 centerWorld = obj->GetWorldPosition();
		// Quick AABB check against WaterField horizontal bounds in WaterField's local space
		XMVECTOR localCenterVec = XMVector3TransformCoord(XMVectorSet(centerWorld.x, baseWaterY, centerWorld.z, 1.0f), waterInvWorld);
		float lcx = XMVectorGetX(localCenterVec);
		float lcz = XMVectorGetZ(localCenterVec);
		if (lcx < -halfW - 4.0f || lcx > halfW + 4.0f || lcz < -halfD - 4.0f || lcz > halfD + 4.0f) {
			rb->_currentSubmergedRatio = 0.0f;
			continue;
		}

		// Build Multi-Point Buoyancy Sample Points based on attached Collider (Plan B + Plan C)
		BuoyancySamplePt points[9];
		int pointCount = 0;
		float bodyFootprintRadius = 0.5f;
		float bodyHalfHeight = 0.5f;

		if (auto* box = obj->GetComponent<ColliderBox>()) {
			centerWorld = box->GetWorldCenter();
			KTVECTOR3 ex = box->_extents;
			float hx = (std::max)(0.08f, ex.x * 0.85f);
			float hy = (std::max)(0.08f, ex.y * 0.85f);
			float hz = (std::max)(0.08f, ex.z * 0.85f);
			float ptHalfH = (std::max)(0.15f, ex.y);
			bodyFootprintRadius = (std::max)(0.25f, (ex.x + ex.z) * 0.5f);
			bodyHalfHeight = ptHalfH;

			const float signs[2] = { -1.0f, 1.0f };
			for (int sx = 0; sx < 2; ++sx) {
				for (int sy = 0; sy < 2; ++sy) {
					for (int sz = 0; sz < 2; ++sz) {
						KTVECTOR3 offset = box->_axis[0] * (signs[sx] * hx)
						                 + box->_axis[1] * (signs[sy] * hy)
						                 + box->_axis[2] * (signs[sz] * hz);
						points[pointCount++] = { centerWorld + offset, ptHalfH, 1.0f / 9.0f };
					}
				}
			}
			points[pointCount++] = { centerWorld, ptHalfH, 1.0f / 9.0f };
		} else if (auto* cap = obj->GetComponent<ColliderCapsule>()) {
			centerWorld = cap->GetWorldCenter();
			KTVECTOR3 wScale = obj->GetWorldScale();
			float rad = (std::max)(0.1f, cap->GetRadius() * (std::max)(std::fabs(wScale.x), std::fabs(wScale.z)));
			float halfSeg = (std::max)(0.05f, (cap->GetHeight() * std::fabs(wScale.y)) * 0.5f - rad);
			KTVECTOR3 up = obj->GetUp();
			KTVECTOR3 right = obj->GetRight();
			KTVECTOR3 fwd = obj->GetForward();
			bodyFootprintRadius = rad;
			bodyHalfHeight = rad + halfSeg;

			points[pointCount++] = { centerWorld,                        rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + up * halfSeg,         rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld - up * halfSeg,         rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + right * (rad * 0.8f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld - right * (rad * 0.8f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + fwd * (rad * 0.8f),   rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld - fwd * (rad * 0.8f),   rad, 1.0f / 7.0f };
		} else {
			float rad = 0.5f;
			if (auto* sph = obj->GetComponent<ColliderSphere>()) {
				centerWorld = sph->GetWorldCenter();
				KTVECTOR3 wScale = obj->GetWorldScale();
				float maxS = (std::max)({ std::fabs(wScale.x), std::fabs(wScale.y), std::fabs(wScale.z) });
				rad = (std::max)(0.1f, sph->_radius * maxS);
			} else {
				KTVECTOR3 wScale = obj->GetWorldScale();
				rad = (std::max)(0.15f, (std::fabs(wScale.x) + std::fabs(wScale.y) + std::fabs(wScale.z)) / 6.0f);
			}
			bodyFootprintRadius = rad;
			bodyHalfHeight = rad;
			float offsetR = rad * 0.75f;
			points[pointCount++] = { centerWorld,                                  rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3( offsetR, 0.0f, 0.0f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(-offsetR, 0.0f, 0.0f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f,  offsetR, 0.0f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, -offsetR, 0.0f), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, 0.0f,  offsetR), rad, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, 0.0f, -offsetR), rad, 1.0f / 7.0f };
		}

		float totalSubmerged = 0.0f;
		float waterYSum = 0.0f;
		float waterWeightSum = 0.0f;
		float gravityMag = 9.8f;
		float mass = (std::max)(0.01f, rb->_mass);
		float effectiveBuoyancy = std::clamp(rb->_buoyancyScale * _fluidBuoyancyMultiplier, 0.0f, 3.0f);

		float totalBuoyancyForceY = 0.0f;
		KTVECTOR3 totalBuoyancyTorque(0.0f, 0.0f, 0.0f);

		// Pass 1: Pure Multi-Point Buoyancy Sampling (read-only on fluid grid to prevent self-interference)
		for (int i = 0; i < pointCount; ++i) {
			const BuoyancySamplePt& sp = points[i];

			// Verify sample point is inside WaterField XZ bounds
			XMVECTOR localPt = XMVector3TransformCoord(XMVectorSet(sp.worldPos.x, baseWaterY, sp.worldPos.z, 1.0f), waterInvWorld);
			float lx = XMVectorGetX(localPt);
			float lz = XMVectorGetZ(localPt);
			if (lx < -halfW || lx > halfW || lz < -halfD || lz > halfD) {
				continue;
			}

			float waterY = SampleWaterHeightAtWorldXZ(sp.worldPos.x, sp.worldPos.z);
			float bottomLimitY = waterY - (std::max)(0.5f, _waterVolumeDepth);
			if (sp.worldPos.y + sp.halfHeight < bottomLimitY) {
				continue;
			}

			// Compute physical submergence ratio of this sample point [0..1]
			float depthBelowSurface = waterY - (sp.worldPos.y - sp.halfHeight);
			if (depthBelowSurface <= 0.0f) {
				continue;
			}

			float subRatio = std::clamp(depthBelowSurface / (2.0f * sp.halfHeight), 0.0f, 1.0f);
			totalSubmerged += subRatio * sp.weight;
			waterYSum += waterY * (subRatio * sp.weight);
			waterWeightSum += (subRatio * sp.weight);

			if (!rb->_isKinematic && rb->_invMass > 0.0f) {
				float upwardForceY = 0.0f;

				if (rb->_targetSubmergeDepth > 0.001f && effectiveBuoyancy >= 0.5f) {
					// Equilibrium Hover Mode: Float stably at (waterY - _targetSubmergeDepth)
					float targetY = waterY - rb->_targetSubmergeDepth;
					float depthError = targetY - sp.worldPos.y;
					float spring = std::clamp(depthError / (std::max)(0.25f, sp.halfHeight), -1.0f, 1.25f);
					float mult = std::clamp(1.0f + spring * effectiveBuoyancy, 0.0f, 2.5f);
					upwardForceY = sp.weight * (mass * gravityMag) * mult;
				} else {
					// Standard Archimedes Buoyancy (Floats on surface if effectiveBuoyancy > 1.0, sinks if < 1.0)
					float clampedBuoy = std::clamp(effectiveBuoyancy, 0.0f, 2.5f);
					upwardForceY = sp.weight * (mass * gravityMag) * clampedBuoy * subRatio;
				}

				totalBuoyancyForceY += upwardForceY;

				// Pure buoyancy righting torque (no velocity/drag cross-coupling -> cannot diverge)
				KTVECTOR3 arm = sp.worldPos - centerWorld;
				totalBuoyancyTorque += Cross(arm, KTVECTOR3(0.0f, upwardForceY, 0.0f));
			}
		}

		totalSubmerged = std::clamp(totalSubmerged, 0.0f, 1.0f);
		rb->_currentSubmergedRatio = totalSubmerged;
		float avgWaterY = (waterWeightSum > 1e-5f)
			? (waterYSum / waterWeightSum)
			: SampleWaterHeightAtWorldXZ(centerWorld.x, centerWorld.z);

		// Capture pre-damped velocity for accurate splash/wake wave generation
		KTVECTOR3 entryVel = rb->_velocity;

		if (totalSubmerged > 0.001f) {
			// Pass 2: Apply clamped buoyancy force & stabilized slope torque + unconditionally stable exponential water drag
			if (!rb->_isKinematic && rb->_invMass > 0.0f) {
				// Clamp max upward buoyancy acceleration to 2.5g so deep spawns rise smoothly instead of launching
				float maxBuoyForce = mass * gravityMag * 2.5f;
				totalBuoyancyForceY = std::clamp(totalBuoyancyForceY, 0.0f, maxBuoyForce);
				rb->ApplyForce(KTVECTOR3(0.0f, totalBuoyancyForceY, 0.0f));

				// Scale torque safely for small objects (since inertia I scales with R^2)
				float smallScaleSafety = std::clamp(bodyFootprintRadius / 0.5f, 0.15f, 1.0f);
				KTVECTOR3 scaledTorque = totalBuoyancyTorque * (_buoyancyTorqueScale * smallScaleSafety);
				float maxTorqueMag = mass * gravityMag * (std::max)(0.1f, bodyFootprintRadius) * 1.5f;
				float torqueMag = scaledTorque.Magnitude();
				if (torqueMag > maxTorqueMag && torqueMag > 1e-6f) {
					scaledTorque *= (maxTorqueMag / torqueMag);
				}
				rb->ApplyTorque(scaledTorque);

				// Unconditionally stable exponential linear water drag & river current advection:
				// v_next = v_flow + (v - v_flow) * exp(-k * dt) -> guaranteed 0 < exp <= 1, never overshoots or reverses!
				float linRateH = (std::max)(0.0f, _fluidDragCoefficient * rb->_waterDragScale * totalSubmerged);
				float linRateV = linRateH * 1.65f;
				float keepH = std::exp(-linRateH * dt);
				float keepV = std::exp(-linRateV * dt);

				rb->_velocity.x = flowVel.x + (rb->_velocity.x - flowVel.x) * keepH;
				rb->_velocity.y = rb->_velocity.y * keepV;
				rb->_velocity.z = flowVel.z + (rb->_velocity.z - flowVel.z) * keepH;

				// Unconditionally stable exponential angular water damping (independent of inertia tensor & scale)
				float angRate = (std::max)(0.0f, _fluidAngularDrag * rb->_waterDragScale * totalSubmerged);
				float keepAng = std::exp(-angRate * dt);
				rb->_angularVelocity *= keepAng;

				// Wake up floating bodies so they continuously respond to waves and ripples
				if (rb->IsSleeping() && (effectiveBuoyancy >= 0.95f || _fluidMaxActivity > 1e-3f || _waveAmplitude > 0.01f)) {
					rb->WakeUp();
				}
			}

			// Pass 3: Queue Two-Way Fluid Wave Disturbance (injected after all rigid bodies finish sampling)
			if (_enableFluidWaveSim && std::fabs(_fluidInteractionStrength) > 1e-4f) {
				float distFromSurface = std::fabs(avgWaterY - centerWorld.y);
				float surfaceBand = (std::max)(0.5f, bodyHalfHeight * 2.5f);
				if (distFromSurface < surfaceBand) {
					float surfaceWeight = 1.0f - (distFromSurface / surfaceBand);
					float vertSpeed = entryVel.y;
					float horizSpeed = std::sqrt(entryVel.x * entryVel.x + entryVel.z * entryVel.z);
					float speedMag = std::fabs(vertSpeed) + horizSpeed * 0.5f;

					if (speedMag > 0.15f) {
						float heightImpulse = std::clamp(vertSpeed * 0.28f - horizSpeed * 0.08f, -1.5f, 1.5f)
						                    * dt * _fluidInteractionStrength * surfaceWeight;
						float splash = std::clamp(speedMag * 0.18f * _fluidInteractionStrength * surfaceWeight, 0.0f, 0.65f);
						pendingDisturbances.push_back({
							centerWorld.x,
							centerWorld.z,
							(std::max)(0.30f, bodyFootprintRadius * 1.15f),
							heightImpulse,
							splash
						});
					}
				}
			}
		}
	}

	// Inject all queued RigidBody disturbances cleanly into the 2D Shallow-Water grid, then step the wave equation
	if (_enableFluidWaveSim) {
		for (const auto& d : pendingDisturbances) {
			InjectFluidDisturbanceWorldXZ(d.worldX, d.worldZ, d.radius, d.heightDelta, d.splashFoam);
		}
		StepShallowWaterGrid(dt);
	}
}

void WaterField::Render() const {
	if (!_owner || !_vertexBuffer || !_indexBuffer || _indexCount == 0) return;

	// WaterField is a translucent surface rendered in the Forward Pass after Deferred Lighting
	if (Renderer::IsShadowPass()) return;
	if (Renderer::IsGeometryPass()) return;

	auto cmdList = Renderer::GetCommandListDX12();
	if (!cmdList) return;

	VERTEX_BUFFER* activeVB = (_useAltVertexBuffer && _vertexBufferAlt) ? _vertexBufferAlt.get() : _vertexBuffer.get();
	if (!activeVB || !activeVB->Resource) return;

	D3D12_VERTEX_BUFFER_VIEW vbView = {};
	vbView.BufferLocation = activeVB->Resource->GetGPUVirtualAddress();
	vbView.StrideInBytes  = activeVB->Stride;
	vbView.SizeInBytes    = activeVB->Stride * activeVB->Size;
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

	ImGui::Separator();
	ImGui::TextColored(ImVec4(0.50f, 1.00f, 0.65f, 1.0f), "Layer 5: 2D Shallow-Water Fluid Sim & Multi-Point Buoyancy (Plan C+B):");
	ImGui::Checkbox("Enable Water Physics & Buoyancy Volume", &_enableWaterPhysics);
	if (_enableWaterPhysics) {
		ImGui::SliderFloat("Water Volume Depth (m)", &_waterVolumeDepth, 0.5f, 100.0f, "%.1f m");
		ImGui::SliderFloat("Fluid Buoyancy Multiplier", &_fluidBuoyancyMultiplier, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("Water Linear Drag", &_fluidDragCoefficient, 0.0f, 12.0f, "%.2f");
		ImGui::SliderFloat("Water Angular Drag", &_fluidAngularDrag, 0.0f, 10.0f, "%.2f");
		ImGui::SliderFloat("Multi-Point Wave Slope Torque", &_buoyancyTorqueScale, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("River / Wind Current Speed (m/s)", &_riverCurrentSpeed, 0.0f, 15.0f, "%.2f m/s");

		ImGui::Spacing();
		ImGui::Checkbox("Enable 2D Shallow-Water Wave Sim (Two-Way Coupling)", &_enableFluidWaveSim);
		if (_enableFluidWaveSim) {
			ImGui::Text("Sim Grid: %d x %d | Active Wave Energy: %.4f", _simGridX, _simGridZ, _fluidMaxActivity);
			ImGui::SliderFloat("Fluid Wave Speed (c)", &_fluidWaveSpeed, 0.5f, 12.0f, "%.2f m/s");
			ImGui::SliderFloat("Fluid Wave Damping", &_fluidWaveDamping, 0.1f, 6.0f, "%.2f");
			ImGui::SliderFloat("RigidBody -> Wave Splash Coupling", &_fluidInteractionStrength, 0.0f, 4.0f, "%.2f");
			ImGui::SliderFloat("Max Sim Wave Height", &_fluidMaxWaveHeight, 0.05f, 2.5f, "%.2f m");

			if (ImGui::SmallButton("Trigger Test Wave Splash at Center")) {
				KTVECTOR3 cPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
				InjectFluidDisturbanceWorldXZ(cPos.x, cPos.z, (std::max)(0.45f, _width * 0.06f), -0.35f, 0.90f);
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("Clear Fluid Waves")) {
				ClearFluidWaves();
			}
		}
	}

	if (dirtyMesh) {
		RebuildMesh();
	}
}
