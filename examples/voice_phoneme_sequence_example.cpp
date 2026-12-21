#include "articulation.h"
#include "consonants.h"
#include "vowels.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility/ResultsStorage.h>
#include <vector>
#include <voice.h>
#include <websterFDTD.h>

/*
    Phoneme sequence version of voice_read_write_example.cpp

    Additional inputs read from the HDF5 file:
      - attribute "phonemes"      : string with the phonemes separated by spaces and/or commas,
                                    e.g. "a p a" or "a, t, a" (must be a fixed-length HDF5 string)
      - vector    "phonemeTimes"  : start time (s) of each phoneme, strictly increasing, one per phoneme.
                                    A phoneme lasts until the start of the next one
                                    (the last one lasts until the end of the simulation).
      - attribute "closingTime"   : (optional, default 0.06 s) duration of the constriction ramp-up of a consonant
      - attribute "openingTime"   : (optional, default 0.03 s) duration of the constriction ramp-down of a consonant

    Known phonemes (extend make_phoneme_table() with the vowels / consonants available in your library):
       a, p, t, k, s, sh

    Behaviour:
      - A vowel event sets the vowel geometry (the resonator moves smoothly towards it).
      - A consonant event keeps the current vowel shape and applies a constriction:
        ramp up (closingTime), hold, ramp down (openingTime). The ramps are shortened
        if the event is too short to contain them.
*/

namespace {

struct PhonemeDef {
    std::string name;
    bool is_consonant;
    std::function<void(phonos::Articulation&)> set_vowel; // used if !is_consonant
    const phonos::consonants::Consonant* consonant;       // used if is_consonant
};

std::map<std::string, PhonemeDef> make_phoneme_table()
{
    std::map<std::string, PhonemeDef> t;
    t["a"] = {"a", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::a); }, nullptr};
    t["e"] = {"e", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::e); }, nullptr};
    t["i"] = {"i", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::i); }, nullptr};
    t["o"] = {"o", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::o); }, nullptr};
    t["u"] = {"u", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::u); }, nullptr};
    t["E"] = {"E", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::E); }, nullptr};
    t["oe"] = {"oe", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::oe); }, nullptr};
    t["y"] = {"y", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::y); }, nullptr};
    t["a_short"] = {
        "a_short", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::a_short); }, nullptr};
    t["E_short"] = {
        "E_short", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::E_short); }, nullptr};
    t["I"] = {"I", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::I); }, nullptr};
    t["O"] = {"O", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::O); }, nullptr};
    t["U"] = {"U", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::U); }, nullptr};
    t["Y"] = {"Y", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::Y); }, nullptr};
    t["oe_short"] = {
        "oe_short", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::oe_short); }, nullptr};
    t["schwa"] = {"schwa", false, [](phonos::Articulation& a) { a.SetFromVowel(phonos::vowels::schwa); }, nullptr};
    t["p"] = {"p", true, nullptr, &phonos::consonants::p};
    t["t"] = {"t", true, nullptr, &phonos::consonants::t};
    t["k"] = {"k", true, nullptr, &phonos::consonants::k};
    t["s"] = {"s", true, nullptr, &phonos::consonants::s};
    t["sh"] = {"sh", true, nullptr, &phonos::consonants::sh};
    return t;
}

// Split a string on spaces, commas and other whitespace
std::vector<std::string> split_phonemes(std::string const& s)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c: s) {
        if (c == ' ' || c == ',' || c == ';' || c == '\t' || c == '\n' || c == '\r' || c == '\0') {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        out.push_back(cur);
    }
    return out;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto t1 = std::chrono::high_resolution_clock::now();
    std::string path = "VoicePhonemes.hdf5";
    if (argc > 1) {
        path = argv[1];
    }
    std::cout << "Running with file path:  " << path << std::endl;

    /*
        1. Read simulation parameters from file, initialize model
    */

    ResultsStorage storage(path);
    // ------------- General settings --------------- //
    float sr;
    float duration;
    storage.readAttribute("sr", sr);
    storage.readAttribute("duration", duration);
    std::size_t N_samples = static_cast<int>(sr * duration);

    // Input pressure vector
    Eigen::VectorXd Psub = Eigen::VectorXd::Zero(N_samples);
    storage.readVector("Psub", Psub);

    bool compute_powers;
    storage.readAttribute("computePowers", compute_powers);

    // ------------- Phoneme sequence --------------- //
    std::string phonemes_str;
    Eigen::VectorXd phoneme_times_raw;
    if (!storage.readAttribute("phonemes", phonemes_str)) {
        throw std::runtime_error("Could not read the 'phonemes' string attribute.");
    }
    if (!storage.readVector("phonemeTimes", phoneme_times_raw)) {
        throw std::runtime_error("Could not read the 'phonemeTimes' vector.");
    }
    const std::vector<std::string> phoneme_names = split_phonemes(phonemes_str);
    if (phoneme_names.empty() || phoneme_names.size() != static_cast<std::size_t>(phoneme_times_raw.size())) {
        throw std::runtime_error("'phonemes' (" + std::to_string(phoneme_names.size()) +
                                 " entries) and 'phonemeTimes' (" + std::to_string(phoneme_times_raw.size()) +
                                 " entries) must be non-empty and have the same length.");
    }
    const int n_events = static_cast<int>(phoneme_names.size());
    for (int k = 1; k < n_events; k++) {
        if (phoneme_times_raw[k] <= phoneme_times_raw[k - 1]) {
            throw std::runtime_error("phonemeTimes must be strictly increasing.");
        }
    }

    // Optional ramp durations: readAttribute returns false (and leaves the value untouched) if the
    // attribute is absent, in which case the defaults are kept (an error message may be printed by the storage class).
    float closing_time = 0.06f, opening_time = 0.03f;
    if (!storage.readAttribute("closingTime", closing_time)) {
        std::cout << "closingTime not found, using " << closing_time << " s." << std::endl;
    }
    if (!storage.readAttribute("openingTime", opening_time)) {
        std::cout << "openingTime not found, using " << opening_time << " s." << std::endl;
    }

    const auto table = make_phoneme_table();
    std::vector<const PhonemeDef*> events(n_events);
    std::vector<float> start(n_events), stop(n_events);
    for (int k = 0; k < n_events; k++) {
        auto it = table.find(phoneme_names[k]);
        if (it == table.end()) {
            throw std::runtime_error("Unknown phoneme '" + phoneme_names[k] + "' at position " + std::to_string(k));
        }
        events[k] = &it->second;
        start[k] = static_cast<float>(phoneme_times_raw[k]);
        stop[k] = (k + 1 < n_events) ? static_cast<float>(phoneme_times_raw[k + 1]) : duration;
        std::cout << "  [" << start[k] << " s -> " << stop[k] << " s] " << events[k]->name << std::endl;
    }

    // ------------- Resonator settings --------------- //
    float l0;
    storage.readAttribute("l0", l0);

    bool yielding_walls, radiation, store_spatial_distributions_vt;
    storage.readAttribute("yieldingWalls", yielding_walls);
    storage.readAttribute("radiation", radiation);
    storage.readAttribute("storeSpatialDistributionsVT", store_spatial_distributions_vt);

    // ------------- Larynx settings ----------------- //
    float a_ct, a_ta, a_lc;
    storage.readAttribute("a_ct", a_ct);
    storage.readAttribute("a_ta", a_ta);
    storage.readAttribute("a_lc", a_lc);

    float noise_ratio;
    storage.readAttribute("noiseRatio", noise_ratio);

    float kt;
    storage.readAttribute("kt", kt);

    float epsilon_smooth;
    storage.readAttribute("epsilonSmooth", epsilon_smooth);

    float lambda_sav;
    storage.readAttribute("lambdaSav", lambda_sav);

    bool store_larynx_state, store_pressure_drop, store_glottal_flow, store_epsilon_sav;
    storage.readAttribute("storeLarynxState", store_larynx_state);
    storage.readAttribute("storePressureDrop", store_pressure_drop);
    storage.readAttribute("storeGlottalFlow", store_glottal_flow);
    storage.readAttribute("storeEpsilonSav", store_epsilon_sav);

    // ------------- Model initialization --------------- //
    phonos::Voice<phonos::BodyCoverPair<double>, double> proc(sr, true);
    // Vocal tract parameters
    proc.get_resonator()->set_l0(l0);
    proc.get_resonator()->set_yielding_walls(yielding_walls);
    proc.get_resonator()->set_radiation(radiation);
    proc.get_resonator()->set_compute_powers(compute_powers);
    // The geometry changes during the simulation
    proc.get_resonator()->set_time_varying_geometry(true);

    // Larynx parameters
    proc.get_vocal_folds()->set_muscles_activation(a_ct, a_ta, a_lc);
    proc.get_vocal_folds()->set_noise_ratio(noise_ratio);
    proc.get_vocal_folds()->set_kt(kt);
    proc.get_vocal_folds()->set_epsilon_smooth(epsilon_smooth);
    proc.set_lambda_sav(lambda_sav);

    // Initial geometry: the first vowel of the sequence (or /a/ if there is none)
    phonos::Articulation art;
    const PhonemeDef* current_vowel = nullptr;
    for (auto* e: events) {
        if (!e->is_consonant) {
            current_vowel = e;
            break;
        }
    }
    if (current_vowel == nullptr) {
        current_vowel = &table.at("a");
    }
    current_vowel->set_vowel(art);
    const phonos::consonants::Consonant* current_consonant = nullptr;
    for (auto* e: events) {
        if (e->is_consonant) {
            current_consonant = e->consonant;
            break;
        }
    }
    if (current_consonant != nullptr) {
        art.SetConsonant(*current_consonant, 0.0f);
    }
    proc.get_resonator()->SetTargetGeometryFromArticulation(art, true);
    proc.get_resonator()->set_lp_frequencies(10);
    proc.get_resonator()->initializeFilters();

    /*
        2. Prepare storage
    */
    using Vector = Eigen::VectorXd;
    using Matrix = Eigen::MatrixXd;

    Vector radiated_pressure, radiated_flow, input_pressure;
    radiated_pressure = Vector::Zero(N_samples);
    radiated_flow = Vector::Zero(N_samples);
    input_pressure = Vector::Zero(N_samples);

    // Resonator
    Matrix density_distribution, velocity_distribution;
    if (store_spatial_distributions_vt) {
        density_distribution = Matrix::Zero(proc.get_resonator()->get_N(), N_samples);
        velocity_distribution = Matrix::Zero(proc.get_resonator()->get_N() - 1, N_samples);
    }

    // Larynx
    Matrix folds_displacement, effective_openings;
    Vector pressure_drop, glottal_flow, epsilon_sav;
    if (store_larynx_state) {
        folds_displacement = Matrix::Zero(proc.get_vocal_folds()->get_N(), N_samples);
        effective_openings = Matrix::Zero(proc.get_vocal_folds()->get_half_N(), N_samples);
    }
    if (store_pressure_drop) {
        pressure_drop = Vector::Zero(N_samples);
    }
    if (store_glottal_flow) {
        glottal_flow = Vector::Zero(N_samples);
    }
    if (store_epsilon_sav) {
        epsilon_sav = Vector::Zero(N_samples);
    }

    // Powers (only for resonator)
    Vector P_stored_fluid, P_stored_fluid_kinetic, P_stored_fluid_potential;
    Vector P_stored_walls;
    Vector P_stored_radiation;
    Vector P_diss_walls, P_diss_radiation;
    Vector P_in;
    Vector P_tot;
    if (compute_powers) {
        P_stored_fluid = Vector::Zero(N_samples);
        P_stored_fluid_kinetic = Vector::Zero(N_samples);
        P_stored_fluid_potential = Vector::Zero(N_samples);
        P_stored_walls = Vector::Zero(N_samples);
        P_stored_radiation = Vector::Zero(N_samples);
        P_diss_walls = Vector::Zero(N_samples);
        P_diss_radiation = Vector::Zero(N_samples);
        P_in = Vector::Zero(N_samples);
        P_tot = Vector::Zero(N_samples);
    }

    /*
        3. Run the simulation
    */
    int current_event = -1;      // index of the event currently applied
    float last_strength = -1.0f; // forces a first update

    // Constriction strength (0..1) of the active event at time t
    auto strength_at = [&](int k, float t) -> float {
        if (!events[k]->is_consonant) {
            return 0.0f;
        }
        const float len = stop[k] - start[k];
        // Shorten the ramps if the event is too short to hold both
        float close_t = closing_time, open_t = opening_time;
        if (close_t + open_t > len) {
            const float scale = len / (close_t + open_t);
            close_t *= scale;
            open_t *= scale;
        }
        const float t_rel = t - start[k];
        if (t_rel < close_t) {
            return close_t > 0 ? t_rel / close_t : 1.0f;
        }
        if (t_rel < len - open_t) {
            return 1.0f;
        }
        return open_t > 0 ? std::max(0.0f, (len - t_rel) / open_t) : 0.0f;
    };

    for (std::size_t i = 0; i < N_samples; i++) {
        const float t = static_cast<float>(i) / sr;

        // Find the active event (the last one that has started; before the first one, keep the initial state)
        int k = current_event;
        while (k + 1 < n_events && t >= start[k + 1]) {
            k++;
        }
        if (k < 0) {
            k = -1;
        }

        // New event: update the base articulation
        if (k != current_event && k >= 0) {
            if (events[k]->is_consonant) {
                current_consonant = events[k]->consonant;
                art.SetConsonant(*current_consonant, 0.0f);
            } else {
                current_vowel = events[k];
                current_vowel->set_vowel(art);
                if (current_consonant != nullptr) {
                    art.SetConsonant(*current_consonant, 0.0f);
                }
            }
            last_strength = -1.0f;
            current_event = k;
        }

        // Only update the target geometry when the articulation actually changed
        if (current_event >= 0) {
            const float strength = strength_at(current_event, t);
            if (strength != last_strength) {
                art.SetConstrictionStrength(strength);
                proc.get_resonator()->SetTargetGeometryFromArticulation(art);
                last_strength = strength;
            }
        }

        proc.Process(Psub[i]);
        radiated_pressure(i) = proc.ReadRadiatedPressure();
        radiated_flow(i) = proc.get_resonator()->ReadRadiatedFlow();
        input_pressure(i) = proc.get_resonator()->ReadInputPressure();

        if (store_spatial_distributions_vt) {
            density_distribution.col(i) = proc.get_resonator()->ReadCurrentDensityDistribution();
            velocity_distribution.col(i) = proc.get_resonator()->ReadCurrentVelocityDistribution();
        }

        if (store_larynx_state) {
            folds_displacement.col(i) = proc.ReadFoldsDisplacement();
            effective_openings.col(i) = proc.ReadEffectiveOpenings();
        }
        if (store_pressure_drop) {
            pressure_drop(i) = proc.ReadPressureDrop();
        }
        if (store_glottal_flow) {
            glottal_flow(i) = proc.ReadMeanGlottalFlow();
        }
        if (store_epsilon_sav) {
            epsilon_sav(i) = proc.ReadEpsilonSav();
        }

        if (compute_powers) {
            P_stored_fluid(i) = proc.get_resonator()->ReadPowerStoredFluid();
            P_stored_fluid_kinetic(i) = proc.get_resonator()->ReadPowerStoredFluidKinetic();
            P_stored_fluid_potential(i) = proc.get_resonator()->ReadPowerStoredFluidPotential();
            P_stored_walls(i) = proc.get_resonator()->ReadPowerStoredWalls();
            P_stored_radiation(i) = proc.get_resonator()->ReadPowerStoredRadiation();
            P_diss_walls(i) = proc.get_resonator()->ReadPowerDissipatedWalls();
            P_diss_radiation(i) = proc.get_resonator()->ReadPowerDissipatedRadiation();
            P_in(i) = proc.get_resonator()->ReadPowerExchanged();
            P_tot(i) = proc.get_resonator()->ReadPowerTotal();
        }
    }

    /*
        4. Write results to the file (as well as some attributes)
    */
    storage.writeAttribute("rho0", proc.get_resonator()->get_rho0());
    storage.writeAttribute("c0", proc.get_resonator()->get_c0());

    storage.writeVector("radiatedPressure", radiated_pressure);
    storage.writeVector("radiatedFlow", radiated_flow);
    storage.writeVector("inputPressure", input_pressure);

    if (store_spatial_distributions_vt) {
        storage.writeMatrix("densityDistribution", density_distribution);
        storage.writeMatrix("velocityDistribution", velocity_distribution);
    }

    if (store_larynx_state) {
        storage.writeMatrix("foldsDisplacement", folds_displacement);
        storage.writeMatrix("effectiveOpenings", effective_openings);
    }
    if (store_pressure_drop) {
        storage.writeVector("pressureDrop", pressure_drop);
    }
    if (store_glottal_flow) {
        storage.writeVector("glottalFlow", glottal_flow);
    }
    if (store_epsilon_sav) {
        storage.writeVector("epsilonSav", epsilon_sav);
    }

    if (compute_powers) {
        storage.writeVector("PStoredFluid", P_stored_fluid);
        storage.writeVector("PStoredFluidKinetic", P_stored_fluid_kinetic);
        storage.writeVector("PStoredFluidPotential", P_stored_fluid_potential);
        storage.writeVector("PStoredWalls", P_stored_walls);
        storage.writeVector("PStoredRadiation", P_stored_radiation);
        storage.writeVector("PDissWalls", P_diss_walls);
        storage.writeVector("PDissRadiation", P_diss_radiation);
        storage.writeVector("PExchanged", P_in);
        storage.writeVector("Ptot", P_tot);
    }

    auto t2 = std::chrono::high_resolution_clock::now();
    auto elapsed_time = std::chrono::duration<double>(t2 - t1).count();
    storage.writeAttribute("elapsedTime", elapsed_time);
    storage.close();
    return 0;
}