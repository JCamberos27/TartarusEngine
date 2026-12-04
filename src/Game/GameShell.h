#pragma once

// What gameplay code asks of the application around it: a key's shortcut. The editor provides
// these, but Game must not include Editor headers; the App wires them up at start-up (App/GameShellWiring.cpp).
// Unwired (the unit tests), no shortcut fires.
namespace GameShell {

struct Hooks {
    bool (*ShortcutTriggered)(const char* id) = nullptr;
};

void Set(const Hooks& hooks);

bool ShortcutTriggered(const char* id);

} // namespace GameShell
