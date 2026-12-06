// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "core/Input.h"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <glm/geometric.hpp>

namespace mage {

namespace {
Input* s_input = nullptr;
}

void Input::Attach(GLFWwindow* window) {
    m_window = window;
    s_input = this;
    // Installed before ImGui so the ImGui GLFW backend chains to these callbacks.
    glfwSetKeyCallback(window, &Input::KeyCallback);
    glfwSetScrollCallback(window, &Input::ScrollCallback);
}

void Input::KeyCallback(GLFWwindow*, int key, int, int action, int) {
    if (!s_input || key < 0 || key >= kMaxKeys) return;
    if (action == GLFW_PRESS) s_input->m_keys[key] = 1;
    else if (action == GLFW_RELEASE) s_input->m_keys[key] = 0;
}

void Input::ScrollCallback(GLFWwindow*, double, double dy) {
    if (s_input) s_input->m_scrollAccum += static_cast<float>(dy);
}

void Input::BeginFrame() {
    m_prevKeys = m_keys;
    m_prevInjected = m_injected;
    m_injected = m_pendingInjected;
    m_prevButtons = m_buttons;
    m_prevPadButtons = m_padButtons;
    m_scrollAccum = 0.0f;
}

void Input::EndFrame() {
    if (!m_window) return;
    for (int b = 0; b < kMaxButtons; ++b)
        m_buttons[b] = glfwGetMouseButton(m_window, b) == GLFW_PRESS ? 1 : 0;

    double x = 0.0, y = 0.0;
    glfwGetCursorPos(m_window, &x, &y);
    const glm::vec2 pos(static_cast<float>(x), static_cast<float>(y));
    m_mouseDelta = m_firstMouse ? glm::vec2(0.0f) : pos - m_mousePos;
    m_mousePos = pos;
    m_firstMouse = false;
    m_scrollDelta = m_scrollAccum;

    GLFWgamepadstate state{};
    const bool focused = glfwGetWindowAttrib(m_window, GLFW_FOCUSED) != 0;
    const int previous = m_pad;
    if (!focused || m_pad < 0 || !glfwGetGamepadState(m_pad, &state)) {
        m_pad = -1;
        for (int pad = GLFW_JOYSTICK_1; focused && pad <= GLFW_JOYSTICK_LAST; ++pad) {
            if (glfwGetGamepadState(pad, &state)) { m_pad = pad; break; }
        }
    }
    m_padAxes.fill(0.0f);
    m_padButtons.fill(0);
    if (m_pad >= 0) {
        std::copy_n(state.axes, m_padAxes.size(), m_padAxes.begin());
        std::copy_n(state.buttons, m_padButtons.size(), m_padButtons.begin());
        if (m_pad != previous) m_prevPadButtons = m_padButtons;
    }
    if (glfwGetWindowAttrib(m_window, GLFW_FOCUSED) == 0) m_keys.fill(0);
}

bool Input::IsKeyDown(int key) const {
    if (key < 0 || key >= kMaxKeys) return false;
    return (m_gameInput && m_keys[key]) || m_injected[key];
}
bool Input::IsKeyPressed(int key) const {
    if (key < 0 || key >= kMaxKeys) return false;
    return ((m_gameInput && m_keys[key]) || m_injected[key]) && !(m_prevKeys[key] || m_prevInjected[key]);
}
bool Input::IsKeyReleased(int key) const {
    if (!m_gameInput || key < 0 || key >= kMaxKeys) return false;
    return !(m_keys[key] || m_injected[key]) && (m_prevKeys[key] || m_prevInjected[key]);
}

bool Input::IsKeyDownRaw(int key) const {
    return key >= 0 && key < kMaxKeys && (m_keys[key] || m_injected[key]);
}
bool Input::IsKeyPressedRaw(int key) const {
    if (key < 0 || key >= kMaxKeys) return false;
    return (m_keys[key] || m_injected[key]) && !(m_prevKeys[key] || m_prevInjected[key]);
}

bool Input::IsMouseDown(int button) const { return button >= 0 && button < kMaxButtons && m_buttons[button]; }
bool Input::IsMousePressed(int button) const {
    return button >= 0 && button < kMaxButtons && m_buttons[button] && !m_prevButtons[button];
}

glm::vec2 Input::GamepadStick(bool right) const {
    if (!m_gameInput || m_pad < 0) return glm::vec2(0.0f);
    const int i = right ? GLFW_GAMEPAD_AXIS_RIGHT_X : GLFW_GAMEPAD_AXIS_LEFT_X;
    const glm::vec2 stick(m_padAxes[i], -m_padAxes[i + 1]);
    const float magnitude = glm::length(stick);
    constexpr float deadzone = 0.18f;
    return magnitude <= deadzone ? glm::vec2(0.0f) :
        stick * (std::min((magnitude - deadzone) / (1.0f - deadzone), 1.0f) / magnitude);
}

float Input::GamepadTrigger(bool right) const {
    if (!m_gameInput || m_pad < 0) return 0.0f;
    const float value = m_padAxes[right ? GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER : GLFW_GAMEPAD_AXIS_LEFT_TRIGGER];
    return std::clamp((value + 0.9f) / 1.9f, 0.0f, 1.0f);
}

bool Input::IsGamepadDown(int button) const {
    return m_gameInput && button >= 0 && button < static_cast<int>(m_padButtons.size()) && m_padButtons[button];
}

bool Input::IsGamepadPressed(int button) const {
    return IsGamepadDown(button) && !m_prevPadButtons[button];
}

} // namespace mage
