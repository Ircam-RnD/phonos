#include "websterFDTD.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace phonos {

template<typename ftype, int kMaxN>
WebsterFDTD<ftype, kMaxN>::WebsterFDTD(ftype sampleRate, ftype length, Articulation* art)
{
    l0_ = length;
    DspSetup(sampleRate, art);
}

// DspSetup – no heap allocation; all arrays are pre-allocated at construction with fixed size
template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::DspSetup(ftype sampleRate, Articulation* art)
{
    sr_ = sampleRate;
    dt_ = 1 / sr_;

    c02_ = c0_ * c0_; // squared sound velocity

    // Determine N (clamped to kMaxN)
    SetNStability();

    vel_coeff_ = c02_ / rho0_ / h_ * dt_;
    // Spatial grids (write only into active segment)
    std::fill(x_dual_.begin(), x_dual_.end(), ftype(0));
    for (int i = 0; i < N_; ++i) {
        // N_ points linearly spaced from 0 to l0_ (inclusive); N_ >= 2 is guaranteed by SetNStability
        x_primal_[i] = l0_ * static_cast<ftype>(i) / static_cast<ftype>(N_ - 1);
    }
    for (int i = 0; i < N_ - 1; ++i) {
        x_dual_[i] = ftype(0.5) * (x_primal_[i] + x_primal_[i + 1]);
    }

    // Sections
    std::fill(S_target_.begin(), S_target_.end(), ftype(0));
    std::fill(S_direct_.begin(), S_direct_.end(), ftype(0));
    std::fill(S_primal_.begin(), S_primal_.end(), ftype(0));
    std::fill(S_direct_last_.begin(), S_direct_last_.end(), ftype(0));
    std::fill(S_primal_last_.begin(), S_primal_last_.end(), ftype(0));
    std::fill(d_S_primal_.begin(), d_S_primal_.end(), ftype(0));
    std::fill(gamma_primal_.begin(), gamma_primal_.end(), ftype(0));
    if (art) {
        SetTargetGeometryFromArticulation(*art, true);
    } else {
        std::fill_n(S_target_.begin(), N_, ftype(1));
        std::copy_n(S_target_.begin(), N_, S_direct_.begin());
        std::copy_n(S_direct_.begin(), N_, S_direct_last_.begin());
        ComputeDiscreteGeometry();
    }
    S_primal_last_ = S_primal_;
    // std::copy_n(S_primal_.begin(), N_, S_primal_last_.begin());

    // Radiation
    UpdateRadiationParameters();

    // Intermediary arrays reset
    std::fill(d_plus_v_.begin(), d_plus_v_.end(), ftype(0));
    std::fill(intermediary_.begin(), intermediary_.end(), ftype(0));
    std::fill(A_.begin(), A_.end(), ftype(0));
    std::fill(B_.begin(), B_.end(), ftype(0));
    std::fill(C_top_.begin(), C_top_.end(), ftype(0));
    std::fill(C_low_.begin(), C_low_.end(), ftype(0));
    std::fill(D_.begin(), D_.end(), ftype(0));
    std::fill(E_.begin(), E_.end(), ftype(0));
    std::fill(A_walls_.begin(), A_walls_.end(), ftype(0));
    std::fill(B_walls_.begin(), B_walls_.end(), ftype(0));

    // State reset
    flip_ = false;
    for (int k = 0; k < 2; ++k) {
        std::fill(rho_buf_[k].begin(), rho_buf_[k].end(), ftype(0));
        std::fill(vel_buf_[k].begin(), vel_buf_[k].end(), ftype(0));
        std::fill(wall_momentum_buf_[k].begin(), wall_momentum_buf_[k].end(), ftype(0));
        std::fill(wall_displacement_buf_[k].begin(), wall_displacement_buf_[k].end(), ftype(0));
        radiation_flow_buf_[k] = 0;
    }

    UpdateCoefficients();

    // LFPs
    initializeFilters();
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::SetNStability()
{
    h_ = c0_ / sr_;
    N_ = static_cast<int>(std::floor(l0_ / h_));

    if (N_ > kMaxN) {
        N_ = kMaxN;
    }
    if (N_ < 2) {
        N_ = 2;
    }

    h_ = l0_ / N_;
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::SetTargetGeometryFromArticulation(Articulation articulation, bool force_direct)
{
    articulation.getAreas(x_primal_.data(), S_target_.data(), N_);
    if (!time_varying_geometry_ or force_direct) {
        CopyTargetToDirect();
        ComputeDiscreteGeometry();
        UpdateRadiationParameters();
        UpdateCoefficients();
        initializeFilters();
        S_primal_last_ = S_primal_;
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::SetConstantSection(ftype section)
{
    std::fill_n(S_target_.begin(), N_, section);
    if (!time_varying_geometry_) {
        CopyTargetToDirect();
        ComputeDiscreteGeometry();
        UpdateRadiationParameters();
        UpdateCoefficients();
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::ComputeDiscreteGeometry()
{
    for (int i = 0; i < N_ - 1; ++i) {
        S_dual_[i] = ftype(0.5) * (S_direct_[i] + S_direct_[i + 1]);
    }
    S_primal_[0] = S_direct_[0];
    // The following is to ensure stability while keeping direct control of the
    // geometry of the primal grid at the boundaries
    if (S_primal_[0] < ftype(0.5) * S_dual_[0]) {
        S_dual_[0] = 2 * S_primal_[0];
    }
    S_primal_[N_ - 1] = S_direct_[N_ - 1];
    if (S_primal_[N_ - 1] < ftype(0.5) * S_dual_[N_ - 2]) {
        S_dual_[N_ - 2] = 2 * S_primal_[N_ - 1];
    }
    for (int i = 1; i < N_ - 1; ++i) {
        S_primal_[i] = ftype(0.5) * (S_dual_[i - 1] + S_dual_[i]);
    }
    const ftype sqrt_pi = static_cast<ftype>(std::sqrt(M_PI));
    for (int i = 0; i < N_; ++i) {
        gamma_primal_[i] = 2 * std::sqrt(S_primal_[i]) * sqrt_pi; // Assume circular shape
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::UpdateRadiationParameters()
{
    ftype Aout = S_primal_[N_ - 1];
    lip_radius = std::sqrt(Aout / static_cast<ftype>(M_PI));
    ftype Z0 = rho0_ * c0_ / Aout;
    L_rad_ = 8 * lip_radius / (3 * static_cast<ftype>(M_PI) * c0_) * Z0;
    R_rad_ = 128 / (9 * static_cast<ftype>(M_PI) * static_cast<ftype>(M_PI)) * Z0;
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::UpdateCoefficients()
{
    const auto& Sp = S_primal_;
    const auto& Sd = S_dual_;
    const auto& gamma = gamma_primal_;
    auto mw = wall_area_mass_;
    auto rw = wall_area_damping_;
    auto kw = wall_area_stiffness_;

    ftype rhoc2 = rho0_ * c02_;

    for (int i = 0; i < N_; ++i) {
        A_[i] = 1 / dt_;
    }

    if (yielding_walls_) {
        for (int i = 0; i < N_; ++i) {
            intermediary_[i] = 2 / dt_ + rw / mw + kw / (2 * mw) * dt_;
            A_[i] += gamma[i] * rhoc2 / (2 * mw * Sp[i] * intermediary_[i]);

            D_[i] = -2 * rho0_ * gamma[i] / (dt_ * mw * intermediary_[i] * Sp[i]);
            E_[i] = rho0_ * gamma[i] * kw / (intermediary_[i] * Sp[i] * mw);

            A_walls_[i] = intermediary_[i] * ftype(0.5);
            B_walls_[i] = 2 / dt_ - A_walls_[i];
        }
    }

    if (radiation_) {
        A_[N_ - 1] += rhoc2 / (Sp[N_ - 1] * h_) * (1 / (2 * R_rad_) + dt_ / (4 * L_rad_));
    }

    for (int i = 0; i < N_; ++i) {
        B_[i] = 2 / dt_ - A_[i];
    }
    for (int i = 0; i < N_ - 1; ++i) {
        C_top_[i] = -1 / Sp[i] * rho0_ / h_ * Sd[i];
        C_low_[i] = 1 / Sp[i + 1] * rho0_ / h_ * Sd[i];
    }

    F_ = -rho0_ / (h_ * Sp[N_ - 1]); // lips boundary
    G_ = rho0_ / (h_ * Sp[0]);       // Glottis boudary
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::Process(ftype inputFlow, ftype outputFlow)
{
    const int N = N_;

    // References to the current ping-pong buffers (only the first N / N-1 entries are used)
    auto& rho_now = rho_now_ac();
    auto& rho_next = rho_next_ac();
    auto& vel_now = vel_now_ac();
    auto& vel_next = vel_next_ac();

    const auto& A = A_;
    const auto& B = B_;
    const auto& C_top = C_top_;
    const auto& C_low = C_low_;
    const auto& D = D_;
    const auto& E = E_;
    const auto& A_walls = A_walls_;
    const auto& B_walls = B_walls_;

    auto& dv = d_plus_v_;
    const auto& dSp = d_S_primal_;
    const auto& Sp = S_primal_;

    const auto kw = wall_area_stiffness_;
    auto& wdisp_now = wall_displacement_now_ac();
    auto& wdisp_next = wall_displacement_next_ac();
    auto& wp_now = wall_momentum_now_ac();
    auto& wp_next = wall_momentum_next_ac();

    dv[0] = C_top[0] * vel_now[0];

    for (int i = 1; i < N - 1; ++i) {
        dv[i] = C_top[i] * vel_now[i] + C_low[i - 1] * vel_now[i - 1];
    }

    dv[N - 1] = C_low[N - 2] * vel_now[N - 2];

    // Density update
    for (int i = 0; i < N; ++i) {
        ftype acc = B[i] * rho_now[i] + dv[i];
        if (yielding_walls_) {
            acc += D[i] * wp_now[i] + E[i] * wdisp_now[i];
        }
        if (pumped_flow_) {
            acc -= rho0_ * (dSp[i] / Sp[i]);
        }
        rho_next[i] = (1 / A[i]) * acc;
    }

    rho_next[0] += G_ * inputFlow / A[0];
    if (radiation_) {
        rho_next[N - 1] += F_ * radiation_flow_now_ac() / A[N - 1];
        rho_next[N - 1] += F_ * outputFlow / A[N - 1];
        radiation_flow_next_ac() =
            radiation_flow_now_ac() + dt_ * c02_ / L_rad_ * ftype(0.5) * (rho_next[N - 1] + rho_now[N - 1]);
    } else {
        rho_next[N - 1] += F_ * outputFlow / A[N - 1];
    }

    // Velocity update
    for (int i = 0; i < N - 1; ++i) {
        vel_next[i] = vel_now[i] - vel_coeff_ * (rho_next[i + 1] - rho_next[i]);
    }

    // Wall update
    ftype half_dt_over_wall_mass = 0.5 * dt_ / (wall_area_mass_);
    if (yielding_walls_) {
        for (int i = 0; i < N; ++i) {
            const ftype wp =
                1 / A_walls[i] * (B_walls[i] * wp_now[i] - kw * wdisp_now[i] + 0.5 * c02_ * (rho_now[i] + rho_next[i]));

            wp_next[i] = wp;

            wdisp_next[i] = wdisp_now[i] + half_dt_over_wall_mass * (wp_now[i] + wp);
        }
    }

    // Swap buffers to advance state
    flip_ = !flip_;

    if (time_varying_geometry_) {
        update_counter_geometry_ += 1;

        if (update_counter_geometry_ == N_update_geometry_) {
            // Filters sampling rate is adapted at initialization to match the down sampling here
            for (int i = 0; i < N_ && i < N_lpf_; ++i) {
                S_direct_[i] = static_cast<ftype>(lp_filters_[i].Process(static_cast<double>(S_target_[i])));
            }
            ComputeDiscreteGeometry();
            UpdateRadiationParameters();
            UpdateCoefficients();

            if (N_update_geometry_ == 1) {
                std::copy_n(S_direct_.begin(), N_, S_direct_last_.begin());
                // d_S_primal_ uses the previous primal sections, then they are refreshed
                for (int i = 0; i < N_; ++i) {
                    d_S_primal_[i] = (S_primal_[i] - S_primal_last_[i]) / dt_;
                }
                std::copy_n(S_primal_.begin(), N_, S_primal_last_.begin());
            }
            update_counter_geometry_ = 0;
        }
    }
}

template<typename ftype, int kMaxN>
std::tuple<ftype, ftype> WebsterFDTD<ftype, kMaxN>::GetIOLinearDependencyCoefficients()
{
    const auto& rho_now = rho_now_ac();
    const auto& vel_now = vel_now_ac();
    const auto& wp_now = wall_momentum_now_ac();
    const auto& wdisp_now = wall_displacement_now_ac();

    ftype inner = B_[0] * rho_now[0] - S_dual_[0] / S_primal_[0] * rho0_ / h_ * vel_now[0] + D_[0] * wp_now[0] +
                  E_[0] * wdisp_now[0];
    if (pumped_flow_) {
        inner -= rho0_ * (d_S_primal_[0] / S_primal_[0]);
    }
    return {c02_ * ftype(0.5) * (rho_now[0] + (1 / A_[0]) * inner), ftype(0.5) * c02_ * (1 / A_[0]) * G_};
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::set_N_lpf(int num)
{
    N_lpf_ = std::clamp(num, 1, kMaxN + 1);
    for (int i = 0; i < N_lpf_; ++i) {
        lp_filters_[i] = Biquad<ftype>(sr_, kLowPass, 10.0f, 0.0f, 0.7f);
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::set_lp_frequency(int index, ftype freq)
{
    if (index >= 0 && index < N_lpf_) {
        lp_filters_[index].set_freq(freq);
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::set_lp_Q(int index, ftype Q)
{
    if (index >= 0 && index < N_lpf_) {
        lp_filters_[index].set_Q(Q);
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::set_lp_frequencies(ftype freq)
{
    lpf_frequency_ = std::clamp(freq, ftype(0.1), ftype(100.0));
    for (int i = 0; i < N_lpf_; ++i) {
        lp_filters_[i].set_freq(lpf_frequency_);
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::set_lp_Qs(ftype Q)
{
    for (int i = 0; i < N_lpf_; ++i) {
        lp_filters_[i].set_Q(Q);
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::filterSdirectTarget()
{
    for (int i = 0; i < N_ + 1 && i < N_lpf_; ++i) {
        S_target_[i] = static_cast<ftype>(lp_filters_[i].Process(static_cast<double>(S_target_[i])));
    }
}

template<typename ftype, int kMaxN>
void WebsterFDTD<ftype, kMaxN>::initializeFilters()
{
    N_lpf_ = N_; // one filter per direct-grid point
    for (int i = 0; i < N_lpf_; ++i) {
        lp_filters_[i] = Biquad<ftype>(sr_ / N_update_geometry_, kLowPass, lpf_frequency_, 0.0f, 0.5f);
        lp_filters_[i].InitializeState(static_cast<double>(S_target_[i]));
    }
    ComputeDiscreteGeometry();
    UpdateRadiationParameters();
    UpdateCoefficients();
}

// Default to kMaxN = 50, enough for voice at 96000 Hz
template class WebsterFDTD<float>;
template class WebsterFDTD<double>;

// also allow for kMaxN = 300, sould be enough for every musical resonator.
template class WebsterFDTD<float, 300>;
template class WebsterFDTD<double, 300>;

} // namespace phonos