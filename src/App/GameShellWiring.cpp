#include "GameShellWiring.h"

#include "GameShell.h"
#include "Shortcuts.h"

void WireGameShell() {
    GameShell::Hooks h;
    h.ShortcutTriggered = [](const char* id) { return Shortcuts::TriggeredGlfw(id); };
    GameShell::Set(h);
}
