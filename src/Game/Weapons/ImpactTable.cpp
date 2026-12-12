#include "ImpactTable.h"

#include "Core/Paths.h"
#include "Log.h"

#include <json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
using S = PhysicalSurface;
constexpr const char* kProceduralHole = "assets/Decals/Runtime/DA_BulletHole.decal";

// Where a surface without an entry of its own looks (before Concrete, the last resort).
PhysicalSurface BuiltinFallback(S s) {
    switch (s) {
    case S::Plaster: case S::Tiles: case S::Bricks: case S::Asphalt: return S::Concrete;
    case S::Plywood: case S::Bark: return S::Wood;
    case S::Grass: case S::Mud: case S::Sand: return S::Dirt;
    case S::SheetMetal: return S::Metal;
    case S::Plastic: case S::Fabric: return S::Wood;
    default: return S::Concrete;
    }
}

double Now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::int64_t Stamp(const std::string& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(fs::u8path(path), ec);
    return ec ? -1 : (std::int64_t)t.time_since_epoch().count();
}

struct Reader {
    std::string Where;
    std::string* Errors;
    void Warn(const std::string& key, const std::string& why) const {
        if (Errors) *Errors += Where + "." + key + ": " + why + "\n";
    }
    void Num(const json& o, const char* k, float& v, float lo, float hi) const {
        auto it = o.find(k);
        if (it == o.end()) return;
        if (!it->is_number()) return Warn(k, "not a number");
        const float x = it->get<float>();
        if (!std::isfinite(x)) return Warn(k, "not finite");
        v = std::clamp(x, lo, hi);
    }
    void Int(const json& o, const char* k, int& v, int lo, int hi) const {
        float f = (float)v;
        Num(o, k, f, (float)lo, (float)hi);
        v = (int)std::lround(f);
    }
    void Range(const json& o, const char* k, glm::vec2& v, float lo, float hi) const {
        auto it = o.find(k);
        if (it == o.end()) return;
        if (it->is_number()) { v = glm::vec2(std::clamp(it->get<float>(), lo, hi)); return; }
        if (!it->is_array() || it->size() != 2 || !(*it)[0].is_number() || !(*it)[1].is_number()) return Warn(k, "must be [min, max]");
        glm::vec2 r((*it)[0].get<float>(), (*it)[1].get<float>());
        if (!std::isfinite(r.x) || !std::isfinite(r.y)) return Warn(k, "not finite");
        r = glm::clamp(r, glm::vec2(lo), glm::vec2(hi));
        v = glm::vec2(std::min(r.x, r.y), std::max(r.x, r.y));
    }
    void Color(const json& o, const char* k, glm::vec3& v) const {
        auto it = o.find(k);
        if (it == o.end()) return;
        if (!it->is_array() || it->size() != 3) return Warn(k, "must be [r, g, b]");
        glm::vec3 c;
        for (int i = 0; i < 3; ++i) {
            if (!(*it)[i].is_number()) return Warn(k, "must be numbers");
            c[i] = std::clamp((*it)[i].get<float>(), 0.0f, 64.0f);
        }
        v = c;
    }
};

void Apply(const json& o, ImpactLook& l, const Reader& r) {
    if (auto d = o.find("decals"); d != o.end()) {
        if (!d->is_array()) r.Warn("decals", "must be an array of .decal paths");
        else {
            l.Decals.clear();
            for (const json& p : *d)
                if (p.is_string() && !p.get<std::string>().empty()) l.Decals.push_back(p.get<std::string>());
                else r.Warn("decals", "a path must be a string");
        }
    }
    r.Range(o, "decalSize", l.DecalSize, 0.005f, 2.0f);
    r.Num(o, "depth", l.Depth, 0.002f, 0.5f);
    r.Color(o, "tint", l.DecalTint);
    r.Int(o, "sortOrder", l.SortOrder, -1000, 1000);
    if (auto d = o.find("dust"); d != o.end() && d->is_object()) {
        r.Color(*d, "color", l.DustColor);
        r.Num(*d, "size", l.DustSize, 0.0f, 4.0f);
        r.Num(*d, "alpha", l.DustAlpha, 0.0f, 1.0f);
        r.Range(*d, "life", l.DustLife, 0.05f, 10.0f);
        r.Range(*d, "speed", l.DustSpeed, 0.0f, 20.0f);
        r.Int(*d, "count", l.DustCount, 0, 8);
        r.Num(*d, "rise", l.DustRise, -10.0f, 10.0f);
    }
    if (auto c = o.find("chips"); c != o.end() && c->is_object()) {
        r.Int(*c, "count", l.Chips, 0, 64);
        r.Color(*c, "color", l.ChipColor);
        r.Range(*c, "size", l.ChipSize, 0.0005f, 0.2f);
        r.Range(*c, "speed", l.ChipSpeed, 0.0f, 50.0f);
        r.Range(*c, "life", l.ChipLife, 0.05f, 10.0f);
        r.Num(*c, "spread", l.ChipSpread, 0.0f, 90.0f);
    }
    if (auto s = o.find("sparks"); s != o.end() && s->is_object()) {
        r.Int(*s, "count", l.Sparks, 0, 64);
        r.Range(*s, "speed", l.SparkSpeed, 0.0f, 50.0f);
        r.Color(*s, "color", l.SparkColor);
        r.Num(*s, "intensity", l.SparkIntensity, 0.0f, 100.0f);
    }
}
} // namespace

ImpactTable::ImpactTable() {
    // The old table's looks: the procedural hole everywhere it leaves one.
    for (size_t i = 0; i < m_Looks.size(); ++i) {
        ImpactLook& l = m_Looks[i];
        l.Decals = {kProceduralHole};
        l.DecalSize = glm::vec2(RefHoleRadius * 5.0f);
        l.Depth = 0.03f;
        m_Fallback[i] = BuiltinFallback((S)i);
    }
    ImpactLook& metal = m_Looks[(size_t)S::Metal];
    metal.DustColor = glm::vec3(0.35f); metal.ChipColor = glm::vec3(0.22f); metal.Chips = 2; metal.Sparks = 10;
    metal.DustSize = 0.10f; metal.DustAlpha = 0.3f; metal.ChipSize *= 0.6f;
    ImpactLook& wood = m_Looks[(size_t)S::Wood];
    wood.DustColor = glm::vec3(0.46f, 0.36f, 0.24f); wood.ChipColor = glm::vec3(0.42f, 0.30f, 0.18f); wood.Chips = 7;
    ImpactLook& dirt = m_Looks[(size_t)S::Dirt];
    dirt.DustColor = glm::vec3(0.30f, 0.24f, 0.17f); dirt.ChipColor = glm::vec3(0.18f, 0.14f, 0.10f); dirt.Chips = 8;
    dirt.DustSize = 0.28f; dirt.DustAlpha = 0.7f;
    ImpactLook& rock = m_Looks[(size_t)S::Rock];
    rock.DustColor = glm::vec3(0.50f, 0.48f, 0.45f); rock.ChipColor = glm::vec3(0.33f, 0.32f, 0.30f); rock.Sparks = 3;
    ImpactLook& glass = m_Looks[(size_t)S::Glass];
    glass.DustColor = glm::vec3(0.80f, 0.85f, 0.90f); glass.ChipColor = glm::vec3(0.70f, 0.78f, 0.82f); glass.Chips = 5;
    glass.DustAlpha = 0.25f; glass.DustSize = 0.10f;
    m_Looks[(size_t)S::Concrete].Sparks = 2;
    for (S s : {S::Metal, S::Wood, S::Dirt, S::Rock, S::Glass, S::Concrete}) m_Has[(size_t)s] = true;
    // Nothing to leave a hole in.
    for (S s : {S::Foliage, S::Water, S::Flesh}) {
        ImpactLook& l = m_Looks[(size_t)s];
        l.Decals.clear();
        l.Chips = 0;
        l.Sparks = 0;
        m_Has[(size_t)s] = true;
    }
}

bool ImpactTable::Load(const std::string& path, std::string* errors) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        if (errors) *errors += "can't open '" + path + "'\n";
        return false;
    }
    return FromJsonString(std::string(std::istreambuf_iterator<char>(in), {}), errors);
}

bool ImpactTable::FromJsonString(const std::string& text, std::string* errors) {
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        if (errors) *errors += "not a JSON object\n";
        return false;
    }
    if (j.value("version", 1) != 1) {
        if (errors) *errors += "unsupported version\n";
        return false;
    }
    const auto surfaces = j.find("surfaces");
    if (surfaces == j.end() || !surfaces->is_object()) {
        if (errors) *errors += "no \"surfaces\" object\n";
        return false;
    }
    // Entries by surface; one may "inherit" another's look (built first) and change some of it.
    std::array<const json*, (size_t)S::Count> entry{};
    for (auto it = surfaces->begin(); it != surfaces->end(); ++it) {
        S s = S::Default;
        if (!PhysicalSurfaces::Parse(it.key(), s) || s == S::Default) {
            if (errors) *errors += "surfaces." + it.key() + ": not a surface\n";
            continue;
        }
        if (!it->is_object()) {
            if (errors) *errors += "surfaces." + it.key() + ": must be an object\n";
            continue;
        }
        entry[(size_t)s] = &*it;
    }
    ImpactTable fresh; // a reload starts from the built-in looks, so a removed key goes back to its default
    std::array<int, (size_t)S::Count> state{}; // 0 not built, 1 building, 2 built
    std::function<void(S)> build = [&](S s) {
        int& st = state[(size_t)s];
        if (st == 2) return;
        const json* o = entry[(size_t)s];
        if (!o || st == 1) { // no entry (or an inherit cycle): the built-in look
            st = 2;
            return;
        }
        st = 1;
        const Reader r{std::string("surfaces.") + PhysicalSurfaces::Name(s), errors};
        if (auto in = o->find("inherit"); in != o->end()) {
            S parent = S::Default;
            if (in->is_string() && PhysicalSurfaces::Parse(in->get<std::string>(), parent) && parent != S::Default && parent != s) {
                build(parent);
                fresh.m_Looks[(size_t)s] = fresh.m_Looks[(size_t)parent];
            } else r.Warn("inherit", "not a surface");
        }
        Apply(*o, fresh.m_Looks[(size_t)s], r);
        fresh.m_Has[(size_t)s] = true;
        st = 2;
    };
    for (size_t i = 1; i < (size_t)S::Count; ++i) build((S)i);
    for (size_t i = 1; i < (size_t)S::Count; ++i)
        if (const json* o = entry[i]; o)
            if (auto f = o->find("fallback"); f != o->end()) {
                S to = S::Default;
                if (f->is_string() && PhysicalSurfaces::Parse(f->get<std::string>(), to) && to != S::Default) fresh.m_Fallback[i] = to;
                else if (errors) *errors += std::string("surfaces.") + PhysicalSurfaces::Name((S)i) + ".fallback: not a surface\n";
            }
    m_Looks = fresh.m_Looks;
    m_Has = fresh.m_Has;
    m_Fallback = fresh.m_Fallback;
    ++m_Version;
    return true;
}

void ImpactTable::Poll() {
    const double now = Now();
    if (now < m_NextPoll) return;
    m_NextPoll = now + 1.0;
    if (m_Path.empty()) m_Path = ProjectPaths::Resolve(kDefaultFile);
    const std::int64_t stamp = Stamp(m_Path);
    if (stamp == m_Stamp) return;
    m_Stamp = stamp;
    if (stamp < 0) return; // no file: the built-in looks
    std::string errors;
    if (Load(m_Path, &errors)) Log::Info("[Impacts] loaded " + std::string(kDefaultFile));
    else Log::Warn("[Impacts] " + std::string(kDefaultFile) + " not loaded (the built-in looks stand)");
    if (!errors.empty()) Log::Warn("[Impacts] " + errors);
}

PhysicalSurface ImpactTable::Resolve(PhysicalSurface s) const {
    if ((size_t)s >= (size_t)S::Count || s == S::Default) s = S::Concrete;
    for (int hops = 0; hops < (int)S::Count && !m_Has[(size_t)s]; ++hops) s = m_Fallback[(size_t)s];
    return m_Has[(size_t)s] ? s : S::Concrete;
}

const ImpactLook& ImpactTable::Look(PhysicalSurface s) const { return m_Looks[(size_t)Resolve(s)]; }
