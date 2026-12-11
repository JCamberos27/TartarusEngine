#pragma once

#include <functional>
#include <string>
#include <vector>

#include <json.hpp>

#include "StringId.h"

// #145 - Unity's Input Manager: named actions ("Horizontal", "Jump", ...) bound to keys, mouse
// buttons, edited in Project Settings > Input and saved with the project.
// Gameplay reads actions by name (GetAxis / GetButton*), so rebinding never touches code. The
// built-in Player goes through it. Names are StringIds: GetButton("Jump") hashes "Jump" at compile time and the lookup
// compares integers (it used to build a std::string per call and string-compare down the list, ~24 calls a frame).
//
// Every action is an axis: the positive side (Positive / Alt Positive) pushes toward +1, the
// negative side toward -1. A "button"
// is simply an action whose positive side is held. Values are raw (no Unity gravity/smoothing).
namespace InputMap {

constexpr int kNone = -1;
// Binding codes: GLFW_KEY_* for keys; kMouseBase + N for mouse button N.
constexpr int kMouseBase = 1000;
constexpr int kMouseButtons = 8;

struct Action {
    std::string Name;
    int  Positive = kNone, Negative = kNone;
    int  AltPositive = kNone, AltNegative = kNone;
};

// What the evaluators read. Live queries use Input's per-frame snapshot; tests pass fakes.
struct Source {
    std::function<bool(int binding)> BindingDown;
};
float Evaluate(const Action& a, const Source& src);       // -1..1
bool  EvaluateButton(const Action& a, const Source& src); // positive side held

std::vector<Action> Defaults();
// The project's map (starts as Defaults()). Taking it mutably marks the name index stale, so an edit made through the
// reference (Project Settings > Input) is seen by the next lookup.
std::vector<Action>& Actions();
const Action* Find(StringId name);

// Gameplay queries against the live map. An unknown name reads 0 / false (and warns once).
// All read 0 / false while disabled - the host disables input whenever the Game view doesn't
// have it (not playing, or the cursor is released).
void  SetEnabled(bool enabled);
bool  Enabled();
// An action name as gameplay passes it: the hash (a literal's at compile time) and the text, for the warning about an
// unknown name. The text is only read during the call.
struct ActionName {
    StringId Id;
    const char* Text = "";
    template <std::size_t N>
    constexpr ActionName(const char (&literal)[N]) : Id(literal), Text(literal) {}
    explicit ActionName(const std::string& name) : Id(std::string_view(name)), Text(name.c_str()) {}
};
float GetAxis(ActionName name);
bool  GetButton(ActionName name);
bool  GetButtonDown(ActionName name); // the frame the positive side went down
bool  GetButtonUp(ActionName name);   // the frame it was released
// Raw binding codes (a GLFW key or kMouseBase + button), same gating.
bool  GetBinding(int code);
bool  GetBindingDown(int code);
bool  GetBindingUp(int code);

// Display names ("Space", "W", "Mouse 0").
std::string BindingName(int code);

// Project Settings persistence. FromJson skips malformed entries (wrong types never throw).
nlohmann::json ToJson(const std::vector<Action>& actions);
std::vector<Action> FromJson(const nlohmann::json& j);

// A saved action list wins over its defaults, but it must never *lose* one. The file only holds
// the actions that existed the last time it was written, so anything added since then would be
// missing from the live map - and an unknown name only warns once, which reads as "the key does
// nothing". Appends every default whose name the list does not already have, leaving the file's
// own entries (including its bindings) untouched.
void MergeDefaults(std::vector<Action>& actions);

} // namespace InputMap
