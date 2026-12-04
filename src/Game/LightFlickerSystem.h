#pragma once

class World;

// Flickers each Light Flicker's Light while the scene is playing (PlayFrame::Advance, on frames the game advances).
void UpdateLightFlickers(World& world, float dt);
