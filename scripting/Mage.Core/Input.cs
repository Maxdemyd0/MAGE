// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
using Mage.Interop;

namespace Mage
{
    /// <summary>Key codes (identical to GLFW key codes used by the native engine).</summary>
    public enum KeyCode
    {
        Space = 32, Apostrophe = 39, Comma = 44, Minus = 45, Period = 46, Slash = 47,
        D0 = 48, D1, D2, D3, D4, D5, D6, D7, D8, D9,
        Semicolon = 59, Equal = 61,
        A = 65, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
        LeftBracket = 91, Backslash = 92, RightBracket = 93, GraveAccent = 96,
        Escape = 256, Enter = 257, Tab = 258, Backspace = 259, Insert = 260, Delete = 261,
        Right = 262, Left = 263, Down = 264, Up = 265,
        PageUp = 266, PageDown = 267, Home = 268, End = 269,
        F1 = 290, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
        LeftShift = 340, LeftControl = 341, LeftAlt = 342, RightShift = 344, RightControl = 345, RightAlt = 346,
    }

    /// <summary>
    /// Keyboard state. Returns false while the game does not have input focus
    /// (e.g. an ImGui text field or an unfocused editor viewport).
    /// </summary>
    public enum GamepadButton
    {
        A, B, X, Y, LeftShoulder, RightShoulder, Back, Start, Guide,
        LeftStick, RightStick, Up, Right, Down, Left
    }

    public static class Input
    {
        /// <summary>True while the key is held.</summary>
        public static (float X, float Y) GamepadStick(bool right = false) => InternalCalls.GetGamepadStick(right);
        public static bool IsGamepadDown(GamepadButton button) => InternalCalls.IsGamepadButton((int)button, false);
        public static bool IsGamepadPressed(GamepadButton button) => InternalCalls.IsGamepadButton((int)button, true);

        public static bool IsKeyDown(KeyCode key) => InternalCalls.IsKeyDown((int)key);

        /// <summary>True on the frame the key went down. Query it from OnUpdate (not OnFixedUpdate).</summary>
        public static bool IsKeyPressed(KeyCode key) => InternalCalls.IsKeyPressed((int)key);

        /// <summary>-1, 0 or +1 from a pair of keys (either of two alternatives per direction).</summary>
        public static float GetAxis(KeyCode negative, KeyCode positive, KeyCode negativeAlt = 0, KeyCode positiveAlt = 0)
        {
            float v = 0f;
            if (IsKeyDown(positive) || (positiveAlt != 0 && IsKeyDown(positiveAlt))) v += 1f;
            if (IsKeyDown(negative) || (negativeAlt != 0 && IsKeyDown(negativeAlt))) v -= 1f;
            return v;
        }
    }
}
