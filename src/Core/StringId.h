#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

// A name as a 32-bit FNV-1a hash: input actions, clip events, weapon classes, anything looked up by name every frame.
// Compared as one integer instead of a string, and built from a literal at compile time:
//
//     InputMap::GetButton("Jump");             // "Jump" -> StringId at compile time, no std::string temporary
//     constexpr StringId kFire = "Fire";       // the same, kept
//     StringId id{def.Name};                   // a name read from data: hashed at run time (explicit)
//
// The hash is Anim::AnimHash's (clip packs and baked graphs store it): 0 only for the empty name, and a non-empty name
// that hashes to 0 becomes 1. 32 bits keep a few hundred names collision-free in practice; a table keyed on names
// that come from data should still check for a collision when it builds (InputMap does).
struct StringId {
    std::uint32_t Value = 0;

    static constexpr std::uint32_t Hash(const char* s, std::size_t n) {
        if (n == 0) return 0;
        std::uint32_t h = 2166136261u;
        for (std::size_t i = 0; i < n; ++i) {
            h ^= (std::uint8_t)s[i];
            h *= 16777619u;
        }
        return h ? h : 1u;
    }

    constexpr StringId() = default;
    // A string literal: implicit, and hashed at compile time wherever the result is used as a constant.
    template <std::size_t N>
    constexpr StringId(const char (&literal)[N]) : Value(Hash(literal, N - 1)) {}
    // Anything else (a std::string, a name from data): explicit, since it hashes at run time.
    constexpr explicit StringId(std::string_view name) : Value(Hash(name.data(), name.size())) {}

    static constexpr StringId FromValue(std::uint32_t v) {
        StringId id;
        id.Value = v;
        return id;
    }

    constexpr bool Empty() const { return Value == 0; }
    constexpr explicit operator bool() const { return Value != 0; }
    friend constexpr bool operator==(StringId a, StringId b) { return a.Value == b.Value; }
    friend constexpr bool operator!=(StringId a, StringId b) { return a.Value != b.Value; }
    friend constexpr bool operator<(StringId a, StringId b) { return a.Value < b.Value; }
};

namespace std {
template <>
struct hash<StringId> {
    std::size_t operator()(StringId id) const noexcept { return id.Value; }
};
} // namespace std

static_assert(StringId("").Value == 0);
static_assert(StringId("Jump").Value == StringId(std::string_view("Jump")).Value);
static_assert(StringId("a").Value == 0xE40C292Cu); // FNV-1a 32 of "a": the published test vector
