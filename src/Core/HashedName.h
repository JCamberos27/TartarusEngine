#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "StringId.h"

// A name that is edited and saved as text but compared at run time as its StringId: a light circuit, an ammo box's
// caliber, a pickup's weapon file. Text() is what the Inspector shows and scene files store; Id() follows it on every
// assignment, so a per-frame lookup compares one integer and never hashes (the reflected field type Name writes
// through the assignment, never the members).
class HashedName {
public:
    HashedName() = default;
    HashedName(std::string text) : m_Text(std::move(text)), m_Id(std::string_view(m_Text)) {}
    HashedName(const char* text) : HashedName(std::string(text)) {}
    HashedName& operator=(std::string text) {
        m_Text = std::move(text);
        m_Id = StringId(std::string_view(m_Text));
        return *this;
    }
    HashedName& operator=(const char* text) { return *this = std::string(text); }

    const std::string& Text() const { return m_Text; }
    StringId Id() const { return m_Id; }
    bool empty() const { return m_Text.empty(); }

    // Equal names: the ids first (one compare when they differ), then the text (a 32-bit hash can collide).
    friend bool operator==(const HashedName& a, const HashedName& b) { return a.m_Id == b.m_Id && a.m_Text == b.m_Text; }
    friend bool operator!=(const HashedName& a, const HashedName& b) { return !(a == b); }
    // Against plain text (exact overloads, so a literal or a std::string isn't ambiguous with the two above).
    friend bool operator==(const HashedName& a, const std::string& b) { return a.m_Text == b; }
    friend bool operator!=(const HashedName& a, const std::string& b) { return a.m_Text != b; }
    friend bool operator==(const HashedName& a, const char* b) { return a.m_Text == b; }
    friend bool operator!=(const HashedName& a, const char* b) { return a.m_Text != b; }

private:
    std::string m_Text;
    StringId m_Id;
};
