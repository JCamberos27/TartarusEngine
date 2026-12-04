#include "GameShell.h"

namespace GameShell {
namespace {
Hooks g_Hooks;
} // namespace

void Set(const Hooks& hooks) { g_Hooks = hooks; }

bool ShortcutTriggered(const char* id) { return g_Hooks.ShortcutTriggered && g_Hooks.ShortcutTriggered(id); }


} // namespace GameShell
