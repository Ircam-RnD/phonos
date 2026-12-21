import numpy as np
import h5py
import os.path as path
import subprocess
from scipy.io.wavfile import write
import matplotlib.pyplot as plt

'''
This class is made to work with the voice_phoneme_sequence_example.cpp file. The main function fills an hdf5 file with
the relevant simulation parameters (including the phoneme sequence), launches the simulation and returns the results
as a python dictionary.
'''


class VoicePhonemeSequence:
    def __init__(self, program_directory):
        self.program_directory = program_directory
        # Initializes with default values for all the necessary parameters

        self.sr = 44100
        self.duration = 2.0
        self.l0 = 17e-2

        self.yielding_walls = True
        self.radiation = True
        self.compute_powers = False
        # Storing spatial data makes the files big: caution
        self.store_spatial_distributions_vt = False

        # Phoneme sequence: list of (phoneme, start_time_in_s) tuples, start times strictly increasing.
        # A phoneme lasts until the start of the next one (the last one until the end of the simulation).
        # Known phonemes (see make_phoneme_table() in the C++ file): a, p, t, k, s, sh
        self.phonemes = [("a", 0.0), ("p", 1.0), ("a", 1.15)]
        # Consonant constriction ramps (s). Shortened by the solver if the phoneme is too short.
        self.closing_time = 0.06
        self.opening_time = 0.03

        # Larynx parameters
        self.a_ct = 0.
        self.a_ta = 0.
        self.a_lc = 0.49

        self.noise_ratio = 0
        self.kt = 1.3
        self.epsilon_smooth = 1e-5
        self.lambda_sav = 0

        self.store_larynx_state = False
        self.store_pressure_drop = False
        self.store_glottal_flow = False
        self.store_epsilon_sav = False

    def Psub(self, t):
        # Overwrite this function to change the subglottal pressure
        return np.zeros_like(t)

    def _check_phonemes(self):
        if len(self.phonemes) == 0:
            raise ValueError("The phoneme sequence is empty.")
        names = [p for p, _ in self.phonemes]
        times = np.array([t for _, t in self.phonemes], dtype=float)
        if any((" " in n) or ("," in n) or (n == "") for n in names):
            raise ValueError(
                "Phoneme names must be non-empty and contain no space or comma.")
        if np.any(np.diff(times) <= 0):
            raise ValueError(
                "Phoneme start times must be strictly increasing.")
        if times[0] < 0 or times[-1] >= self.duration:
            raise ValueError("Phoneme start times must lie in [0, duration).")
        return names, times

    def run_simulation(self, fname: str, mute=False) -> dict:
        """Write inputs, run the C++ solver, and return the relevant arrays. if mute==True, the C++ code stdout output is ignored."""
        self.N_samples = int(self.sr * self.duration)
        self.t = np.linspace(0, self.duration, self.N_samples)
        self.PinVec = self.Psub(self.t)
        names, times = self._check_phonemes()

        with h5py.File(fname, "w") as f:
            f.attrs["sr"] = self.sr
            f.attrs["duration"] = self.duration
            f["Psub"] = self.PinVec
            f["t"] = self.t

            f.attrs["l0"] = self.l0

            f.attrs["yieldingWalls"] = self.yielding_walls
            f.attrs["radiation"] = self.radiation
            f.attrs["computePowers"] = self.compute_powers
            f.attrs["storeSpatialDistributionsVT"] = self.store_spatial_distributions_vt

            # Phoneme sequence. np.bytes_ gives a fixed-length HDF5 string, which is what
            # ResultsStorage::readAttribute(std::string) expects (a python str would be variable-length).
            f.attrs["phonemes"] = np.bytes_(" ".join(names))
            f["phonemeTimes"] = times
            f.attrs["closingTime"] = self.closing_time
            f.attrs["openingTime"] = self.opening_time

            # Larynx parameters
            f.attrs["a_ct"] = self.a_ct
            f.attrs["a_ta"] = self.a_ta
            f.attrs["a_lc"] = self.a_lc

            f.attrs["noiseRatio"] = self.noise_ratio
            f.attrs["kt"] = self.kt
            f.attrs["epsilonSmooth"] = self.epsilon_smooth
            f.attrs["lambdaSav"] = self.lambda_sav

            f.attrs["storeLarynxState"] = self.store_larynx_state
            f.attrs["storePressureDrop"] = self.store_pressure_drop
            f.attrs["storeGlottalFlow"] = self.store_glottal_flow
            f.attrs["storeEpsilonSav"] = self.store_epsilon_sav

        subprocess.run(
            [self.program_directory, f"{path.realpath(fname)}"],
            check=True,
            stdout=subprocess.DEVNULL if mute else None,
        )

        with h5py.File(fname, "r") as f:
            results = {}
            results["rho0"] = f.attrs["rho0"]
            results["c0"] = f.attrs["c0"]
            results["Psub"] = self.PinVec
            results["radiatedPressure"] = f["radiatedPressure"][:]
            results["radiatedFlow"] = f["radiatedFlow"][:]
            results["inputPressure"] = f["inputPressure"][:]
            if (self.store_spatial_distributions_vt):
                results["densityDistribution"] = f["densityDistribution"][:]
                results["velocityDistribution"] = f["velocityDistribution"][:]
            if (self.store_larynx_state):
                results["foldsDisplacement"] = f["foldsDisplacement"][:]
                results["effectiveOpenings"] = f["effectiveOpenings"][:]
            if (self.store_glottal_flow):
                results["glottalFlow"] = f["glottalFlow"][:]
            if (self.store_pressure_drop):
                results["pressureDrop"] = f["pressureDrop"][:]
            if (self.store_epsilon_sav):
                results["epsilonSav"] = f["epsilonSav"][:]

            if (self.compute_powers):
                results["PStoredFluid"] = f["PStoredFluid"][:]
                results["PStoredFluidKinetic"] = f["PStoredFluidKinetic"][:]
                results["PStoredFluidPotential"] = f["PStoredFluidPotential"][:]
                results["PStoredWalls"] = f["PStoredWalls"][:]
                results["PStoredRadiation"] = f["PStoredRadiation"][:]
                results["PDissWalls"] = f["PDissWalls"][:]
                results["PDissRadiation"] = f["PDissRadiation"][:]
                results["PExchanged"] = f["PExchanged"][:]
                results["Ptot"] = f["Ptot"][:]
            return results


if __name__ == "__main__":
    runner = VoicePhonemeSequence(
        "../build/examples/phonos-voice_phoneme_sequence_example")
    mute = False
    runner.lambda_sav = 1000
    runner.epsilon_smooth = 1e-4

    Pmax = 800
    ramp = 0.1
    runner.duration = 2.0

    def smoothstep(x):
        x = np.clip(x, 0, 1)
        return x * x * (3 - 2 * x)

    def Psub(t):
        # Smooth rise and fall of the subglottal pressure
        return Pmax * smoothstep(t / ramp) * smoothstep((runner.duration - ramp - t) / ramp)

    runner.Psub = Psub

    # /apa/ with a closure starting at 1 s and lasting 0.15 s
    runner.phonemes = [("a", 0.0), ("k", 1.0), ("a", 1.5)]
    runner.closing_time = 0.06
    runner.opening_time = 0.001

    runner.compute_powers = True
    runner.store_pressure_drop = True
    runner.store_glottal_flow = True
    runner.store_larynx_state = True
    runner.store_epsilon_sav = True
    runner.store_spatial_distributions_vt = True

    results = runner.run_simulation("VoicePhonemeSequenceExample.hdf5", mute)
    write("voicePhoneme.wav", runner.sr,
          results["radiatedPressure"] / np.max(np.abs(results["radiatedPressure"])))
    write("voicePhonemeFlow.wav", runner.sr,
          np.diff(results["radiatedFlow"]) / np.max(np.abs(np.diff(results["radiatedFlow"]))))

    # Plotting stuff
    fig1 = plt.figure()
    plt.imshow(results["densityDistribution"].T * 340 * 340, aspect="auto")
    plt.colorbar()
    plt.suptitle("Pressure distribution")
    plt.xlabel("Distance to glottis (no unit)")
    plt.ylabel("Time (no unit)")

    fig2 = plt.figure()
    plt.imshow(results["velocityDistribution"].T, aspect="auto")
    plt.colorbar()
    plt.suptitle("Velocity distribution")
    plt.xlabel("Distance to glottis (no unit)")
    plt.ylabel("Time (no unit)")

    plt.show(block=True)
