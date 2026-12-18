#pragma once
#include <string>
#include <vector>

// A measured light distribution: an IES LM-63 photometric file (.ies) as lighting manufacturers publish them for
// each fixture (1986, 1991, 1995, 2002 and 2019 revisions). CPU only, no GL: LightProfiles turns it into a row
// of the light-profile texture the shaders sample.
//
// Only Type C photometry is read (every interior and street fixture; Type A/B are car lamps and floodlights).
// Angles follow LM-63: the vertical angle is from nadir (0 = straight down the fixture's aim, 180 = straight up),
// the horizontal angle turns counter-clockwise seen from above, from the fixture's C0 axis (its length, for a
// linear fixture). The engine maps nadir to the light's -Z (where a spot points) and C0 to its +X.
struct IesProfile {
    // Candela at (vertical, horizontal) degrees, bilinear between the file's samples. Symmetric files (one
    // horizontal plane, a quadrant or a half) are mirrored out to a full 360. Absolute candela, after the file's
    // candela multiplier and ballast factor.
    float Candela(float verticalDeg, float horizontalDeg) const;

    // The file's angles and values, as read (VerticalDeg ascending, HorizontalDeg ascending,
    // Values[h * VerticalDeg.size() + v]).
    std::vector<float> VerticalDeg, HorizontalDeg, Values;

    float PeakCandela = 0.0f;   // the largest value
    float Lumens = 0.0f;        // the total flux, integrated from the candela over the sphere
    float CutoffDeg = 180.0f;   // the widest vertical angle that still carries light (> 0.1% of the peak)
    bool  Symmetric = true;     // one horizontal plane: the same in every direction around the aim
    float SourceRadius = 0.0f;  // metres: half the luminous opening's largest side (0 = a point)
    std::string Manufacturer, Luminaire, CatalogNumber, Lamp; // [MANUFAC] [LUMINAIRE] [LUMCAT] [LAMP]

    // Parses `text` (a whole .ies file). False with `error` set when it isn't a readable Type C file.
    bool Parse(const std::string& text, std::string& error);
    bool Load(const std::string& path, std::string& error);

    // The profile resampled for the GPU: `width` vertical steps (texel i centred on (i + 0.5) / width * 180 deg)
    // by `height` horizontal steps (texel j centred on (j + 0.5) / height * 360 deg), divided by PeakCandela so
    // the brightest direction is 1. Row-major, horizontal rows: out[j * width + i].
    std::vector<float> Bake(int width, int height) const;
};
