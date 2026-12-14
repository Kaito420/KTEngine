#include "EditorCamera.h"
#include "Input.h"
#include "Renderer.h"
#include "Manager.h"
#include <algorithm>

using namespace DirectX;

EditorCamera::EditorCamera() {
	_viewMatrix = XMMatrixIdentity();
	_projectionMatrix = XMMatrixIdentity();
}

EditorCamera::~EditorCamera() {}

void EditorCamera::Update() {
	const auto cursorPos = Input::GetMousePosition();
	const bool sceneHovered = Input::IsSceneViewHovered();
	const bool rightDown = Input::IsMouseButtonDown(Input::MouseButton::Right);
	const bool middleDown = Input::IsMouseButtonDown(Input::MouseButton::Middle);

	// Right-click drag: Orbit / Look rotation (capture anchor on press frame; apply cursor delta only while dragging)
	if (!rightDown) {
		_isRotating = false;
	}
	else if (!_isRotating) {
		if (Input::IsMouseButtonPressed(Input::MouseButton::Right) && sceneHovered) {
			_isRotating = true;
			_lastRotateCursorX = cursorPos.first;
			_lastRotateCursorY = cursorPos.second;
		}
	}
	else {
		float dx = std::clamp(static_cast<float>(cursorPos.first - _lastRotateCursorX), -200.0f, 200.0f);
		float dy = std::clamp(static_cast<float>(cursorPos.second - _lastRotateCursorY), -200.0f, 200.0f);
		_lastRotateCursorX = cursorPos.first;
		_lastRotateCursorY = cursorPos.second;

		_rotation.y += dx * 0.01f;
		_rotation.x += dy * 0.01f;
		const float maxPitch = XMConvertToRadians(89.0f);
		_rotation.x = std::clamp(_rotation.x, -maxPitch, maxPitch);
	}

	// Calculate rotation matrices (using updated rotation)
	XMMATRIX rotY = XMMatrixRotationY(_rotation.y);
	XMMATRIX rotX = XMMatrixRotationX(_rotation.x);
	XMMATRIX rotZ = XMMatrixRotationZ(_rotation.z);
	XMMATRIX rotMatrix = rotZ * rotX * rotY;

	XMVECTOR frontVec = XMVector3TransformCoord(XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f), rotMatrix);
	XMVECTOR rightVec = XMVector3TransformCoord(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), rotMatrix);
	XMVECTOR upVec = XMVector3TransformCoord(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), rotMatrix);

	XMFLOAT3 frontTemp, rightTemp, upTemp;
	XMStoreFloat3(&frontTemp, frontVec);
	XMStoreFloat3(&rightTemp, rightVec);
	XMStoreFloat3(&upTemp, upVec);

	// Middle-click drag: Camera pan (capture anchor on press frame; apply cursor delta only while dragging)
	if (!middleDown) {
		_isPanning = false;
	}
	else if (!_isPanning) {
		if (Input::IsMouseButtonPressed(Input::MouseButton::Middle) && sceneHovered) {
			_isPanning = true;
			_lastPanCursorX = cursorPos.first;
			_lastPanCursorY = cursorPos.second;
		}
	}
	else {
		float dx = std::clamp(static_cast<float>(cursorPos.first - _lastPanCursorX), -200.0f, 200.0f);
		float dy = std::clamp(static_cast<float>(cursorPos.second - _lastPanCursorY), -200.0f, 200.0f);
		_lastPanCursorX = cursorPos.first;
		_lastPanCursorY = cursorPos.second;

		_position.x += upTemp.x * dy * 0.05f;
		_position.y += upTemp.y * dy * 0.05f;
		_position.z += upTemp.z * dy * 0.05f;

		_position.x -= rightTemp.x * dx * 0.05f;
		_position.y -= rightTemp.y * dx * 0.05f;
		_position.z -= rightTemp.z * dx * 0.05f;
	}

	if (Input::GetMouseWheelDelta() != 0 && sceneHovered) {
		float wheel = std::clamp(static_cast<float>(Input::GetMouseWheelDelta()), -2400.0f, 2400.0f);
		_position.x += frontTemp.x * wheel * 0.003f;
		_position.y += frontTemp.y * wheel * 0.003f;
		_position.z += frontTemp.z * wheel * 0.003f;
	}

	XMVECTOR position = XMVectorSet(_position.x, _position.y, _position.z, 1.0f);

	_viewMatrix = XMMatrixLookAtLH(
		position,
		position + frontVec * _distance,
		upVec
	);

	float width = Renderer::GetSceneWidth();
	float height = Renderer::GetSceneHeight();
	float aspectRatio = (height > 0.0f) ? (width / height) : Manager::GetAspectRatioValue();

	_projectionMatrix = XMMatrixPerspectiveFovLH(
		XMConvertToRadians(60.0f),
		aspectRatio,
		0.1f,
		1000.0f);
}
