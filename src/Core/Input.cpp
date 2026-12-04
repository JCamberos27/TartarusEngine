#include "Input.h"
#include <GLFW/glfw3.h>
#include <cstring>

GLFWwindow* Input::s_Window = nullptr;
double Input::s_LastX = 0.0, Input::s_LastY = 0.0;
double Input::s_DeltaX = 0.0, Input::s_DeltaY = 0.0;
double Input::s_ScrollAccum = 0.0, Input::s_ScrollY = 0.0;
bool Input::s_FirstMouse = true;
bool Input::s_PrevKeys[512] = {};
static bool s_CurKeys[512] = {};
static bool s_SimKeys[512] = {}; // SimulateKeyTap: down for the next Update() only
static bool s_IgnoreDevices = false; // SetIgnoreDevices: a harness run
static bool s_IgnoreMouseMotion = false; // SetIgnoreMouseMotion: a hidden run
static constexpr int kMouseButtons = 8; // GLFW_MOUSE_BUTTON_1 .. GLFW_MOUSE_BUTTON_LAST
static bool s_CurButtons[kMouseButtons] = {};
static bool s_PrevButtons[kMouseButtons] = {};
// Installed before Dear ImGui's own GLFW backend (EditorLayer::Init() runs after Input::Init()
// in main()), so ImGui_ImplGlfw_InitForOpenGL's callback-chaining picks this up as the "previous
// user callback" and still forwards scroll events to ImGui — this doesn't steal ImGui's scroll
// input, both just see every event.
void Input::ScrollCallback(GLFWwindow*, double, double yoffset) {
    s_ScrollAccum += yoffset;
}

void Input::Init(GLFWwindow* window) {
    s_Window = window;
    // Input is polled once per frame, so a key or button pressed AND released between two
    // polls (a quick tap at a low frame rate, or synthetic/remote input) used to be missed
    // entirely - e.g. Esc not releasing a captured Game view. Sticky mode makes glfwGetKey /
    // glfwGetMouseButton report such a tap as down for one poll. Input.cpp is their only caller.
    glfwSetInputMode(window, GLFW_STICKY_KEYS, GLFW_TRUE);
    glfwSetInputMode(window, GLFW_STICKY_MOUSE_BUTTONS, GLFW_TRUE);
    glfwGetCursorPos(window, &s_LastX, &s_LastY);
    glfwSetScrollCallback(window, ScrollCallback);
}

void Input::Update() {
    // A GLFW_CURSOR mode change (lock <-> unlock, e.g. clicking into or Esc-ing out of a
    // captured game view) makes the next reported cursor position jump: GLFW switches between
    // real screen coords and virtualized deltas, and may recenter a frame late. Feeding that
    // jump into mouse-look whips the camera. Zero the look delta for a couple of frames after
    // any such transition; s_LastX/Y still track the real position so the frame after settles
    // cleanly with no residual spike.
    static int prevCursorMode = -1;
    static int cursorSettleFrames = 0;
    int curCursorMode = glfwGetInputMode(s_Window, GLFW_CURSOR);
    if (curCursorMode != prevCursorMode) {
        prevCursorMode = curCursorMode;
        cursorSettleFrames = 2;
    }

    double x, y;
    glfwGetCursorPos(s_Window, &x, &y);
    if (s_FirstMouse) {
        s_LastX = x;
        s_LastY = y;
        s_FirstMouse = false;
    }
    s_DeltaX = x - s_LastX;
    s_DeltaY = s_LastY - y; // inverted: up is positive
    s_LastX = x;
    s_LastY = y;
    if (cursorSettleFrames > 0) {
        s_DeltaX = 0.0;
        s_DeltaY = 0.0;
        --cursorSettleFrames;
    }

    s_ScrollY = s_ScrollAccum;
    s_ScrollAccum = 0.0;

    // #145 - unfocused: everything reads as up (and releases on the frame focus is lost), so a
    // key or button held while switching away can't stay stuck down for the game or the editor.
    // A harness run (SetIgnoreDevices) reads the same either way: as if unfocused, always.
    const bool focused = !s_IgnoreDevices && glfwGetWindowAttrib(s_Window, GLFW_FOCUSED) == GLFW_TRUE;
    if (s_IgnoreDevices) s_DeltaX = s_DeltaY = s_ScrollY = 0.0;
    if (s_IgnoreMouseMotion) s_DeltaX = s_DeltaY = 0.0;

    // Only GLFW_KEY_SPACE (32) .. GLFW_KEY_LAST (348) are valid arguments to glfwGetKey — any
    // code outside that range raises GLFW_INVALID_VALUE (previously silent; now caught by the
    // error callback). The arrays stay sized 512 and indexed by raw keycode; slots outside this
    // range are just never touched, since nothing in the engine maps a key there.
    for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; ++key) {
        s_PrevKeys[key] = s_CurKeys[key];
        s_CurKeys[key] = (focused && glfwGetKey(s_Window, key) == GLFW_PRESS) || s_SimKeys[key];
        s_SimKeys[key] = false;
    }
    for (int b = 0; b < kMouseButtons; ++b) {
        s_PrevButtons[b] = s_CurButtons[b];
        s_CurButtons[b] = focused && glfwGetMouseButton(s_Window, b) == GLFW_PRESS;
    }
}

void Input::SetIgnoreDevices(bool ignore) { s_IgnoreDevices = ignore; }
void Input::SetIgnoreMouseMotion(bool ignore) { s_IgnoreMouseMotion = ignore; }

// #145 - reads the per-frame snapshot, like IsKeyPressed (it used to query live GLFW state, so
// the two could disagree within a frame).
void Input::SimulateKeyTap(int key) {
    if (key >= GLFW_KEY_SPACE && key <= GLFW_KEY_LAST) s_SimKeys[key] = true;
}

bool Input::IsKeyDown(int key) {
    if (key < 0 || key >= 512) return false;
    return s_CurKeys[key];
}

bool Input::IsKeyPressed(int key) {
    // s_CurKeys / s_PrevKeys are bool[512] indexed by raw keycode. GLFW_KEY_UNKNOWN (-1) or a
    // stale rebindable-shortcut int would be an out-of-bounds read; IsKeyDown is already safe
    // because glfwGetKey range-checks internally.
    if (key < 0 || key >= 512) return false;
    return s_CurKeys[key] && !s_PrevKeys[key];
}

bool Input::IsKeyReleased(int key) {
    if (key < 0 || key >= 512) return false;
    return !s_CurKeys[key] && s_PrevKeys[key];
}

bool Input::IsMouseButtonDown(int button) {
    return button >= 0 && button < kMouseButtons && s_CurButtons[button];
}

bool Input::IsMouseButtonPressed(int button) {
    return button >= 0 && button < kMouseButtons && s_CurButtons[button] && !s_PrevButtons[button];
}

bool Input::IsMouseButtonReleased(int button) {
    return button >= 0 && button < kMouseButtons && !s_CurButtons[button] && s_PrevButtons[button];
}

double Input::GetMouseDeltaX() { return s_DeltaX; }
double Input::GetMouseDeltaY() { return s_DeltaY; }
double Input::GetScrollDeltaY() { return s_ScrollY; }
