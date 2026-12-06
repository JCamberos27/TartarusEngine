#pragma once
// The hands on a gun as its first-person clips hold it (the idle's first frame). Those clips were authored on this gun's
// own mesh, so the third-person body takes its grip from here: where each hand sits on the gun and how its fingers
// close, instead of the grip a body clip authored for another gun leaves.
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>
#include <vector>

struct WeaponHandGrip {
    bool Valid = false;
    glm::mat4 RightInRoot{1.0f}; // hand_r in the gun's root node frame
    glm::mat4 LeftInGrip{1.0f};  // hand_l in the left-hand grip bone's frame (sockets.leftHandGrip.bone)
    struct Finger {
        std::string Bone;
        glm::quat InHand{1.0f, 0.0f, 0.0f, 0.0f}; // its rotation in its hand's frame
    };
    std::vector<Finger> Fingers[2]; // [0] left, [1] right: every bone below the hand, parents first
};
