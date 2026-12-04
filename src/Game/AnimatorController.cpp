#include "AnimatorController.h"
#include "AnimationSystem.h"
#include "AssetLibrary.h"
#include "AssetDatabase.h" // #132 - clip GUIDs
#include "AtomicFile.h"
#include "Components.h"
#include "CameraEffects.h"
#include "IK.h"
#include "Log.h"
#include "LiveReload.h"
#include "Model.h"
#include "Profiler.h"
#include "Core/Paths.h"
#include "World.h"
#include "Core/Env.h"

#include <json.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <memory>
#include <cstdint>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

const char* kTypeNames[] = {"float", "int", "bool", "trigger"};
const char* kOpNames[] = {"greater", "less", "equals", "notEqual", "if", "ifNot"};
const char* kBlendingNames[] = {"override", "additive"};

// A crossfade stack deeper than this only happens under trigger spam; the oldest entries are
// already all but invisible by then.
constexpr size_t kMaxStack = 8;

template <size_t N>
int IndexOf(const char* (&names)[N], const std::string& s, int fallback) {
    for (size_t i = 0; i < N; ++i) if (s == names[i]) return (int)i;
    return fallback;
}

float Num(const json& j, const char* key, float fallback) {
    const auto f = j.find(key);
    return (f != j.end() && f->is_number()) ? f->get<float>() : fallback;
}
bool Flag(const json& j, const char* key, bool fallback) {
    const auto f = j.find(key);
    return (f != j.end() && f->is_boolean()) ? f->get<bool>() : fallback;
}
std::string Str(const json& j, const char* key) {
    const auto f = j.find(key);
    return (f != j.end() && f->is_string()) ? f->get<std::string>() : std::string();
}
std::vector<std::string> Strings(const json& j, const char* key) {
    std::vector<std::string> out;
    if (const auto f = j.find(key); f != j.end() && f->is_array())
        for (const auto& s : *f) if (s.is_string() && !s.get<std::string>().empty()) out.push_back(s.get<std::string>());
    return out;
}
glm::vec2 Vec2(const json& j, const char* key, glm::vec2 fallback) {
    const auto f = j.find(key);
    if (f == j.end() || !f->is_array() || f->size() != 2 || !(*f)[0].is_number() || !(*f)[1].is_number()) return fallback;
    return {(*f)[0].get<float>(), (*f)[1].get<float>()};
}

bool ConditionHolds(const AnimatorController::Condition& c, const std::vector<AnimatorParam>& params) {
    const AnimatorParam* p = nullptr;
    for (const auto& q : params) if (q.Name == c.Param) { p = &q; break; }
    if (!p) return false;
    using Op = AnimatorController::Op;
    switch (c.Mode) {
        case Op::Greater:  return p->Value > c.Threshold;
        case Op::Less:     return p->Value < c.Threshold;
        case Op::Equals:   return std::abs(p->Value - c.Threshold) < 1e-4f;
        case Op::NotEqual: return std::abs(p->Value - c.Threshold) >= 1e-4f;
        case Op::If:       return p->Value > 0.5f;
        case Op::IfNot:    return p->Value <= 0.5f;
    }
    return false;
}

bool ConditionsHold(const std::vector<AnimatorController::Condition>& cs, const std::vector<AnimatorParam>& params) {
    for (const auto& c : cs) if (!ConditionHolds(c, params)) return false;
    return true;
}

// A trigger is consumed by the transition it fires.
void ConsumeTriggers(const std::vector<AnimatorController::Condition>& cs, std::vector<AnimatorParam>& params) {
    for (const auto& c : cs)
        for (auto& p : params)
            if (p.Name == c.Param && p.Type == (int)AnimatorController::ParamType::Trigger) p.Value = 0.0f;
}

// Floats go through float->double on the way out, which prints 0.1f as 0.10000000149011612. Round to
// 6 decimals so saved files stay readable and hand-editable.
void RoundFloats(json& j) {
    if (j.is_number_float()) { j = std::round(j.get<double>() * 1e6) / 1e6; return; }
    if (j.is_object() || j.is_array()) for (auto& v : j) RoundFloats(v);
}

float ParamValue(const std::vector<AnimatorParam>& params, const std::string& name, float fallback) {
    for (const auto& p : params) if (p.Name == name) return p.Value;
    return fallback;
}

// ParamValue(params, prefix + name) without building the string: this runs per layer per rig per frame.
float ParamValue(const std::vector<AnimatorParam>& params, std::string_view prefix, const std::string& name, float fallback) {
    for (const auto& p : params)
        if (p.Name.size() == prefix.size() + name.size() && p.Name.compare(0, prefix.size(), prefix) == 0 &&
            p.Name.compare(prefix.size(), name.size(), name) == 0)
            return p.Value;
    return fallback;
}

AnimatorController::Motion MotionFromJson(const json& m) {
    AnimatorController::Motion out;
    if (!m.is_object()) return out;
    out.Clip = AssetDatabase::FollowRef(Str(m, "clip"), Str(m, "clipGuid")); // #132
    out.BlendParam = Str(m, "blendParam");
    out.BlendParamY = Str(m, "blendParamY");
    if (const auto cs = m.find("children"); cs != m.end() && cs->is_array())
        for (const auto& c : *cs) {
            if (!c.is_object()) continue;
            AnimatorController::BlendChild ch;
            ch.Clip = AssetDatabase::FollowRef(Str(c, "clip"), Str(c, "clipGuid"));
            ch.Threshold = Num(c, "threshold", 0.0f);
            ch.ThresholdY = Num(c, "thresholdY", 0.0f);
            ch.Speed = Num(c, "speed", 1.0f);
            out.Children.push_back(std::move(ch));
        }
    return out;
}

json ClipJson(const std::string& clip) {
    json j = {{"clip", clip}};
    if (const std::string g = AssetDatabase::RefGuid(clip); !g.empty()) j["clipGuid"] = g; // #132
    return j;
}

json MotionToJson(const AnimatorController::Motion& m) {
    if (!m.IsBlendTree()) return ClipJson(m.Clip);
    json cs = json::array();
    for (const auto& c : m.Children) {
        json cj = ClipJson(c.Clip);
        cj["threshold"] = c.Threshold;
        if (m.Is2D()) cj["thresholdY"] = c.ThresholdY;
        cj["speed"] = c.Speed;
        cs.push_back(std::move(cj));
    }
    json out = {{"blendParam", m.BlendParam}, {"children", cs}};
    if (m.Is2D()) out["blendParamY"] = m.BlendParamY;
    return out;
}

std::vector<AnimatorController::Condition> ConditionsFromJson(const json& t) {
    std::vector<AnimatorController::Condition> out;
    if (const auto cs = t.find("conditions"); cs != t.end() && cs->is_array())
        for (const auto& cj : *cs) {
            if (!cj.is_object()) continue;
            AnimatorController::Condition cond;
            cond.Param = Str(cj, "param");
            cond.Mode = (AnimatorController::Op)IndexOf(kOpNames, Str(cj, "mode"), 0);
            cond.Threshold = Num(cj, "threshold", 0.0f);
            out.push_back(std::move(cond));
        }
    return out;
}

} // namespace

// --- data ------------------------------------------------------------------------------------

const AnimatorController::Motion& AnimatorController::State::MotionFor(int track) const {
    static const Motion kEmpty;
    return track >= 0 && track < (int)Motions.size() ? Motions[track] : kEmpty;
}

bool AnimatorController::State::HasTag(const std::string& tag) const {
    return std::find(Tags.begin(), Tags.end(), tag) != Tags.end();
}

int AnimatorController::Layer::FindState(const std::string& name) const {
    for (int i = 0; i < (int)States.size(); ++i) if (States[i].Name == name) return i;
    return -1;
}

int AnimatorController::Layer::DefaultStateIndex() const {
    if (States.empty()) return -1;
    const int i = FindState(DefaultState);
    return i >= 0 ? i : 0;
}

bool AnimatorController::IsReservedName(const std::string& name) {
    return name == kAnyState || name == kEntryState || name == kExitState || name == "Any State";
}

int AnimatorController::TrackIndex(const std::string& name) const {
    for (int i = 0; i < (int)Tracks.size(); ++i) if (Tracks[i] == name) return i;
    return 0;
}

const AnimatorController::Parameter* AnimatorController::FindParameter(const std::string& name) const {
    for (const auto& p : Parameters) if (p.Name == name) return &p;
    return nullptr;
}

bool AnimatorController::Transition::Cuts(const std::string& track) const {
    return std::find(CutTracks.begin(), CutTracks.end(), track) != CutTracks.end();
}

float AnimatorController::Transition::TrackDuration(const std::string& track) const {
    for (const auto& [name, seconds] : TrackDurations)
        if (name == track) return std::max(seconds, 0.0f);
    return -1.0f;
}

float AnimatorController::Transition::LongestDuration() const {
    float most = Duration;
    for (const auto& td : TrackDurations) most = std::max(most, td.second);
    return most;
}

int AnimatorController::PickTransition(int layer, int state, float normalizedTime,
                                       std::vector<AnimatorParam>& params) const {
    if (layer < 0 || layer >= (int)Layers.size()) return -1;
    const Layer& L = Layers[layer];
    if (state < 0 || state >= (int)L.States.size()) return -1;
    const std::string& current = L.States[state].Name;
    for (int pass = 0; pass < 2; ++pass) {
        const bool anyPass = pass == 0;
        for (int i = 0; i < (int)L.Transitions.size(); ++i) {
            const Transition& t = L.Transitions[i];
            if (anyPass ? t.FromKind != Source::Any : (t.FromKind != Source::State || t.From != current)) continue;
            const bool toExit = t.To == kExitState;
            const int to = toExit ? -1 : L.FindState(t.To);
            if (!toExit && to < 0) continue;
            if (anyPass && to == state && !t.CanTransitionToSelf) continue;
            if (anyPass && t.RespectPriority && to >= 0 && to != state &&
                L.States[to].Priority <= L.States[state].Priority)
                continue;
            // Neither conditions nor exit time would fire every frame - Unity refuses those too.
            if (t.Conditions.empty() && !t.HasExitTime) continue;
            if (t.HasExitTime && normalizedTime < t.ExitTime) continue;
            if (!ConditionsHold(t.Conditions, params)) continue;
            ConsumeTriggers(t.Conditions, params);
            return i;
        }
    }
    return -1;
}

int AnimatorController::PickEntry(int layer, std::vector<AnimatorParam>& params) const {
    if (layer < 0 || layer >= (int)Layers.size()) return -1;
    const Layer& L = Layers[layer];
    for (const Transition& t : L.Transitions) {
        if (t.FromKind != Source::Entry) continue;
        const int to = L.FindState(t.To);
        if (to < 0 || !ConditionsHold(t.Conditions, params)) continue;
        ConsumeTriggers(t.Conditions, params);
        return to;
    }
    return L.DefaultStateIndex();
}

bool AnimatorController::FromJsonString(const std::string& text, AnimatorController& out, std::string* error) {
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    if (!j.is_object()) {
        if (error) *error = "not a JSON object";
        return false;
    }
    AnimatorController c;
    if (const auto ps = j.find("parameters"); ps != j.end() && ps->is_array())
        for (const auto& p : *ps) {
            if (!p.is_object() || Str(p, "name").empty()) continue;
            Parameter q;
            q.Name = Str(p, "name");
            q.Type = (ParamType)IndexOf(kTypeNames, Str(p, "type"), 0);
            q.Default = Num(p, "default", 0.0f);
            c.Parameters.push_back(std::move(q));
        }
    if (auto tracks = Strings(j, "tracks"); !tracks.empty()) c.Tracks = std::move(tracks);

    auto readState = [&](const json& s, State& st) {
        st.Name = Str(s, "name");
        st.Speed = Num(s, "speed", 1.0f);
        st.SpeedParam = Str(s, "speedParam");
        st.DistanceParam = Str(s, "distanceParam");
        {
            const std::string mode = Str(s, "distanceMode");
            st.Distance = mode == "remaining" ? State::DistanceMode::Remaining
                        : mode == "pivot"     ? State::DistanceMode::Pivot
                                              : State::DistanceMode::Traveled;
        }
        st.PhaseParam = Str(s, "phaseParam");
        st.PhaseOffset = Num(s, "phaseOffset", 0.0f);
        st.PhaseCycles = Num(s, "phaseCycles", 1.0f);
        st.Loop = Flag(s, "loop", true);
        st.RootMotion = Flag(s, "rootMotion", true);
        st.Priority = (int)Num(s, "priority", 0.0f);
        st.Tags = Strings(s, "tags");
        st.Position = Vec2(s, "position", glm::vec2(0.0f));
        st.Motions.assign(c.Tracks.size(), Motion{});
        if (const auto ms = s.find("motions"); ms != s.end() && ms->is_object()) {
            for (int t = 0; t < (int)c.Tracks.size(); ++t)
                if (const auto m = ms->find(c.Tracks[t]); m != ms->end()) st.Motions[t] = MotionFromJson(*m);
        } else {
            // v1, or the one-track shorthand: the state itself carries the first track's motion.
            st.Motions[0] = MotionFromJson(s);
        }
        if (const auto cs = s.find("curves"); cs != s.end() && cs->is_array())
            for (const auto& cj : *cs) {
                if (!cj.is_object() || Str(cj, "name").empty()) continue;
                Curve cv;
                cv.Name = Str(cj, "name");
                if (const auto ks = cj.find("keys"); ks != cj.end() && ks->is_array())
                    for (const auto& k : *ks)
                        if (k.is_array() && k.size() >= 2 && k[0].is_number() && k[1].is_number())
                        {
                            CurveKey key{std::clamp((float)k[0].get<double>(),0.0f,1.0f),(float)k[1].get<double>()};
                            if(k.size()>=4&&k[2].is_number()&&k[3].is_number()) {
                                key.InTangent=k[2].get<float>();key.OutTangent=k[3].get<float>();key.Interpolation=CurveInterpolation::Cubic;
                            }
                            if(k.size()>=5&&k[4].is_number_integer()&&k[4].get<int>()>=0&&k[4].get<int>()<=2)key.Interpolation=CurveInterpolation(k[4].get<int>());
                            cv.Keys.push_back(key);
                        }
                std::stable_sort(cv.Keys.begin(), cv.Keys.end(),
                                 [](const CurveKey& a, const CurveKey& b) { return a.Time < b.Time; });
                st.Curves.push_back(std::move(cv));
            }
        if (const auto es = s.find("events"); es != s.end() && es->is_array())
            for (const auto& e : *es) {
                if (!e.is_object() || Str(e, "name").empty()) continue;
                st.Events.push_back({Str(e, "name"), std::clamp(Num(e, "time", 1.0f), 0.0f, 1.0f)});
            }
    };
    auto readTransition = [&](const json& t, Transition& tr) {
        tr.From = Str(t, "from");
        if (Flag(t, "fromAny", false) || tr.From == kAnyState) tr.FromKind = Source::Any;
        else if (Flag(t, "fromEntry", false) || tr.From == kEntryState) tr.FromKind = Source::Entry;
        if (tr.FromKind != Source::State) tr.From.clear();
        tr.To = Str(t, "to");
        tr.HasExitTime = Flag(t, "hasExitTime", false);
        tr.ExitTime = std::max(0.0f, Num(t, "exitTime", 0.9f));
        tr.Duration = std::max(0.0f, Num(t, "duration", 0.25f));
        tr.Offset = std::clamp(Num(t, "offset", 0.0f), 0.0f, 1.0f);
        tr.Interruptible = Flag(t, "interruptible", true);
        tr.RespectPriority = Flag(t, "respectPriority", false);
        tr.CanTransitionToSelf = Flag(t, "canTransitionToSelf", false);
        tr.CutTracks = Strings(t, "cutTracks");
        tr.TrackDurations.clear();
        if (const auto it = t.find("trackDurations"); it != t.end() && it->is_object())
            for (const auto& [name, v] : it->items())
                if (v.is_number() && std::isfinite(v.get<float>())) tr.TrackDurations.emplace_back(name, std::clamp(v.get<float>(), 0.0f, 5.0f));
        tr.Conditions = ConditionsFromJson(t);
    };
    auto readLayerBody = [&](const json& lj, Layer& L) {
        if (const auto ss = lj.find("states"); ss != lj.end() && ss->is_array())
            for (const auto& s : *ss) {
                if (!s.is_object() || Str(s, "name").empty()) continue;
                State st;
                readState(s, st);
                L.States.push_back(std::move(st));
            }
        if (const auto ts = lj.find("transitions"); ts != lj.end() && ts->is_array())
            for (const auto& t : *ts) {
                if (!t.is_object()) continue;
                Transition tr;
                readTransition(t, tr);
                L.Transitions.push_back(std::move(tr));
            }
        L.DefaultState = Str(lj, "defaultState");
    };

    c.Layers.clear();
    if (const auto ls = j.find("layers"); ls != j.end() && ls->is_array()) {
        for (const auto& lj : *ls) {
            if (!lj.is_object()) continue;
            Layer L;
            if (const std::string n = Str(lj, "name"); !n.empty()) L.Name = n;
            L.Weight = std::clamp(Num(lj, "weight", 1.0f), 0.0f, 1.0f);
            L.Mode = (Blending)IndexOf(kBlendingNames, Str(lj, "blending"), 0);
            L.AdditiveReferenceState = Str(lj,"additiveReferenceState");
            L.WeightCurve = Str(lj,"weightCurve");
            L.WeightCurveLayer = Str(lj,"weightCurveLayer");
            L.MaskInclude = Strings(lj, "maskInclude");
            L.MaskExclude = Strings(lj, "maskExclude");
            L.EntryPosition = Vec2(lj, "entryPosition", L.EntryPosition);
            L.AnyPosition = Vec2(lj, "anyPosition", L.AnyPosition);
            L.ExitPosition = Vec2(lj, "exitPosition", L.ExitPosition);
            readLayerBody(lj, L);
            c.Layers.push_back(std::move(L));
        }
    } else {
        Layer L; // v1: the whole file is the base layer
        readLayerBody(j, L);
        // v1 files have no graph positions: lay the states out on a grid so the window opens tidy.
        for (int i = 0; i < (int)L.States.size(); ++i)
            L.States[i].Position = {(float)(i % 4) * 220.0f, (float)(i / 4) * 110.0f};
        c.Layers.push_back(std::move(L));
    }
    if (c.Layers.empty()) c.Layers.emplace_back();
    out = std::move(c);
    return true;
}

std::string AnimatorController::ToJsonString() const {
    json j;
    j["version"] = 2;
    j["parameters"] = json::array();
    for (const auto& p : Parameters)
        j["parameters"].push_back({{"name", p.Name}, {"type", kTypeNames[(int)p.Type]}, {"default", p.Default}});
    j["tracks"] = Tracks;
    j["layers"] = json::array();
    for (const Layer& L : Layers) {
        json lj = {{"name", L.Name}, {"weight", L.Weight}, {"blending", kBlendingNames[(int)L.Mode]},
                   {"defaultState", L.DefaultState},
                   {"entryPosition", {L.EntryPosition.x, L.EntryPosition.y}},
                   {"anyPosition", {L.AnyPosition.x, L.AnyPosition.y}},
                   {"exitPosition", {L.ExitPosition.x, L.ExitPosition.y}}};
        if (!L.MaskInclude.empty()) lj["maskInclude"] = L.MaskInclude;
        if (!L.AdditiveReferenceState.empty()) lj["additiveReferenceState"] = L.AdditiveReferenceState;
        if (!L.WeightCurve.empty()) lj["weightCurve"] = L.WeightCurve;
        if (!L.WeightCurveLayer.empty()) lj["weightCurveLayer"] = L.WeightCurveLayer;
        if (!L.MaskExclude.empty()) lj["maskExclude"] = L.MaskExclude;
        lj["states"] = json::array();
        for (const State& s : L.States) {
            json st = {{"name", s.Name}, {"speed", s.Speed}, {"loop", s.Loop},
                       {"position", {s.Position.x, s.Position.y}}};
            if (!s.SpeedParam.empty()) st["speedParam"] = s.SpeedParam;
            if (!s.DistanceParam.empty()) {
                static const char* kModes[] = {"traveled", "remaining", "pivot"};
                st["distanceParam"] = s.DistanceParam;
                st["distanceMode"] = kModes[(int)s.Distance];
            }
            if (!s.PhaseParam.empty()) {
                st["phaseParam"] = s.PhaseParam;
                st["phaseOffset"] = s.PhaseOffset;
                st["phaseCycles"] = s.PhaseCycles;
            }
            if (s.Priority != 0) st["priority"] = s.Priority;
            if (!s.RootMotion) st["rootMotion"] = false;
            if (!s.Tags.empty()) st["tags"] = s.Tags;
            json ms = json::object();
            for (int t = 0; t < (int)Tracks.size(); ++t)
                if (!s.MotionFor(t).Empty()) ms[Tracks[t]] = MotionToJson(s.MotionFor(t));
            st["motions"] = std::move(ms);
            if (!s.Curves.empty()) {
                json cs = json::array();
                for (const auto& c : s.Curves) {
                    json ks = json::array();
                    for (const auto& k : c.Keys) {
                        if(k.Interpolation==CurveInterpolation::Linear&&k.InTangent==0&&k.OutTangent==0)ks.push_back({k.Time,k.Value});
                        else ks.push_back({k.Time,k.Value,k.InTangent,k.OutTangent,int(k.Interpolation)});
                    }
                    cs.push_back({{"name", c.Name}, {"keys", std::move(ks)}});
                }
                st["curves"] = std::move(cs);
            }
            if (!s.Events.empty()) {
                json es = json::array();
                for (const auto& e : s.Events) es.push_back({{"name", e.Name}, {"time", e.Time}});
                st["events"] = std::move(es);
            }
            lj["states"].push_back(std::move(st));
        }
        lj["transitions"] = json::array();
        for (const Transition& t : L.Transitions) {
            json cs = json::array();
            for (const auto& c : t.Conditions)
                cs.push_back({{"param", c.Param}, {"mode", kOpNames[(int)c.Mode]}, {"threshold", c.Threshold}});
            json tj;
            if (t.FromKind == Source::Any) tj["fromAny"] = true;
            else if (t.FromKind == Source::Entry) tj["fromEntry"] = true;
            else tj["from"] = t.From;
            tj["to"] = t.To;
            tj["hasExitTime"] = t.HasExitTime;
            tj["exitTime"] = t.ExitTime;
            tj["duration"] = t.Duration;
            if (t.Offset != 0.0f) tj["offset"] = t.Offset;
            if (!t.Interruptible) tj["interruptible"] = false;
            if (t.RespectPriority) tj["respectPriority"] = true;
            if (t.CanTransitionToSelf) tj["canTransitionToSelf"] = true;
            if (!t.CutTracks.empty()) tj["cutTracks"] = t.CutTracks;
            if (!t.TrackDurations.empty()) {
                json td = json::object();
                for (const auto& [name, seconds] : t.TrackDurations) td[name] = seconds;
                tj["trackDurations"] = std::move(td);
            }
            tj["conditions"] = std::move(cs);
            lj["transitions"].push_back(std::move(tj));
        }
        j["layers"].push_back(std::move(lj));
    }
    RoundFloats(j);
    return j.dump(2);
}

bool AnimatorController::LoadFile(const std::string& path, AnimatorController& out, std::string* error) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in.is_open()) {
        if (error) *error = "can't open the file";
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return FromJsonString(ss.str(), out, error);
}

bool AnimatorController::SaveFile(const std::string& path) const {
    return AtomicFile::WriteJson(fs::u8path(path), json::parse(ToJsonString()));
}

void AnimatorBlendWeights(const std::vector<AnimatorController::BlendChild>& children, float value, std::vector<float>& w) {
    w.assign(children.size(), 0.0f);
    if (children.empty()) return;
    thread_local std::vector<int> order; // (scratch: this runs per blend tree per rig per frame)
    order.resize(children.size());
    for (int i = 0; i < (int)order.size(); ++i) order[i] = i;
    // By threshold, ties kept in order (an insertion sort: stable like std::stable_sort, without its buffer; a blend tree
    // has a handful of children).
    for (size_t i = 1; i < order.size(); ++i)
        for (size_t j = i; j > 0 && children[order[j]].Threshold < children[order[j - 1]].Threshold; --j) std::swap(order[j], order[j - 1]);
    if (value <= children[order.front()].Threshold) { w[order.front()] = 1.0f; return; }
    if (value >= children[order.back()].Threshold) { w[order.back()] = 1.0f; return; }
    for (size_t k = 0; k + 1 < order.size(); ++k) {
        const float a = children[order[k]].Threshold, b = children[order[k + 1]].Threshold;
        if (value >= a && value <= b) {
            const float t = b > a ? (value - a) / (b - a) : 0.0f;
            w[order[k]] = 1.0f - t;
            w[order[k + 1]] += t;
            break;
        }
    }
}

std::vector<float> AnimatorBlendWeights(const std::vector<AnimatorController::BlendChild>& children, float value) {
    std::vector<float> w;
    AnimatorBlendWeights(children, value, w);
    return w;
}

void AnimatorBlendWeights2D(const std::vector<AnimatorController::BlendChild>& children, float x, float y, std::vector<float>& w) {
    const size_t n = children.size();
    w.assign(n, 0.0f);
    if (n == 0) return;
    if (n == 1) { w[0] = 1.0f; return; }
    const glm::vec2 p(x, y);
    float sum = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const glm::vec2 pi(children[i].Threshold, children[i].ThresholdY);
        float wi = 1.0f;
        for (size_t j = 0; j < n && wi > 0.0f; ++j) {
            if (j == i) continue;
            const glm::vec2 pij = glm::vec2(children[j].Threshold, children[j].ThresholdY) - pi;
            const float len2 = glm::dot(pij, pij);
            if (len2 < 1e-10f) continue; // two children on one spot: neither shuts the other out
            wi = std::min(wi, 1.0f - glm::dot(p - pi, pij) / len2);
        }
        w[i] = std::max(wi, 0.0f);
        sum += w[i];
    }
    if (sum > 1e-6f) {
        for (float& v : w) v /= sum;
        return;
    }
    // Outside every band (can't happen with a finite set, but be safe): the nearest child.
    size_t best = 0;
    float bestD = 1e30f;
    for (size_t i = 0; i < n; ++i) {
        const float d = glm::distance(p, glm::vec2(children[i].Threshold, children[i].ThresholdY));
        if (d < bestD) { bestD = d; best = i; }
    }
    w[best] = 1.0f;
}

std::vector<float> AnimatorBlendWeights2D(const std::vector<AnimatorController::BlendChild>& children, float x, float y) {
    std::vector<float> w;
    AnimatorBlendWeights2D(children, x, y, w);
    return w;
}

void AnimatorMotionWeights(const AnimatorController::Motion& m, const std::vector<AnimatorParam>& params, std::vector<float>& w) {
    if (m.Is2D())
        AnimatorBlendWeights2D(m.Children, ParamValue(params, m.BlendParam, 0.0f), ParamValue(params, m.BlendParamY, 0.0f), w);
    else
        AnimatorBlendWeights(m.Children, ParamValue(params, m.BlendParam, 0.0f), w);
}

std::vector<float> AnimatorMotionWeights(const AnimatorController::Motion& m, const std::vector<AnimatorParam>& params) {
    std::vector<float> w;
    AnimatorMotionWeights(m, params, w);
    return w;
}

void AnimatorStackWeights(const std::vector<float>& fades, std::vector<float>& w) {
    w.assign(fades.size(), 0.0f);
    if (fades.empty()) return;
    w[0] = 1.0f;
    for (size_t k = 1; k < fades.size(); ++k) {
        const float a = AnimatorCrossfadeWeight(fades[k]);
        for (size_t j = 0; j < k; ++j) w[j] *= 1.0f - a;
        w[k] = a;
    }
}

std::vector<float> AnimatorStackWeights(const std::vector<float>& fades) {
    std::vector<float> w;
    AnimatorStackWeights(fades, w);
    return w;
}

std::vector<float> AnimatorMaskWeights(const AnimatorController::Layer& layer,
                                       const std::vector<std::string>& names, const std::vector<int>& parents) {
    const size_t n = names.size();
    std::vector<float> w(n, layer.MaskInclude.empty() ? 1.0f : 0.0f);
    auto listed = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    // Parents come first, so each node inherits its parent's answer unless it is listed itself.
    for (size_t i = 0; i < n; ++i) {
        const int p = i < parents.size() ? parents[i] : -1;
        float v = p >= 0 && p < (int)i ? w[p] : (layer.MaskInclude.empty() ? 1.0f : 0.0f);
        if (listed(layer.MaskInclude, names[i])) v = 1.0f;
        if (listed(layer.MaskExclude, names[i])) v = 0.0f;
        w[i] = v;
    }
    return w;
}

// --- cache / discovery -----------------------------------------------------------------------

std::shared_ptr<const AnimatorController> GetAnimatorController(const std::string& path) {
    if (path.empty()) return nullptr;
    struct Entry {
        std::shared_ptr<const AnimatorController> Ctrl;
        fs::file_time_type Stamp{};
        std::chrono::steady_clock::time_point Checked{};
        bool Failed = false;
    };
    static std::unordered_map<std::string, Entry> cache;
    const std::string abs = fs::u8path(path).is_absolute() ? path : ProjectPaths::Resolve(path);
    Entry& e = cache[abs];
    const auto now = std::chrono::steady_clock::now();
    // A stat per lookup is cheap, but lookups happen per entity per frame: check twice a second.
    if (e.Ctrl && (!LiveReload::Enabled() || now - e.Checked < std::chrono::milliseconds(500))) return e.Ctrl;
    if (e.Failed && now - e.Checked < std::chrono::seconds(2)) return nullptr;
    e.Checked = now;
    std::error_code ec;
    const auto stamp = fs::last_write_time(fs::u8path(abs), ec);
    if (ec) { e.Ctrl.reset(); e.Failed = true; return nullptr; }
    if (e.Ctrl && stamp == e.Stamp) return e.Ctrl;
    auto c = std::make_shared<AnimatorController>();
    std::string err;
    if (!AnimatorController::LoadFile(abs, *c, &err)) {
        if (!e.Failed) Log::Error("Animator Controller '" + ProjectPaths::Relativize(abs) + "' couldn't be read: " + err);
        e.Failed = true;
        return e.Ctrl; // keep the last good version running
    }
    e.Ctrl = std::move(c);
    e.Stamp = stamp;
    e.Failed = false;
    return e.Ctrl;
}

std::vector<std::string> FindAnimatorControllers() {
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path root(ProjectPaths::Root());
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() == 0 && it->is_directory() && it->path().filename() == "Library") {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file() && it->path().extension() == ".controller")
            out.push_back(fs::relative(it->path(), root, ec).generic_string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// --- state machine ---------------------------------------------------------------------------

namespace {

// Pushes the events of `state` whose time lies in (from, to] - per pass for a looping state, so
// an event fires once every loop - onto `out`.
void CrossEvents(const AnimatorController::State& s, float from, float to, std::vector<std::string>& out) {
    if (s.Events.empty() || to <= from) return;
    if (!s.Loop) {
        for (const auto& e : s.Events) if (e.Time > from && e.Time <= to) out.push_back(e.Name);
        return;
    }
    const int first = (int)std::floor(std::max(from, 0.0f));
    const int last = (int)std::floor(to);
    for (int k = first; k <= last; ++k)
        for (const auto& e : s.Events) {
            const float t = e.Time + (float)k;
            if (t > from && t <= to) out.push_back(e.Name);
        }
}

void EnterState(const AnimatorController::Layer& L, AnimatorLayerRuntime& rt, int state, float fade,
                float offset, int transition, bool interruptible, std::vector<std::string>& events) {
    if (state < 0 || state >= (int)L.States.size()) return;
    AnimatorLayerRuntime::Item item;
    item.State = state;
    item.Phase = offset;
    if (transition >= 0 && transition < (int)L.Transitions.size()) {
        const auto& tr = L.Transitions[transition];
        item.Via = transition;
        item.TrackScale = tr.Duration > 1e-6f ? fade / tr.Duration : 1.0f;
        for (const auto& td : tr.TrackDurations) item.Hold = std::max(item.Hold, td.second * item.TrackScale);
    }
    if ((fade > 0.0f || item.Hold > 0.0f) && !rt.Stack.empty()) {
        item.Fade = fade > 0.0f ? 0.0f : 1.0f;
        item.FadeDuration = fade;
    } else {
        rt.Stack.clear();
    }
    rt.Stack.push_back(item);
    if (rt.Stack.size() > kMaxStack) rt.Stack.erase(rt.Stack.begin(), rt.Stack.end() - kMaxStack);
    rt.Transition = rt.Stack.size() > 1 ? transition : -1;
    rt.Interruptible = rt.Stack.size() > 1 ? interruptible : true;
    CrossEvents(L.States[state], offset - 1e-6f, offset, events); // entry events (time 0)
}

void SyncBaseLayerFields(const AnimatorController& ctrl, AnimatorControllerComponent& ac) {
    if (ac.Layers.empty() || ac.Layers[0].Stack.empty() || ctrl.Layers.empty()) return;
    const auto& top = ac.Layers[0].Stack.back();
    const auto& L = ctrl.Layers[0];
    if (top.State < 0 || top.State >= (int)L.States.size()) return;
    ac.State = top.State;
    ac.StateName = L.States[top.State].Name;
    ac.StateTags = L.States[top.State].Tags;
    ac.StateTime = top.Phase;
    ac.InTransition = ac.Layers[0].Stack.size() > 1;
}

} // namespace

float AnimatorDistanceToPhase(const std::vector<float>& curve, float turnaround, AnimatorController::State::DistanceMode mode,
                              float metres) {
    using M = AnimatorController::State::DistanceMode;
    if (curve.size() < 2) return -1.0f;
    const float total = curve.back();
    const float d = mode == M::Remaining ? total - metres : mode == M::Pivot ? turnaround + metres : metres;
    if (d <= curve.front()) return 0.0f;
    const int n = (int)curve.size() - 1;
    if (d >= total - 1e-3f) { // the travel is over: where the clip stops moving (a stop's settle plays on the clock)
        for (int i = 0; i <= n; ++i)
            if (curve[i] >= total - 1e-3f) return (float)i / (float)n;
        return 1.0f;
    }
    for (int i = 1; i <= n; ++i)
        if (curve[i] >= d) {
            const float span = curve[i] - curve[i - 1];
            const float f = span > 1e-6f ? (d - curve[i - 1]) / span : 0.0f;
            return ((float)(i - 1) + f) / (float)n;
        }
    return 1.0f;
}

float AnimatorPhaseStep(float before, float want01, float natural, bool& matched) {
    want01 -= std::floor(want01);
    const float base = std::floor(before), frac = before - base;
    if (!matched && before < 0.02f) { matched = true; return base + want01; }
    float d = want01 - frac;
    if (d > 0.5f) d -= 1.0f;
    else if (d <= -0.5f) d += 1.0f;
    if (!matched) {
        if (std::abs(d - natural) <= 0.5f * natural + 1e-4f) matched = true; // within this frame's reach: on it
        else return before + natural + std::clamp(d - natural, -0.5f * natural, 0.5f * natural);
    }
    return before + std::max(d, -0.05f);
}

float AnimatorDistanceStep(float before, float want, float natural, bool first) {
    if (first) return std::max(before, want);
    if (want <= before) return before + natural; // the travel says nothing new (stopped, or done): the clock plays on
    return std::clamp(want, before + natural * 0.35f, before + natural * 3.0f);
}

void AdvanceAnimator(const AnimatorController& ctrl, AnimatorControllerComponent& ac, float dt,
                     const std::function<float(int, int)>& stateLength, const AnimatorDistancePhase& distancePhase) {
    ac.FiredEvents.clear();
    ac.Clock += dt;
    if (!ac.Started) {
        ac.Started = true;
        // Declared parameters get their defaults unless game code already set them.
        for (const auto& p : ctrl.Parameters) {
            bool found = false;
            for (auto& q : ac.Params)
                if (q.Name == p.Name) { q.Type = (int)p.Type; found = true; }
            if (!found) ac.Params.push_back({p.Name, (int)p.Type, p.Default});
        }
        ac.Layers.clear();
    }
    if (ac.Layers.size() != ctrl.Layers.size()) ac.Layers.resize(ctrl.Layers.size());

    for (int li = 0; li < (int)ctrl.Layers.size(); ++li) {
        const auto& L = ctrl.Layers[li];
        auto& rt = ac.Layers[li];
        if (L.States.empty()) { rt = {}; continue; }
        // The controller was edited while playing: drop anything pointing past the state list,
        // and re-find the base layer's state by name when it moved.
        if (li == 0 && !rt.Stack.empty() && !ac.StateName.empty()) {
            auto& top = rt.Stack.back();
            if (top.State >= (int)L.States.size() || L.States[top.State].Name != ac.StateName) {
                const int same = L.FindState(ac.StateName);
                if (same >= 0) {
                    const float phase = top.Phase; // `top` dies with the clear
                    rt.Stack.clear();
                    rt.Stack.push_back({same, phase, 1.0f, 0.0f});
                }
            }
        }
        rt.Stack.erase(std::remove_if(rt.Stack.begin(), rt.Stack.end(),
                                      [&](const AnimatorLayerRuntime::Item& it) {
                                          return it.State < 0 || it.State >= (int)L.States.size();
                                      }),
                       rt.Stack.end());
        if (rt.Transition >= (int)L.Transitions.size()) rt.Transition = -1;
        if (rt.Stack.empty()) {
            EnterState(L, rt, ctrl.PickEntry(li, ac.Params), 0.0f, 0.0f, -1, true, ac.FiredEvents);
            if (rt.Stack.empty()) continue;
        }

        // Advance every entry's clock and fade; only the current state fires events.
        for (size_t k = 0; k < rt.Stack.size(); ++k) {
            auto& it = rt.Stack[k];
            const auto& s = L.States[it.State];
            float speed = s.Speed * ac.Speed;
            if (!s.SpeedParam.empty()) speed *= ParamValue(ac.Params, s.SpeedParam, 1.0f);
            float len = stateLength ? stateLength(li, it.State) : 1.0f;
            if (!(len > 1e-4f)) len = 1.0f;
            const float before = it.Phase;
            it.PrevPhase = before;
            const float natural = dt * std::abs(speed) / len;
            it.Phase += natural;
            if (!s.DistanceParam.empty() && distancePhase && !s.Loop) {
                const float want = distancePhase(li, it.State, s.Distance, ParamValue(ac.Params, s.DistanceParam, 0.0f));
                if (want >= 0.0f) {
                    it.Phase = AnimatorDistanceStep(before, want, natural, !it.Matched);
                    it.Matched = true;
                }
            }
            if (!s.PhaseParam.empty() && s.Loop) {
                const float raw = ParamValue(ac.Params, s.PhaseParam, -1.0f); // negative: no phase to follow, the clock runs it
                if (raw >= 0.0f) it.Phase = AnimatorPhaseStep(before, raw * s.PhaseCycles + s.PhaseOffset, natural, it.Matched);
                else it.Matched = false; // the phase gone: back on the clock, and caught up again when it returns
            }
            if (k + 1 == rt.Stack.size()) CrossEvents(s, before, it.Phase, ac.FiredEvents);
            if (it.Fade < 1.0f)
                it.Fade = it.FadeDuration > 0.0f ? std::min(1.0f, it.Fade + dt / it.FadeDuration) : 1.0f;
            if (it.Age < it.Hold) it.Age += dt;
        }
        // An entry at full weight (on every track) hides everything beneath it.
        for (int k = (int)rt.Stack.size() - 1; k > 0; --k)
            if (rt.Stack[k].Fade >= 1.0f && rt.Stack[k].Age >= rt.Stack[k].Hold) { rt.Stack.erase(rt.Stack.begin(), rt.Stack.begin() + k); break; }
        if (rt.Stack.size() == 1) { rt.Transition = -1; rt.Interruptible = true; }

        if (!rt.Interruptible) continue;
        const auto& top = rt.Stack.back();
        const int t = ctrl.PickTransition(li, top.State, top.Phase, ac.Params);
        if (t < 0) continue;
        const auto& tr = L.Transitions[t];
        const int to = tr.To == AnimatorController::kExitState ? ctrl.PickEntry(li, ac.Params) : L.FindState(tr.To);
        {
            AnimatorTransitionLog log;
            log.Time = ac.Clock;
            log.Layer = li;
            log.Transition = t;
            log.From = L.States[top.State].Name;
            log.To = to >= 0 ? L.States[to].Name : std::string("?");
            static const char* kOps[] = {">", "<", "==", "!=", "", "not "};
            for (const auto& c : tr.Conditions) {
                char b[96];
                const float v = ParamValue(ac.Params, c.Param, 0.0f);
                if (c.Mode == AnimatorController::Op::If || c.Mode == AnimatorController::Op::IfNot)
                    std::snprintf(b, sizeof b, "%s%s", kOps[(int)c.Mode], c.Param.c_str());
                else
                    std::snprintf(b, sizeof b, "%s %s %.2f (is %.2f)", c.Param.c_str(), kOps[(int)c.Mode], c.Threshold, v);
                log.Why += (log.Why.empty() ? "" : ", ") + std::string(b);
            }
            if (tr.HasExitTime) log.Why += (log.Why.empty() ? "" : ", ") + std::string("exit time");
            if (log.Why.empty()) log.Why = "no conditions";
            ac.History.push_back(std::move(log));
            if (ac.History.size() > 24) ac.History.erase(ac.History.begin());
        }
        float duration=ParamValue(ac.Params,"TransitionDuration:"+tr.From,tr.Duration);
        if(to>=0) duration=ParamValue(ac.Params,"TransitionDuration:"+L.States[to].Name,duration);
        if(!std::isfinite(duration)) duration=tr.Duration;
        EnterState(L, rt, to, std::clamp(duration,0.0f,5.0f), tr.Offset, t, tr.Interruptible, ac.FiredEvents);
    }
    SyncBaseLayerFields(ctrl, ac);
}

bool AnimatorStartInState(const AnimatorController& ctrl, AnimatorControllerComponent& ac, const std::string& state, float phase) {
    if (ctrl.Layers.empty()) return false;
    const int s = ctrl.Layers[0].FindState(state);
    if (s < 0) return false;
    // What the first AdvanceAnimator would do, minus picking the entry state.
    for (const auto& p : ctrl.Parameters) {
        bool found = false;
        for (auto& q : ac.Params)
            if (q.Name == p.Name) { q.Type = (int)p.Type; found = true; }
        if (!found) ac.Params.push_back({p.Name, (int)p.Type, p.Default});
    }
    ac.Started = true;
    ac.Layers.assign(ctrl.Layers.size(), AnimatorLayerRuntime{});
    AnimatorLayerRuntime::Item item;
    item.State = s;
    item.Phase = phase; // by default its end: a holstered state holds the holster's last frame
    ac.Layers[0].Stack.push_back(item);
    SyncBaseLayerFields(ctrl, ac);
    return true;
}

// --- weight curves ---------------------------------------------------------------------------

float AnimatorController::EvaluateCurve(const std::vector<CurveKey>& keys, float t, float fallback) {
    if (keys.empty()) return fallback;
    if (t <= keys.front().Time) return keys.front().Value;
    for (size_t i = 1; i < keys.size(); ++i) {
        if (t > keys[i].Time) continue;
        const float span = keys[i].Time - keys[i - 1].Time;
        const float u = span > 1e-6f ? (t - keys[i - 1].Time) / span : 1.0f;
        const auto& a=keys[i-1];const auto& b=keys[i];
        if(t==b.Time||span<=1e-6f)return b.Value;
        if(a.Interpolation==CurveInterpolation::Constant)return a.Value;
        if(a.Interpolation==CurveInterpolation::Linear)return a.Value+(b.Value-a.Value)*u;
        const float u2=u*u,u3=u2*u;
        return (2*u3-3*u2+1)*a.Value+(u3-2*u2+u)*span*a.OutTangent+(-2*u3+3*u2)*b.Value+(u3-u2)*span*b.InTangent;
    }
    return keys.back().Value;
}

const AnimatorController::Curve* AnimatorController::State::FindCurve(const std::string& name) const {
    for (const Curve& c : Curves)
        if (c.Name == name) return &c;
    return nullptr;
}

float AnimatorSampleCurve(const AnimatorController& ctrl, const AnimatorControllerComponent& ac, int layer,
                          const std::string& name, float fallback) {
    if (name.empty() || layer < 0 || layer >= (int)ctrl.Layers.size() || layer >= (int)ac.Layers.size()) return fallback;
    const AnimatorController::Layer& L = ctrl.Layers[layer];
    float out = fallback;
    bool first = true;
    for (const auto& it : ac.Layers[layer].Stack) {
        if (it.State < 0 || it.State >= (int)L.States.size()) continue;
        const AnimatorController::State& s = L.States[it.State];
        float phase = it.Phase;
        if (s.Loop) phase -= std::floor(phase);                // loops count past 1
        else phase = std::clamp(phase, 0.0f, 1.0f);
        const AnimatorController::Curve* c = s.FindCurve(name);
        const float v = c ? AnimatorController::EvaluateCurve(c->Keys, phase, fallback) : fallback;
        if (first) { out = v; first = false; }
        else out += (v - out) * AnimatorCrossfadeWeight(it.Fade);
    }
    return out;
}

// --- sampling --------------------------------------------------------------------------------

namespace {
float TrackFadeWeight(const AnimatorController::Layer& L, const AnimatorLayerRuntime::Item& it, const std::string* track) {
    if (track && it.Via >= 0 && it.Via < (int)L.Transitions.size()) {
        const float own = L.Transitions[it.Via].TrackDuration(*track);
        if (own >= 0.0f) {
            const float seconds = own * it.TrackScale;
            return AnimatorCrossfadeWeight(seconds > 1e-6f ? std::min(1.0f, it.Age / seconds) : 1.0f);
        }
    }
    return AnimatorCrossfadeWeight(it.Fade);
}
}

float AnimatorTrackFadeWeight(const AnimatorController& ctrl, const AnimatorControllerComponent& ac, int layer, int entry, int track) {
    if (layer < 0 || layer >= (int)ctrl.Layers.size() || layer >= (int)ac.Layers.size()) return 1.0f;
    const auto& rt = ac.Layers[layer];
    if (entry < 0 || entry >= (int)rt.Stack.size()) return 1.0f;
    const std::string* name = track >= 0 && track < (int)ctrl.Tracks.size() ? &ctrl.Tracks[track] : nullptr;
    return TrackFadeWeight(ctrl.Layers[layer], rt.Stack[entry], name);
}

bool AnimatorTrackCuts(const AnimatorController& ctrl, const AnimatorControllerComponent& ac, int layer, int track) {
    if (layer < 0 || layer >= (int)ctrl.Layers.size() || layer >= (int)ac.Layers.size()) return false;
    if (track < 0 || track >= (int)ctrl.Tracks.size()) return false;
    const auto& L = ctrl.Layers[layer];
    const auto& rt = ac.Layers[layer];
    return rt.Stack.size() > 1 && rt.Transition >= 0 && rt.Transition < (int)L.Transitions.size() &&
           L.Transitions[rt.Transition].Cuts(ctrl.Tracks[track]);
}

float AnimatorLayerWeight(const AnimatorController& ctrl, const AnimatorControllerComponent& ac, int layer) {
    if (layer < 0 || layer >= (int)ctrl.Layers.size()) return 0.0f;
    if (layer == 0) return 1.0f;
    const auto& l = ctrl.Layers[layer];
    float weight = l.Weight * std::clamp(ParamValue(ac.Params, "LayerWeight:", l.Name, 1.0f), 0.0f, 1.0f);
    if (!l.WeightCurve.empty()) {
        int source = layer;
        if (!l.WeightCurveLayer.empty()) {
            source = -1;
            for (int i = 0; i < (int)ctrl.Layers.size(); ++i)
                if (ctrl.Layers[i].Name == l.WeightCurveLayer) { source = i; break; }
        }
        weight *= std::clamp(AnimatorSampleCurve(ctrl, ac, source, l.WeightCurve, 0.0f), 0.0f, 1.0f);
    }
    return weight;
}

bool AnimatorSampleMotion(Model& M, AssetLibrary& assets, const AnimatorController::Motion& m,
                          const std::vector<float>& weights, bool loop, bool stripRoot, int rootNode,
                          const RootMotionSettings& rm, float phase, float stateLen, std::vector<LocalTRS>& out,
                          std::vector<LocalTRS>& scratch, float* longestClip) {
    if (longestClip) *longestClip = 0.0f;
    if (m.Empty()) return false;
    const AnimationWrapMode wrap = loop ? AnimationWrapMode::Loop : AnimationWrapMode::ClampForever;
    const bool strip = rootNode >= 0 && stripRoot;
    auto clip = [&](const std::string& ref) { return ref.empty() ? -1 : ResolveAnimationClip(M, ref, assets); };
    if (!m.IsBlendTree()) {
        const int c = clip(m.Clip);
        if (c < 0) return false;
        // Real time, not stretched: tracks of different lengths each play at their own rate
        // and a shorter one holds (or loops) - how the paired arms/weapon clips were authored.
        M.SampleLocalPose(c, phase * stateLen, wrap, out);
        if (strip) M.StripRootMotion(out, c, rootNode, rm, loop ? phase * stateLen : -1.0f);
        if (longestClip) *longestClip = M.AnimationLength(c);
        return true;
    }
    // Blend tree: children are phase-synced, so a walk and a run keep their feet in step.
    bool any = false;
    float acc = 0.0f;
    for (size_t i = 0; i < m.Children.size() && i < weights.size(); ++i) {
        if (weights[i] <= 0.0f) continue;
        const int c = clip(m.Children[i].Clip);
        if (c < 0) continue;
        const float len = M.AnimationLength(c);
        std::vector<LocalTRS>& dst = any ? scratch : out;
        M.SampleLocalPose(c, phase * len, wrap, dst);
        if (strip) M.StripRootMotion(dst, c, rootNode, rm, loop ? phase * len : -1.0f);
        if (any) {
            const float w = weights[i] / (acc + weights[i]);
            for (size_t b = 0; b < out.size() && b < scratch.size(); ++b) out[b] = LocalTRS::Blend(out[b], scratch[b], w);
        }
        acc += weights[i];
        any = true;
        if (longestClip) *longestClip = std::max(*longestClip, len);
    }
    return any;
}

bool AnimatorSampleState(Model& M, AssetLibrary& assets, const AnimatorController& D, const AnimatorController::State& st,
                         int track, float phase, const std::map<std::string, float>& params, int rootNode,
                         const RootMotionSettings& rm, std::vector<LocalTRS>& pose, float* longestClip) {
    const AnimatorController::Motion& m = st.MotionFor(track);
    if (longestClip) *longestClip = 0.0f;
    if (m.Empty()) return false;
    auto valueOf = [&](const std::string& name) {
        auto it = params.find(name);
        if (it != params.end()) return it->second;
        const auto* prm = D.FindParameter(name);
        return prm ? prm->Default : 0.0f;
    };
    std::vector<float> weights;
    float stateLen = 0.0f;
    if (m.IsBlendTree())
        weights = m.Is2D() ? AnimatorBlendWeights2D(m.Children, valueOf(m.BlendParam), valueOf(m.BlendParamY))
                           : AnimatorBlendWeights(m.Children, valueOf(m.BlendParam));
    else if (const int c = m.Clip.empty() ? -1 : ResolveAnimationClip(M, m.Clip, assets); c >= 0)
        stateLen = M.AnimationLength(c);
    // A looping state wraps at 1: keep the end of the slider on the last pose rather than the first.
    phase = std::clamp(phase, 0.0f, st.Loop ? 0.9999f : 1.0f);
    std::vector<LocalTRS> scratch;
    M.BindLocalPose(pose);
    return AnimatorSampleMotion(M, assets, m, weights, st.Loop, st.RootMotion, rootNode, rm, phase, stateLen, pose, scratch, longestClip);
}

namespace {

using Pose = std::vector<LocalTRS>;

void BlendInto(Pose& a, const Pose& b, float w) {
    if (w <= 0.0f) return;
    if (w >= 1.0f) { a = b; return; }
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) a[i] = LocalTRS::Blend(a[i], b[i], w);
}

struct Sampler {
    Model& M;
    AssetLibrary& Assets;
    int Track;
    // Root motion: when RootNode >= 0, states that use it are sampled in place.
    int RootNode = -1;
    RootMotionSettings RM;

    int Clip(const std::string& ref) { return ref.empty() ? -1 : ResolveAnimationClip(M, ref, Assets); }

    float MotionLength(const AnimatorController::Motion& m, const std::vector<AnimatorParam>& params) {
        if (m.Empty()) return 0.0f;
        if (!m.IsBlendTree()) {
            const int c = Clip(m.Clip);
            return c >= 0 ? M.AnimationLength(c) : 0.0f;
        }
        thread_local std::vector<float> w; // (scratch: per state per rig per frame)
        AnimatorMotionWeights(m, params, w);
        float len = 0.0f;
        for (size_t i = 0; i < m.Children.size(); ++i) {
            if (w[i] <= 0.0f) continue;
            const int c = Clip(m.Children[i].Clip);
            const float sp = std::max(std::abs(m.Children[i].Speed), 1e-3f);
            if (c >= 0) len += w[i] * M.AnimationLength(c) / sp;
        }
        return len;
    }

    // Returns false when the motion is empty or nothing resolves.
    bool Sample(const AnimatorController::State& s, float phase, float stateLen,
                const std::vector<AnimatorParam>& params, Pose& out) {
        const auto& m = s.MotionFor(Track);
        if (m.Empty()) return false;
        thread_local std::vector<float> w; // (scratch: per state per rig per frame)
        if (m.IsBlendTree()) AnimatorMotionWeights(m, params, w);
        else w.clear();
        thread_local Pose scratch; // a blend tree's second child (kept between calls: this runs per state per rig per frame)
        return AnimatorSampleMotion(M, Assets, m, w, s.Loop, s.RootMotion, RootNode, RM, phase, stateLen, out, scratch);
    }

    // The root's travel in state `s` between two phases, timed exactly as Sample plays it.
    RootMotionDelta Motion(const AnimatorController::State& s, float phase0, float phase1, float stateLen,
                           const std::vector<AnimatorParam>& params) {
        const auto& m = s.MotionFor(Track);
        if (RootNode < 0 || !s.RootMotion || m.Empty() || phase0 < 0.0f) return {};
        const AnimationWrapMode wrap = s.Loop ? AnimationWrapMode::Loop : AnimationWrapMode::ClampForever;
        if (!m.IsBlendTree()) {
            const int c = Clip(m.Clip);
            return c < 0 ? RootMotionDelta{} : M.ClipRootMotion(c, phase0 * stateLen, phase1 * stateLen, wrap, RootNode, RM);
        }
        thread_local std::vector<float> w; // (scratch: per state per rig per frame)
        AnimatorMotionWeights(m, params, w);
        RootMotionMix mix;
        for (size_t i = 0; i < m.Children.size(); ++i) {
            if (w[i] <= 0.0f) continue;
            const int c = Clip(m.Children[i].Clip);
            if (c < 0) continue;
            const float len = M.AnimationLength(c);
            mix.Add(M.ClipRootMotion(c, phase0 * len, phase1 * len, wrap, RootNode, RM), w[i]);
        }
        return mix.Result();
    }
};

// Resolves every clip `smp`'s track can reach (attaching the ones in other files), once per
// model + controller + track. A pointer reused by a later model only skips the warm-up; clips
// still resolve lazily.
void WarmControllerClips(const AnimatorController& ctrl, Sampler& smp) {
    static std::unordered_set<std::uint64_t> s_Warmed;
    const std::uint64_t key = (std::uint64_t)(std::uintptr_t)&smp.M * 1099511628211ull ^
                              (std::uint64_t)(std::uintptr_t)&ctrl * 31ull ^ (std::uint64_t)smp.Track;
    if (!s_Warmed.insert(key).second) return;
    PROFILE_SCOPE("Animator Clip Warm-up");
    for (const auto& L : ctrl.Layers)
        for (const auto& s : L.States) {
            const auto& m = s.MotionFor(smp.Track);
            if (!m.IsBlendTree()) smp.Clip(m.Clip);
            for (const auto& child : m.Children) smp.Clip(child.Clip);
        }
}

// The pose one layer's crossfade stack produces. `base` fills in for empty motions.
// `top`, when given, also receives the current (topmost) state's own unblended pose; `under`, the blend of the states
// below it (what's being faded from; left empty when nothing is), and `topWeight` the top's weight in `out`.
void SampleLayer(const AnimatorController::Layer& L, const AnimatorLayerRuntime& rt, Sampler& smp,
                 const std::vector<AnimatorParam>& params, const std::function<float(int, int)>& stateLength,
                 int layerIndex, const Pose& base, bool atPhaseZero, Pose& out, Pose* top = nullptr, bool cut = false,
                 const std::string* track = nullptr, Pose* under = nullptr, float* topWeight = nullptr) {
    out = base;
    if (top) *top = base;
    if (under) under->clear();
    if (topWeight) *topWeight = 1.0f;
    thread_local Pose item;
    bool first = true;
    // A cut track (the running transition's CutTracks) shows only the state being faded into.
    for (size_t k = cut && !rt.Stack.empty() ? rt.Stack.size() - 1 : 0; k < rt.Stack.size(); ++k) {
        const auto& it = rt.Stack[k];
        if (it.State < 0 || it.State >= (int)L.States.size()) continue;
        const auto& s = L.States[it.State];
        float len = stateLength(layerIndex, it.State);
        if (!(len > 1e-4f)) len = 1.0f;
        if (!smp.Sample(s, atPhaseZero ? 0.0f : it.Phase, len, params, item)) item = base;
        if (top) *top = item;
        if (first) { out = item; first = false; continue; }
        const float w = TrackFadeWeight(L, it, track);
        if (k + 1 == rt.Stack.size()) {
            if (under) *under = out;
            if (topWeight) *topWeight = w;
        }
        BlendInto(out, item, w);
    }
}

// Whether every state a layer is in has no motion for `track`: sampled, it gives back the pose it was handed.
bool LayerIsIdle(const AnimatorController::Layer& L, const AnimatorLayerRuntime& rt, int track) {
    for (const auto& it : rt.Stack) {
        if (it.State < 0 || it.State >= (int)L.States.size()) continue;
        if (!L.States[it.State].MotionFor(track).Empty()) return false;
    }
    return true;
}

// A layer's per-node mask weights for a model, worked out once (names and parents walked, the mask lists searched)
// and kept: an additive layer asked for it every frame, for every rig.
const std::vector<float>& CachedLayerMask(const AnimatorController::Layer& L, const Model& model) {
    struct Key {
        const AnimatorController::Layer* Layer; const Model* M; int Nodes; std::size_t Lists;
        bool operator==(const Key& o) const { return Layer == o.Layer && M == o.M && Nodes == o.Nodes && Lists == o.Lists; }
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const {
            return std::hash<const void*>()(k.Layer) * 31u ^ std::hash<const void*>()(k.M) * 131u ^ (std::size_t)k.Nodes ^ k.Lists;
        }
    };
    static std::unordered_map<Key, std::vector<float>, KeyHash> s_Masks;
    // The key carries a hash of the mask lists, so an edited (reloaded) layer at a reused address still misses.
    std::size_t lists = L.MaskInclude.size() * 7919u + L.MaskExclude.size();
    for (const auto& s : L.MaskInclude) lists = lists * 1099511628211ull ^ std::hash<std::string>()(s);
    for (const auto& s : L.MaskExclude) lists = lists * 1099511628211ull ^ (std::hash<std::string>()(s) + 1u);
    const Key key{&L, &model, model.NodeCount(), lists};
    auto it = s_Masks.find(key);
    if (it == s_Masks.end()) {
        if (s_Masks.size() > 512) s_Masks.clear();
        std::vector<std::string> names((size_t)model.NodeCount());
        std::vector<int> parents((size_t)model.NodeCount());
        for (int i = 0; i < model.NodeCount(); ++i) { names[(size_t)i] = model.NodeName(i); parents[(size_t)i] = model.NodeParent(i); }
        it = s_Masks.emplace(key, AnimatorMaskWeights(L, names, parents)).first;
    }
    return it->second;
}

// Poses `model` from the component's layers. With `rootNode` >= 0 the base layer's states are
// sampled in place, and `motion` receives their mixed travel since the last update.
void PoseModel(const AnimatorController& ctrl, const AnimatorControllerComponent& ac, Model& model,
               AssetLibrary& assets, int track, const std::function<float(int, int)>& stateLength,
               const IKRigComponent* ikRig, int rootNode, const RootMotionSettings& rm, RootMotionDelta* motion) {
    if (motion) *motion = {};
    if (model.NodeCount() == 0) return;
    Sampler smp{model, assets, track};
    smp.RootNode = rootNode;
    smp.RM = rm;
    // Scratch kept between calls (every rig, every frame): sized once per rig size, not allocated per pose.
    thread_local Pose bind, pose, layerPose, refPose, gripPose, gripFromPose;
    gripPose.clear(); // empty = no grip pose this frame (read below)
    gripFromPose.clear(); // ... and the one being faded from (empty = none)
    float gripWeight = 1.0f;
    model.BindLocalPose(bind);
    pose = bind;
    const bool heldBeforeLayers=ikRig && ikRig->Enabled && ikRig->Weight>0 &&
        ikRig->HoldPose.size()==bind.size() && ikRig->HoldWeights.size()==bind.size();
    const bool preserveBaseGrip=ikRig && ikRig->PreserveBaseGrip;
    for (int li = 0; li < (int)ctrl.Layers.size() && li < (int)ac.Layers.size(); ++li) {
        const auto& L = ctrl.Layers[li];
        const auto& rt = ac.Layers[li];
        if (rt.Stack.empty()) continue;
        const bool cut = AnimatorTrackCuts(ctrl, ac, li, track);
        const std::string* trackName = track >= 0 && track < (int)ctrl.Tracks.size() ? &ctrl.Tracks[track] : nullptr;
        if (li == 0) {
            // The grip the IK keeps comes from the state being faded into (see IK::ApplyRig), eased in from the grip of the
            // states it fades from by the fade's own weight: read whole from the first frame, the kept hand jumped to the new
            // state's grip in one frame however long the fade (a melee's free hand leaving the gun: 9-13 cm).
            const bool wantGrip = ikRig && (rt.Stack.size() > 1 || preserveBaseGrip);
            SampleLayer(L, rt, smp, ac.Params, stateLength, li, bind, false, pose, wantGrip ? &gripPose : nullptr, cut,
                        trackName, wantGrip ? &gripFromPose : nullptr, wantGrip ? &gripWeight : nullptr);
            if (motion && rootNode >= 0) {
                // Each entry's travel, weighted by how much of it shows in the blended pose.
                thread_local std::vector<float> fades;
                fades.clear();
                for (const auto& it : rt.Stack) fades.push_back(it.Fade);
                thread_local std::vector<float> w;
                AnimatorStackWeights(fades, w);
                RootMotionMix mix;
                for (size_t k = 0; k < rt.Stack.size(); ++k) {
                    const auto& it = rt.Stack[k];
                    if (it.State < 0 || it.State >= (int)L.States.size()) continue;
                    float len = stateLength(li, it.State);
                    if (!(len > 1e-4f)) len = 1.0f;
                    mix.Add(smp.Motion(L.States[it.State], it.PrevPhase, it.Phase, len, ac.Params), w[k]);
                }
                *motion = mix.Result();
            }
            if(heldBeforeLayers) {
                // Preserve the reload hand's free grip, while holding the ADS gun BEFORE locomotion.
                if(gripPose.empty()) gripPose=pose;
                IK::ApplyHeldPose(pose,ikRig->HoldPose,ikRig->HoldWeights);
            }
            // Later layers sample their own states whole: the base layer already owns the root.
            smp.RootNode = -1;
            continue;
        }
        const float layerWeight=AnimatorLayerWeight(ctrl,ac,li);
        if (layerWeight <= 0.0f) continue;
        // A layer resting in an empty state (an overlay between its moves) has nothing to add: no sampling at all.
        if (LayerIsIdle(L, rt, track)) continue;
        const std::vector<float>& mask = CachedLayerMask(L, model);
        if (L.Mode == AnimatorController::Blending::Override) {
            SampleLayer(L, rt, smp, ac.Params, stateLength, li, pose, false, layerPose, nullptr, cut, trackName);
            for (size_t i = 0; i < pose.size(); ++i) {
                const float w = layerWeight * mask[i];
                if (w > 0.0f) pose[i] = LocalTRS::Blend(pose[i], layerPose[i], std::min(w, 1.0f));
                if(heldBeforeLayers && !preserveBaseGrip && w>0) {
                    gripPose[i]=LocalTRS::Blend(gripPose[i],layerPose[i],std::min(w,1.0f));
                    if(i<gripFromPose.size()) gripFromPose[i]=LocalTRS::Blend(gripFromPose[i],layerPose[i],std::min(w,1.0f));
                }
            }
        } else {
            const int reference=L.FindState(L.AdditiveReferenceState);
            if(reference>=0) {
                // A common resting pose preserves held sprint poses and coherent entry/exit offsets.
                if(!smp.Sample(L.States[reference],0.0f,stateLength(li,reference),ac.Params,refPose)) refPose=bind;
                SampleLayer(L,rt,smp,ac.Params,stateLength,li,refPose,false,layerPose,nullptr,cut,trackName);
            } else {
                SampleLayer(L, rt, smp, ac.Params, stateLength, li, bind, false, layerPose, nullptr, cut, trackName);
                SampleLayer(L, rt, smp, ac.Params, stateLength, li, bind, true, refPose, nullptr, cut, trackName);
            }
            IK::ApplyAdditivePose(pose, layerPose, refPose, mask, layerWeight);
            if(heldBeforeLayers && !preserveBaseGrip) {
                IK::ApplyAdditivePose(gripPose,layerPose,refPose,mask,layerWeight);
                if(!gripFromPose.empty()) IK::ApplyAdditivePose(gripFromPose,layerPose,refPose,mask,layerWeight);
            }
        }
    }
    // Procedural offsets and IK run on the finished blend, so they see what the clips did.
    if (ikRig)
        IK::ApplyRig(*ikRig, model, pose, gripPose.empty() ? nullptr : &gripPose, heldBeforeLayers,
                     gripFromPose.empty() || gripWeight >= 1.0f ? nullptr : &gripFromPose, gripWeight);
    model.ApplyLocalPose(pose);
}

} // namespace

CameraEffectPose AnimatorActionCamera(Model& arms,Model* weapon,AssetLibrary& assets,
    const AnimatorController& ctrl,const AnimatorControllerComponent& ac,
    const ActionCameraSettings& settings,const std::string& fallbackNode,
    const glm::quat& modelToView,float modelScale,float adsWeight) {
    CameraEffectPose result;
    if(!settings.Enabled || ctrl.Layers.empty() || ac.Layers.empty()) return result;
    const int node=arms.NodeIndex(settings.Node.empty()?fallbackNode:settings.Node);
    const int track=ctrl.TrackIndex("arms");
    if(node<0 || track<0) return result;
    const auto& layer=ctrl.Layers[0];
    const int reference=layer.FindState(settings.ReferenceState);
    if(reference<0) return result;
    Sampler sample{arms,assets,track}, paired{weapon?*weapon:arms,assets,ctrl.TrackIndex("weapon")};
    auto length=[&](int state) {
        float len=sample.MotionLength(layer.States[state].MotionFor(track),ac.Params);
        if(weapon) len=std::max(len,paired.MotionLength(layer.States[state].MotionFor(paired.Track),ac.Params));
        return len>1e-4f?len:1.0f;
    };
    Pose neutral,animated;
    if(!sample.Sample(layer.States[reference],0,length(reference),ac.Params,neutral)) return result;
    std::vector<int> parents(arms.NodeCount());
    for(int i=0;i<arms.NodeCount();++i) parents[i]=arms.NodeParent(i);
    std::vector<glm::mat4> neutralGlobals,globals;
    IK::ComputeGlobals(neutral,parents,neutralGlobals);
    bool first=true;
    for(const auto& item:ac.Layers[0].Stack) {
        if(item.State<0 || item.State>=(int)layer.States.size()) continue;
        const auto& state=layer.States[item.State];
        bool eligible=std::find(settings.States.begin(),settings.States.end(),state.Name)!=settings.States.end();
        for(const auto& tag:settings.Tags)
            eligible=eligible || std::find(state.Tags.begin(),state.Tags.end(),tag)!=state.Tags.end();
        CameraEffectPose delta;
        if(eligible && sample.Sample(state,item.Phase,length(item.State),ac.Params,animated)) {
            IK::ComputeGlobals(animated,parents,globals);
            const float ads=glm::mix(1.0f,settings.AdsScale,std::clamp(adsWeight,0.0f,1.0f));
            delta=ActionCameraDelta(neutralGlobals[node],globals[node],modelToView,modelScale,
                settings.RotationScale*ads,settings.PositionScale*ads);
        }
        if(first) { result=delta; first=false; }
        else {
            const float weight=AnimatorCrossfadeWeight(item.Fade);
            result.Position=glm::mix(result.Position,delta.Position,weight);
            result.Rotation=glm::normalize(glm::slerp(result.Rotation,delta.Rotation,weight));
        }
    }
    return result;
}

namespace {

// A follower's pose from its driver's, by node name. The name map is built once per model pair.
bool CopyDriverPose(const Model& driver, Model& follower) {
    const auto& src = driver.AppliedLocalPose();
    if (src.empty() || (int)src.size() != driver.NodeCount()) return false;
    struct Key {
        const Model* A; const Model* B; int NA, NB;
        bool operator==(const Key& o) const { return A == o.A && B == o.B && NA == o.NA && NB == o.NB; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            return std::hash<const void*>()(k.A) * 31u ^ std::hash<const void*>()(k.B) ^ (size_t)k.NA * 131u ^ (size_t)k.NB;
        }
    };
    struct Map { std::vector<int> Node; bool Exact = true; };
    static std::unordered_map<Key, Map, KeyHash> s_Maps;
    const Key key{&driver, &follower, driver.NodeCount(), follower.NodeCount()};
    auto it = s_Maps.find(key);
    if (it == s_Maps.end()) {
        std::unordered_map<std::string, int> byName;
        byName.reserve((size_t)driver.NodeCount());
        for (int i = 0; i < driver.NodeCount(); ++i) byName.emplace(driver.NodeName(i), i);
        Map map;
        map.Node.assign((size_t)follower.NodeCount(), -1);
        for (int i = 0; i < follower.NodeCount(); ++i)
            if (auto f = byName.find(follower.NodeName(i)); f != byName.end()) map.Node[(size_t)i] = f->second;
        // A copy is only the same as sampling when the shared bones rest alike: a channel a clip doesn't key
        // keeps each rig's own rest value. Otherwise this pair samples as before.
        Pose db, fb;
        driver.BindLocalPose(db);
        follower.BindLocalPose(fb);
        for (size_t i = 0; i < map.Node.size() && map.Exact; ++i) {
            const int dn = map.Node[i];
            if (dn < 0 || i >= fb.size() || (size_t)dn >= db.size()) continue;
            if (glm::length(fb[i].T - db[(size_t)dn].T) > 1e-4f || glm::length(fb[i].S - db[(size_t)dn].S) > 1e-4f ||
                std::abs(glm::dot(fb[i].R, db[(size_t)dn].R)) < 0.99999f)
                map.Exact = false;
        }
        it = s_Maps.emplace(key, std::move(map)).first;
    }
    if (!it->second.Exact) return false;
    static thread_local Pose s_Pose;
    follower.BindLocalPose(s_Pose);
    const std::vector<int>& map = it->second.Node;
    for (size_t i = 0; i < map.size() && i < s_Pose.size(); ++i)
        if (map[i] >= 0) s_Pose[i] = src[(size_t)map[i]];
    follower.ApplyLocalPose(s_Pose);
    return true;
}

} // namespace

namespace {
// A clip's root path for distance matching: cumulative ground travel at evenly spaced times, and the travel at
// its turnaround (the farthest it gets along the direction it starts in - a pivot's plant).
struct AnimatorClipPath {
    static constexpr int kSamples = 48;
    float Distance[kSamples + 1] = {};
    float Turnaround = 0.0f;
    float Length = 0.0f; // the clip it was measured on (a model freed and another allocated at its address re-measures)
};

const AnimatorClipPath* ClipPath(const Model& m, int clip) {
    if (clip < 0) return nullptr;
    static std::map<std::pair<const Model*, int>, std::unique_ptr<AnimatorClipPath>> s_Paths;
    // Keyed by model address: every rig instance ever spawned (each dummy, each respawn) adds its clips, so it is dropped
    // wholesale now and then (a cache: the paths are measured again on demand), as CachedLayerMask does.
    if (s_Paths.size() > 4096) s_Paths.clear();
    auto& slot = s_Paths[{&m, clip}];
    const float len = m.AnimationLength(clip);
    if (slot && slot->Length == len) return slot.get();
    const int root = m.FindRootMotionNode();
    if (root < 0 || !(len > 0.0f)) return nullptr;
    RootMotionSettings rm;
    rm.Rotation = true;
    rm.Vertical = false;
    auto path = std::make_unique<AnimatorClipPath>();
    path->Length = len;
    constexpr int n = AnimatorClipPath::kSamples;
    glm::vec2 at[n + 1];
    for (int i = 0; i <= n; ++i) {
        const RootMotionDelta d = m.ClipRootMotion(clip, 0.0f, len * i / n, AnimationWrapMode::ClampForever, root, rm);
        at[i] = glm::vec2(d.Translation.x, d.Translation.z);
        path->Distance[i] = i ? path->Distance[i - 1] + glm::length(at[i] - at[i - 1]) : 0.0f;
    }
    glm::vec2 entry(0.0f);
    for (int i = 1; i <= n && glm::length(entry) < 0.05f; ++i) entry = at[i] - at[0];
    if (glm::length(entry) > 1e-4f) {
        entry = glm::normalize(entry);
        float far = -1.0f;
        for (int i = 0; i <= n; ++i)
            if (const float a = glm::dot(at[i] - at[0], entry); a > far) { far = a; path->Turnaround = path->Distance[i]; }
    }
    slot = std::move(path);
    return slot.get();
}
} // namespace

void UpdateAnimatorControllers(World& world, AssetLibrary& assets, float dt) {
    struct Rig {
        entt::entity E;
        AnimatorControllerComponent* AC;
        Model* M;
    };
    // Group followers under their drivers: a state's length is the longest of its motions over
    // every rig in the group, so no rig's clip is cut short by a shorter partner's.
    // (Reused between frames: no allocations once the scene's rigs have been seen.)
    static std::unordered_map<entt::entity, std::vector<Rig>> groups;
    static std::vector<entt::entity> drivers;
    if (groups.size() > 256) groups.clear();
    for (auto& kv : groups) kv.second.clear();
    drivers.clear();
    auto view = world.Registry.view<AnimatorControllerComponent, RenderableComponent>();
    for (auto e : view) {
        auto& ac = view.get<AnimatorControllerComponent>(e);
        if (world.Registry.all_of<InactiveTag>(e) && !ac.UpdateWhenInactive) continue;
        if (ac.SkipUpdate) {
            // Held this frame (animation LOD): the pose stays, the time is kept for the next update. The root motion is zero, and
            // the next update's covers dt + SkippedTime at once: a reader dividing it by its own frame's dt must use that instead
            // (NpcBody::Tick works it out from SkippedTime, which is > 0 exactly after a held frame).
            ac.SkippedTime += dt;
            ac.RootMotion.DeltaPosition = glm::vec3(0.0f);
            ac.RootMotion.DeltaYaw = 0.0f;
            continue;
        }
        Model* m = view.get<RenderableComponent>(e).ModelRef.get();
        const entt::entity driver =
            ac.Driver != entt::null && world.Registry.valid(ac.Driver) &&
                    world.Registry.all_of<AnimatorControllerComponent>(ac.Driver)
                ? ac.Driver
                : e;
        if (driver == e) drivers.push_back(e);
        groups[driver].push_back({e, &ac, m});
    }

    for (entt::entity d : drivers) {
        auto& group = groups[d];
        auto& dac = world.Registry.get<AnimatorControllerComponent>(d);
        const auto ctrl = GetAnimatorController(dac.Controller);
        if (!ctrl) continue;

        static std::vector<Sampler> samplers; // (reused: Samplers own no heap memory, only the vector's capacity is kept)
        samplers.clear();
        for (const Rig& r : group)
            if (r.M) samplers.push_back({*r.M, assets, ctrl->TrackIndex(r.AC->Track)});
        // Resolve every clip a rig's track can reach the first time the rig meets this controller:
        // a clip in another file loads (and attaches) on first use, and entering a new state
        // mid-Play used to hitch a frame by ~20 ms. PrefetchAnimatorClips normally did this behind
        // the editor already (the files on worker threads, the attach on the main thread), so this
        // is the fallback for a rig that appeared since.
        for (Sampler& smp : samplers) WarmControllerClips(*ctrl, smp);
        // Once the animator has advanced, the parameters are fixed for the frame, and so is each state's
        // length: every rig's pose asks for the same few (per crossfade entry, per layer), each a pass
        // over every rig's clips, so they are worked out once.
        bool memo = false;
        static std::vector<std::vector<float>> lengths; // (reused: assign below keeps each row's capacity)
        const auto stateLength = [&](int li, int si) {
            if (li < 0 || li >= (int)ctrl->Layers.size() || si < 0 || si >= (int)ctrl->Layers[li].States.size())
                return 1.0f;
            if (memo && lengths[li][si] >= 0.0f) return lengths[li][si];
            const auto& s = ctrl->Layers[li].States[si];
            float len = 0.0f;
            for (Sampler& smp : samplers) len = std::max(len, smp.MotionLength(s.MotionFor(smp.Track), dac.Params));
            len = len > 1e-4f ? len : 1.0f;
            if (memo) lengths[li][si] = len;
            return len;
        };

        const float stepDt = dt + dac.SkippedTime; // plus whatever frames the LOD held
        dac.SkippedTime = 0.0f;
        // Distance matching: each clip's path (cumulative root travel over its length, and where it turns around),
        // measured once per rig and clip; a blend tree's is its children's at the current weights.
        const auto distancePhase = [&](int li, int si, AnimatorController::State::DistanceMode mode, float metres) {
            if (samplers.empty() || li < 0 || li >= (int)ctrl->Layers.size() || si < 0 || si >= (int)ctrl->Layers[li].States.size())
                return -1.0f;
            Sampler* smp = &samplers.front();
            for (size_t k = 0; k < group.size() && k < samplers.size(); ++k)
                if (group[k].AC == &dac) smp = &samplers[k];
            const auto& m = ctrl->Layers[li].States[si].MotionFor(smp->Track);
            if (m.Empty()) return -1.0f;
            std::vector<float> curve(AnimatorClipPath::kSamples + 1, 0.0f);
            float turn = 0.0f, weight = 0.0f;
            const auto add = [&](const std::string& ref, float w) {
                const AnimatorClipPath* path = ClipPath(smp->M, smp->Clip(ref));
                if (!path || w <= 0.0f) return;
                for (size_t i = 0; i < curve.size(); ++i) curve[i] += w * path->Distance[i];
                turn += w * path->Turnaround;
                weight += w;
            };
            if (!m.IsBlendTree()) add(m.Clip, 1.0f);
            else {
                thread_local std::vector<float> w;
                AnimatorMotionWeights(m, dac.Params, w);
                for (size_t i = 0; i < m.Children.size(); ++i) add(m.Children[i].Clip, w[i]);
            }
            if (weight <= 0.0f) return -1.0f;
            for (float& d : curve) d /= weight;
            return AnimatorDistanceToPhase(curve, turn / weight, mode, metres);
        };
        AdvanceAnimator(*ctrl, dac, stepDt, stateLength, distancePhase);
        lengths.resize(ctrl->Layers.size());
        for (size_t li = 0; li < ctrl->Layers.size(); ++li) lengths[li].assign(ctrl->Layers[li].States.size(), -1.0f);
        memo = true;
        // The driver poses first, so a follower that copies its pose (CopyDriverPose) reads this frame's.
        std::stable_partition(group.begin(), group.end(), [&](const Rig& r) { return r.AC == &dac; });
        Model* driverModel = nullptr;
        const bool driverHasIk = world.Registry.all_of<IKRigComponent>(d);
        for (const Rig& r : group) {
            if (r.AC != &dac) {
                // Followers mirror the driver's playback exactly; their own params are unused.
                r.AC->Controller = dac.Controller;
                r.AC->Params = dac.Params;
                r.AC->Layers = dac.Layers;
                r.AC->Started = true;
                r.AC->State = dac.State;
                r.AC->StateName = dac.StateName;
                r.AC->StateTags = dac.StateTags;
                r.AC->StateTime = dac.StateTime;
                r.AC->InTransition = dac.InTransition;
                r.AC->FiredEvents = dac.FiredEvents;
            }
            if (!r.M) continue;
            if (r.AC == &dac) driverModel = r.M;
            if (r.AC != &dac && r.AC->CopyDriverPose && driverModel && !driverHasIk &&
                !world.Registry.all_of<IKRigComponent>(r.E) && CopyDriverPose(*driverModel, *r.M)) {
                r.AC->RootMotion.DeltaPosition = glm::vec3(0.0f);
                r.AC->RootMotion.DeltaYaw = 0.0f;
                r.AC->SkippedTime = 0.0f; // (posed this frame, as the driver: nothing held any more)
                continue;
            }
            RootMotionOptions& rmo = r.AC->RootMotion;
            const bool rootMotion = rmo.Mode != (int)RootMotionMode::Off;
            rmo.ResolvedBone = rootMotion ? r.M->FindRootMotionNode(rmo.Bone) : -1;
            RootMotionSettings rms;
            rms.Rotation = rmo.Rotation;
            rms.Vertical = rmo.Vertical;
            RootMotionDelta motion;
            PoseModel(*ctrl, *r.AC, *r.M, assets, ctrl->TrackIndex(r.AC->Track), stateLength,
                      world.Registry.try_get<IKRigComponent>(r.E), rmo.ResolvedBone, rms, &motion);
            r.AC->SkippedTime = 0.0f;
            ApplyRootMotion(world, r.E, rmo, motion, stepDt);
        }
    }
}

std::vector<std::string> AnimatorControllerClipFiles(const AnimatorController& ctrl, int track) {
    std::vector<std::string> files;
    std::unordered_set<std::string> seen;
    const auto add = [&](const std::string& ref) {
        if (ref.empty()) return;
        std::string path = ref.substr(0, ref.find('#'));
        std::string ext = fs::u8path(path).extension().u8string();
        for (char& c : ext) c = (char)std::tolower((unsigned char)c);
        if (ext != ".fbx" && ext != ".gltf" && ext != ".glb" && ext != ".dae" && ext != ".obj") return; // an own clip
        if (seen.insert(path).second) files.push_back(std::move(path));
    };
    for (const auto& L : ctrl.Layers)
        for (const auto& s : L.States) {
            const auto& m = s.MotionFor(track);
            if (!m.IsBlendTree()) add(m.Clip);
            for (const auto& child : m.Children) add(child.Clip);
        }
    return files;
}

void PrefetchAnimatorClips(World& world, AssetLibrary& assets) {
    // Twice a second is plenty: a controller or rig that appears is picked up well before Play is pressed.
    static const bool s_Off = Env::Flag(Env::Var::NoAnimPrefetch); // A/B switch for timing runs
    if (s_Off) return;
    static std::chrono::steady_clock::time_point s_Next;
    const auto now = std::chrono::steady_clock::now();
    if (now < s_Next) return;
    s_Next = now + std::chrono::milliseconds(500);
    static std::unordered_map<std::string, AssetLibrary::AsyncHandle> s_Requested;
    // (controller, track) pairs whose files are all loaded, and (model, controller, track) rigs already warmed: a squad
    // of soldiers is ~40 rigs on a few controllers, and listing, resolving and statting every clip file of each one
    // twice a second was a ~20 ms frame. Forgotten every 10 s, so a controller edited in place is looked at again.
    static std::unordered_set<std::uint64_t> s_Ready, s_Warm;
    static std::chrono::steady_clock::time_point s_Forget = now + std::chrono::seconds(10);
    if (now >= s_Forget) { s_Ready.clear(); s_Warm.clear(); s_Forget = now + std::chrono::seconds(10); }
    const auto pairKey = [](const void* a, const void* b, int track) {
        return ((std::uint64_t)(std::uintptr_t)a * 1099511628211ull) ^ ((std::uint64_t)(std::uintptr_t)b * 31ull) ^ (std::uint64_t)(std::uint32_t)track;
    };
    // Prefetches one controller's clip files (the rigs' own track, or every track for `track` < 0); true once all are loaded.
    const auto request = [&](const AnimatorController& ctrl, int track) {
        const std::uint64_t readyKey = pairKey(&ctrl, nullptr, track);
        if (s_Ready.count(readyKey)) return true;
        bool ready = true;
        std::vector<std::string> files;
        if (track >= 0) files = AnimatorControllerClipFiles(ctrl, track);
        else {
            size_t tracks = 1;
            for (const auto& L : ctrl.Layers)
                for (const auto& s : L.States) tracks = std::max(tracks, s.Motions.size());
            for (size_t t = 0; t < tracks; ++t)
                for (std::string& f : AnimatorControllerClipFiles(ctrl, (int)t))
                    if (std::find(files.begin(), files.end(), f) == files.end()) files.push_back(std::move(f));
        }
        for (const std::string& rel : files) {
            const std::string abs = fs::u8path(rel).is_absolute() ? rel : ProjectPaths::Resolve(rel);
            auto it = s_Requested.find(abs);
            if (it == s_Requested.end()) {
                std::error_code ec;
                if (!fs::exists(fs::u8path(abs), ec)) continue; // a ref that doesn't resolve stays lazy
                it = s_Requested.emplace(abs, assets.RequestModelAsync(abs)).first;
            }
            if (!AssetLibrary::IsReady(it->second)) ready = false;
        }
        if (ready) s_Ready.insert(readyKey);
        return ready;
    };
    // The training dummies are built at Play from their body prefab: its controllers' clips are loaded too, or the first
    // dummy spawned stalls its frame on them.
    if (!world.Registry.view<NpcSpawnComponent>().empty()) {
        static std::vector<std::string> s_SoldierControllers;
        static std::string s_Path;auto path=SquadSettingsComponent{}.BodyPrefab;
        // The first active Dummy Settings' body prefab (a loop that always breaks is C4702 in Debug).
        const auto squads = world.Registry.view<SquadSettingsComponent>(entt::exclude<InactiveTag>);
        if (squads.begin() != squads.end()) path = world.Registry.get<SquadSettingsComponent>(*squads.begin()).BodyPrefab;
        if(s_Path!=path){
            s_Path=path;s_SoldierControllers.clear();
            std::ifstream in(fs::u8path(ProjectPaths::Resolve(path)),std::ios::binary);
            const json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
            // Every "Controller" string anywhere in the prefab: the body's pieces each carry one.
            const std::function<void(const json&)> collect = [&](const json& j) {
                if (j.is_object()) {
                    for (auto it = j.begin(); it != j.end(); ++it) {
                        if (it.key() == "Controller" && it->is_string()) {
                            const std::string ref = it->get<std::string>();
                            if (!ref.empty() && std::find(s_SoldierControllers.begin(), s_SoldierControllers.end(), ref) ==
                                                    s_SoldierControllers.end())
                                s_SoldierControllers.push_back(ref);
                        } else {
                            collect(*it);
                        }
                    }
                } else if (j.is_array()) {
                    for (const json& e : j) collect(e);
                }
            };
            if (!doc.is_discarded()) collect(doc);
        }
        for (const std::string& ref : s_SoldierControllers)
            if (const auto ctrl = GetAnimatorController(ref)) request(*ctrl, -1);
    }
    auto view = world.Registry.view<AnimatorControllerComponent, RenderableComponent>();
    for (auto e : view) {
        Model* m = view.get<RenderableComponent>(e).ModelRef.get();
        if (!m) continue;
        auto& ac = view.get<AnimatorControllerComponent>(e);
        const auto ctrl = GetAnimatorController(ac.Controller);
        if (!ctrl) continue;
        const int track = ctrl->TrackIndex(ac.Track);
        const std::uint64_t warmKey = pairKey(m, ctrl.get(), track);
        if (s_Warm.count(warmKey)) continue;
        if (!request(*ctrl, track)) continue;
        Sampler smp{*m, assets, track};
        WarmControllerClips(*ctrl, smp);
        s_Warm.insert(warmKey);
    }
}
