#define MINIAUDIO_IMPLEMENTATION
#include "articulation.h"
#include "utility/audiowrite.h"
#include "utility/maths.h"
#include "vocal_folds/body_cover_pair.h"
#include "voice.h"
#include "vowels.h"

#include <chrono>
#include <iostream>
#include <string>
#include <vector>

int main(int, char*[])
{
    std::string path = "voice.wav";
    float samplerate = 48000;
    float duration = 200;
    float subglottal_pressure = 2000;
    std::size_t num_sample = static_cast<int>(samplerate * duration);
    phonos::Voice<phonos::BodyCoverPair<double>, double> proc(samplerate, true);
    phonos::Articulation art;
    art.SetFromVowel(phonos::vowels::a);
    proc.get_resonator()->set_l0(17e-2);
    proc.get_resonator()->set_time_varying_geometry(true);
    proc.get_resonator()->set_N_update_geometry(1);
    proc.get_resonator()->SetTargetGeometryFromArticulation(art, true);
    proc.get_resonator()->set_lp_frequencies(3);
    proc.get_resonator()->initializeFilters();

    proc.set_lambda_sav(1000);
    proc.get_vocal_folds()->set_epsilon_smooth(1e-4);
    // proc.set_contact_stiffness(15);
    // proc.set_eta_stiffness(0);
    // proc.set_noise_ratio(0.3);

    // phonos::VFPair<phonos::BodyCoverVF<double>, double> vf_pair;

    std::vector<float> samples;
    samples.resize(num_sample);

    auto t1 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < samples.size(); i++) {
        proc.Process(subglottal_pressure);
        if (i == samples.size() / 2) {
            art.SetFromFormants(500, 1500);
            proc.get_resonator()->SetTargetGeometryFromArticulation(art);
        }
        samples[i] = proc.ReadRadiatedPressure();
    }
    auto t2 = std::chrono::high_resolution_clock::now();
    std::cout << "Varying geometry, yielding walls : "
              << std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count() / duration
              << " milliseconds of computation per second of output\n";
    phonos::normalize_vector(samples);
    // Write an example wav file
    phonos::WriteWav(path, samples, samplerate);
    return 0;
}
