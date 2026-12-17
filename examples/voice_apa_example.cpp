#define MINIAUDIO_IMPLEMENTATION
#include "articulation.h"
#include "consonants.h"
#include "utility/audiowrite.h"
#include "utility/maths.h"
#include "vocal_folds/body_cover_pair.h"
#include "voice.h"
#include "vowels.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

int main(int, char*[])
{
    std::string path = "voice_apa.wav";
    float samplerate = 48000;
    float duration = 2.0;
    float subglottal_pressure = 800;
    std::size_t num_sample = static_cast<int>(samplerate * duration);
    phonos::Voice<phonos::BodyCoverPair<double>, double> proc(samplerate, true);
    phonos::Articulation art;
    proc.get_vocal_folds()->set_epsilon_smooth(1e-4);
    art.SetFromVowel(phonos::vowels::a);
    proc.get_resonator()->set_l0(17e-2);
    proc.get_resonator()->set_time_varying_geometry(true);
    proc.get_resonator()->SetTargetGeometryFromArticulation(art, true);
    proc.get_resonator()->set_lp_frequencies(10);
    proc.get_resonator()->initializeFilters();

    proc.set_lambda_sav(1000);

    // The consonant to put between the two vowels: any entry of phonos::consonants
    // (e.g. t, k, s, sh, ...) can be used here instead of p.
    phonos::consonants::Consonant const& consonant = phonos::consonants::p;

    // The vowel shape stays the one of /a:/ the whole time: only the strength of the
    // consonant constriction changes (0 = no constriction, 1 = full constriction).
    art.SetFromVowel(phonos::vowels::a);
    art.SetConsonant(consonant, 0.0f);

    float delay{1}, closing{0.06}, closed{0.09}, opening{0.03}; // In s
    float t1 = delay;
    float t2 = delay + closing;
    float t3 = t2 + closed;
    float t4 = t3 + opening;

    // Strength of the constriction as a function of time: ramp up, hold, ramp down
    auto strength_at = [&](float t) -> float {
        if (t < t1)
            return 0.0f;
        if (t < t2)
            return (t - t1) / (t2 - t1);
        if (t < t3)
            return 1.0f;
        if (t < t4)
            return (t4 - t) / (t4 - t3);
        return 0.0f;
    };

    // Subglottal pressure ramp at the beginning: 0 -> subglottal_pressure
    float pressure_ramp{0.1}; // Times in s
    auto smoothstep = [](float x) {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    };
    auto pressure_at = [&](float t) -> float {
        float up = smoothstep(t / pressure_ramp);
        float down = smoothstep((duration - pressure_ramp - t) / pressure_ramp);
        return subglottal_pressure * up * down;
    };

    std::vector<float> samples;
    samples.resize(num_sample);

    float current_time = 0;
    float last_strength = -1.0f;
    for (std::size_t i = 0; i < samples.size(); i++) {

        // Only update the target geometry when the constriction actually changed
        float strength = strength_at(current_time);
        if (strength != last_strength) {
            art.SetConstrictionStrength(strength);
            proc.get_resonator()->SetTargetGeometryFromArticulation(art);
            last_strength = strength;
        }

        proc.Process(pressure_at(current_time));
        samples[i] = proc.ReadRadiatedPressure();
        current_time = i / samplerate;
    }
    phonos::normalize_vector(samples);
    // Write an example wav file
    phonos::WriteWav(path, samples, samplerate);
    return 0;
}