// The animation debug overlay's drawing (AnimDebug::Session::Draw): over the Game view's image, a band of timelines and
// graphs along the bottom (the clip, each foot, the bounce) over the last kWindow seconds, and a column of readings on the
// right (the take, jumps a second, a flicker, the step rhythm, stance and slide). Dark panels, white text, the left foot
// cyan and the right orange throughout; sized off the view's height (text 1.5% of it, 12-20 px: the band about a fifth
// of a 1080p view).
#include "AnimDebugSession.h"

#include "FirstPersonJankMeter.h"
#include "MotionMatching/MotionFeatures.h"
#include "MotionMatching/MotionMatcher.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace AnimDebug {

namespace {

const ImU32 kPanel = IM_COL32(4, 6, 8, 196);
const ImU32 kRule = IM_COL32(60, 64, 66, 255);
const ImU32 kText = IM_COL32(230, 232, 230, 255);
const ImU32 kDim = IM_COL32(150, 154, 150, 255);
const ImU32 kFoot[2] = {IM_COL32(64, 210, 255, 255), IM_COL32(255, 150, 40, 255)}; // left cyan, right orange
const ImU32 kBad = IM_COL32(255, 70, 70, 255);
const ImU32 kWarn = IM_COL32(255, 214, 64, 255);
const ImU32 kJump = IM_COL32(255, 255, 255, 235);

ImU32 WithAlpha(ImU32 c, float a) { return (c & 0x00FFFFFFu) | ((ImU32)std::clamp((int)(a * 255.0f), 0, 255) << IM_COL32_A_SHIFT); }

// A take's colour: hues a golden-ratio step apart, so neighbouring take ids differ.
ImU32 ClipColor(int clip) {
    if (clip < 0) return IM_COL32(70, 70, 70, 255);
    float h = std::fmod((float)clip * 0.61803398875f, 1.0f), r, g, b;
    ImGui::ColorConvertHSVtoRGB(h, 0.55f, 0.85f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// The search cause's one-letter tag on a jump (MotionMatcher::Cause).
char CauseLetter(int c) {
    switch (c) {
    case MotionMatcher::CauseStart: return 'S';
    case MotionMatcher::CauseTimer: return 't';
    case MotionMatcher::CauseVelocity: return 'V';
    case MotionMatcher::CauseFacing: return 'F';
    case MotionMatcher::CauseFilter: return 'f';
    case MotionMatcher::CauseTakeEnd: return 'E';
    case MotionMatcher::CauseNoSearch: return 'N';
    case MotionMatcher::CauseExcluded: return 'X';
    case MotionMatcher::CauseRefused: return 'R';
    case MotionMatcher::CauseIdleRefit: return 'I';
    case MotionMatcher::CauseForced: return '!';
    default: return '?';
    }
}

struct Painter {
    ImDrawList* Dl;
    ImFont* Font;
    float Px; // the text size
    void Text(ImVec2 p, ImU32 c, const std::string& s, float scale = 1.0f) const {
        Dl->AddText(Font, Px * scale, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 200), s.c_str());
        Dl->AddText(Font, Px * scale, p, c, s.c_str());
    }
    float Width(const std::string& s, float scale = 1.0f) const { return Font->CalcTextSizeA(Px * scale, 1e9f, 0.0f, s.c_str()).x; }
    // `s` cut to fit `w` (an ellipsis when cut).
    std::string Fit(std::string s, float w, float scale = 1.0f) const {
        if (Width(s, scale) <= w) return s;
        while (s.size() > 1 && Width(s + "...", scale) > w) s.pop_back();
        return s + "...";
    }
};

std::string Fmt(const char* f, double a) { char b[64]; std::snprintf(b, sizeof(b), f, a); return b; }
std::string Fmt(const char* f, double a, double b2) { char b[96]; std::snprintf(b, sizeof(b), f, a, b2); return b; }

} // namespace

void Session::DrawOverlay(ImVec2 min, ImVec2 max) const {
    if (!m_Overlay) return;
    const float W = max.x - min.x, H = max.y - min.y;
    if (W < 200.0f || H < 150.0f) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->PushClipRect(min, max, true);
    const Painter P{dl, ImGui::GetFont(), std::clamp(H * 0.015f, 12.0f, 20.0f)};
    const float px = P.Px, pad = px * 0.5f;

    // The header: what this is, the keys, the camera, the legend.
    {
        const std::string head = std::string("ANIM DEBUG   F10 hide   Shift+F10 camera: ") + CamModeName(m_Cam);
        const float hw = P.Width(head) + pad * 2.0f;
        dl->AddRectFilled(ImVec2(min.x + pad, min.y + pad), ImVec2(min.x + pad + hw, min.y + pad + px * 2.6f), kPanel, px * 0.25f);
        P.Text(ImVec2(min.x + pad * 2, min.y + pad * 1.4f), kText, head);
        float x = min.x + pad * 2, y = min.y + pad * 1.4f + px * 1.2f;
        auto key = [&](ImU32 c, const char* label) {
            dl->AddRectFilled(ImVec2(x, y + px * 0.2f), ImVec2(x + px * 0.7f, y + px * 0.9f), c);
            x += px * 0.9f;
            P.Text(ImVec2(x, y), kDim, label, 0.85f);
            x += P.Width(label, 0.85f) + px * 0.8f;
        };
        key(kFoot[0], "left foot");
        key(kFoot[1], "right foot");
        key(kBad, "slide / jank");
        key(kJump, "clip jump");
    }
    if (Scrubbing()) { // the rewind's keys: under the header in third person, in the bottom corner in first (the band is on top)
        const std::string keys = "PAUSED   Left / Right frame   Shift 10   Home / End   drag the timeline" +
                                 std::string(ThirdPerson() ? "   right-drag orbit" : "") +
                                 (CursorHasPose() || m_Back == 0 ? "" : "   (no pose here: the overlay was off)");
        const float kw = P.Width(keys, 0.8f) + pad * 2.0f;
        const float ky = m_Cam == CamMode::FirstPerson ? max.y - pad - px * 1.3f : min.y + pad * 1.6f + px * 2.6f;
        dl->AddRectFilled(ImVec2(min.x + pad, ky), ImVec2(min.x + pad + kw, ky + px * 1.3f), kPanel, px * 0.25f);
        P.Text(ImVec2(min.x + pad * 2, ky + px * 0.2f), kWarn, keys, 0.8f);
    }

    if (m_Rec.Empty()) {
        P.Text(ImVec2(min.x + pad * 2, min.y + px * 3.6f), kWarn, m_HaveBody ? "Recording..." : "No first-person body in this scene");
        dl->PopClipRect();
        return;
    }

    // Live, the window ends at the newest frame; rewound, it holds the cursor (ScrubViewEnd) and the readings are the
    // cursor's frame and the window round it.
    const bool scrub = Scrubbing();
    const std::size_t cursor = Cursor();
    const std::size_t last = scrub ? std::max(FrameAt(m_Rec, m_ViewEnd), cursor) : m_Rec.Size() - 1;
    const std::size_t first = m_Rec.FirstWithin(last, kWindow);
    const Frame& now = m_Rec.At(scrub ? cursor : last);
    const float t1 = m_Rec.At(last).Time, t0 = t1 - kWindow;

    // The band: along the bottom in third person - label column, timelines; the readings column on the right. In first
    // person it is compact and at the top, under the header (the clip, the feet, the pelvis and the eye only), so the hands
    // and the gun at the bottom of the view stay in sight.
    const bool compact = m_Cam == CamMode::FirstPerson;
    const float colW = std::min(px * 17.0f, W * 0.28f);
    const float labelW = px * 4.6f;
    const float rowH = px * 1.1f, graphH = compact ? px * 1.6f : px * 2.0f, gap = px * 0.3f;
    const int graphs = compact ? 2 : (now.Flags & kArmed) ? 4 : 3;
    const float bandH = pad * 2 + rowH * 3 + gap * 3 + graphH * graphs + gap * (graphs - 1);
    const float bandTop = compact ? min.y + pad * 2 + px * 2.6f : max.y - pad - bandH;
    const ImVec2 bandMin(min.x + pad, bandTop), bandMax(max.x - pad * 2 - colW, bandTop + bandH);
    dl->AddRectFilled(bandMin, bandMax, kPanel, px * 0.25f);
    const float x0 = bandMin.x + pad + labelW, x1 = bandMax.x - pad;
    auto tx = [&](float t) { return x0 + (t - t0) / kWindow * (x1 - x0); };
    m_TlX0 = x0;
    m_TlX1 = x1;
    m_TlY0 = bandMin.y;
    m_TlY1 = bandMax.y;
    m_TlT0 = t0;
    float y = bandMin.y + pad;

    // Seconds ticks.
    for (int s = 1; s < (int)kWindow; ++s) {
        const float x = tx(t1 - (float)s);
        dl->AddLine(ImVec2(x, bandMin.y + pad * 0.5f), ImVec2(x, bandMax.y - pad * 0.5f), IM_COL32(255, 255, 255, 22));
    }

    // A frame's left edge on the timeline (the window's first frame: one step back).
    auto xFrom = [&](std::size_t i) { return tx(i == first ? m_Rec.At(i).Time - m_Rec.At(i).Dt : m_Rec.At(i - 1).Time); };

    // The clip: one colour per take (a rect per run of one take), a white tick at each jump with its cause.
    P.Text(ImVec2(bandMin.x + pad, y), kText, "CLIP", 0.9f);
    for (std::size_t i = first; i <= last;) {
        std::size_t j = i;
        while (j < last && m_Rec.At(j + 1).Clip == m_Rec.At(i).Clip) ++j;
        dl->AddRectFilled(ImVec2(xFrom(i), y + rowH * 0.1f), ImVec2(std::max(tx(m_Rec.At(j).Time), xFrom(i) + 1.0f), y + rowH * 0.9f),
                          ClipColor(m_Rec.At(i).Clip));
        i = j + 1;
    }
    for (std::size_t i = first; i <= last; ++i) {
        const Frame& f = m_Rec.At(i);
        if (!(f.Flags & kJumped)) continue;
        const float x = tx(f.Time);
        dl->AddLine(ImVec2(x, y - rowH * 0.05f), ImVec2(x, y + rowH * 1.05f), kJump, std::max(2.0f, px * 0.12f));
        if (f.Cause >= 0) P.Text(ImVec2(x + 2.0f, y - rowH * 0.05f), kJump, std::string(1, CauseLetter(f.Cause)), 0.75f);
    }
    y += rowH + gap;

    // Both feet off the ground in a walk (WalkFlights): a red block across both foot rows.
    const Flights flights = WalkFlights(m_Rec, first, last);
    for (const auto& [a, b] : flights.Spans)
        dl->AddRectFilled(ImVec2(tx(a), y), ImVec2(std::max(tx(b), tx(a) + 2.0f), y + rowH * 2.0f + gap), WithAlpha(kBad, 0.55f));
    // Each foot: a bar while planted (solid while the foot lock holds it, faint while not; a rect per run), red where it has
    // slid over 2 cm since it settled; a re-plant (down again without a swing) gets a red tick over its bar.
    std::vector<Step> replants;
    const std::vector<Step> steps = Steps(m_Rec, m_Rec.FirstWithin(last, Recorder::kSeconds), last, &replants);
    for (int s = 0; s < 2; ++s) {
        P.Text(ImVec2(bandMin.x + pad, y), kFoot[s], s == 0 ? "L FOOT" : "R FOOT", 0.9f);
        dl->AddLine(ImVec2(x0, y + rowH * 0.5f), ImVec2(x1, y + rowH * 0.5f), kRule);
        auto lockStep = [&](std::size_t i) { return (int)std::lround(m_Rec.At(i).Lock[s] * 10.0f); };
        for (std::size_t i = first; i <= last;) {
            const bool planted = m_Rec.At(i).Planted(s), sliding = planted && m_Rec.At(i).Slide[s] > 0.02f;
            const int lock = lockStep(i);
            std::size_t j = i;
            while (j < last && m_Rec.At(j + 1).Planted(s) == planted && (!planted || lockStep(j + 1) == lock) &&
                   (planted && m_Rec.At(j + 1).Slide[s] > 0.02f) == sliding)
                ++j;
            if (planted) {
                const float xa = xFrom(i), xb = std::max(tx(m_Rec.At(j).Time), xa + 1.0f);
                dl->AddRectFilled(ImVec2(xa, y + rowH * 0.1f), ImVec2(xb, y + rowH * 0.9f), WithAlpha(kFoot[s], 0.35f + 0.065f * (float)lock));
                if (sliding) dl->AddRectFilled(ImVec2(xa, y + rowH * 0.62f), ImVec2(xb, y + rowH * 0.9f), kBad);
            }
            i = j + 1;
        }
        for (const Step& rp : replants)
            if (rp.Side == s && rp.Time >= t0)
                dl->AddRectFilled(ImVec2(tx(rp.Time) - 2.0f, y - gap * 0.5f), ImVec2(tx(rp.Time) + 2.0f, y + rowH + gap * 0.5f), kBad);
        y += rowH + gap;
    }

    // The graphs. Each series is scaled to its own range over the window (two heights 10 cm apart would flatten each other's
    // bob), its range printed under the name in its colour; `shared` scales them together (the grip gaps, all from 0).
    struct Series { float Frame::*Field; float (Frame::*Pair)[2]; int Side; ImU32 Color; };
    std::vector<ImVec2> pts;
    pts.reserve(last - first + 1);
    auto graph = [&](const char* label, const char* unit, float scale, bool shared, std::initializer_list<Series> series) {
        const ImVec2 g0(x0, y), g1(x1, y + graphH);
        dl->AddRect(g0, g1, kRule);
        auto value = [&](const Frame& f, const Series& sr) { return (sr.Field ? f.*sr.Field : (f.*sr.Pair)[sr.Side]) * scale; };
        auto range = [&](const Series* only, float& lo, float& hi) {
            lo = 1e9f;
            hi = -1e9f;
            for (std::size_t i = first; i <= last; ++i)
                for (const Series& sr : series) {
                    if (only && &sr != only) continue;
                    const float v = value(m_Rec.At(i), sr);
                    if (v <= -999.0f) continue; // (a -1 "none", in mm)
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            if (hi < lo) { lo = 0.0f; hi = 1.0f; }
        };
        float sharedLo = 0.0f, sharedHi = 1.0f;
        if (shared) range(nullptr, sharedLo, sharedHi);
        P.Text(ImVec2(bandMin.x + pad, y), kText, label, 0.9f);
        float ly = y + px * 1.0f;
        for (const Series& sr : series) {
            float lo = sharedLo, hi = sharedHi;
            if (!shared) range(&sr, lo, hi);
            const float span = std::max(hi - lo, 1e-3f);
            pts.clear();
            auto flush = [&] {
                if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), sr.Color, ImDrawFlags_None, std::max(1.5f, px * 0.09f));
                pts.clear();
            };
            for (std::size_t i = first; i <= last; ++i) {
                const Frame& f = m_Rec.At(i);
                const float v = value(f, sr);
                if (v <= -999.0f) { flush(); continue; }
                pts.push_back(ImVec2(tx(f.Time), g1.y - (v - lo) / span * (graphH - 4.0f) - 2.0f));
            }
            flush();
            if ((!shared && !(compact && &sr != series.begin())) || (shared && &sr == series.begin())) { // (compact: the first range only)
                P.Text(ImVec2(bandMin.x + pad, ly), shared ? kDim : sr.Color, Fmt(span < 10.0f ? "%.1f" : "%.0f", span) + " " + unit, 0.7f);
                ly += px * 0.8f;
            }
        }
        y += graphH + gap;
    };
    const ImU32 white = kText, yellow = kWarn;
    graph("PELVIS", "mm", 1000.0f, false, {{&Frame::PelvisHeight, nullptr, 0, white}});
    graph("EYE", "mm", 1000.0f, false, {{&Frame::EyeHeight, nullptr, 0, white}, {&Frame::HeadHeight, nullptr, 0, WithAlpha(yellow, 0.8f)}});
    if (!compact) graph("CHEST", "deg", 1.0f, false, {{&Frame::ChestPitchDeg, nullptr, 0, white}, {&Frame::ChestRollDeg, nullptr, 0, WithAlpha(yellow, 0.8f)}});
    if (!compact && (now.Flags & kArmed))
        graph("GRIP", "mm", 1000.0f, true, {{nullptr, &Frame::HandGap, 0, kFoot[0]}, {nullptr, &Frame::HandGap, 1, kFoot[1]},
                                      {nullptr, &Frame::TwinHandGap, 0, WithAlpha(kFoot[0], 0.5f)},
                                      {nullptr, &Frame::TwinHandGap, 1, WithAlpha(kFoot[1], 0.5f)}});
    // The jank meter's flags: a red tick along the band's foot.
    for (std::size_t i = first; i <= last; ++i)
        if (m_Rec.At(i).Jank) {
            const float x = tx(m_Rec.At(i).Time);
            dl->AddRectFilled(ImVec2(x - 1.5f, bandMax.y - pad * 0.9f), ImVec2(x + 1.5f, bandMax.y - pad * 0.2f), kBad);
        }

    // Rewound: the cursor, a line down the whole band, and how far back it is.
    if (scrub) {
        const float x = tx(now.Time);
        dl->AddLine(ImVec2(x, bandMin.y + pad * 0.3f), ImVec2(x, bandMax.y - pad * 0.3f), kWarn, std::max(2.0f, px * 0.1f));
        const std::string tag = Fmt("%.2f s", now.Time - m_Rec.Latest().Time);
        const float tw = P.Width(tag, 0.75f);
        const float lx = std::clamp(x - tw * 0.5f, bandMin.x, bandMax.x - tw);
        dl->AddRectFilled(ImVec2(lx - 3.0f, bandMin.y - px * 1.0f), ImVec2(lx + tw + 3.0f, bandMin.y - px * 0.05f), kPanel, px * 0.15f);
        P.Text(ImVec2(lx, bandMin.y - px * 0.98f), kWarn, tag, 0.75f);
    }

    // The readings column.
    // (At the bottom it is as tall as its readings need - ~18 lines' worth - or the band, whichever is taller: unarmed, the
    // band has no grip graph.)
    const ImVec2 cMin(max.x - pad - colW, compact ? bandMin.y : std::min(bandMin.y, max.y - pad - px * 18.5f)),
                 cMax(max.x - pad, compact ? bandMax.y : max.y - pad);
    dl->AddRectFilled(cMin, cMax, kPanel, px * 0.25f);
    float cy = cMin.y + pad;
    const float cx = cMin.x + pad, cw = colW - pad * 2;
    auto line = [&](ImU32 c, const std::string& s, float scale = 0.9f) { P.Text(ImVec2(cx, cy), c, P.Fit(s, cw, scale), scale); cy += px * scale * 1.25f; };
    if (now.Flags & kMm) {
        line(kText, ClipName(now.Clip).empty() ? std::string("take ") + std::to_string(now.Clip) : ClipName(now.Clip), 0.85f);
        if (!compact) line(kDim, Fmt("frame %.0f", now.MmFrame) + "  " + MotionLabel::StyleName(now.Style) + " / " + MotionLabel::GaitName(now.Gait), 0.8f);
    } else {
        line(kDim, "not motion matched");
    }
    const float jps = JumpsPerSecond(m_Rec, first, last);
    line(jps > 2.3f ? kBad : kText, Fmt("jumps %.1f/s", jps) + Fmt("   speed %.2f m/s", now.Speed));
    const Flicker fl = FindFlicker(m_Rec, first, last);
    if (fl.Returns >= 2) {
        line(kBad, "FLICKER x" + std::to_string(fl.Returns) + ":", 0.85f);
        line(kBad, "  " + ClipName(fl.A), 0.75f);
        line(kBad, "  " + ClipName(fl.B), 0.75f);
    } else if (!compact) {
        line(kDim, "no flicker");
    }
    if (!compact) cy += px * 0.2f;
    // The step rhythm (alternating steps), and the bars: each step's gap from the step before, coloured by the foot that came down.
    // UNEVEN when the two kinds of step differ (a limp: one foot quick, the other slow) or steps in the window are short
    // (FindShortSteps: a shuffle of half-length steps, even on both feet).
    const Rhythm rh = StepRhythm(steps);
    const float uneven = rh.Unevenness();
    std::vector<Interval> iv = StepGaps(steps, &m_Rec);
    const ShortSteps shorts = FindShortSteps(iv, t0);
    const bool bad = uneven > 1.25f || shorts.Count > 0 || shorts.Repeats > 0;
    line(bad ? kBad : kText, rh.Pairs >= 2 ? Fmt("steps L>R %.2f  R>L %.2f s", rh.LeftToRight, rh.RightToLeft) : std::string("steps: -"));
    if (shorts.Count || shorts.Repeats)
        line(kBad, "UNEVEN: " + (shorts.Count ? std::to_string(shorts.Count) + " short" + Fmt(" (%.2f m)", shorts.Shortest) : std::string()) +
                       (shorts.Count && shorts.Repeats ? ", " : "") +
                       (shorts.Repeats ? std::to_string(shorts.Repeats) + " double" : std::string()), 0.85f);
    else if (rh.Pairs >= 2 && (uneven > 1.25f || !compact))
        line(uneven > 1.25f ? kBad : kDim, uneven > 1.25f ? Fmt("UNEVEN x%.2f (a limp)", uneven) : Fmt("even x%.2f", uneven), 0.8f);
    // Both feet off the ground in a walk, and feet put down again without a step (WalkFlights, Steps' re-plants), in the
    // timelines' window.
    int replantsShown = 0;
    for (const Step& rp : replants) replantsShown += rp.Time >= t0 ? 1 : 0;
    if (flights.Count)
        line(kBad, "WALK FLIGHT x" + std::to_string(flights.Count) + Fmt(", longest %.2f s", flights.Longest), 0.85f);
    else if (!compact)
        line(kDim, "no walk flight", 0.8f);
    if (replantsShown) line(kBad, "RE-PLANTS x" + std::to_string(replantsShown) + " (down again, no step)", 0.85f);
    if (!compact) {
        if (iv.size() > 10) iv.erase(iv.begin(), iv.end() - 10);
        const float bh = px * 2.2f, bw = cw / 10.0f;
        float longest = 0.05f;
        for (const Interval& v : iv) longest = std::max(longest, v.Seconds);
        for (std::size_t k = 0; k < iv.size(); ++k) {
            const float h = iv[k].Seconds / longest * bh, bx = cx + (float)k * bw;
            dl->AddRectFilled(ImVec2(bx + 1.0f, cy + bh - h), ImVec2(bx + bw - 2.0f, cy + bh), kFoot[iv[k].From]);
            if (iv[k].Speed >= kShortStepSpeed && iv[k].Meters < kShortStep) // a short step: outlined red
                dl->AddRect(ImVec2(bx + 1.0f, cy + bh - h), ImVec2(bx + bw - 2.0f, cy + bh), kBad, 0.0f, 0, std::max(2.0f, px * 0.12f));
            if (iv[k].Repeat) // a double step: a red dot over it
                dl->AddCircleFilled(ImVec2(bx + bw * 0.5f - 0.5f, cy + bh - h - px * 0.3f), px * 0.18f, kBad);
        }
        dl->AddLine(ImVec2(cx, cy + bh), ImVec2(cx + cw, cy + bh), kRule);
        cy += bh + px * 0.35f;
    }
    int side = -1;
    const float slide = WorstSlide(m_Rec, first, last, &side);
    line(slide > 0.05f ? kBad : (slide > 0.02f ? kWarn : kText),
         Fmt("slide worst %.1f cm", slide * 100.0) + (side < 0 ? "" : side == 0 ? " (L)" : " (R)"));
    float meter = 0.0f;
    for (std::size_t i = first; i <= last; ++i) meter = std::max(meter, m_Rec.At(i).MeterDrift);
    if (compact) { dl->PopClipRect(); return; }
    line(meter > 0.05f ? kBad : kDim, Fmt("slide meter (plants) %.1f cm", meter * 100.0), 0.8f);
    line(kText, Fmt("stance %.0f cm", now.StanceWidth * 100.0) + "   lock " + (now.Lock[0] > 0.5f ? "L" : "-") + (now.Lock[1] > 0.5f ? "R" : "-"), 0.85f);
    line(kDim, Fmt("foot IK %.2f", now.FootWeight) + ((now.Flags & kArmed) ? "   armed" : "   unarmed"), 0.8f);

    dl->PopClipRect();
}

} // namespace AnimDebug
