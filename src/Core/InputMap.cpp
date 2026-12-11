#include "InputMap.h"

#include "Input.h"
#include "Log.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace InputMap {

namespace {
// Made on first use, not at static initialisation (which ran Defaults() before main, in whatever order the linker
// put the module's initialisers).
std::vector<Action>& ActionList() {
    static std::vector<Action> actions = Defaults();
    return actions;
}
bool g_Enabled = false;
// StringId of each ActionList()[i].Name, rebuilt on the first lookup after Actions() handed out a mutable reference.
std::vector<std::uint32_t> g_Ids;
bool g_IdsStale = true;

void RebuildIds() {
    g_Ids.resize(ActionList().size());
    std::unordered_map<std::uint32_t, const std::string*> seen;
    for (size_t i = 0; i < ActionList().size(); ++i) {
        g_Ids[i] = StringId(ActionList()[i].Name).Value;
        auto [it, fresh] = seen.emplace(g_Ids[i], &ActionList()[i].Name);
        if (!fresh && *it->second != ActionList()[i].Name)
            Log::Warn("Input: actions '" + *it->second + "' and '" + ActionList()[i].Name +
                      "' have the same name hash; rename one (lookups find the first).");
    }
    g_IdsStale = false;
}

bool LiveBindingDown(int code) {
    if (code >= kMouseBase) return Input::IsMouseButtonDown(code - kMouseBase);
    return Input::IsKeyDown(code);
}
bool LiveBindingPressed(int code) {
    if (code >= kMouseBase) return Input::IsMouseButtonPressed(code - kMouseBase);
    return Input::IsKeyPressed(code);
}
bool LiveBindingReleased(int code) {
    if (code >= kMouseBase) return Input::IsMouseButtonReleased(code - kMouseBase);
    return Input::IsKeyReleased(code);
}

const Source& LiveSource() {
    static const Source s{[](int code) { return LiveBindingDown(code); }};
    return s;
}

const Action* Lookup(ActionName name) {
    if (const Action* a = Find(name.Id)) return a;
    static std::unordered_set<std::uint32_t> warned;
    if (warned.insert(name.Id.Value).second)
        Log::Warn(std::string("Input: no action named '") + name.Text + "' (Project Settings > Input).");
    return nullptr;
}

bool Down(const Source& src, int code) { return code != kNone && src.BindingDown && src.BindingDown(code); }
} // namespace

float Evaluate(const Action& a, const Source& src) {
    float v = 0.0f;
    if (EvaluateButton(a, src)) v += 1.0f;
    if (Down(src, a.Negative) || Down(src, a.AltNegative)) v -= 1.0f;
    return std::clamp(v, -1.0f, 1.0f);
}

bool EvaluateButton(const Action& a, const Source& src) {
    return Down(src, a.Positive) || Down(src, a.AltPositive);
}

std::vector<Action> Defaults() {
    auto act = [](const char* name, int pos, int neg, int altPos, int altNeg) {
        Action a;
        a.Name = name;
        a.Positive = pos; a.Negative = neg; a.AltPositive = altPos; a.AltNegative = altNeg;
        return a;
    };
    return {
        act("Horizontal", GLFW_KEY_D, GLFW_KEY_A, GLFW_KEY_RIGHT, GLFW_KEY_LEFT),
        act("Vertical",   GLFW_KEY_W, GLFW_KEY_S, GLFW_KEY_UP,    GLFW_KEY_DOWN),
        act("Jump",   GLFW_KEY_SPACE,      kNone, kNone, kNone),
        act("Sprint", GLFW_KEY_LEFT_SHIFT, kNone, kNone, kNone),
        act("Walk", GLFW_KEY_LEFT_ALT, kNone, kNone, kNone),
        act("Crouch", GLFW_KEY_LEFT_CONTROL, kNone, kNone, kNone),
        act("Interact", GLFW_KEY_E, kNone, kNone, kNone),
        act("Cancel", GLFW_KEY_ESCAPE, kNone, kNone, kNone),
        act("Flashlight", GLFW_KEY_F, kNone, kNone, kNone),
        act("Aim", kMouseBase + GLFW_MOUSE_BUTTON_RIGHT, kNone, kNone, kNone),
        act("Toggle View", GLFW_KEY_V, kNone, kNone, kNone),
        act("Swap Shoulder", GLFW_KEY_X, kNone, kNone, kNone),
        // The weapon (Game/Weapons): Aim above raises the sights in first person.
        act("Fire", kMouseBase + GLFW_MOUSE_BUTTON_LEFT, kNone, kNone, kNone),
        act("Reload", GLFW_KEY_R, kNone, kNone, kNone),
        act("Holster", GLFW_KEY_H, kNone, kNone, kNone),
        act("Inspect", GLFW_KEY_I, kNone, kNone, kNone),
        act("Melee", GLFW_KEY_Q, kNone, kNone, kNone),
        act("Fire Mode", GLFW_KEY_B, kNone, kNone, kNone),
        act("Toggle Suppressor", GLFW_KEY_J, kNone, kNone, kNone), // the gun's muzzle attachment on / off
        // Weapon switching (the mouse wheel cycles too).
        act("Weapon 1", GLFW_KEY_1, kNone, kNone, kNone),
        act("Weapon 2", GLFW_KEY_2, kNone, kNone, kNone),
        act("Weapon 3", GLFW_KEY_3, kNone, kNone, kNone),
        act("Weapon 4", GLFW_KEY_4, kNone, kNone, kNone),
    };
}

std::vector<Action>& Actions() {
    g_IdsStale = true;
    return ActionList();
}

const Action* Find(StringId name) {
    if (g_IdsStale || g_Ids.size() != ActionList().size()) RebuildIds();
    for (size_t i = 0; i < g_Ids.size(); ++i)
        if (g_Ids[i] == name.Value) return &ActionList()[i];
    return nullptr;
}

void SetEnabled(bool enabled) { g_Enabled = enabled; }
bool Enabled() { return g_Enabled; }

float GetAxis(ActionName name) {
    if (!g_Enabled) return 0.0f;
    const Action* a = Lookup(name);
    return a ? Evaluate(*a, LiveSource()) : 0.0f;
}

bool GetButton(ActionName name) {
    if (!g_Enabled) return false;
    const Action* a = Lookup(name);
    return a && EvaluateButton(*a, LiveSource());
}

bool GetButtonDown(ActionName name) {
    if (!g_Enabled) return false;
    const Action* a = Lookup(name);
    if (!a) return false;
    return (a->Positive != kNone && LiveBindingPressed(a->Positive)) ||
           (a->AltPositive != kNone && LiveBindingPressed(a->AltPositive));
}

bool GetButtonUp(ActionName name) {
    if (!g_Enabled) return false;
    const Action* a = Lookup(name);
    if (!a) return false;
    return (a->Positive != kNone && LiveBindingReleased(a->Positive)) ||
           (a->AltPositive != kNone && LiveBindingReleased(a->AltPositive));
}

bool GetBinding(int code)     { return g_Enabled && code != kNone && LiveBindingDown(code); }
bool GetBindingDown(int code) { return g_Enabled && code != kNone && LiveBindingPressed(code); }
bool GetBindingUp(int code)   { return g_Enabled && code != kNone && LiveBindingReleased(code); }

std::string BindingName(int code) {
    if (code == kNone) return "None";
    if (code >= kMouseBase) return "Mouse " + std::to_string(code - kMouseBase);
    if ((code >= GLFW_KEY_0 && code <= GLFW_KEY_9) || (code >= GLFW_KEY_A && code <= GLFW_KEY_Z))
        return std::string(1, (char)code);
    if (code >= GLFW_KEY_F1 && code <= GLFW_KEY_F25) return "F" + std::to_string(code - GLFW_KEY_F1 + 1);
    if (code >= GLFW_KEY_KP_0 && code <= GLFW_KEY_KP_9) return "Keypad " + std::to_string(code - GLFW_KEY_KP_0);
    switch (code) {
    case GLFW_KEY_SPACE: return "Space";
    case GLFW_KEY_APOSTROPHE: return "'";
    case GLFW_KEY_COMMA: return ",";
    case GLFW_KEY_MINUS: return "-";
    case GLFW_KEY_PERIOD: return ".";
    case GLFW_KEY_SLASH: return "/";
    case GLFW_KEY_SEMICOLON: return ";";
    case GLFW_KEY_EQUAL: return "=";
    case GLFW_KEY_LEFT_BRACKET: return "[";
    case GLFW_KEY_BACKSLASH: return "\\";
    case GLFW_KEY_RIGHT_BRACKET: return "]";
    case GLFW_KEY_GRAVE_ACCENT: return "`";
    case GLFW_KEY_ESCAPE: return "Escape";
    case GLFW_KEY_ENTER: return "Enter";
    case GLFW_KEY_TAB: return "Tab";
    case GLFW_KEY_BACKSPACE: return "Backspace";
    case GLFW_KEY_INSERT: return "Insert";
    case GLFW_KEY_DELETE: return "Delete";
    case GLFW_KEY_RIGHT: return "Right Arrow";
    case GLFW_KEY_LEFT: return "Left Arrow";
    case GLFW_KEY_DOWN: return "Down Arrow";
    case GLFW_KEY_UP: return "Up Arrow";
    case GLFW_KEY_PAGE_UP: return "Page Up";
    case GLFW_KEY_PAGE_DOWN: return "Page Down";
    case GLFW_KEY_HOME: return "Home";
    case GLFW_KEY_END: return "End";
    case GLFW_KEY_CAPS_LOCK: return "Caps Lock";
    case GLFW_KEY_KP_ENTER: return "Keypad Enter";
    case GLFW_KEY_LEFT_SHIFT: return "Left Shift";
    case GLFW_KEY_LEFT_CONTROL: return "Left Ctrl";
    case GLFW_KEY_LEFT_ALT: return "Left Alt";
    case GLFW_KEY_RIGHT_SHIFT: return "Right Shift";
    case GLFW_KEY_RIGHT_CONTROL: return "Right Ctrl";
    case GLFW_KEY_RIGHT_ALT: return "Right Alt";
    default: return "Key " + std::to_string(code);
    }
}

nlohmann::json ToJson(const std::vector<Action>& actions) {
    nlohmann::json arr = nlohmann::json::array();
    for (const Action& a : actions) {
        arr.push_back({
            {"name", a.Name},
            {"positive", a.Positive}, {"negative", a.Negative},
            {"altPositive", a.AltPositive}, {"altNegative", a.AltNegative},
        });
    }
    return arr;
}

std::vector<Action> FromJson(const nlohmann::json& j) {
    std::vector<Action> out;
    if (!j.is_array()) return out;
    auto code = [](const nlohmann::json& o, const char* key, int lo, int hi) {
        const auto it = o.find(key);
        if (it == o.end() || !it->is_number_integer()) return kNone;
        const int v = it->get<int>();
        return v >= lo && v <= hi ? v : kNone;
    };
    for (const auto& o : j) {
        if (!o.is_object()) continue;
        const auto n = o.find("name");
        if (n == o.end() || !n->is_string() || n->get<std::string>().empty()) continue;
        Action a;
        a.Name = n->get<std::string>();
        a.Positive    = code(o, "positive", 0, kMouseBase + kMouseButtons - 1);
        a.Negative    = code(o, "negative", 0, kMouseBase + kMouseButtons - 1);
        a.AltPositive = code(o, "altPositive", 0, kMouseBase + kMouseButtons - 1);
        a.AltNegative = code(o, "altNegative", 0, kMouseBase + kMouseButtons - 1);
        out.push_back(std::move(a));
    }
    return out;
}

void MergeDefaults(std::vector<Action>& actions) {
    for (Action& d : Defaults()) {
        bool have = false;
        for (const Action& a : actions)
            if (a.Name == d.Name) { have = true; break; }
        if (!have) actions.push_back(std::move(d));
    }
}

} // namespace InputMap
