#include <chrono>
#include <iostream>
#include <string>
#include <utility/ResultsStorage.h>
#include <websterFDTD.h>

int main(int argc, char const* argv[])
{
    auto t1 = std::chrono::high_resolution_clock::now();
    std::string path = "websterFDTDReadWrite.hdf5";
    if (argc > 1) {
        path = argv[1];
    }
    std::cout << "Running with file path:  " << path << std::endl;

    /*
        1. Read simulation parameters from file, initialize model
    */

    // Opens the file
    ResultsStorage storage(path);
    // Samplerate, duration
    float sr;
    float duration;
    storage.readAttribute("sr", sr);
    storage.readAttribute("duration", duration);
    std::size_t N_samples = static_cast<int>(sr * duration);

    // Input flow vector
    Eigen::VectorXd Qin = Eigen::VectorXd::Zero(N_samples);
    storage.readVector("Qin", Qin);

    // length
    float l0;
    storage.readAttribute("l0", l0);

    // Flags
    bool yielding_walls, radiation;
    storage.readAttribute("yieldingWalls", yielding_walls);
    storage.readAttribute("radiation", radiation);

    // Initialize model
    phonos::WebsterFDTD<double, 300> proc(sr);
    proc.set_l0(l0);
    proc.set_yielding_walls(yielding_walls);
    proc.set_radiation(radiation);
    proc.set_time_varying_geometry(false);

    // Set geometry
    int articulation_mode;
    storage.readAttribute("articulationMode", articulation_mode);
    phonos::Articulation art;
    float constant_section;
    switch (articulation_mode) {
    case 0: // Constant section (straight tube)
        storage.readAttribute("constantSection", constant_section);
        proc.SetConstantSection(constant_section);
        std::cout << "Using constant section geometry with S = " << constant_section << " m^2." << std::endl;
        break;

    case 1: // Set from formants (interpolation done in the geometrical space, not in the formant space)
        float F1, F2;
        storage.readAttribute("F1", F1);
        storage.readAttribute("F2", F2);
        art.SetFromFormants(F1, F2);
        proc.SetTargetGeometryFromArticulation(art);
        std::cout << "Using geometry computed from target F1 = " << F1 << ", F2 = " << F2 << " Hz." << std::endl;
        break;

    default: // Constant section (straight tube)
        storage.readAttribute("constantSection", constant_section);
        proc.SetConstantSection(constant_section);
        std::cout << "Using constant section geometry with S=" << constant_section << " m^2." << std::endl;
        break;
    }

    /*
        2. Prepare storage
    */
    using Vector = Eigen::VectorXd;
    using Matrix = Eigen::MatrixXd;

    Vector radiated_pressure, input_pressure;
    radiated_pressure = Vector::Zero(N_samples);
    input_pressure = Vector::Zero(N_samples);

    /*
        3. Run the simulation
    */

    // Run a simulation with the default parameters and a dirac impulse as input
    for (int i = 0; i < N_samples; i++) {
        proc.Process(Qin[i]);
        radiated_pressure(i) = proc.ReadRadiatedPressure();
        input_pressure(i) = proc.ReadInputPressure();
    }

    /*
        4. Write results to the file (as well as some attributes)
    */
    storage.writeAttribute("rho0", proc.get_rho0());
    storage.writeAttribute("c0", proc.get_c0());

    storage.writeVector("radiatedPressure", radiated_pressure);
    storage.writeVector("inputPressure", input_pressure);

    auto t2 = std::chrono::high_resolution_clock::now();
    auto elapsed_time = std::chrono::duration<double>(t2 - t1).count();
    storage.writeAttribute("elapsedTime", elapsed_time);
    storage.close();
    return 0;
}