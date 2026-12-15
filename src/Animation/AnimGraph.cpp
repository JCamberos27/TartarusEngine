#include "AnimGraph.h"
#include "Core/Env.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace Anim {

namespace {
using json = nlohmann::json;

float WrapDeg(float d) {
    if (!std::isfinite(d)) return 0.0f;
    d = std::fmod(d + 180.0f, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d - 180.0f;
}

float Smooth01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// Capture tuning (TARTARUS_ANIM_TUNE layerfade=0): the transitions' own layer fades off, every layer at its own (a before).
bool LayerFadeOff() {
    static const bool off = Env::Str(Env::Var::AnimTune).find("layerfade=0") != std::string::npos;
    return off;
}

bool ParseOp(const std::string& s, CondOp& op) {
    if (s == ">") op = CondOp::Gt;
    else if (s == ">=") op = CondOp::Ge;
    else if (s == "<") op = CondOp::Lt;
    else if (s == "<=") op = CondOp::Le;
    else if (s == "==") op = CondOp::Eq;
    else if (s == "!=") op = CondOp::Ne;
    else return false;
    return true;
}

bool ParseFoot(const std::string& s, FootPhase& f) {
    if (s.empty() || s == "any") f = FootPhase::Any;
    else if (s == "LU") f = FootPhase::LU;
    else if (s == "RU") f = FootPhase::RU;
    else return false;
    return true;
}

// Marker k of a clip's sync markers and the seconds to the next one (a cycle round for the last).
float MarkerSpan(const ClipMeta& m, int k, float& start) {
    const int n = (int)m.SyncMarkers.size();
    start = m.SyncMarkers[(size_t)k].Time;
    const float next = k + 1 < n ? m.SyncMarkers[(size_t)k + 1].Time : m.SyncMarkers.front().Time + m.Length;
    return std::max(1e-4f, next - start);
}

struct ParseError {
    std::string What;
};
[[noreturn]] void Fail(const std::string& s) { throw ParseError{s}; }
} // namespace

// ---- definition ----------------------------------------------------------------------------------------------------

int AnimGraphDef::FindLayer(const std::string& name) const {
    for (size_t i = 0; i < Layers.size(); ++i)
        if (Layers[i].Name == name) return (int)i;
    return -1;
}

int AnimGraphDef::FindState(int layer, const std::string& name) const {
    if (layer < 0 || layer >= (int)Layers.size()) return -1;
    const auto& states = Layers[(size_t)layer].States;
    for (size_t i = 0; i < states.size(); ++i)
        if (states[i].Name == name) return (int)i;
    return -1;
}

bool AnimGraphDef::FromJson(const std::string& text, std::string* error) {
    *this = AnimGraphDef{};
    try {
        const json root = json::parse(text, nullptr, true, true);
        EventWeightThreshold = root.value("eventWeightThreshold", 0.3f);
        PlayRateDeviation = std::clamp(root.value("playRateDeviation", 0.1f), 0.0f, 1.0f);
        for (const json& c : root.value("carry", json::array())) {
            AnimCarryDef d;
            d.Bone = c.value("bone", std::string());
            d.With = c.value("with", std::string());
            if (d.Bone.empty() || d.With.empty()) Fail("carry: needs a bone and a with bone");
            Carries.push_back(d);
        }
        if (root.contains("masks"))
            for (const auto& [name, lines] : root["masks"].items()) {
                std::vector<MaskEntry> entries;
                for (const json& l : lines) {
                    MaskEntry e;
                    e.Bone = l.value("bone", std::string());
                    e.Weight = l.value("weight", 1.0f);
                    e.Descendants = l.value("descendants", true);
                    entries.push_back(e);
                }
                MaskNames.push_back(name);
                Masks.push_back(std::move(entries));
            }
        std::vector<std::string> spaceNames;
        if (root.contains("blendSpaces"))
            for (const auto& [name, b] : root["blendSpaces"].items()) {
                AnimBlendSpaceDef d;
                d.Space.Name = name;
                d.Space.XParam = b.value("x", std::string("direction"));
                d.Space.YParam = b.value("y", std::string("speed"));
                if (!ParseAnimParam(d.Space.XParam, d.X) || !ParseAnimParam(d.Space.YParam, d.Y))
                    Fail("blend space '" + name + "': unknown parameter");
                d.Space.XPeriod = b.value("xPeriod", d.X == AnimParamId::Direction || d.X == AnimParamId::AimYaw ? 360.0f : 0.0f);
                d.SyncMarkers = b.value("sync", std::string("markers")) != "phase";
                const std::string fill = b.value("fill", std::string("nearest"));
                if (fill != "nearest" && fill != "interpolate") Fail("blend space '" + name + "': fill is nearest or interpolate");
                d.Space.FillInterpolate = fill == "interpolate";
                for (const json& s : b.value("samples", json::array())) {
                    BlendSample bs;
                    bs.Clip = s.value("clip", std::string());
                    bs.X = s.value("x", 0.0f);
                    bs.Y = s.value("y", 0.0f);
                    bs.AnyX = s.value("anyX", false);
                    d.Space.Samples.push_back(bs);
                }
                std::string err;
                if (!d.Space.Finalize(&err)) Fail(err);
                for (const std::string& w : d.Space.Warnings) Warnings.push_back(w);
                spaceNames.push_back(name);
                BlendSpaces.push_back(std::move(d));
            }
        for (const json& lj : root.value("layers", json::array())) {
            AnimLayerDef layer;
            layer.Name = lj.value("name", std::string("layer") + std::to_string(Layers.size()));
            const std::string blend = lj.value("blend", std::string("override"));
            if (blend == "override") layer.Blend = LayerBlend::Override;
            else if (blend == "additive") layer.Blend = LayerBlend::Additive;
            else if (blend == "meshAdditive") layer.Blend = LayerBlend::MeshAdditive;
            else if (blend == "meshOverride") layer.Blend = LayerBlend::MeshOverride;
            else Fail("layer '" + layer.Name + "': unknown blend '" + blend + "'");
            if (lj.contains("mask") && lj["mask"].is_string()) {
                const std::string m = lj["mask"].get<std::string>();
                const auto it = std::find(MaskNames.begin(), MaskNames.end(), m);
                if (it == MaskNames.end()) Fail("layer '" + layer.Name + "': unknown mask '" + m + "'");
                layer.Mask = (int)(it - MaskNames.begin());
            }
            layer.Weight = std::clamp(lj.value("weight", 1.0f), 0.0f, 1.0f);
            layer.FadeIn = lj.value("fadeIn", 0.15f);
            {   // capture tuning: TARTARUS_ANIM_TUNE aimfadein=<s> (the aim layer's ease in, for a before)
                const std::string t = Env::Str(Env::Var::AnimTune);
                if (const size_t k = t.find("aimfadein="); k != std::string::npos && layer.Name == "aim")
                    layer.FadeIn = std::strtof(t.c_str() + k + 10, nullptr);
            }
            layer.FadeOut = lj.value("fadeOut", 0.2f);
            for (const json& sj : lj.value("states", json::array())) {
                AnimStateDef s;
                s.Name = sj.value("name", std::string());
                s.Clip = sj.value("clip", std::string());
                s.Empty = sj.value("empty", false);
                s.Rate = sj.value("rate", 1.0f);
                s.SpeedMatch = sj.value("speedMatch", false);
                if (sj.contains("loop")) s.Loop = sj["loop"].get<bool>() ? 1 : 0;
                s.AdditiveRef = sj.value("additiveRef", std::string());
                s.AdditiveRefTime = sj.value("additiveRefTime", 0.0f);
                s.AdditiveScale = std::clamp(sj.value("additiveScale", 1.0f), 0.0f, 4.0f);
                if (sj.contains("time") && !ParseAnimParam(sj["time"].get<std::string>(), s.TimeParam))
                    Fail("state '" + s.Name + "': unknown time parameter");
                if (sj.contains("blendSpace")) {
                    const std::string b = sj["blendSpace"].get<std::string>();
                    const auto it = std::find(spaceNames.begin(), spaceNames.end(), b);
                    if (it == spaceNames.end()) Fail("state '" + s.Name + "': unknown blend space '" + b + "'");
                    s.BlendSpace = (int)(it - spaceNames.begin());
                }
                if (s.Name.empty()) Fail("layer '" + layer.Name + "': a state has no name");
                if (!s.Empty && s.Clip.empty() && s.BlendSpace < 0) Fail("state '" + s.Name + "': no clip, blend space or empty");
                layer.States.push_back(s);
            }
            if (layer.States.empty()) Fail("layer '" + layer.Name + "' has no states");
            auto stateIndex = [&](const std::string& n) {
                int found = -1;
                for (size_t i = 0; i < layer.States.size() && found < 0; ++i)
                    if (layer.States[i].Name == n) found = (int)i;
                if (found < 0) Fail("layer '" + layer.Name + "': unknown state '" + n + "'");
                return found;
            };
            layer.Entry = lj.contains("entry") ? stateIndex(lj["entry"].get<std::string>()) : 0;
            for (const json& tj : lj.value("transitions", json::array())) {
                AnimTransitionDef t;
                t.To = stateIndex(tj.value("to", std::string()));
                const std::string kind = tj.value("kind", std::string("inertial"));
                if (kind == "inertial") t.Kind = TransitionKind::Inertial;
                else if (kind == "waitForEnd") t.Kind = TransitionKind::WaitForEnd;
                else if (kind == "clip") t.Kind = TransitionKind::Clip;
                else Fail("transition to '" + layer.States[(size_t)t.To].Name + "': unknown kind '" + kind + "'");
                t.Duration = tj.value("duration", 0.2f);
                t.ExitTime = tj.value("exitTime", 1.0f);
                t.MatchFoot = tj.value("matchFoot", false);
                t.MatchSpeed = tj.value("matchSpeed", false);
                t.MatchDistance = tj.value("matchDistance", false);
                t.MatchReverse = tj.value("matchReverse", false);
                t.BlendOut = tj.value("blendOut", 0.2f);
                t.LayerFade = tj.value("layerFade", -1.0f);
                if (tj.contains("angleParam") && !ParseAnimParam(tj["angleParam"].get<std::string>(), t.AngleParam))
                    Fail("transition: unknown angleParam");
                for (const json& cj : tj.value("when", json::array())) {
                    AnimCondition c;
                    if (cj.contains("event")) {
                        c.IsEvent = true;
                        if (!ParseAnimEvent(cj["event"].get<std::string>(), c.EventFlag))
                            Fail("unknown event '" + cj["event"].get<std::string>() + "'");
                    } else {
                        const std::string p = cj.value("param", std::string());
                        if (!ParseAnimParam(p, c.Param)) Fail("unknown parameter '" + p + "'");
                        if (!ParseOp(cj.value("op", std::string("==")), c.Op)) Fail("unknown op in a condition on '" + p + "'");
                        c.Abs = cj.value("abs", false);
                        const json v = cj.value("value", json(0.0f));
                        if (c.Param == AnimParamId::WeaponClass || c.Param == AnimParamId::Weapon) { // by name, as a hash
                            const std::string name = v.is_string() ? v.get<std::string>() : std::string();
                            c.Hash = (name == "unarmed" || name == "none") ? 0u : AnimHash(name);
                            if (c.Op != CondOp::Ne) c.Op = CondOp::Eq;
                        } else if (v.is_string()) {
                            if (!ParseAnimEnumValue(c.Param, v.get<std::string>(), c.Value))
                                Fail("condition on '" + p + "': unknown value '" + v.get<std::string>() + "'");
                        } else if (v.is_boolean()) {
                            c.Value = v.get<bool>() ? 1.0f : 0.0f;
                        } else {
                            c.Value = v.get<float>();
                        }
                    }
                    t.When.push_back(c);
                }
                for (const json& cj : tj.value("clips", json::array())) {
                    TransitionClipDef tc;
                    tc.Clip = cj.value("clip", std::string());
                    tc.Angle = cj.value("angle", 0.0f);
                    tc.Start = std::max(0.0f, cj.value("start", 0.0f));
                    if (!ParseFoot(cj.value("foot", std::string()), tc.Foot)) Fail("transition clip '" + tc.Clip + "': foot is LU, RU or any");
                    t.Clips.push_back(tc);
                }
                if (t.Kind == TransitionKind::Clip && t.Clips.empty()) Fail("a clip transition has no clips");
                // "from": "*", a name, or a list of names.
                const json from = tj.value("from", json("*"));
                if (from.is_array()) {
                    for (const json& f : from) {
                        AnimTransitionDef copy = t;
                        copy.From = stateIndex(f.get<std::string>());
                        layer.Transitions.push_back(copy);
                    }
                } else {
                    const std::string f = from.get<std::string>();
                    t.From = f == "*" ? -1 : stateIndex(f);
                    layer.Transitions.push_back(t);
                }
            }
            Layers.push_back(std::move(layer));
        }
        if (Layers.empty()) Fail("the graph has no layers");
    } catch (const ParseError& e) {
        if (error) *error = e.What;
        *this = AnimGraphDef{};
        return false;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        *this = AnimGraphDef{};
        return false;
    }
    return true;
}

bool AnimGraphDef::LoadFile(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return FromJson(ss.str(), error);
}

// ---- instance ------------------------------------------------------------------------------------------------------

bool AnimGraphInstance::Bind(const AnimGraphDef& def, const Skeleton& skel, const ClipProvider& clips,
                             std::vector<std::string>* missing) {
    m_Def = &def;
    m_Skel = &skel;
    if (def.Layers.empty()) return false;
    const size_t n = (size_t)skel.Count();
    auto find = [&](const std::string& id) -> const ClipSource* {
        if (id.empty()) return nullptr;
        const ClipSource* c = clips.FindClip(id);
        if (!c && missing && std::find(missing->begin(), missing->end(), id) == missing->end()) missing->push_back(id);
        return c;
    };
    m_Masks.clear();
    for (const auto& m : def.Masks) {
        std::vector<std::string> lost;
        m_Masks.push_back(BuildMask(skel, m, &lost));
        if (missing)
            for (const std::string& b : lost) missing->push_back("mask bone " + b);
    }
    m_States.assign(def.Layers.size(), {});
    m_TransitionClips.assign(def.Layers.size(), {});
    for (size_t li = 0; li < def.Layers.size(); ++li) {
        const AnimLayerDef& ld = def.Layers[li];
        m_States[li].resize(ld.States.size());
        for (size_t si = 0; si < ld.States.size(); ++si) {
            const AnimStateDef& sd = ld.States[si];
            StateRt& st = m_States[li][si];
            if (sd.Empty) continue;
            const ClipSource* first = nullptr;
            if (sd.BlendSpace >= 0) {
                const AnimBlendSpaceDef& bs = def.BlendSpaces[(size_t)sd.BlendSpace];
                for (const BlendSample& s : bs.Space.Samples) st.Samples.push_back(find(s.Clip));
                first = st.Samples.empty() ? nullptr : st.Samples.front();
                // Foot-marker sync when every sample has the same marker sequence, up to a rotation (where it starts).
                bool markers = bs.SyncMarkers && first && !first->Meta().SyncMarkers.empty();
                const auto& ref = markers ? first->Meta().SyncMarkers : std::vector<SyncMarker>{};
                const size_t M = ref.size();
                st.MarkerOffset.assign(st.Samples.size(), 0);
                for (size_t j = 0; j < st.Samples.size() && markers; ++j) {
                    const ClipSource* c = st.Samples[j];
                    if (!c || c->Meta().SyncMarkers.size() != M) {
                        markers = false;
                        break;
                    }
                    int found = -1;
                    for (size_t o = 0; o < M && found < 0; ++o) {
                        bool same = true;
                        for (size_t k = 0; k < M && same; ++k)
                            same = c->Meta().SyncMarkers[(k + o) % M].Foot == ref[k].Foot;
                        if (same) found = (int)o;
                    }
                    if (found < 0) markers = false;
                    else st.MarkerOffset[j] = found;
                }
                st.Markers = markers;
                st.MarkerCount = markers ? (int)M : 0;
            } else {
                st.Clip = find(sd.Clip);
                first = st.Clip;
            }
            st.Loop = sd.Loop >= 0 ? sd.Loop == 1 : (first ? first->Meta().Loop : true);
            if (ld.Blend == LayerBlend::Additive || ld.Blend == LayerBlend::MeshAdditive) {
                const ClipSource* ref = sd.AdditiveRef.empty() ? first : find(sd.AdditiveRef);
                st.RefPose = skel.Bind;
                if (ref) ref->Sample(sd.AdditiveRefTime, st.RefPose);
                st.RefPose.resize(n, LocalTRS{});
                LocalToModelRotations(skel, st.RefPose, st.RefModel);
                st.HaveRef = true;
            }
        }
        m_TransitionClips[li].resize(ld.Transitions.size());
        for (size_t ti = 0; ti < ld.Transitions.size(); ++ti)
            for (const TransitionClipDef& c : ld.Transitions[ti].Clips) m_TransitionClips[li][ti].push_back(find(c.Clip));
    }
    m_Carry.clear();
    for (const AnimCarryDef& c : def.Carries) {
        CarryRt rt;
        rt.Bone = skel.Find(c.Bone);
        rt.With = skel.Find(c.With);
        if (rt.Bone < 0 || rt.With < 0) {
            if (missing) missing->push_back("carry bone " + (rt.Bone < 0 ? c.Bone : c.With));
            continue;
        }
        m_Carry.push_back(rt);
    }
    m_CarryGlobals.assign(n, glm::mat4(1.0f));
    m_Layers.assign(def.Layers.size(), LayerRt{});
    for (size_t li = 0; li < m_Layers.size(); ++li) {
        LayerRt& L = m_Layers[li];
        for (Pose* p : {&L.Target, &L.Out, &L.Prev, &L.Prev2, &L.Delta}) *p = skel.Bind;
        for (Pose& p : L.Samples) p = skel.Bind;
        L.DeltaModel.assign(n, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        L.Bones.clear();
        if (li > 0 && def.Layers[li].Mask >= 0) {
            const BoneMask& mask = m_Masks[(size_t)def.Layers[li].Mask];
            std::vector<char> used(n, 0);
            for (size_t b = 0; b < n; ++b) {
                if (mask.At((int)b) <= 0.0f) continue;
                used[b] = 1;
                if (def.Layers[li].Blend == LayerBlend::MeshAdditive || def.Layers[li].Blend == LayerBlend::MeshOverride)
                    for (int p = skel.Parents[b]; p >= 0 && !used[(size_t)p]; p = skel.Parents[(size_t)p]) used[(size_t)p] = 1;
            }
            // An override layer's carry relation is read off its own clips: both chains of each carry are sampled, all
            // the way to the root (a masked bone part way up still has unsampled parents above it).
            if (def.Layers[li].Blend == LayerBlend::Override)
                for (const CarryRt& c : m_Carry)
                    for (int b : {c.Bone, c.With})
                        for (int p = b; p >= 0; p = skel.Parents[(size_t)p]) used[(size_t)p] = 1;
            for (size_t b = 0; b < n; ++b)
                if (used[b]) L.Bones.push_back((int)b);
        }
        // Sizes the inertializer's buffers now, so a transition never allocates.
        L.Inert.Transition(skel.Bind, skel.Bind, 1.0f / 60.0f);
        L.Inert.Reset();
        const AnimLayerDef& ld = def.Layers[li];
        EnterState((int)li, ld.Entry, nullptr, 0.0f, false);
        L.Fade = (li == 0 || !ld.States[(size_t)ld.Entry].Empty) ? 1.0f : 0.0f;
        BuildPlays((int)li, 0.0f, AnimParams{}, false);
    }
    m_Events.clear();
    m_Events.reserve(64);
    m_ScratchA.assign(n, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    m_ScratchB.assign(n, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    return true;
}

const std::string& AnimGraphInstance::CurrentStateName(int layer) const {
    return m_Def->Layers[(size_t)layer].States[(size_t)m_Layers[(size_t)layer].State].Name;
}

float AnimGraphInstance::LayerWeight(int layer) const {
    if (layer == 0) return 1.0f;
    return m_Def->Layers[(size_t)layer].Weight * m_Layers[(size_t)layer].Scale * Smooth01(m_Layers[(size_t)layer].Fade);
}

void AnimGraphInstance::ForceState(int layer, int state) {
    if (!m_Def || layer < 0 || layer >= (int)m_Layers.size()) return;
    if (state < 0 || state >= (int)m_Def->Layers[(size_t)layer].States.size()) return;
    EnterState(layer, state, nullptr, 0.0f, false);
    m_Layers[(size_t)layer].Inert.Reset();
    BuildPlays(layer, 0.0f, AnimParams{}, false);
}

void AnimGraphInstance::PlaceTime(int li, const ClipSource* fromClip, float fromTime, bool matchFoot) {
    LayerRt& L = m_Layers[(size_t)li];
    L.Time = 0.0f;
    L.Sync = 0.0f;
    if (!matchFoot || !fromClip) return;
    float since = 0.0f;
    const int m = fromClip->Meta().MarkerBefore(fromTime, since);
    if (m < 0) return;
    const int foot = fromClip->Meta().SyncMarkers[(size_t)m].Foot;
    const StateRt& st = m_States[(size_t)li][(size_t)L.State];
    const ClipSource* lead = st.Clip ? st.Clip : (st.Samples.empty() ? nullptr : st.Samples.front());
    if (!lead) return;
    const ClipMeta& meta = lead->Meta();
    for (size_t k = 0; k < meta.SyncMarkers.size(); ++k) {
        if (meta.SyncMarkers[k].Foot != foot) continue;
        if (st.Clip) {
            L.Time = meta.Wrap(meta.SyncMarkers[k].Time + since);
        } else if (st.Markers) {
            float start = 0.0f;
            const float span = MarkerSpan(meta, (int)k, start);
            L.Sync = (float)k + std::clamp(since / span, 0.0f, 0.999f);
        } else if (meta.Length > 0.0f) {
            L.Sync = meta.Wrap(meta.SyncMarkers[k].Time + since) / meta.Length;
        }
        return;
    }
}

void AnimGraphInstance::EnterState(int li, int state, const ClipSource* fromClip, float fromTime, bool matchFoot) {
    LayerRt& L = m_Layers[(size_t)li];
    L.State = state;
    L.StateTime = 0.0f;
    L.Override = nullptr;
    L.OverrideTime = 0.0f;
    L.OverrideMatchDistance = false;
    L.OverrideReverse = false;
    L.LeadEnded = false;
    L.NormalizedTime = 0.0f;
    L.PlayCount = 0; // a new state: no play continues across (its first frame fires no events from before)
    if (!m_Def->Layers[(size_t)li].States[(size_t)state].Empty) {
        if (state != L.RefState) {
            L.PrevRef = L.RefState;
            L.RefBlend = 0.0f;
            L.RefBlendTime = 0.0f; // (the transition's StartBlend sets it; none: no ease)
        }
        L.RefState = state;
    }
    PlaceTime(li, fromClip, fromTime, matchFoot);
}

void AnimGraphInstance::StartBlend(LayerRt& L, float duration) {
    ++L.BlendStarts;
    if (L.Shown == 0 || L.Fade <= 0.01f || !(duration > 0.0f)) {
        L.Inert.Reset();
        L.RefBlend = 1.0f;
        return;
    }
    if (L.RefBlend < 1.0f) L.RefBlendTime = duration;
    L.Inert.Transition(L.Shown >= 2 ? L.Prev2 : L.Prev, L.Prev, L.LastDt, duration);
}

void AnimGraphInstance::EmitEvents(int li, const Play& play) {
    LayerRt& L = m_Layers[(size_t)li];
    if (!play.Clip || !(play.Now > play.Prev)) return;
    play.Clip->Meta().ForEachEvent(play.Prev, play.Now, [&](const ClipEvent& e) {
        for (int k = 0; k < L.EmittedCount; ++k)
            if (L.Emitted[k] == e.Hash) return; // once per layer per frame (a blend's clips share their footsteps)
        if (L.EmittedCount < 16) L.Emitted[L.EmittedCount++] = e.Hash;
        AnimEventOut out;
        out.Hash = e.Hash;
        out.Name = e.Name.c_str();
        out.Layer = li;
        out.Weight = play.Weight;
        if (m_Events.size() < m_Events.capacity()) m_Events.push_back(out);
        if (OnEvent) OnEvent(out);
    });
}

void AnimGraphInstance::BuildPlays(int li, float dt, const AnimParams& params, bool advance) {
    LayerRt& L = m_Layers[(size_t)li];
    const AnimStateDef& sd = m_Def->Layers[(size_t)li].States[(size_t)L.State];
    const StateRt& st = m_States[(size_t)li][(size_t)L.State];
    Play old[4];
    const int oldCount = L.PlayCount;
    for (int k = 0; k < oldCount; ++k) old[k] = L.Plays[k];
    L.PlayCount = 0;
    L.Lead = -1;
    L.LeadEnded = false;
    L.Rate = 1.0f;
    L.StrideWarp = 1.0f;
    L.LeadLoops = true;
    const float dev = m_Def->PlayRateDeviation;
    auto speedMatch = [&](float clipSpeed, float& rate) {
        if (!sd.SpeedMatch || clipSpeed <= 0.05f) return;
        const float ratio = std::max(0.0f, params.Speed) / clipSpeed;
        const float r = std::clamp(ratio, 1.0f - dev, 1.0f + dev);
        rate *= r;
        L.StrideWarp = std::clamp(ratio / r, 0.5f, 1.5f);
    };

    if (L.Override) {
        const ClipMeta& m = L.Override->Meta();
        const float prev = L.OverrideTime;
        if (advance) {
            // A stop fitted to the brake: held where the clip has as far to go as the body (never back); once the
            // body stands, on at the clock's pace through the settle.
            const float next = L.OverrideMatchDistance && params.StopDistance > 1e-3f
                                   ? std::max(prev, m.DistanceMatchTime(params.StopDistance))
                                   : L.OverrideTime + std::max(0.0f, dt);
            L.OverrideTime = std::min(next, std::max(m.Length, prev));
        }
        L.Plays[0] = Play{L.Override, prev, L.OverrideTime, 1.0f, -1};
        L.PlayCount = 1;
        L.Lead = 0;
        L.LeadLoops = false;
        L.LeadEnded = L.OverrideTime >= m.Length - 1e-5f;
        L.NormalizedTime = m.Length > 0.0f ? L.OverrideTime / m.Length : 1.0f;
        return;
    }
    if (sd.Empty) {
        L.NormalizedTime = 0.0f;
        return;
    }
    float rate = sd.Rate;
    if (sd.BlendSpace >= 0) {
        const AnimBlendSpaceDef& bs = m_Def->BlendSpaces[(size_t)sd.BlendSpace];
        int ids[4];
        float ws[4];
        const int count = bs.Space.Evaluate(AnimParamValue(params, bs.X), AnimParamValue(params, bs.Y), ids, ws);
        float clipSpeed = 0.0f, length = 0.0f;
        for (int k = 0; k < count; ++k) {
            const ClipSource* c = st.Samples[(size_t)ids[k]];
            if (!c) continue;
            clipSpeed += ws[k] * c->Meta().Speed;
            length += ws[k] * c->Meta().Length;
        }
        speedMatch(clipSpeed, rate);
        bool wrapped = false;
        if (st.Markers) {
            const int M = st.MarkerCount;
            if (advance) {
                // Through the marker segments: each lasts the weighted blend of the samples' own segments.
                float remaining = std::max(0.0f, dt) * std::max(0.0f, rate);
                for (int guard = 0; guard < 4 * M + 4 && remaining > 0.0f; ++guard) {
                    const int k = std::min((int)std::floor(L.Sync), M - 1);
                    const float f = L.Sync - (float)k;
                    float span = 0.0f;
                    for (int j = 0; j < count; ++j) {
                        const ClipSource* c = st.Samples[(size_t)ids[j]];
                        float s0 = 0.0f;
                        if (c) span += ws[j] * MarkerSpan(c->Meta(), (k + st.MarkerOffset[(size_t)ids[j]]) % M, s0);
                    }
                    span = std::max(1e-4f, span);
                    const float df = remaining / span;
                    if (f + df < 1.0f) {
                        L.Sync += df;
                        remaining = 0.0f;
                    } else {
                        remaining -= (1.0f - f) * span;
                        if (k + 1 >= M) wrapped = true;
                        L.Sync = (float)((k + 1) % M);
                    }
                }
            }
            L.NormalizedTime = L.Sync / (float)M;
        } else {
            if (advance && length > 1e-4f) L.Sync += std::max(0.0f, dt) * std::max(0.0f, rate) / length;
            if (L.Sync >= 1.0f) {
                L.Sync -= std::floor(L.Sync);
                wrapped = true;
            }
            L.NormalizedTime = L.Sync;
        }
        float best = -1.0f;
        for (int j = 0; j < count; ++j) {
            const ClipSource* c = st.Samples[(size_t)ids[j]];
            if (!c) continue;
            const ClipMeta& m = c->Meta();
            float t;
            if (st.Markers) {
                const int k = std::min((int)std::floor(L.Sync), st.MarkerCount - 1);
                float s0 = 0.0f;
                const float span = MarkerSpan(m, (k + st.MarkerOffset[(size_t)ids[j]]) % st.MarkerCount, s0);
                t = m.Wrap(s0 + (L.Sync - (float)k) * span);
            } else {
                t = L.Sync * m.Length;
            }
            Play p{c, t, t, ws[j], ids[j]};
            if (advance)
                for (int o = 0; o < oldCount; ++o)
                    if (old[o].Sample == ids[j]) {
                        const float prev = m.Wrap(old[o].Now);
                        p.Prev = prev;
                        p.Now = t + 1e-5f >= prev ? std::max(t, prev) : t + m.Length; // wrapped over the loop's end
                        break;
                    }
            L.Plays[L.PlayCount++] = p;
            if (ws[j] > best) {
                best = ws[j];
                L.Lead = L.PlayCount - 1;
            }
        }
        L.LeadEnded = wrapped;
        L.LeadLoops = st.Loop;
    } else {
        const ClipSource* c = st.Clip;
        if (!c) return;
        const ClipMeta& m = c->Meta();
        speedMatch(m.Speed, rate);
        float prev = L.Time;
        if (sd.TimeParam != AnimParamId::Count) {
            // Driven: the clip shows the parameter's time; going back (a restart) crosses no events.
            const float want = std::max(0.0f, AnimParamValue(params, sd.TimeParam));
            if (advance || L.StateTime <= 0.0f) L.Time = want;
            if (L.Time < prev) prev = L.Time;
        } else if (advance) {
            L.Time += std::max(0.0f, dt) * std::max(0.0f, rate);
        }
        if (!st.Loop) L.Time = std::min(L.Time, std::max(m.Length, prev));
        L.Plays[0] = Play{c, prev, L.Time, 1.0f, -1};
        L.PlayCount = 1;
        L.Lead = 0;
        L.LeadLoops = st.Loop;
        if (m.Length > 0.0f) {
            L.NormalizedTime = L.Time / m.Length;
            L.LeadEnded = st.Loop ? std::floor(prev / m.Length) != std::floor(L.Time / m.Length) : L.Time >= m.Length - 1e-5f;
        } else {
            L.NormalizedTime = 1.0f;
            L.LeadEnded = true;
        }
    }
    L.Rate = rate;
}

bool AnimGraphInstance::CheckConditions(const AnimTransitionDef& t, const LayerRt& L, const AnimParams& params) const {
    for (const AnimCondition& c : t.When) {
        if (c.IsEvent) {
            if (!(params.Events & c.EventFlag)) return false;
            continue;
        }
        if (c.Param == AnimParamId::WeaponClass || c.Param == AnimParamId::Weapon) {
            const bool eq = (c.Param == AnimParamId::Weapon ? params.Weapon : params.WeaponClass) == c.Hash;
            if (c.Op == CondOp::Ne ? eq : !eq) return false;
            continue;
        }
        float v = c.Param == AnimParamId::StateTime        ? L.StateTime
                  : c.Param == AnimParamId::NormalizedTime ? L.NormalizedTime
                  : c.Param == AnimParamId::TransitionClip ? (L.Override ? 1.0f : 0.0f)
                                                           : AnimParamValue(params, c.Param);
        if (c.Abs) v = std::fabs(v);
        bool ok = false;
        switch (c.Op) {
        case CondOp::Gt: ok = v > c.Value; break;
        case CondOp::Ge: ok = v >= c.Value; break;
        case CondOp::Lt: ok = v < c.Value; break;
        case CondOp::Le: ok = v <= c.Value; break;
        case CondOp::Eq: ok = std::fabs(v - c.Value) < 1e-4f; break;
        case CondOp::Ne: ok = std::fabs(v - c.Value) >= 1e-4f; break;
        }
        if (!ok) return false;
    }
    return true;
}

FootPhase AnimGraphInstance::LayerFootPhase(const LayerRt& L) const {
    if (L.Lead < 0 || L.Lead >= L.PlayCount || !L.Plays[L.Lead].Clip) return FootPhase::Any;
    const Play& p = L.Plays[L.Lead];
    return p.Clip->Meta().PhaseAt(p.Now);
}

FootPhase AnimGraphInstance::CurrentFootPhase() const { return m_Layers.empty() ? FootPhase::Any : LayerFootPhase(m_Layers[0]); }

int AnimGraphInstance::PickTransitionClip(int li, int ti, const AnimParams& params) const {
    const AnimTransitionDef& t = m_Def->Layers[(size_t)li].Transitions[(size_t)ti];
    const auto& resolved = m_TransitionClips[(size_t)li][(size_t)ti];
    const float angle = WrapDeg(AnimParamValue(params, t.AngleParam));
    const FootPhase phase = LayerFootPhase(m_Layers[(size_t)li]);
    for (int pass = 0; pass < 2; ++pass) {
        int pick = -1;
        float best = 1e30f;
        for (size_t j = 0; j < t.Clips.size(); ++j) {
            if (!resolved[j]) continue;
            const FootPhase f = t.Clips[j].Foot;
            if (pass == 0 && phase != FootPhase::Any && f != FootPhase::Any && f != phase) continue;
            const float d = std::fabs(WrapDeg(angle - t.Clips[j].Angle));
            if (d < best - 1e-3f) {
                best = d;
                pick = (int)j;
            }
        }
        if (pick >= 0) return pick;
    }
    return -1;
}

const ClipSource* AnimGraphInstance::LeadClip(int layer) const {
    const LayerRt& L = m_Layers[(size_t)layer];
    if (L.Override) return L.Override;
    return L.Lead >= 0 && L.Lead < L.PlayCount ? L.Plays[L.Lead].Clip : nullptr;
}

float AnimGraphInstance::PlayTime(int layer, int k) const {
    const Play& p = m_Layers[(size_t)layer].Plays[k];
    return p.Clip ? p.Clip->Meta().Wrap(p.Now) : 0.0f;
}

float AnimGraphInstance::LeadClipTime(int layer) const {
    const LayerRt& L = m_Layers[(size_t)layer];
    if (L.Override) return L.OverrideTime;
    if (L.Lead < 0 || L.Lead >= L.PlayCount || !L.Plays[L.Lead].Clip) return 0.0f;
    return L.Plays[L.Lead].Clip->Meta().Wrap(L.Plays[L.Lead].Now);
}

void AnimGraphInstance::SampleLayer(int li) {
    LayerRt& L = m_Layers[(size_t)li];
    const AnimStateDef& sd = m_Def->Layers[(size_t)li].States[(size_t)L.State];
    if (L.PlayCount == 0) {
        // An empty state holds what it showed last (the layer fades out over it); a state whose clips are missing
        // shows the bind pose.
        if (!sd.Empty || L.Override) L.Target = m_Skel->Bind;
        return;
    }
    const bool subset = !L.Bones.empty();
    auto sample = [&](const Play& p, Pose& into) {
        if (subset) p.Clip->SampleBones(p.Clip->Meta().Wrap(p.Now), into, L.Bones);
        else p.Clip->Sample(p.Clip->Meta().Wrap(p.Now), into);
    };
    if (L.PlayCount == 1) {
        sample(L.Plays[0], L.Target);
        return;
    }
    const Pose* poses[4];
    float weights[4];
    for (int k = 0; k < L.PlayCount; ++k) {
        sample(L.Plays[k], L.Samples[k]);
        poses[k] = &L.Samples[k];
        weights[k] = L.Plays[k].Weight;
    }
    if (subset) BlendPoses(poses, weights, L.PlayCount, L.Target, L.Bones);
    else BlendPoses(poses, weights, L.PlayCount, L.Target);
}

void AnimGraphInstance::Advance(int li, float dt, const AnimParams& params) {
    LayerRt& L = m_Layers[(size_t)li];
    const AnimLayerDef& ld = m_Def->Layers[(size_t)li];
    L.EmittedCount = 0;
    dt = std::max(0.0f, dt);

    // Time moves on in the current state (or transition clip); its events fire.
    BuildPlays(li, dt, params, true);
    L.StateTime += dt;
    for (int k = 0; k < L.PlayCount; ++k)
        if (L.PlayCount == 1 || L.Plays[k].Weight >= m_Def->EventWeightThreshold) EmitEvents(li, L.Plays[k]);

    // A transition clip that has played out hands over to its state.
    if (L.Override && L.LeadEnded) {
        const ClipSource* clip = L.Override;
        const float at = L.OverrideTime;
        L.Override = nullptr;
        PlaceTime(li, clip, at, L.OverrideMatchFoot);
        StartBlend(L, L.OverrideBlendOut);
        BuildPlays(li, 0.0f, params, false);
    }

    // The first transition whose conditions hold.
    for (size_t ti = 0; ti < ld.Transitions.size(); ++ti) {
        const AnimTransitionDef& t = ld.Transitions[ti];
        if (t.From >= 0 && t.From != L.State) continue;
        if (t.From < 0 && t.To == L.State) continue;
        if (!CheckConditions(t, L, params)) continue;
        if (t.Kind == TransitionKind::WaitForEnd) {
            const bool ended = L.LeadLoops ? L.LeadEnded : (L.PlayCount == 0 || L.NormalizedTime >= t.ExitTime - 1e-4f);
            if (!ended) continue;
        }
        const ClipSource* fromClip = L.Lead >= 0 ? L.Plays[L.Lead].Clip : nullptr;
        const float fromTime = L.Lead >= 0 ? L.Plays[L.Lead].Now : 0.0f;
        if (t.Kind == TransitionKind::Clip) {
            const int choice = PickTransitionClip(li, (int)ti, params);
            const ClipSource* pick = choice >= 0 ? m_TransitionClips[(size_t)li][ti][(size_t)choice] : nullptr;
            // A reverse cut in (MatchReverse): how far the playing one had got, before EnterState clears it.
            const float cutAt = t.MatchReverse && L.Override && L.OverrideReverse && L.Override->Meta().Length > 1e-4f
                                    ? std::clamp(L.OverrideTime / L.Override->Meta().Length, 0.0f, 1.0f)
                                    : -1.0f;
            EnterState(li, t.To, fromClip, fromTime, false);
            if (pick) {
                const ClipMeta& pm = pick->Meta();
                float start = std::min(t.Clips[(size_t)choice].Start, pm.Length);
                if (t.MatchSpeed) start = std::max(start, pm.SpeedMatchTime(params.Speed));
                if (t.MatchDistance) start = std::max(start, pm.DistanceMatchTime(params.StopDistance));
                if (cutAt >= 0.0f) start = std::max(start, (1.0f - cutAt) * pm.Length);
                L.Override = pick;
                L.OverrideTime = start;
                L.OverrideMatchDistance = t.MatchDistance;
                L.OverrideReverse = t.MatchReverse;
                L.OverrideBlendOut = t.BlendOut;
                L.OverrideMatchFoot = t.MatchFoot;
            } else {
                PlaceTime(li, fromClip, fromTime, t.MatchFoot);
            }
        } else {
            EnterState(li, t.To, fromClip, fromTime, t.MatchFoot);
        }
        StartBlend(L, t.Duration);
        L.FadeTime = t.LayerFade;
        BuildPlays(li, 0.0f, params, false);
        break;
    }

    // Layer fade: in while something plays, out over an empty state.
    const bool active = L.Override || !ld.States[(size_t)L.State].Empty;
    const bool own = L.FadeTime > 0.0f && !LayerFadeOff();
    if (li == 0) L.Fade = 1.0f;
    else if (active) L.Fade = std::min(1.0f, L.Fade + dt / std::max(1e-4f, own ? L.FadeTime : ld.FadeIn));
    else L.Fade = std::max(0.0f, L.Fade - dt / std::max(1e-4f, own ? L.FadeTime : ld.FadeOut));

    if (L.RefBlend < 1.0f) L.RefBlend = L.RefBlendTime > 0.0f ? std::min(1.0f, L.RefBlend + dt / L.RefBlendTime) : 1.0f;
    SampleLayer(li);
    L.Inert.Update(dt, L.Target, L.Out);
    std::swap(L.Prev2, L.Prev);
    L.Prev = L.Out;
    if (dt > 0.0f) L.LastDt = dt;
    if (L.Shown < 2) ++L.Shown;
}

void AnimGraphInstance::Update(float dt, const AnimParams& params, Pose& out) {
    m_Events.clear();
    if (!m_Def || !m_Skel) return;
    for (int li = 0; li < (int)m_Layers.size(); ++li) Advance(li, dt, params);

    // Compose the layers.
    const LayerRt& base = m_Layers[0];
    out = base.Out;
    for (size_t li = 1; li < m_Layers.size(); ++li) {
        const float w = LayerWeight((int)li);
        if (w <= 1e-4f) continue;
        LayerRt& L = m_Layers[li];
        const AnimLayerDef& ld = m_Def->Layers[li];
        const BoneMask* mask = ld.Mask >= 0 ? &m_Masks[(size_t)ld.Mask] : nullptr;
        const StateRt& st = m_States[li][(size_t)L.RefState];
        const bool subset = !L.Bones.empty();
        const Pose* refp = st.HaveRef ? &st.RefPose : &m_Skel->Bind;
        const std::vector<glm::quat>* refModel = &st.RefModel;
        float addScale = ld.States[(size_t)L.RefState].AdditiveScale;
        // Through a transition between two references: the one before eased into this one (see RefBlend).
        if (L.RefBlend < 1.0f && L.PrevRef >= 0 && L.PrevRef != L.RefState && st.HaveRef &&
            m_States[li][(size_t)L.PrevRef].HaveRef && (ld.Blend == LayerBlend::Additive || ld.Blend == LayerBlend::MeshAdditive)) {
            const StateRt& was = m_States[li][(size_t)L.PrevRef];
            const float s = Smooth01(L.RefBlend);
            addScale = glm::mix(ld.States[(size_t)L.PrevRef].AdditiveScale, addScale, s);
            const size_t nb = st.RefPose.size();
            auto each = [&](auto&& fn) {
                if (subset) for (int b : L.Bones) fn((size_t)b);
                else for (size_t b = 0; b < nb; ++b) fn(b);
            };
            if (ld.Blend == LayerBlend::Additive && was.RefPose.size() == nb) {
                L.RefMix.resize(nb);
                each([&](size_t b) {
                    const LocalTRS &a = was.RefPose[b], &z = st.RefPose[b];
                    LocalTRS& m = L.RefMix[b];
                    m.T = glm::mix(a.T, z.T, s);
                    m.R = glm::normalize(glm::slerp(a.R, glm::dot(a.R, z.R) < 0.0f ? -z.R : z.R, s));
                    m.S = glm::mix(a.S, z.S, s);
                });
                refp = &L.RefMix;
            } else if (ld.Blend == LayerBlend::MeshAdditive && was.RefModel.size() == st.RefModel.size()) {
                L.RefModelMix.resize(st.RefModel.size());
                const size_t nm = st.RefModel.size();
                auto eachM = [&](auto&& fn) {
                    if (subset) { for (int b : L.Bones) if ((size_t)b < nm) fn((size_t)b); }
                    else for (size_t b = 0; b < nm; ++b) fn(b);
                };
                eachM([&](size_t b) {
                    const glm::quat a = was.RefModel[b], z = st.RefModel[b];
                    L.RefModelMix[b] = glm::normalize(glm::slerp(a, glm::dot(a, z) < 0.0f ? -z : z, s));
                });
                refModel = &L.RefModelMix;
            }
        }
        const Pose& ref = *refp;
        switch (ld.Blend) {
        case LayerBlend::Override:
            BlendMasked(out, L.Out, mask, w);
            break;
        case LayerBlend::MeshOverride:
            BlendMaskedMeshSpace(*m_Skel, out, L.Out, mask, w, m_ScratchA, m_ScratchB);
            break;
        case LayerBlend::Additive: {
            // The state's strength: the last one that played (held through the fade out, as its reference is).
            // (capture tuning: TARTARUS_ANIM_TUNE addscale=0, every additive at its clip's own strength, for a before)
            static const bool noScale = Env::Str(Env::Var::AnimTune).find("addscale=0") != std::string::npos;
            const float aw = w * (noScale ? 1.0f : addScale);
            if (subset) {
                MakeAdditive(L.Out, ref, L.Delta, L.Bones);
                ApplyAdditive(out, L.Delta, mask, aw, L.Bones);
            } else {
                MakeAdditive(L.Out, ref, L.Delta);
                ApplyAdditive(out, L.Delta, mask, aw);
            }
            break;
        }
        case LayerBlend::MeshAdditive:
            if (!st.HaveRef) break;
            if (subset) MakeMeshSpaceAdditiveFromRef(*m_Skel, L.Out, *refModel, L.DeltaModel, L.Bones);
            else MakeMeshSpaceAdditiveFromRef(*m_Skel, L.Out, *refModel, L.DeltaModel);
            ApplyMeshSpaceAdditive(*m_Skel, out, L.DeltaModel, mask, w, m_ScratchA, m_ScratchB);
            break;
        }
    }

    // Carried bones: the relation each override layer's clips give it, blended as the layers blend, then re-placed off
    // the composed pose's hand (which the additive layers have moved).
    if (!m_Carry.empty()) {
        for (CarryRt& c : m_Carry) {
            c.Rel = CarryRelationIn(base.Out, c);
            for (size_t li = 1; li < m_Layers.size(); ++li) {
                const AnimLayerDef& ld = m_Def->Layers[li];
                if (ld.Blend != LayerBlend::Override) continue;
                float w = LayerWeight((int)li);
                if (ld.Mask >= 0) w *= m_Masks[(size_t)ld.Mask].At(c.Bone);
                if (w <= 1e-4f) continue;
                const glm::mat4 r = CarryRelationIn(m_Layers[li].Out, c);
                const glm::quat q = glm::slerp(Rotation(c.Rel), Rotation(r), w);
                const glm::vec3 t = glm::mix(glm::vec3(c.Rel[3]), glm::vec3(r[3]), w);
                c.Rel = glm::mat4_cast(q);
                c.Rel[3] = glm::vec4(t, 1.0f);
            }
        }
        LocalToModel(*m_Skel, out, m_CarryGlobals);
        ApplyCarries(out, m_CarryGlobals);
    }

    // What the IK stage reads: the locomotion clips' foot contacts, the left hand's IK weight, the stride warp.
    for (int f = 0; f < 2; ++f) {
        float c = 0.0f;
        for (int k = 0; k < base.PlayCount; ++k) {
            const Play& p = base.Plays[k];
            if (p.Clip && p.Clip->Meta().InContact(f, p.Now)) c += p.Weight;
        }
        m_Contact[f] = std::clamp(c, 0.0f, 1.0f);
    }
    auto handIK = [](const LayerRt& L, float fallback) {
        if (L.PlayCount == 0) return fallback;
        float v = 0.0f, w = 0.0f;
        for (int k = 0; k < L.PlayCount; ++k) {
            const Play& p = L.Plays[k];
            if (!p.Clip) continue;
            v += p.Weight * p.Clip->Meta().LeftHandIKAt(p.Now);
            w += p.Weight;
        }
        return w > 0.0f ? v / w : fallback;
    };
    m_LeftHandIK = handIK(base, 1.0f);
    for (size_t li = 1; li < m_Layers.size(); ++li)
        if (m_Def->Layers[li].Blend == LayerBlend::Override || m_Def->Layers[li].Blend == LayerBlend::MeshOverride)
            m_LeftHandIK += (handIK(m_Layers[li], m_LeftHandIK) - m_LeftHandIK) * LayerWeight((int)li);
    m_StrideWarp = base.StrideWarp;
}

glm::mat4 AnimGraphInstance::CarryRelationIn(const Pose& pose, const CarryRt& c) const {
    // Up each chain to the root (no full pose conversion: two short chains).
    auto model = [&](int b) {
        glm::mat4 m(1.0f);
        for (int i = b; i >= 0; i = m_Skel->Parents[(size_t)i]) m = pose[(size_t)i].ToMatrix() * m;
        return m;
    };
    return glm::inverse(model(c.With)) * model(c.Bone);
}

void AnimGraphInstance::ApplyCarries(Pose& pose, std::vector<glm::mat4>& globals) const {
    for (const CarryRt& c : m_Carry) {
        globals[(size_t)c.Bone] = globals[(size_t)c.With] * c.Rel;
        ModelToLocalChain(*m_Skel, globals, &c.Bone, 1, pose);
        // Anything below the carried bone follows it.
        for (int b = c.Bone + 1; b < m_Skel->Count(); ++b) {
            const int p = m_Skel->Parents[(size_t)b];
            if (p >= 0 && m_Skel->IsInSubtree(p, c.Bone)) globals[(size_t)b] = globals[(size_t)p] * pose[(size_t)b].ToMatrix();
        }
    }
}

} // namespace Anim
