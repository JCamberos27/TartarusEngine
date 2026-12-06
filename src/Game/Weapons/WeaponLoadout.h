#pragma once
// The guns the player carries and which one is in hand. A switch puts the gun in hand away (its holster action, cutting
// whatever it was doing: a reload stops where it is), then the chosen one comes out (its draw). Each gun keeps its own
// rounds while it is away. Pure bookkeeping: the caller owns the guns and acts on what Step says.
//
// Asking again mid-switch changes where it is going; asking for the gun being put away brings it straight back out
// once it is away (the holster still plays: a switch never pops).
class WeaponController;

class WeaponLoadout {
public:
    void Reset(int count, int active);
    int Count() const { return m_Count; }
    int Active() const { return m_Active; }   // the gun in hand (or being put away / drawn)
    int Pending() const { return m_Pending; } // where a switch is going, -1 none
    bool Switching() const { return m_Pending >= 0; }

    // Asks for slot `slot` (out of range: ignored; the one in hand with no switch going: nothing to do).
    void Select(int slot);
    // The next (+1) or previous (-1) slot from where the switch is going (or the gun in hand), wrapping.
    void Cycle(int dir);

    enum class Do { Nothing, Holster, Swap };
    // Once per step, before the gun in hand's Update. Holster: call its HolsterForSwitch. Swap: Active() is now the
    // new slot: put it away at once if it isn't (SetHolstered) and start its draw.
    Do Step(const WeaponController& inHand);

private:
    int m_Count = 0, m_Active = 0, m_Pending = -1;
};
