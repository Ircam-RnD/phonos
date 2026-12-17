#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace phonos::consonants {

// A consonant is modelled as a localized constriction superimposed on the current vowel
// shape (coarticulation: the tongue body keeps its vowel posture, the active articulator
// makes a gesture on top of it).
//
// Positions and widths are expressed as FRACTIONS of the total tract length
// (0 = glottis, 1 = lips), so they stay valid whatever the vowel's absolute length is.
// Areas are in m^2, like the vowel data.
struct Constriction {
    float position = 0.9f; // center of the constriction, fraction of tract length
    float width = 0.05f;   // half-width of the affected region, fraction of tract length
    float area = 1e-4f;    // minimal cross-section area at the center [m^2]
};

enum class Place { Bilabial, Labiodental, Dental, Alveolar, Postalveolar, Palatal, Velar, Uvular, Pharyngeal };

enum class Manner {
    Stop,        // full closure
    Fricative,   // narrow channel, turbulent noise
    Approximant, // wide channel, no turbulence
};

// Approximate places of articulation (fraction of the glottis->lips length) and the
// half-width of the region the gesture affects. Starting values, meant to be tuned by ear
// and by comparing the resulting formant transitions.
struct PlaceInfo {
    float position;
    float width;
};

inline PlaceInfo placeInfo(Place p)
{
    switch (p) {
    case Place::Bilabial: return {1.00f, 0.03f};
    case Place::Labiodental: return {0.99f, 0.03f};
    case Place::Dental: return {0.95f, 0.04f};
    case Place::Alveolar: return {0.89f, 0.05f};
    case Place::Postalveolar: return {0.82f, 0.06f};
    case Place::Palatal: return {0.72f, 0.09f};
    case Place::Velar: return {0.62f, 0.10f};
    case Place::Uvular: return {0.54f, 0.08f};
    case Place::Pharyngeal: return {0.36f, 0.09f};
    }
    return {0.9f, 0.05f};
}

// Minimal area at the constriction center for each manner [m^2].
inline float mannerArea(Manner m, bool sibilant = false)
{
    switch (m) {
    case Manner::Stop: return 1e-8f; // effectively closed (matches the lower bound in getAreas)
    case Manner::Fricative: return sibilant ? 0.10e-4f : 0.20e-4f; // 0.10 / 0.20 cm^2
    case Manner::Approximant: return 0.40e-4f;                     // 0.40 cm^2
    }
    return 1e-4f;
}

inline Constriction makeConstriction(Place p, Manner m, bool sibilant = false)
{
    PlaceInfo info = placeInfo(p);
    return Constriction{info.position, info.width, mannerArea(m, sibilant)};
}

struct Consonant {
    std::string name;
    Constriction constriction;
    bool voiced;
    bool noise; // frication noise source should be driven at the constriction
};

inline const Consonant p{"/p/", makeConstriction(Place::Bilabial, Manner::Stop), false, false};
inline const Consonant b{"/b/", makeConstriction(Place::Bilabial, Manner::Stop), true, false};
inline const Consonant t{"/t/", makeConstriction(Place::Alveolar, Manner::Stop), false, false};
inline const Consonant d{"/d/", makeConstriction(Place::Alveolar, Manner::Stop), true, false};
inline const Consonant k{"/k/", makeConstriction(Place::Velar, Manner::Stop), false, false};
inline const Consonant g{"/g/", makeConstriction(Place::Velar, Manner::Stop), true, false};
inline const Consonant f{"/f/", makeConstriction(Place::Labiodental, Manner::Fricative), false, true};
inline const Consonant v{"/v/", makeConstriction(Place::Labiodental, Manner::Fricative), true, true};
inline const Consonant s{"/s/", makeConstriction(Place::Alveolar, Manner::Fricative, true), false, true};
inline const Consonant z{"/z/", makeConstriction(Place::Alveolar, Manner::Fricative, true), true, true};
inline const Consonant sh{"/S/", makeConstriction(Place::Postalveolar, Manner::Fricative, true), false, true};
inline const Consonant zh{"/Z/", makeConstriction(Place::Postalveolar, Manner::Fricative, true), true, true};
inline const Consonant j{"/j/", makeConstriction(Place::Palatal, Manner::Approximant), true, false};

inline const std::array<Consonant, 13> consonants = {p, b, t, d, k, g, f, v, s, z, sh, zh, j};

// Applies a constriction to a single area value.
//   vowel_area : area of the underlying vowel shape at this point [m^2]
//   x_norm     : position along the tract as a fraction of its length (0..1)
//   strength   : gesture progress, 0 = no constriction, 1 = full constriction
//
// The weight follows a raised cosine around the constriction center, and the blend is done
// geometrically (in the log domain) because areas span several orders of magnitude;
// a linear blend would keep a stop "open" for most of the closing gesture.
template<typename T>
inline T applyConstriction(T vowel_area, double x_norm, Constriction const& c, float strength)
{
    if (strength <= 0.0f || c.width <= 0.0f)
        return vowel_area;

    double d = std::abs(x_norm - c.position);
    if (d >= c.width)
        return vowel_area;

    double w = 0.5 * (1.0 + std::cos(M_PI * d / c.width)) * std::min(strength, 1.0f); // 0..1
    double target = std::max(static_cast<double>(c.area), 1e-8);
    double va = std::max(static_cast<double>(vowel_area), 1e-8);
    double blended = std::exp((1.0 - w) * std::log(va) + w * std::log(target));

    // A constriction never opens the tract beyond what the vowel already allows
    return static_cast<T>(std::min(va, blended));
}

} // namespace phonos::consonants