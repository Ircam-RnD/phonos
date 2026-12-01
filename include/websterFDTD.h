#pragma once

#include <articulation.h>
#include <utility/biquad.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <iostream>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace phonos {

// Maximum number of discretization elements supported is kMaxN.
// All arrays are pre-allocated to this size (at construction) to avoid dynamic allocation
// during real-time processing and to make DspSetup / Process safe to
// call from different threads without heap-reallocation races.

template<typename ftype, int kMaxN = 50>
class WebsterFDTD {
public:
    // Fixed-capacity arrays. Only the first N_ (or N_ - 1) elements are active.
    using ArrayN = std::vector<ftype>;   // capacity kMaxN
    using ArrayNm1 = std::vector<ftype>; // capacity kMaxN - 1

private:
    static ArrayN Zeros(std::size_t n) { return ArrayN(n, ftype(0)); }

    // Physical parameters
    ftype c0_{340}, rho0_{1.2}, l0_{17e-2}, c02_{0.0};                               // Acoustic
    ftype lip_radius{0}, L_rad_{0}, R_rad_{0};                                       // Radiation
    ftype wall_area_mass_{15}, wall_area_stiffness_{3e6}, wall_area_damping_{16000}; // Yielding walls, per-area values

    // General settings
    bool radiation_{true};
    bool yielding_walls_{false};
    bool time_varying_geometry_{false},
        pumped_flow_{true}; // If pumped flow is off, then geometry can be updated once per buffer
    int N_update_geometry_{1};
    int update_counter_geometry_{0};
    // Articulation
    // S_target_ has kMaxN + 1 entries: the geometry setters may write N_ + 1 values.
    ArrayN S_direct_ = Zeros(kMaxN), S_direct_last_ = Zeros(kMaxN);
    ArrayN S_target_ = Zeros(kMaxN + 1);
    ArrayNm1 S_dual_ = Zeros(kMaxN - 1);
    ArrayN S_primal_ = Zeros(kMaxN), S_primal_last_ = Zeros(kMaxN), d_S_primal_ = Zeros(kMaxN);
    ArrayN gamma_primal_ = Zeros(kMaxN); // Circumference

    // Discretization parameters
    ftype dt_{0}, sr_{0}, h_{0};
    ArrayNm1 x_dual_ = Zeros(kMaxN - 1);
    ArrayN x_primal_ = Zeros(kMaxN);
    int N_{0}; // Active number of elements; always <= kMaxN

    // State variables, ping-pong buffer
    bool flip_ = false;

    ArrayN rho_buf_[2] = {Zeros(kMaxN), Zeros(kMaxN)};               // Acoustic density
    ArrayNm1 vel_buf_[2] = {Zeros(kMaxN - 1), Zeros(kMaxN - 1)};     // Acoustic velocity
    ArrayN wall_momentum_buf_[2] = {Zeros(kMaxN), Zeros(kMaxN)};     // Per-area wall momentum
    ArrayN wall_displacement_buf_[2] = {Zeros(kMaxN), Zeros(kMaxN)}; // Wall radial displacement
    ftype radiation_flow_buf_[2] = {0, 0};                           // Radiation flow
    // accessors
    auto& rho_now_ac() { return rho_buf_[flip_]; }
    auto& rho_next_ac() { return rho_buf_[!flip_]; }
    auto& vel_now_ac() { return vel_buf_[flip_]; }
    auto& vel_next_ac() { return vel_buf_[!flip_]; }
    auto& wall_momentum_now_ac() { return wall_momentum_buf_[flip_]; }
    auto& wall_momentum_next_ac() { return wall_momentum_buf_[!flip_]; }
    auto& wall_displacement_now_ac() { return wall_displacement_buf_[flip_]; }
    auto& wall_displacement_next_ac() { return wall_displacement_buf_[!flip_]; }
    auto& radiation_flow_now_ac() { return radiation_flow_buf_[flip_]; }
    auto& radiation_flow_next_ac() { return radiation_flow_buf_[!flip_]; }

    // LPF  (N_lpf_ <= kMaxN + 1)
    std::array<Biquad<ftype>, kMaxN + 1> lp_filters_;
    float lpf_frequency_{10.0f};
    int N_lpf_{kMaxN + 1};

    // FDTD coefficient arrays
    ArrayN intermediary_ = Zeros(kMaxN);
    ArrayN d_plus_v_ = Zeros(kMaxN), A_ = Zeros(kMaxN), B_ = Zeros(kMaxN), D_ = Zeros(kMaxN), E_ = Zeros(kMaxN),
           A_walls_ = Zeros(kMaxN), B_walls_ = Zeros(kMaxN);
    ftype F_, G_;
    ftype vel_coeff_;
    ArrayNm1 C_top_ = Zeros(kMaxN - 1), C_low_ = Zeros(kMaxN - 1);

    // Private helpers
    void SetNStability();
    void ComputeDiscreteGeometry();
    void UpdateRadiationParameters();
    void UpdateCoefficients();

    void filterSdirectTarget();
    void set_N_lpf(int num);

    // Copies the first N_ target sections to the direct sections
    void CopyTargetToDirect() { std::copy_n(S_target_.begin(), N_, S_direct_.begin()); }

public:
    WebsterFDTD(ftype sampleRate, ftype length = ftype(17e-2), Articulation* art = nullptr);

    // Recomputes everything
    void DspSetup(ftype sampleRate, Articulation* art = nullptr);

    // Geometry setters
    template<typename intype>
    void SetTargetGeometryPiecewiseLinear(intype const* in, std::size_t const size)
    {
        if (size < 2) {
            throw std::invalid_argument("Need at least 2 points for piecewise linear interpolation");
        }

        std::vector<ftype> interpolated_area(N_ + 1, 0.);

        // Input grid spacing in index units: output point i sits at
        // position t = i * (size - 1) / N_ on the input index axis.
        for (std::size_t i = 0; i <= static_cast<std::size_t>(N_); ++i) {
            ftype const t = static_cast<ftype>(i) * static_cast<ftype>(size - 1) / static_cast<ftype>(N_);

            std::size_t index = static_cast<std::size_t>(t);
            if (index >= size - 1) {
                index = size - 2; // clamp so index + 1 is valid
            }
            ftype const frac = t - static_cast<ftype>(index); // in [0, 1]

            interpolated_area[i] =
                (1 - frac) * static_cast<ftype>(in[index]) + frac * static_cast<ftype>(in[index + 1]);
        }

        for (std::size_t i = 0; i <= static_cast<std::size_t>(N_); ++i) {
            S_target_[i] = std::max(static_cast<ftype>(1e-8), interpolated_area[i]);
        }

        if (!time_varying_geometry_) {
            CopyTargetToDirect();
            ComputeDiscreteGeometry();
            UpdateRadiationParameters();
            UpdateCoefficients();
        }
    }

    template<typename intype>
    void SetTargetGeometry(intype const* in, std::size_t const size)
    {
        // Only write into the active N+1 segment
        std::size_t safe_size = std::min(size, std::size_t(N_ + 1));
        for (std::size_t i = 0; i < safe_size; ++i) {
            S_target_[i] = static_cast<ftype>(std::max(float(1e-8), float(in[i])));
        }
        if (!time_varying_geometry_) {
            CopyTargetToDirect();
            ComputeDiscreteGeometry();
            UpdateRadiationParameters();
            UpdateCoefficients();
        }
    }
    void SetTargetGeometryFromArticulation(Articulation articulation, bool force_direct = false);
    void SetConstantSection(ftype section);

    // Geometry smoothing
    void set_lp_frequency(int index, ftype freq);
    void set_lp_Q(int index, ftype Q);
    void set_lp_frequencies(ftype freq);
    void set_lp_Qs(ftype Q);

    // DSP
    void Process(ftype inputFlow, ftype outputFlow = 0);

    std::tuple<ftype, ftype> GetIOLinearDependencyCoefficients();

    // Listeners
    inline ftype ReadInputPressure() { return c02_ * (rho_now_ac()[0] + rho_next_ac()[0]) * ftype(0.5); }
    inline ftype ReadRadiatedPressure() { return c02_ * (rho_now_ac()[N_ - 1] + rho_next_ac()[N_ - 1]) * ftype(0.5); }

    // The returned vectors have kMaxN (resp. kMaxN - 1) entries, only the first N_ (resp. N_ - 1) are meaningful.
    inline ArrayN ReadCurrentDensityDistribution()
    {
        ArrayN out(kMaxN);
        const auto& now = rho_now_ac();
        const auto& next = rho_next_ac();
        for (int i = 0; i < kMaxN; ++i) {
            out[i] = (now[i] + next[i]) / 2;
        }
        return out;
    }
    inline ArrayNm1 ReadCurrentVelocityDistribution()
    {
        ArrayNm1 out(kMaxN - 1);
        const auto& now = vel_now_ac();
        const auto& next = vel_next_ac();
        for (int i = 0; i < kMaxN - 1; ++i) {
            out[i] = (now[i] + next[i]) / 2;
        }
        return out;
    }

    // Getters
    inline std::size_t get_N() { return static_cast<std::size_t>(N_); }
    inline ftype get_c0() { return c0_; }
    inline ftype get_rho0() { return rho0_; }
    inline ftype get_l0() { return l0_; }
    inline ftype get_wall_area_mass() { return wall_area_mass_; }
    inline ftype get_wall_area_damping() { return wall_area_damping_; }
    inline float get_lpf_frequency() { return lpf_frequency_; }

    void getTargetGeometry(ftype* out, const size_t N)
    {
        if (N == static_cast<size_t>(N_)) {
            for (size_t i = 0; i < N; ++i) {
                out[i] = S_target_[i];
            }
        }
    }

    // Setters
    inline void set_radiation(const bool isRadiating)
    {
        radiation_ = isRadiating;
        UpdateCoefficients();
    }
    inline void set_yielding_walls(const bool isYielding)
    {
        yielding_walls_ = isYielding;
        UpdateCoefficients();
    }
    inline void set_time_varying_geometry(const bool isVarying) { time_varying_geometry_ = isVarying; }
    inline void set_N_update_geometry(const int NUpdateGeometry)
    {
        N_update_geometry_ = std::max(NUpdateGeometry, 1);
        initializeFilters();
        if (NUpdateGeometry > 1) {
            pumped_flow_ = false;
        }
    }
    void set_c0(const ftype sound_velocity)
    {
        c0_ = sound_velocity;
        DspSetup(sr_);
    }
    inline void set_pumped_flow(const bool pumpedFlow)
    {
        // Only sets to on if geometry is varying and updated every sample.
        if (pumpedFlow == true) {
            if (time_varying_geometry_ and (N_update_geometry_ == 1)) {
                pumped_flow_ = pumpedFlow;
            }
        } else {
            pumped_flow_ = pumpedFlow;
        }
    }
    void set_l0(const ftype length)
    {
        l0_ = length;
        DspSetup(sr_);
    }
    void set_rho0(const ftype rest_density)
    {
        rho0_ = rest_density;
        UpdateRadiationParameters();
        UpdateCoefficients();
    }
    void initializeFilters(); //.Can be used to force geometry before begining a simulation with varying geometry
};

} // namespace phonos