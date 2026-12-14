//=====================================================================================
// Input.h
// Author:Kaito Aoki
// Date:2025/07/22
//=====================================================================================

#include "Input.h"
#include "ImGuiLayer.h"
#include "imgui.h"
#include <cmath>
#include <vector>

namespace {
	HWND _hWnd = nullptr;
	
	std::array<bool, 256> _currentKeys = { false };
	std::array<bool, 256> _previousKeys = { false };

	std::array<bool, 5> _currentMouseButtons = { false };
	std::array<bool, 5> _previousMouseButtons = { false };

	LONG _mouseX = 0;
	LONG _mouseY = 0;
	LONG _deltaX = 0;
	LONG _deltaY = 0;

	bool _hasLastAbsolutePos = false;
	LONG _lastAbsoluteX = 0;
	LONG _lastAbsoluteY = 0;

	int _wheelDelta = 0;

	bool _isGameViewHovered = false;
	bool _isSceneViewHovered = false;
}




void Input::SetGameViewHovered(bool hovered){
	_isGameViewHovered = hovered;
}

bool Input::IsGameViewHovered(){
	return _isGameViewHovered;
}

void Input::Initialize(HWND hwnd){
	_hWnd = hwnd;

	//キーボードとマウス
	RAWINPUTDEVICE rid[2];

	//キーボード
	rid[0].usUsagePage = 0x01;
	rid[0].usUsage = 0x06;
	rid[0].dwFlags = RIDEV_INPUTSINK;
	rid[0].hwndTarget = hwnd;

	//マウス
	rid[1].usUsagePage = 0x01;
	rid[1].usUsage = 0x02;
	rid[1].dwFlags = RIDEV_INPUTSINK;
	rid[1].hwndTarget = hwnd;

	RegisterRawInputDevices(rid, 2, sizeof(RAWINPUTDEVICE));
}

void Input::Update(){
	_previousKeys = _currentKeys;
	_previousMouseButtons = _currentMouseButtons;

	_deltaX = 0;
	_deltaY = 0;
	_wheelDelta = 0;
}

void Input::Finalize(){

}

void Input::OnWindowFocusChanged(bool active) {
	_hasLastAbsolutePos = false;
	_deltaX = 0;
	_deltaY = 0;
	_wheelDelta = 0;
	if (!active) {
		_currentKeys.fill(false);
		_previousKeys.fill(false);
		_currentMouseButtons.fill(false);
		_previousMouseButtons.fill(false);
	}
}

void Input::ProcessRawInput(LPARAM lParam){
	UINT dwSize = 0;
	if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, nullptr, &dwSize, sizeof(RAWINPUTHEADER)) != 0 || dwSize == 0) {
		return;
	}

	BYTE stackBuf[128];
	std::vector<BYTE> heapBuf;
	BYTE* lpb = stackBuf;
	if (dwSize > sizeof(stackBuf)) {
		heapBuf.resize(dwSize);
		lpb = heapBuf.data();
	}

	if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, lpb, &dwSize, sizeof(RAWINPUTHEADER)) != dwSize) {
		OutputDebugString("GetRawInputData size mismatch\n");
		return;
	}

	RAWINPUT* raw = (RAWINPUT*)lpb;

	if (raw->header.dwType == RIM_TYPEKEYBOARD) {
		RAWKEYBOARD& kbd = raw->data.keyboard;
		USHORT key = kbd.VKey;
		USHORT flags = kbd.Flags;

		if (key < 256) {
			if (!(flags & RI_KEY_BREAK))
				_currentKeys[key] = true;
			else
				_currentKeys[key] = false;
		}
	}
	else if (raw->header.dwType == RIM_TYPEMOUSE) {
		RAWMOUSE& mouse = raw->data.mouse;

		const bool isAbsolute = (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0;
		if (isAbsolute) {
			// Remote desktop clients (Jump Desktop, RDP, etc.) often send button-only packets
			// with MOUSE_MOVE_ABSOLUTE and (lLastX == 0, lLastY == 0); ignore position update for those.
			const bool isButtonOnlyZero = (mouse.lLastX == 0 && mouse.lLastY == 0 && mouse.usButtonFlags != 0);
			if (!isButtonOnlyZero) {
				const bool isVirtualDesktop = (mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
				const int left   = isVirtualDesktop ? GetSystemMetrics(SM_XVIRTUALSCREEN) : 0;
				const int top    = isVirtualDesktop ? GetSystemMetrics(SM_YVIRTUALSCREEN) : 0;
				int width        = isVirtualDesktop ? GetSystemMetrics(SM_CXVIRTUALSCREEN) : GetSystemMetrics(SM_CXSCREEN);
				int height       = isVirtualDesktop ? GetSystemMetrics(SM_CYVIRTUALSCREEN) : GetSystemMetrics(SM_CYSCREEN);
				if (width < 2) width = 2;
				if (height < 2) height = 2;

				const LONG absX = static_cast<LONG>(std::lround((static_cast<double>(mouse.lLastX) / 65535.0) * (width - 1))) + left;
				const LONG absY = static_cast<LONG>(std::lround((static_cast<double>(mouse.lLastY) / 65535.0) * (height - 1))) + top;

				if (_hasLastAbsolutePos) {
					_deltaX += (absX - _lastAbsoluteX);
					_deltaY += (absY - _lastAbsoluteY);
				}
				_lastAbsoluteX = absX;
				_lastAbsoluteY = absY;
				_hasLastAbsolutePos = true;
			}
		}
		else {
			_hasLastAbsolutePos = false;
			_deltaX += mouse.lLastX;
			_deltaY += mouse.lLastY;
		}

		if (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN)
			_currentMouseButtons[(int)MouseButton::Left] = true;
		if (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP)
			_currentMouseButtons[(int)MouseButton::Left] = false;

		if (mouse.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN)
			_currentMouseButtons[(int)MouseButton::Right] = true;
		if (mouse.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP)
			_currentMouseButtons[(int)MouseButton::Right] = false;

		if (mouse.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_DOWN)
			_currentMouseButtons[(int)MouseButton::Middle] = true;
		if (mouse.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_UP)
			_currentMouseButtons[(int)MouseButton::Middle] = false;

		if (mouse.usButtonFlags & RI_MOUSE_BUTTON_4_DOWN)
			_currentMouseButtons[(int)MouseButton::Button4] = true;
		if (mouse.usButtonFlags & RI_MOUSE_BUTTON_4_UP)
			_currentMouseButtons[(int)MouseButton::Button4] = false;

		if (mouse.usButtonFlags & RI_MOUSE_BUTTON_5_DOWN)
			_currentMouseButtons[(int)MouseButton::Button5] = true;
		if (mouse.usButtonFlags & RI_MOUSE_BUTTON_5_UP)
			_currentMouseButtons[(int)MouseButton::Button5] = false;

		if (mouse.usButtonFlags & RI_MOUSE_WHEEL) {
			SHORT wheel = (SHORT)mouse.usButtonData;
			_wheelDelta += wheel;	//WHEEL_DELTA単位（通常120）
		}
	}
}

bool Input::IsKeyDown(UINT key){
	return (key < 256) ? _currentKeys[key] : false;
}

bool Input::IsKeyPressed(UINT key){
	return (key < 256) ? (_currentKeys[key] && !_previousKeys[key]) : false;
}

bool Input::IsKeyReleased(UINT key){
	return (key < 256) ? (!_currentKeys[key] && _previousKeys[key]) : false;
}

bool Input::IsMouseButtonDown(MouseButton btn){
	return _currentMouseButtons[(int)btn];
}

bool Input::IsMouseButtonPressed(MouseButton btn){
	return _currentMouseButtons[(int)btn] && !_previousMouseButtons[(int)btn];
}

bool Input::IsMouseButtonReleased(MouseButton btn){
	return !_currentMouseButtons[(int)btn] && _previousMouseButtons[(int)btn];
}

std::pair<LONG, LONG> Input::GetMousePosition(){
	POINT p;
	GetCursorPos(&p);
	ScreenToClient(_hWnd, &p);
	return { p.x, p.y };
}

std::pair<LONG, LONG> Input::GetMouseDelta(){
	return { _deltaX, _deltaY };
}

int Input::GetMouseWheelDelta()
{
	return _wheelDelta;
}


void Input::SetSceneViewHovered(bool hovered) {
	_isSceneViewHovered = hovered;
}

bool Input::IsSceneViewHovered() {
	return _isSceneViewHovered;
}
