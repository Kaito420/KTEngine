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
	_fluidVelX.assign(totalCells, 0.0f);
	_fluidVelZ.assign(totalCells, 0.0f);
	_fluidVelTempX.assign(totalCells, 0.0f);
	_fluidVelTempZ.assign(totalCells, 0.0f);
	_fluidAdvectTemp.assign(totalCells, 0.0f);
	_fluidSimAccumulator = 0.0f;
	_fluidMaxActivity    = 0.0f;
	_fluidVerticesDirty  = false;
}

void WaterField::ClearFluidWaves() {
	std::fill(_fluidHeightCurr.begin(), _fluidHeightCurr.end(), 0.0f);
	std::fill(_fluidHeightPrev.begin(), _fluidHeightPrev.end(), 0.0f);
	std::fill(_fluidHeightTemp.begin(), _fluidHeightTemp.end(), 0.0f);
	std::fill(_fluidSplashFoam.begin(), _fluidSplashFoam.end(), 0.0f);
	std::fill(_fluidVelX.begin(), _fluidVelX.end(), 0.0f);
	std::fill(_fluidVelZ.begin(), _fluidVelZ.end(), 0.0f);
	std::fill(_fluidVelTempX.begin(), _fluidVelTempX.end(), 0.0f);
	std::fill(_fluidVelTempZ.begin(), _fluidVelTempZ.end(), 0.0f);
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

void WaterField::SampleFluidSimVelocityAtLocalUV(float u, float v, float& outLocalVx, float& outLocalVz) const {
	outLocalVx = 0.0f;
	outLocalVz = 0.0f;

	if (!_enableFluidWaveSim || _fluidVelX.empty() || _fluidVelZ.empty() || _simGridX < 2 || _simGridZ < 2 || _fluidMaxActivity < 1e-6f) {
		return;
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

	size_t r0 = static_cast<size_t>(iz0) * _simGridX;
	size_t r1 = static_cast<size_t>(iz1) * _simGridX;

	float vx0 = _fluidVelX[r0 + ix0] + (_fluidVelX[r0 + ix1] - _fluidVelX[r0 + ix0]) * tx;
	float vx1 = _fluidVelX[r1 + ix0] + (_fluidVelX[r1 + ix1] - _fluidVelX[r1 + ix0]) * tx;
	outLocalVx = vx0 + (vx1 - vx0) * tz;

	float vz0 = _fluidVelZ[r0 + ix0] + (_fluidVelZ[r0 + ix1] - _fluidVelZ[r0 + ix0]) * tx;
	float vz1 = _fluidVelZ[r1 + ix0] + (_fluidVelZ[r1 + ix1] - _fluidVelZ[r1 + ix0]) * tx;
	outLocalVz = vz0 + (vz1 - vz0) * tz;
}

void WaterField::InjectFluidDisturbanceWorldXZ(float worldX, float worldZ, float worldRadius, float heightDelta, float splashFoam, float worldVelDeltaX, float worldVelDeltaZ, float radialOutflowSpeed) {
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

	float maxH   = (std::max)(0.05f, _fluidMaxWaveHeight);
	float maxVel = std::clamp((std::max)(0.1f, _fluidWaveSpeed) * 1.25f, 1.5f, 10.0f);

	// Project world XZ wake velocity impulse onto WaterField local +X / +Z horizontal axes
	KTVECTOR3 axisX = _owner->GetRight();
	KTVECTOR3 axisZ = _owner->GetForward();
	float localVelDeltaX = worldVelDeltaX * axisX.x + worldVelDeltaZ * axisX.z;
	float localVelDeltaZ = worldVelDeltaX * axisZ.x + worldVelDeltaZ * axisZ.z;
	bool hasVelImpulse    = (std::fabs(localVelDeltaX) > 1e-5f || std::fabs(localVelDeltaZ) > 1e-5f);
	bool hasRadialOutflow = (std::fabs(radialOutflowSpeed) > 1e-5f);

	for (int dz = -radCellsZ; dz <= radCellsZ; ++dz) {
		int iz = centerZ + dz;
		if (iz <= 0 || iz >= _simGridZ - 1) continue;
		for (int dx = -radCellsX; dx <= radCellsX; ++dx) {
			int ix = centerX + dx;
			if (ix <= 0 || ix >= _simGridX - 1) continue;

			float offsetX = dx * cellW;
			float offsetZ = dz * cellD; // Note: +dz corresponds to -localZ
			float distWorld = std::sqrt(offsetX * offsetX + offsetZ * offsetZ);
			if (distWorld > effRadius) continue;

			// Smooth cosine bell kernel for height & foam
			float t = distWorld / effRadius;
			float kernel = 0.5f * (1.0f + std::cos(t * 3.1415926535f));

			size_t idx = static_cast<size_t>(iz) * _simGridX + ix;
			_fluidHeightCurr[idx] = std::clamp(_fluidHeightCurr[idx] + heightDelta * kernel, -maxH, maxH);
			if (splashFoam > 0.0f) {
				_fluidSplashFoam[idx] = std::clamp(_fluidSplashFoam[idx] + splashFoam * kernel, 0.0f, 1.0f);
			}
			if ((hasVelImpulse || hasRadialOutflow) && idx < _fluidVelX.size() && idx < _fluidVelZ.size()) {
				float dvx = hasVelImpulse ? (localVelDeltaX * kernel) : 0.0f;
				float dvz = hasVelImpulse ? (localVelDeltaZ * kernel) : 0.0f;
				if (hasRadialOutflow && distWorld > 1e-4f) {
					// Ring kernel sin(pi * t): 0 at impact center (so impacting body doesn't self-launch), peaks around mid-ring
					float ringKernel = std::sin(t * 3.1415926535f);
					float dirLocalX =  offsetX / distWorld;
					float dirLocalZ = -offsetZ / distWorld; // +dz maps to -localZ
					dvx += dirLocalX * (radialOutflowSpeed * ringKernel);
					dvz += dirLocalZ * (radialOutflowSpeed * ringKernel);
				}
				_fluidVelX[idx] = std::clamp(_fluidVelX[idx] + dvx, -maxVel, maxVel);
				_fluidVelZ[idx] = std::clamp(_fluidVelZ[idx] + dvz, -maxVel, maxVel);
			}
			float velAct = (idx < _fluidVelX.size()) ? ((std::fabs(_fluidVelX[idx]) + std::fabs(_fluidVelZ[idx])) * 0.25f) : 0.0f;
			_fluidMaxActivity = (std::max)(_fluidMaxActivity, std::fabs(_fluidHeightCurr[idx]) + _fluidSplashFoam[idx] + velAct);
		}
	}

	_fluidVerticesDirty = true;
}

void WaterField::AdvectFluidGridByCurrent(float dt) {
	if (!_advectFluidWavesByCurrent || !_enableFluidWaveSim || !_owner || dt <= 0.0f) return;
	if (std::fabs(_riverCurrentSpeed) < 1e-3f || _fluidMaxActivity < 1e-5f) return;
	if (_simGridX < 3 || _simGridZ < 3 || _fluidHeightCurr.empty()) return;

	KTVECTOR3 wScale = _owner->GetWorldScale();
	float worldW = (std::max)(0.1f, _width * std::fabs(wScale.x));
	float worldD = (std::max)(0.1f, _depth * std::fabs(wScale.z));
	float cellW  = (std::max)(1e-4f, worldW / static_cast<float>(_simGridX - 1));
	float cellD  = (std::max)(1e-4f, worldD / static_cast<float>(_simGridZ - 1));

	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);
	float worldFlowX = std::cos(windRad) * _riverCurrentSpeed;
	float worldFlowZ = std::sin(windRad) * _riverCurrentSpeed;

	KTVECTOR3 axisX = _owner->GetRight();
	KTVECTOR3 axisZ = _owner->GetForward();
	float flowLocalX = worldFlowX * axisX.x + worldFlowZ * axisX.z;
	float flowLocalZ = worldFlowX * axisZ.x + worldFlowZ * axisZ.z;

	// +ix maps to +localX, +iz maps to -localZ -> backtrace upstream cell position
	float shiftCellsX = (flowLocalX * dt) / cellW;
	float shiftCellsZ = -(flowLocalZ * dt) / cellD;
	if (std::fabs(shiftCellsX) < 1e-5f && std::fabs(shiftCellsZ) < 1e-5f) {
		return;
	}

	if (_fluidAdvectTemp.size() != _fluidHeightCurr.size()) {
		_fluidAdvectTemp.assign(_fluidHeightCurr.size(), 0.0f);
	}

	auto advectField = [&](std::vector<float>& field) {
		if (field.size() != _fluidAdvectTemp.size()) return;
		for (int iz = 0; iz < _simGridZ; ++iz) {
			float srcZ = static_cast<float>(iz) - shiftCellsZ;
			size_t dstRow = static_cast<size_t>(iz) * _simGridX;
			if (srcZ < 0.0f || srcZ > static_cast<float>(_simGridZ - 1)) {
				for (int ix = 0; ix < _simGridX; ++ix) {
					_fluidAdvectTemp[dstRow + ix] = 0.0f;
				}
				continue;
			}
			int iz0 = std::clamp(static_cast<int>(std::floor(srcZ)), 0, _simGridZ - 2);
			int iz1 = iz0 + 1;
			float tz = srcZ - static_cast<float>(iz0);
			size_t srcRow0 = static_cast<size_t>(iz0) * _simGridX;
			size_t srcRow1 = static_cast<size_t>(iz1) * _simGridX;

			for (int ix = 0; ix < _simGridX; ++ix) {
				float srcX = static_cast<float>(ix) - shiftCellsX;
				if (srcX < 0.0f || srcX > static_cast<float>(_simGridX - 1)) {
					_fluidAdvectTemp[dstRow + ix] = 0.0f;
					continue;
				}
				int ix0 = std::clamp(static_cast<int>(std::floor(srcX)), 0, _simGridX - 2);
				int ix1 = ix0 + 1;
				float tx = srcX - static_cast<float>(ix0);

				float v00 = field[srcRow0 + ix0];
				float v10 = field[srcRow0 + ix1];
				float v01 = field[srcRow1 + ix0];
				float v11 = field[srcRow1 + ix1];
				float vx0 = v00 + (v10 - v00) * tx;
				float vx1 = v01 + (v11 - v01) * tx;
				_fluidAdvectTemp[dstRow + ix] = vx0 + (vx1 - vx0) * tz;
			}
		}
		field.swap(_fluidAdvectTemp);
	};

	// Advect both HeightCurr & HeightPrev together to preserve wave phase velocity (Doppler shift),
	// along with splash foam and 2D horizontal velocity fields
	advectField(_fluidHeightCurr);
	advectField(_fluidHeightPrev);
	advectField(_fluidSplashFoam);
	advectField(_fluidVelX);
	advectField(_fluidVelZ);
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
	float cellW  = (std::max)(1e-3f, worldW / static_cast<float>(_simGridX - 1));
	float cellD  = (std::max)(1e-3f, worldD / static_cast<float>(_simGridZ - 1));
	float dx     = (std::min)(cellW, cellD);

	// Fixed internal sub-step for unconditional 2D wave equation CFL stability
	constexpr float SIM_DT = 1.0f / 120.0f;
	_fluidSimAccumulator = (std::min)(0.05f, _fluidSimAccumulator + dt);

	float c = (std::max)(0.1f, _fluidWaveSpeed);
	// CFL Courant number squared: alpha = (c * dt / dx)^2, clamped to <= 0.38 for 9-point isotropic Laplacian stability
	float alpha = (c * SIM_DT / dx);
	alpha = (std::min)(0.38f, alpha * alpha);

	float dampingFactor = std::exp(-(std::max)(0.05f, _fluidWaveDamping) * SIM_DT);
	float velDampFactor = std::exp(-(std::max)(0.25f, _fluidWaveDamping * 1.15f) * SIM_DT);
	float foamDecay     = std::exp(-1.35f * SIM_DT);
	float maxH          = (std::max)(0.05f, _fluidMaxWaveHeight);
	float gWave         = std::clamp(c * 1.15f, 0.8f, 10.0f);
	float fluxGain      = std::clamp(c * 2.20f, 2.0f, 12.0f);
	float maxVel        = std::clamp(c * 1.25f, 1.5f, 10.0f);
	float invTwoCellW   = 1.0f / (2.0f * cellW);
	float invTwoCellD   = 1.0f / (2.0f * cellD);
	float invSimDt      = 1.0f / SIM_DT;

	bool stepped = false;
	float totalSteppedDt = 0.0f;
	while (_fluidSimAccumulator >= SIM_DT) {
		_fluidSimAccumulator -= SIM_DT;
		stepped = true;
		totalSteppedDt += SIM_DT;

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

				// Phase 2: Shallow-Water horizontal momentum update from height gradient (-g * grad(h))
				// + Traveling-Wave Energy Flux (-dh/dt * grad(h)) so outward ripples impart gentle net outward drift
				// Note: +ix = +localX, rowUp (iz-1) = +localZ, rowDn (iz+1) = -localZ
				float dhDx = (_fluidHeightCurr[idx + 1] - _fluidHeightCurr[idx - 1]) * invTwoCellW;
				float dhDz = (_fluidHeightCurr[rowUp + ix] - _fluidHeightCurr[rowDn + ix]) * invTwoCellD;
				float dhDt = (hNext - hC) * invSimDt;

				float fluxAccX = std::clamp(-dhDt * dhDx * fluxGain, -6.0f, 6.0f);
				float fluxAccZ = std::clamp(-dhDt * dhDz * fluxGain, -6.0f, 6.0f);

				float avgVx = 0.25f * (_fluidVelX[idx - 1] + _fluidVelX[idx + 1] + _fluidVelX[rowUp + ix] + _fluidVelX[rowDn + ix]);
				float avgVz = 0.25f * (_fluidVelZ[idx - 1] + _fluidVelZ[idx + 1] + _fluidVelZ[rowUp + ix] + _fluidVelZ[rowDn + ix]);

				float vxNext = (_fluidVelX[idx] * 0.96f + avgVx * 0.04f) * velDampFactor + (-gWave * dhDx + fluxAccX) * SIM_DT;
				float vzNext = (_fluidVelZ[idx] * 0.96f + avgVz * 0.04f) * velDampFactor + (-gWave * dhDz + fluxAccZ) * SIM_DT;
				vxNext = (std::fabs(vxNext) < 1e-5f) ? 0.0f : std::clamp(vxNext, -maxVel, maxVel);
				vzNext = (std::fabs(vzNext) < 1e-5f) ? 0.0f : std::clamp(vzNext, -maxVel, maxVel);

				_fluidVelTempX[idx] = vxNext;
				_fluidVelTempZ[idx] = vzNext;

				// Steep wave acceleration generates subtle additional crest foam
				float accel = std::fabs(laplacian);
				float foam = _fluidSplashFoam[idx] * foamDecay + std::clamp((accel - 0.02f) * 0.45f, 0.0f, 0.15f);
				foam = (foam < 1e-4f) ? 0.0f : std::clamp(foam, 0.0f, 1.0f);
				_fluidSplashFoam[idx] = foam;

				maxAct = (std::max)(maxAct, std::fabs(hNext) + foam + (std::fabs(vxNext) + std::fabs(vzNext)) * 0.25f);
			}
		}

		// Absorbing / soft zero-gradient boundary condition at the 4 edges
		for (int ix = 0; ix < _simGridX; ++ix) {
			size_t bRow = static_cast<size_t>(_simGridZ - 1) * _simGridX + ix;
			size_t bIn  = static_cast<size_t>(_simGridZ - 2) * _simGridX + ix;
			_fluidHeightTemp[ix]   = _fluidHeightTemp[_simGridX + ix] * 0.5f;
			_fluidHeightTemp[bRow] = _fluidHeightTemp[bIn] * 0.5f;
			_fluidVelTempX[ix]     = _fluidVelTempX[_simGridX + ix] * 0.5f;
			_fluidVelTempX[bRow]   = _fluidVelTempX[bIn] * 0.5f;
			_fluidVelTempZ[ix]     = _fluidVelTempZ[_simGridX + ix] * 0.5f;
			_fluidVelTempZ[bRow]   = _fluidVelTempZ[bIn] * 0.5f;
		}
		for (int iz = 0; iz < _simGridZ; ++iz) {
			size_t lRow = static_cast<size_t>(iz) * _simGridX;
			size_t rRow = lRow + (_simGridX - 1);
			_fluidHeightTemp[lRow] = _fluidHeightTemp[lRow + 1] * 0.5f;
			_fluidHeightTemp[rRow] = _fluidHeightTemp[rRow - 1] * 0.5f;
			_fluidVelTempX[lRow]   = _fluidVelTempX[lRow + 1] * 0.5f;
			_fluidVelTempX[rRow]   = _fluidVelTempX[rRow - 1] * 0.5f;
			_fluidVelTempZ[lRow]   = _fluidVelTempZ[lRow + 1] * 0.5f;
			_fluidVelTempZ[rRow]   = _fluidVelTempZ[rRow - 1] * 0.5f;
		}

		_fluidHeightPrev.swap(_fluidHeightCurr);
		_fluidHeightCurr.swap(_fluidHeightTemp);
		_fluidVelX.swap(_fluidVelTempX);
		_fluidVelZ.swap(_fluidVelTempZ);
		_fluidMaxActivity = maxAct;

		if (_fluidMaxActivity < 1e-5f) {
			std::fill(_fluidHeightCurr.begin(), _fluidHeightCurr.end(), 0.0f);
			std::fill(_fluidHeightPrev.begin(), _fluidHeightPrev.end(), 0.0f);
			std::fill(_fluidSplashFoam.begin(), _fluidSplashFoam.end(), 0.0f);
			std::fill(_fluidVelX.begin(), _fluidVelX.end(), 0.0f);
			std::fill(_fluidVelZ.begin(), _fluidVelZ.end(), 0.0f);
			_fluidMaxActivity = 0.0f;
			break;
		}
	}

	// Phase 2: Perform Semi-Lagrangian advection once per frame (reduces numerical diffusion vs per-120Hz advection)
	if (stepped && totalSteppedDt > 0.0f && _fluidMaxActivity >= 1e-5f) {
		AdvectFluidGridByCurrent(totalSteppedDt);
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

float WaterField::SampleSmoothedFluidSimHeightAtLocalUV(float u, float v) const {
	if (!_enableFluidWaveSim || _fluidHeightCurr.empty() || _simGridX < 3 || _simGridZ < 3 || _fluidMaxActivity < 1e-6f) {
		return 0.0f;
	}

	float cu = std::clamp(u, 0.0f, 1.0f);
	float cv = std::clamp(v, 0.0f, 1.0f);
	float du = 1.0f / static_cast<float>(_simGridX - 1);
	float dv = 1.0f / static_cast<float>(_simGridZ - 1);

	// 9-point isotropic smoothing suppresses localized self-rebound spikes under a floating body
	float hC  = SampleFluidSimHeightAtLocalUV(cu, cv);
	float hL  = SampleFluidSimHeightAtLocalUV(cu - du, cv);
	float hR  = SampleFluidSimHeightAtLocalUV(cu + du, cv);
	float hU  = SampleFluidSimHeightAtLocalUV(cu, cv - dv);
	float hD  = SampleFluidSimHeightAtLocalUV(cu, cv + dv);
	float hUL = SampleFluidSimHeightAtLocalUV(cu - du, cv - dv);
	float hUR = SampleFluidSimHeightAtLocalUV(cu + du, cv - dv);
	float hDL = SampleFluidSimHeightAtLocalUV(cu - du, cv + dv);
	float hDR = SampleFluidSimHeightAtLocalUV(cu + du, cv + dv);

	return hC * 0.20f + (hL + hR + hU + hD) * 0.12f + (hUL + hUR + hDL + hDR) * 0.08f;
}

float WaterField::SampleGerstnerWaveOffsetAtWorldXZ(float worldX, float worldZ) const {
	if (std::fabs(_waveAmplitude) < 1e-5f) {
		return 0.0f;
	}

	KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);
	float baseFreq = (std::max)(0.01f, _waveFrequency);

	if (_waveMode == static_cast<int>(WaveMode::RadialRipples)) {
		float dx = worldX - ownerPos.x;
		float dz = worldZ - ownerPos.z;
		float dist = std::sqrt(dx * dx + dz * dz);
		float s1 = std::sin(dist * baseFreq * 2.5f - _time * _waveSpeed * 2.2f);
		float s2 = std::sin(dist * baseFreq * 5.2f - _time * _waveSpeed * 3.1f + 1.3f);
		return (s1 * 0.7f + s2 * 0.3f) * _waveAmplitude;
	}

	auto makeDir = [&](float angleRad, bool alignRiver) -> XMFLOAT2 {
		float d0x = std::cos(windRad);
		float d0z = std::sin(windRad);
		float dx = std::cos(angleRad);
		float dz = std::sin(angleRad);
		if (alignRiver) {
			float crossSpread = 0.35f;
			dx = d0x + (dx - d0x) * crossSpread;
			dz = d0z + (dz - d0z) * crossSpread;
			float len = std::sqrt(dx * dx + dz * dz);
			if (len > 1e-5f) {
				dx /= len;
				dz /= len;
			}
		}
		return XMFLOAT2(dx, dz);
	};

	auto evalWaveY = [&](const XMFLOAT2& dir, float ampScale, float freqScale, float speedScale, float timeOffset) -> float {
		float k = baseFreq * freqScale;
		float phase = k * (dir.x * worldX + dir.y * worldZ) - (_waveSpeed * speedScale) * (_time + timeOffset);
		return (_waveAmplitude * ampScale) * std::sin(phase);
	};

	bool isRiver = (_waveMode == static_cast<int>(WaveMode::DirectionalRiver));
	float h = 0.0f;
	h += evalWaveY(makeDir(windRad,          false),   0.50f, 1.00f, 1.00f, 0.0f);
	h += evalWaveY(makeDir(windRad + 0.42f,  isRiver), 0.26f, 1.72f, 1.34f, 1.7f);
	h += evalWaveY(makeDir(windRad - 0.58f,  isRiver), 0.15f, 2.85f, 1.78f, 3.4f);
	h += evalWaveY(makeDir(windRad + 1.15f,  isRiver), 0.09f, 4.40f, 2.25f, 5.1f);
	return h;
}

float WaterField::SampleWaterHeightAtWorldXZ(float worldX, float worldZ) const {
	KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
	float baseWorldY = ownerPos.y;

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

	return baseWorldY + SampleGerstnerWaveOffsetAtWorldXZ(worldX, worldZ) + simH;
}

float WaterField::SampleWaterHeightForBuoyancyAtWorldXZ(float worldX, float worldZ, float* outSimH) const {
	if (outSimH) *outSimH = 0.0f;
	KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
	float baseWorldY = ownerPos.y;

	// Use smoothed & attenuated 2D shallow-water height for buoyancy coupling to prevent self-oscillation
	float buoyancySimH = 0.0f;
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
			float smoothH = SampleSmoothedFluidSimHeightAtLocalUV(u, v);
			if (outSimH) *outSimH = smoothH;
			buoyancySimH = std::clamp(smoothH * 0.35f, -0.25f, 0.25f);
		}
	}

	return baseWorldY + SampleGerstnerWaveOffsetAtWorldXZ(worldX, worldZ) + buoyancySimH;
}

KTVECTOR3 WaterField::SampleFluidVelocityAtWorldPos(const KTVECTOR3& worldPos, float waterY) const {
	float depth = (std::max)(0.0f, waterY - worldPos.y);
	float windRad = _windDirectionDeg * (3.1415926535f / 180.0f);
	float windDirX = std::cos(windRad);
	float windDirZ = std::sin(windRad);

	// 1. Steady River / Wind Current with configurable underwater depth retention profile
	//    At surface (depth = 0): 100%, deep underwater: smoothly approaches _underwaterCurrentScale
	float deepRetention = std::clamp(_underwaterCurrentScale, 0.0f, 1.0f);
	float currentDepthFactor = 1.0f + (deepRetention - 1.0f) * (1.0f - std::exp(-depth * 0.65f));
	float vx = windDirX * (_riverCurrentSpeed * currentDepthFactor);
	float vz = windDirZ * (_riverCurrentSpeed * currentDepthFactor);

	// 2. Surface Wave Stokes Drift (decays exponentially with water depth, aligned with traveling wave direction)
	float waveDriftSpeed = 0.0f;
	if (_waveDriftStrength > 1e-4f && std::fabs(_waveAmplitude) > 1e-4f && std::fabs(_waveSpeed) > 1e-4f) {
		float waveDepthDecay = std::exp(-depth * 2.2f);
		if (_waveMode == static_cast<int>(WaveMode::RadialRipples)) {
			KTVECTOR3 ownerPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
			float rx = worldPos.x - ownerPos.x;
			float rz = worldPos.z - ownerPos.z;
			float dist = std::sqrt(rx * rx + rz * rz);
			if (dist > 1e-3f) {
				float radialMag = std::fabs(_waveAmplitude * _waveSpeed) * _waveDriftStrength * 0.60f * std::exp(-dist * 0.15f) * waveDepthDecay;
				vx += (rx / dist) * radialMag;
				vz += (rz / dist) * radialMag;
				waveDriftSpeed = radialMag;
			}
		} else {
			float modeScale = (_waveMode == static_cast<int>(WaveMode::DirectionalRiver)) ? 1.25f : 0.80f;
			float driftMag = (_waveAmplitude * _waveSpeed) * _waveDriftStrength * modeScale * waveDepthDecay;
			vx += windDirX * driftMag;
			vz += windDirZ * driftMag;
			waveDriftSpeed = std::fabs(driftMag);
		}
	}

	// 3. Divergence-free 2D Spatial Flow Turbulence / Eddies (only active when flow exists -> strictly zero in still water)
	float refSpeed = std::fabs(_riverCurrentSpeed) + waveDriftSpeed;
	if (_flowTurbulence > 1e-4f && refSpeed > 1e-3f) {
		// Stream function psi(x, z, t) -> curl (dPsi/dz, -dPsi/dx) produces smooth natural meandering & eddies
		float p1 = 0.55f * worldPos.x + 0.35f * worldPos.z - 0.60f * _time;
		float p2 = 1.15f * worldPos.x - 0.85f * worldPos.z + 0.45f * _time;
		float dPsiDx = 0.55f * std::cos(p1) - 0.50f * 1.15f * std::sin(p2);
		float dPsiDz = 0.35f * std::cos(p1) + 0.50f * 0.85f * std::sin(p2);

		float turbScale = refSpeed * _flowTurbulence * 0.25f * currentDepthFactor;
		vx +=  dPsiDz * turbScale;
		vz += -dPsiDx * turbScale;
	}

	// 4. Phase 2: 2D Shallow-Water Grid Local Horizontal Velocity (expanding ripples, splash waves & object wakes)
	if (_enableFluidWaveSim && _fluidWaveFlowStrength > 1e-4f && _fluidMaxActivity > 1e-5f && _owner) {
		XMMATRIX waterWorld = _owner->GetWorldMatrix();
		XMVECTOR det = XMMatrixDeterminant(waterWorld);
		XMMATRIX waterInvWorld = XMMatrixInverse(&det, waterWorld);
		XMVECTOR localPt = XMVector3TransformCoord(XMVectorSet(worldPos.x, _owner->GetWorldPosition().y, worldPos.z, 1.0f), waterInvWorld);
		float lx = XMVectorGetX(localPt);
		float lz = XMVectorGetZ(localPt);
		float halfW = _width * 0.5f;
		float halfD = _depth * 0.5f;
		if (lx >= -halfW && lx <= halfW && lz >= -halfD && lz <= halfD) {
			float u = (lx + halfW) / _width;
			float v = (halfD - lz) / _depth;
			float localVx = 0.0f;
			float localVz = 0.0f;
			SampleFluidSimVelocityAtLocalUV(u, v, localVx, localVz);

			if (std::fabs(localVx) > 1e-5f || std::fabs(localVz) > 1e-5f) {
				KTVECTOR3 axisX = _owner->GetRight();
				KTVECTOR3 axisZ = _owner->GetForward();
				float shallowDepthDecay = std::exp(-depth * 1.4f);
				float gain = _fluidWaveFlowStrength * shallowDepthDecay;
				float simWorldVx = std::clamp((axisX.x * localVx + axisZ.x * localVz) * gain, -6.0f, 6.0f);
				float simWorldVz = std::clamp((axisX.z * localVx + axisZ.z * localVz) * gain, -6.0f, 6.0f);
				vx += simWorldVx;
				vz += simWorldVz;
			}
		}
	}

	return KTVECTOR3(vx, 0.0f, vz);
}

void WaterField::BeginFluidPhysicsStep() {
	_pendingDisturbances.clear();
}

void WaterField::StepFluidBuoyancySubStep(float subDt, const std::vector<RigidBody*>& rigidBodies) {
	if (!_enableWaterPhysics || !_owner || subDt <= 0.0f) return;

	XMMATRIX waterWorld = _owner->GetWorldMatrix();
	XMVECTOR det = XMMatrixDeterminant(waterWorld);
	XMMATRIX waterInvWorld = XMMatrixInverse(&det, waterWorld);
	KTVECTOR3 waterScale = _owner->GetWorldScale();
	float halfW = _width * 0.5f;
	float halfD = _depth * 0.5f;
	float marginLocalX = 4.0f / (std::max)(0.05f, std::fabs(waterScale.x));
	float marginLocalZ = 4.0f / (std::max)(0.05f, std::fabs(waterScale.z));
	float baseWaterY = _owner->GetWorldPosition().y;

	bool hasActiveWave = (std::fabs(_waveAmplitude) > 0.005f && std::fabs(_waveSpeed) > 0.005f);
	bool hasCurrent    = (std::fabs(_riverCurrentSpeed) > 0.05f);

	struct BuoyancySamplePt {
		KTVECTOR3 worldPos;
		float     halfHeight;
		float     weight;
	};

	struct SubmergedFlowSample {
		KTVECTOR3 subCenterPos;
		KTVECTOR3 fluidVel;
		float     subWeight;
	};

	for (auto* rb : rigidBodies) {
		if (!rb || !rb->GetActive() || !rb->GetOwner() || !rb->GetOwner()->GetActive()) continue;
		GameObject* obj = rb->GetOwner();
		if (obj == _owner) continue;

		KTVECTOR3 centerWorld = obj->GetWorldPosition();
		// Quick AABB check against WaterField horizontal bounds in WaterField's local space
		XMVECTOR localCenterVec = XMVector3TransformCoord(XMVectorSet(centerWorld.x, baseWaterY, centerWorld.z, 1.0f), waterInvWorld);
		float lcx = XMVectorGetX(localCenterVec);
		float lcz = XMVectorGetZ(localCenterVec);
		if (lcx < -halfW - marginLocalX || lcx > halfW + marginLocalX ||
		    lcz < -halfD - marginLocalZ || lcz > halfD + marginLocalZ) {
			continue;
		}

		// Build Multi-Point Buoyancy Sample Points strictly bounded inside actual world-space Collider dimensions
		BuoyancySamplePt points[9];
		int pointCount = 0;
		float bodyFootprintRadius = 0.5f;
		float bodyHalfHeight = 0.5f;

		if (auto* box = obj->GetComponent<ColliderBox>()) {
			// ColliderBox::_extents is already world-space half-extents (WorldScale * 0.5)
			centerWorld = box->GetWorldCenter();
			KTVECTOR3 ex = box->_extents;
			float exX = (std::max)(0.005f, ex.x);
			float exY = (std::max)(0.005f, ex.y);
			float exZ = (std::max)(0.005f, ex.z);
			float hx = exX * 0.70f;
			float hy = exY * 0.50f;
			float hz = exZ * 0.70f;
			bodyFootprintRadius = (std::max)(0.005f, (exX + exZ) * 0.5f);
			bodyHalfHeight = exY;

			// Upper/lower 8 corners at +/-0.5*exY with halfHeight 0.5*exY stay strictly within +/-1.0*exY
			const float signs[2] = { -1.0f, 1.0f };
			for (int sx = 0; sx < 2; ++sx) {
				for (int sy = 0; sy < 2; ++sy) {
					for (int sz = 0; sz < 2; ++sz) {
						KTVECTOR3 offset = box->_axis[0] * (signs[sx] * hx)
						                 + box->_axis[1] * (signs[sy] * hy)
						                 + box->_axis[2] * (signs[sz] * hz);
						points[pointCount++] = { centerWorld + offset, hy, 1.0f / 9.0f };
					}
				}
			}
			points[pointCount++] = { centerWorld, exY, 1.0f / 9.0f };
		} else if (auto* cap = obj->GetComponent<ColliderCapsule>()) {
			// ColliderCapsule::GetRadius() and GetHeight() are already world-space dimensions
			centerWorld = cap->GetWorldCenter();
			float rad = (std::max)(0.005f, cap->GetRadius());
			float halfTotalH = (std::max)(rad, cap->GetHeight() * 0.5f);
			float halfSeg = (std::max)(0.0f, halfTotalH - rad);
			KTVECTOR3 up = obj->GetUp();
			KTVECTOR3 right = obj->GetRight();
			KTVECTOR3 fwd = obj->GetForward();
			bodyFootprintRadius = rad;
			bodyHalfHeight = halfTotalH;

			float sideOff = rad * 0.65f;
			float sideHalfH = rad * 0.76f;
			points[pointCount++] = { centerWorld,                 rad,       1.0f / 7.0f };
			points[pointCount++] = { centerWorld + up * halfSeg,  rad,       1.0f / 7.0f };
			points[pointCount++] = { centerWorld - up * halfSeg,  rad,       1.0f / 7.0f };
			points[pointCount++] = { centerWorld + right * sideOff, sideHalfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld - right * sideOff, sideHalfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + fwd * sideOff,   sideHalfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld - fwd * sideOff,   sideHalfH, 1.0f / 7.0f };
		} else {
			float rad = 0.5f;
			if (auto* sph = obj->GetComponent<ColliderSphere>()) {
				// ColliderSphere::_radius is already world-space radius (Sphere::Radius * maxWorldScale)
				centerWorld = sph->GetWorldCenter();
				rad = (std::max)(0.005f, sph->_radius);
			} else {
				KTVECTOR3 wScale = obj->GetWorldScale();
				rad = (std::max)(0.005f, (std::fabs(wScale.x) + std::fabs(wScale.y) + std::fabs(wScale.z)) / 6.0f);
			}
			bodyFootprintRadius = rad;
			bodyHalfHeight = rad;

			// All 7 points stay strictly within [center.y - rad, center.y + rad]
			float offsetH = rad * 0.65f;
			float halfH   = rad * 0.76f; // sqrt(1 - 0.65^2) * rad
			float offsetV = rad * 0.50f;
			float halfV   = rad * 0.50f;
			points[pointCount++] = { centerWorld,                                  rad,   1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3( offsetH, 0.0f, 0.0f), halfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(-offsetH, 0.0f, 0.0f), halfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f,  offsetV, 0.0f), halfV, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, -offsetV, 0.0f), halfV, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, 0.0f,  offsetH), halfH, 1.0f / 7.0f };
			points[pointCount++] = { centerWorld + KTVECTOR3(0.0f, 0.0f, -offsetH), halfH, 1.0f / 7.0f };
		}

		float totalSubmerged = 0.0f;
		float waterYSum = 0.0f;
		float waterWeightSum = 0.0f;
		float maxLocalSimH = 0.0f;
		KTVECTOR3 flowVelSum(0.0f, 0.0f, 0.0f);
		SubmergedFlowSample flowSamples[9];
		int flowSampleCount = 0;

		float rbGrav = rb->GetGravityMagnitude();
		float gravityMag = (rb->_useGravity && rbGrav > 1e-4f) ? rbGrav : 9.8f;
		float mass = (std::max)(0.01f, rb->_mass);
		float effectiveBuoyancy = std::clamp(rb->_buoyancyScale * _fluidBuoyancyMultiplier, 0.0f, 3.0f);

		float totalBuoyancyForceY = 0.0f;
		KTVECTOR3 totalBuoyancyTorque(0.0f, 0.0f, 0.0f);

		// Pass 1: Multi-Point Buoyancy & Unified 3D Fluid Velocity Field Sampling
		for (int i = 0; i < pointCount; ++i) {
			const BuoyancySamplePt& sp = points[i];

			XMVECTOR localPt = XMVector3TransformCoord(XMVectorSet(sp.worldPos.x, baseWaterY, sp.worldPos.z, 1.0f), waterInvWorld);
			float lx = XMVectorGetX(localPt);
			float lz = XMVectorGetZ(localPt);
			if (lx < -halfW || lx > halfW || lz < -halfD || lz > halfD) {
				continue;
			}

			float localSimH = 0.0f;
			float waterY = SampleWaterHeightForBuoyancyAtWorldXZ(sp.worldPos.x, sp.worldPos.z, &localSimH);
			maxLocalSimH = (std::max)(maxLocalSimH, std::fabs(localSimH));

			float bottomLimitY = waterY - (std::max)(0.5f, _waterVolumeDepth);
			if (sp.worldPos.y + sp.halfHeight < bottomLimitY) {
				continue;
			}

			float depthBelowSurface = waterY - (sp.worldPos.y - sp.halfHeight);
			if (depthBelowSurface <= 0.0f) {
				continue;
			}

			float subRatio = std::clamp(depthBelowSurface / (2.0f * (std::max)(0.002f, sp.halfHeight)), 0.0f, 1.0f);
			float subWeight = subRatio * sp.weight;
			totalSubmerged += subWeight;
			waterYSum += waterY * subWeight;
			waterWeightSum += subWeight;

			// Compute actual submerged vertical midpoint of this sample cell for accurate depth & torque lever arm
			float subBottomY = sp.worldPos.y - sp.halfHeight;
			float subTopY    = (std::min)(waterY, sp.worldPos.y + sp.halfHeight);
			float subCenterY = 0.5f * (subBottomY + subTopY);
			KTVECTOR3 subCenterPos(sp.worldPos.x, subCenterY, sp.worldPos.z);

			KTVECTOR3 ptFluidVel = SampleFluidVelocityAtWorldPos(subCenterPos, waterY);
			flowVelSum += ptFluidVel * subWeight;
			if (flowSampleCount < 9) {
				flowSamples[flowSampleCount++] = { subCenterPos, ptFluidVel, subWeight };
			}

			if (!rb->_isKinematic && rb->_invMass > 0.0f) {
				float upwardForceY = 0.0f;

				if (rb->_targetSubmergeDepth > 0.001f && effectiveBuoyancy >= 0.5f) {
					// Equilibrium Hover Mode: Float stably at (waterY - _targetSubmergeDepth)
					float targetY = waterY - rb->_targetSubmergeDepth;
					float depthError = targetY - sp.worldPos.y;
					float spring = std::clamp(depthError / (std::max)(0.05f, sp.halfHeight), -1.0f, 1.25f);
					float mult = std::clamp(1.0f + spring * effectiveBuoyancy, 0.0f, 2.5f);
					upwardForceY = sp.weight * (mass * gravityMag) * mult;
				} else {
					// Standard Archimedes Buoyancy (Floats on surface if effectiveBuoyancy > 1.0, sinks if < 1.0)
					float clampedBuoy = std::clamp(effectiveBuoyancy, 0.0f, 2.5f);
					upwardForceY = sp.weight * (mass * gravityMag) * clampedBuoy * subRatio;
				}

				totalBuoyancyForceY += upwardForceY;

				KTVECTOR3 arm = sp.worldPos - centerWorld;
				totalBuoyancyTorque += Cross(arm, KTVECTOR3(0.0f, upwardForceY, 0.0f));
			}
		}

		totalSubmerged = std::clamp(totalSubmerged, 0.0f, 1.0f);
		rb->_currentSubmergedRatio = (std::max)(rb->_currentSubmergedRatio, totalSubmerged);
		float avgWaterY = (waterWeightSum > 1e-5f)
			? (waterYSum / waterWeightSum)
			: SampleWaterHeightForBuoyancyAtWorldXZ(centerWorld.x, centerWorld.z);
		KTVECTOR3 avgFlowVel = (waterWeightSum > 1e-5f)
			? (flowVelSum / waterWeightSum)
			: SampleFluidVelocityAtWorldPos(centerWorld, avgWaterY);

		// Capture pre-damped velocity for accurate splash/wake wave generation & flow torque
		KTVECTOR3 entryVel = rb->_velocity;

		if (totalSubmerged > 0.001f) {
			// Pass 2: Apply size-adaptive critical vertical damping & multi-point horizontal current advection,
			// then apply sub-step buoyancy & flow-induced rolling/yaw torque
			if (!rb->_isKinematic && rb->_invMass > 0.0f) {
				float maxBuoyForce = mass * gravityMag * 2.5f;
				totalBuoyancyForceY = std::clamp(totalBuoyancyForceY, 0.0f, maxBuoyForce);

				bool hasLocalSimWave    = (maxLocalSimH > 0.001f);
				bool hasLocalFlow       = (avgFlowVel.MagnitudeSqr() > 0.000225f);
				bool isOutOfEquilibrium = (std::fabs(totalBuoyancyForceY - mass * gravityMag) > mass * gravityMag * 0.05f);
				if (rb->IsSleeping() && (hasActiveWave || hasCurrent || hasLocalFlow || hasLocalSimWave || isOutOfEquilibrium)) {
					rb->WakeUp();
				}

				if (!rb->IsSleeping()) {
					// Scale-independent natural frequency of Archimedes buoyancy spring: omega_n = sqrt(g * B / (2 * R))
					float effectiveHeight = (std::max)(0.04f, 2.0f * bodyHalfHeight);
					float omegaN = std::sqrt(gravityMag * (std::max)(1.0f, effectiveBuoyancy) / effectiveHeight);
					float dragRatio = (std::max)(0.0f, (_fluidDragCoefficient / 3.2f) * rb->_waterDragScale);

					// Mass-aware horizontal current acceleration: lighter bodies accelerate quickly into the current, heavier ones keep inertia
					float massDragFactor = 1.0f / std::pow((std::max)(0.25f, mass), 0.35f);
					float linRateH = (std::max)(0.0f, _fluidDragCoefficient * rb->_waterDragScale * massDragFactor * totalSubmerged);

					// Target damping ratio zeta ~ 0.85 at default drag so objects of ANY size settle cleanly in 1-2 gentle bobs
					float criticalRateV = 2.0f * omegaN * (0.85f * dragRatio);
					float baseLinRateV  = (std::max)(0.0f, _fluidDragCoefficient * rb->_waterDragScale * totalSubmerged) * 1.65f;
					float linRateV      = (std::max)(baseLinRateV, criticalRateV * std::sqrt(totalSubmerged));
					float keepH = std::exp(-linRateH * subDt);
					float keepV = std::exp(-linRateV * subDt);

					rb->_velocity.x = avgFlowVel.x + (rb->_velocity.x - avgFlowVel.x) * keepH;
					rb->_velocity.y = rb->_velocity.y * keepV;
					rb->_velocity.z = avgFlowVel.z + (rb->_velocity.z - avgFlowVel.z) * keepH;

					// Apply sub-step vertical buoyancy acceleration directly so it stays synced with this substep's position
					rb->_velocity.y += (totalBuoyancyForceY * rb->_invMass) * subDt;

					// Unconditionally stable exponential angular water damping (also scaled to object size)
					float baseAngRate = (std::max)(0.0f, _fluidAngularDrag * rb->_waterDragScale * totalSubmerged);
					float critAngRate = omegaN * 0.55f * dragRatio * std::sqrt(totalSubmerged);
					float angRate = (std::max)(baseAngRate, critAngRate);
					rb->_angularVelocity *= std::exp(-angRate * subDt);

					// Multi-point current shear & bottom-drag rolling/yaw torque:
					// Partially submerged objects get pulled at their submerged center below CoM -> natural rolling/tilting with the current
					KTVECTOR3 totalCurrentTorque(0.0f, 0.0f, 0.0f);
					if (_currentTorqueScale > 1e-4f && flowSampleCount > 0 && waterWeightSum > 1e-5f && linRateH > 1e-4f) {
						for (int i = 0; i < flowSampleCount; ++i) {
							const SubmergedFlowSample& fs = flowSamples[i];
							KTVECTOR3 arm = fs.subCenterPos - centerWorld;
							KTVECTOR3 ptBodyVel = entryVel + Cross(rb->_angularVelocity, arm);
							KTVECTOR3 relFlowH(fs.fluidVel.x - ptBodyVel.x, 0.0f, fs.fluidVel.z - ptBodyVel.z);
							float normW = fs.subWeight / waterWeightSum;
							KTVECTOR3 ptDragForce = relFlowH * (mass * linRateH * normW);
							totalCurrentTorque += Cross(arm, ptDragForce);
						}
					}

					// Apply clamped wave-slope righting torque + flow-induced rolling/yaw torque for this substep
					float smallScaleSafety = std::clamp(bodyFootprintRadius / 0.5f, 0.10f, 1.0f);
					KTVECTOR3 scaledBuoyTorque = totalBuoyancyTorque * (_buoyancyTorqueScale * smallScaleSafety);
					float maxBuoyTorqueMag = mass * gravityMag * (std::max)(0.02f, bodyFootprintRadius) * 1.25f;
					float buoyTorqueMag = scaledBuoyTorque.Magnitude();
					if (buoyTorqueMag > maxBuoyTorqueMag && buoyTorqueMag > 1e-6f) {
						scaledBuoyTorque *= (maxBuoyTorqueMag / buoyTorqueMag);
					}

					KTVECTOR3 scaledCurrentTorque = totalCurrentTorque * (_currentTorqueScale * smallScaleSafety);
					float avgFlowSpeed = std::sqrt(avgFlowVel.x * avgFlowVel.x + avgFlowVel.z * avgFlowVel.z);
					float maxCurrTorqueMag = mass * (std::max)(1.5f, avgFlowSpeed * 3.0f) * (std::max)(0.02f, bodyFootprintRadius) * 1.5f;
					float currTorqueMag = scaledCurrentTorque.Magnitude();
					if (currTorqueMag > maxCurrTorqueMag && currTorqueMag > 1e-6f) {
						scaledCurrentTorque *= (maxCurrTorqueMag / currTorqueMag);
					}

					KTVECTOR3 combinedTorque = scaledBuoyTorque + scaledCurrentTorque;
					KTQUATERNION worldQuat = obj->GetWorldQuaternion();
					KTMATRIX3 R = worldQuat.ToMatrix().ToMatrix3();
					KTMATRIX3 worldInertiaInv = R * rb->_inertiaTensorBodyInv * R.Transpose();
					rb->_angularVelocity += (worldInertiaInv * combinedTorque) * subDt;
				}
			}

			// Pass 3: Queue Two-Way Fluid Wave Disturbance using velocity RELATIVE to the local water flow
			if (_enableFluidWaveSim && std::fabs(_fluidInteractionStrength) > 1e-4f) {
				float distFromSurface = std::fabs(avgWaterY - centerWorld.y);
				float surfaceBand = (std::max)(0.15f, bodyHalfHeight * 2.5f);
				if (distFromSurface < surfaceBand) {
					float surfaceWeight = 1.0f - (distFromSurface / surfaceBand);
					float downSpeed  = (std::max)(0.0f, -entryVel.y);
					float relVx      = entryVel.x - avgFlowVel.x;
					float relVz      = entryVel.z - avgFlowVel.z;
					float relHorizSpeed = std::sqrt(relVx * relVx + relVz * relVz);

					// Deadzone prevents micro-oscillations from re-exciting the fluid wave grid
					float effDown  = (std::max)(0.0f, downSpeed     - 0.25f);
					float effHoriz = (std::max)(0.0f, relHorizSpeed - 0.35f);

					if (effDown > 0.0f || effHoriz > 0.0f) {
						float sizeScale   = std::clamp(bodyFootprintRadius / 0.25f, 0.25f, 1.8f);
						float massFactor  = std::clamp(std::pow(mass, 0.35f), 0.5f, 4.0f);
						float impactScale = sizeScale * massFactor;

						// Strictly non-positive displacement (pushes water down on impact / wake) so rising bodies cannot boost themselves
						float heightImpulse = -std::clamp((effDown * 0.55f + effHoriz * 0.12f) * impactScale, 0.0f, 3.0f)
						                    * subDt * _fluidInteractionStrength * surfaceWeight;
						float splash = std::clamp((effDown * 0.22f + effHoriz * 0.10f) * impactScale * _fluidInteractionStrength * surfaceWeight, 0.0f, 0.65f);
						float distRadius = (std::max)(0.28f, bodyFootprintRadius * 3.5f);

						// Phase 2: Gentle radial outward outflow from vertical impact volume displacement
						float radialImpulse = (effDown > 0.0f)
							? (std::clamp(effDown * 0.85f * impactScale, 0.0f, 6.0f) * subDt * _fluidInteractionStrength * surfaceWeight)
							: 0.0f;

						// Phase 2: Horizontal wake momentum coupling (moving body drags surrounding fluid cells along its relative motion)
						float velImpulseX = 0.0f;
						float velImpulseZ = 0.0f;
						if (effHoriz > 0.0f && relHorizSpeed > 1e-4f) {
							float wakeScale = std::clamp(effHoriz * 0.65f * impactScale, 0.0f, 2.5f) * subDt * _fluidInteractionStrength * surfaceWeight;
							velImpulseX = (relVx / relHorizSpeed) * wakeScale;
							velImpulseZ = (relVz / relHorizSpeed) * wakeScale;
						}

						// Aggregate per RigidBody across substeps so each body injects once per FixedUpdate
						bool merged = false;
						for (auto& pd : _pendingDisturbances) {
							if (pd.body == rb) {
								pd.worldX        = centerWorld.x;
								pd.worldZ        = centerWorld.z;
								pd.radius        = (std::max)(pd.radius, distRadius);
								pd.heightDelta   = (std::max)(-0.25f, pd.heightDelta + heightImpulse);
								pd.splashFoam    = (std::max)(pd.splashFoam, splash);
								pd.velDeltaX     = std::clamp(pd.velDeltaX + velImpulseX, -2.0f, 2.0f);
								pd.velDeltaZ     = std::clamp(pd.velDeltaZ + velImpulseZ, -2.0f, 2.0f);
								pd.radialOutflow = std::clamp(pd.radialOutflow + radialImpulse, 0.0f, 1.5f);
								merged = true;
								break;
							}
						}
						if (!merged) {
							_pendingDisturbances.push_back({
								rb,
								centerWorld.x,
								centerWorld.z,
								distRadius,
								(std::max)(-0.25f, heightImpulse),
								splash,
								std::clamp(velImpulseX, -2.0f, 2.0f),
								std::clamp(velImpulseZ, -2.0f, 2.0f),
								std::clamp(radialImpulse, 0.0f, 1.5f)
							});
						}
					}
				}
			}
		}
	}
}

void WaterField::StepFluidWaveGrid(float dt) {
	if (!_enableWaterPhysics || !_owner || dt <= 0.0f) {
		_pendingDisturbances.clear();
		return;
	}

	if (_enableFluidWaveSim) {
		for (const auto& d : _pendingDisturbances) {
			InjectFluidDisturbanceWorldXZ(d.worldX, d.worldZ, d.radius, d.heightDelta, d.splashFoam, d.velDeltaX, d.velDeltaZ, d.radialOutflow);
		}
		StepShallowWaterGrid(dt);
	}
	_pendingDisturbances.clear();
}

void WaterField::StepFluidPhysics(float dt, const std::vector<RigidBody*>& rigidBodies) {
	BeginFluidPhysicsStep();
	StepFluidBuoyancySubStep(dt, rigidBodies);
	StepFluidWaveGrid(dt);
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
		_riverCurrentSpeed     = 0.0f;
		_underwaterCurrentScale = 0.65f;
		_waveDriftStrength     = 0.15f;
		_flowTurbulence        = 0.08f;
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
		_riverCurrentSpeed     = 0.40f;
		_underwaterCurrentScale = 0.45f;
		_waveDriftStrength     = 0.65f;
		_flowTurbulence        = 0.20f;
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
		_riverCurrentSpeed     = 0.15f;
		_underwaterCurrentScale = 0.60f;
		_waveDriftStrength     = 0.30f;
		_flowTurbulence        = 0.12f;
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
		_riverCurrentSpeed     = 2.20f;
		_underwaterCurrentScale = 0.80f;
		_waveDriftStrength     = 0.55f;
		_currentTorqueScale    = 0.75f;
		_flowTurbulence        = 0.22f;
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
		_riverCurrentSpeed     = 0.0f;
		_underwaterCurrentScale = 0.35f;
		_waveDriftStrength     = 0.45f;
		_flowTurbulence        = 0.05f;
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

		ImGui::Spacing();
		ImGui::TextColored(ImVec4(0.45f, 0.92f, 1.0f, 1.0f), "Horizontal Flow / River Current (Surface & Underwater):");
		ImGui::SliderFloat("River / Wind Current Speed (m/s)", &_riverCurrentSpeed, 0.0f, 15.0f, "%.2f m/s");
		ImGui::SliderFloat("Flow Direction (Synced with Wind)", &_windDirectionDeg, -180.0f, 180.0f, "%.1f deg");
		if (ImGui::SmallButton("Reverse Flow (+180 deg)")) {
			_windDirectionDeg += 180.0f;
			if (_windDirectionDeg > 180.0f) _windDirectionDeg -= 360.0f;
		}
		ImGui::SliderFloat("Underwater Current Retention", &_underwaterCurrentScale, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat("Wave Surface Drift Strength", &_waveDriftStrength, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("Flow Rolling / Yaw Torque", &_currentTorqueScale, 0.0f, 3.0f, "%.2f");
		ImGui::SliderFloat("Flow Turbulence / Eddy", &_flowTurbulence, 0.0f, 2.0f, "%.2f");

		ImGui::Spacing();
		ImGui::Checkbox("Enable 2D Shallow-Water Wave Sim (Two-Way Coupling)", &_enableFluidWaveSim);
		if (_enableFluidWaveSim) {
			ImGui::Text("Sim Grid: %d x %d | Active Wave Energy: %.4f", _simGridX, _simGridZ, _fluidMaxActivity);
			ImGui::SliderFloat("Fluid Wave Speed (c)", &_fluidWaveSpeed, 0.5f, 12.0f, "%.2f m/s");
			ImGui::SliderFloat("Fluid Wave Damping", &_fluidWaveDamping, 0.1f, 6.0f, "%.2f");
			ImGui::SliderFloat("RigidBody -> Wave Splash Coupling", &_fluidInteractionStrength, 0.0f, 4.0f, "%.2f");
			ImGui::SliderFloat("Max Sim Wave Height", &_fluidMaxWaveHeight, 0.05f, 2.5f, "%.2f m");
			ImGui::SliderFloat("2D Wave Horizontal Push Strength", &_fluidWaveFlowStrength, 0.0f, 3.0f, "%.2f");
			ImGui::Checkbox("Advect Ripples & Foam by River Current", &_advectFluidWavesByCurrent);

			if (ImGui::SmallButton("Trigger Test Wave Splash at Center")) {
				KTVECTOR3 cPos = _owner ? _owner->GetWorldPosition() : KTVECTOR3(0.0f, 0.0f, 0.0f);
				InjectFluidDisturbanceWorldXZ(cPos.x, cPos.z, (std::max)(0.65f, _width * 0.08f), -0.35f, 0.90f, 0.0f, 0.0f, 0.85f);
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
