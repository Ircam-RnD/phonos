#include "voice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace phonos {

namespace {
// Sets every element of a flat container (std::vector / std::array) to zero
template<typename V>
void ZeroVec(V& v)
{
    std::fill(v.begin(), v.end(), typename V::value_type(0));
}
// Sets every element of a container of flat containers to zero
template<typename M>
void ZeroMat(M& m)
{
    for (auto& row: m) {
        ZeroVec(row);
    }
}
template<typename V>
typename V::value_type Dot(const V& a, const V& b)
{
    typename V::value_type sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += a[i] * b[i];
    }
    return sum;
}
} // namespace

template<VFPairModel vf_pair, typename ftype>
Voice<vf_pair, ftype>::Voice(ftype samplerate, bool yielding_walls)
{
    constexpr int N = vf_pair::get_N();

    sr_ = samplerate;
    dt_ = 1 / sr_;

    vfs_ = std::make_shared<vf_pair>();

    resonator_ = std::make_shared<WebsterFDTD<ftype>>(sr_);
    resonator_->set_yielding_walls(yielding_walls);
    resonator_->set_time_varying_geometry(true);

    A0_inv_ = dt_;

    // Allocate all N-sized work vectors once, here, so Process() never has to
    p_ = std::vector<std::vector<ftype>>(2, std::vector<ftype>(N, ftype(0)));
    q_ = std::vector<std::vector<ftype>>(2, std::vector<ftype>(N, ftype(0)));
    Psub_centered_.assign(2, ftype(0));
    Psub_.assign(2, ftype(0));
    r_.assign(2, ftype(0));

    g_sav_.assign(N, ftype(0));
    Fnl_.assign(N, ftype(0));
    Minv_p_.assign(N, ftype(0));
    Minv_p_next_.assign(N, ftype(0));
    Minv_g_.assign(N, ftype(0));
    Minv_Psup_.assign(N, ftype(0));
    KOp_result_.assign(N, ftype(0));
    ROp_result_.assign(N, ftype(0));
    rhs_.assign(N, ftype(0));
    qmid_.assign(N, ftype(0));
    effective_surfaces_Psub_.assign(N, ftype(0));
    effective_surfaces_Psup_.assign(N, ftype(0));
    C1_feedback_.assign(N, ftype(0));

    u_woodburry_ = std::vector<std::vector<ftype>>(2, std::vector<ftype>(N, ftype(0)));
    v_woodburry_ = std::vector<std::vector<ftype>>(2, std::vector<ftype>(N, ftype(0)));
    woodburry_inv_ = std::vector<std::vector<ftype>>(2, std::vector<ftype>(2, ftype(0)));

    ZeroMat(p_);
    ZeroMat(q_);
    ZeroVec(r_);
    ZeroVec(Psub_centered_);
    ZeroVec(Psub_);

    ZeroVec(g_sav_);
    ZeroVec(Fnl_);
};

template<VFPairModel vf_pair, typename ftype>
void Voice<vf_pair, ftype>::DspSetup(ftype samplerate, Articulation* art)
{
    sr_ = samplerate;
    dt_ = 1 / sr_;
    resonator_->DspSetup(samplerate, art);

    A0_inv_ = dt_;

    ZeroMat(p_);
    ZeroMat(q_);
    ZeroVec(r_);
    ZeroVec(Psub_centered_);
    ZeroVec(Psub_);
    Psup_ = 0;

    a_resonator_ = b_resonator_ = C0_feedback_ = 0;
    sub_glottal_flow = sup_glottal_flow = 0;
}

template<VFPairModel vf_pair, typename ftype>
void Voice<vf_pair, ftype>::ComputeNonlinearDissipationCoefficient()
{
    mean_flow_ = vfs_->ComputeFlow(Psub_[idx_now_], Psup_);
    Rk_ = mean_flow_ / (Psub_[idx_now_] - Psup_ + std::copysign(1e-14, Psub_[idx_now_] - Psup_));
}

template<VFPairModel vf_pair, typename ftype>
void Voice<vf_pair, ftype>::ComputeSavVector()
{
    constexpr int N = vf_pair::get_N();
    const auto& q_next = q_[idx_next_];
    const auto& q_now = q_[idx_now_];

    Enl_ = vfs_->Enl(q_next);
    vfs_->Fnl(q_next, Fnl_);
    const ftype inv_norm = 1 / (std::sqrt(2 * Enl_) + ftype(1e-14));
    for (int i = 0; i < N; ++i) {
        g_sav_[i] = Fnl_[i] * inv_norm;
    }

    if (control_term_) {
        for (int i = 0; i < N; ++i) {
            qmid_[i] = ftype(0.5) * (q_next[i] + q_now[i]);
        }
        Enl_ = vfs_->Enl(qmid_, true);

        epsilon_sav_ = r_[idx_now_] - std::sqrt(2 * Enl_);

        vfs_->MinvOp(p_[idx_now_], Minv_p_);
        ftype l1_norm = 0;
        for (int i = 0; i < N; ++i) {
            l1_norm += std::abs(Minv_p_[i]);
        }

        const auto& p_now = p_[idx_now_];
        for (int i = 0; i < N; ++i) {
            const ftype sign = (p_now[i] > 0) ? ftype(1) : ftype(-1);
            g_sav_[i] -= lambda_sav_ * epsilon_sav_ * sign / (l1_norm + ftype(1e-14));
        }
    }
}

template<VFPairModel vf_pair, typename ftype>
void Voice<vf_pair, ftype>::Process(ftype Pin, ftype Q_chirp)
{
    constexpr int N = vf_pair::get_N();

    // auto mass_matrix_inv_left = mass_matrix_inv_.diagonal().head(3).asDiagonal();
    // auto mass_matrix_inv_right = mass_matrix_inv_.diagonal().tail(3).asDiagonal();

    // if (compute_powers_) {
    //     // Optional computations needed for power balance variables
    //     pmid_ = 0.5 * (p_(idx_now_, Eigen::placeholders::all) + p_(idx_next_, Eigen::placeholders::all)).transpose();
    //     sub_glottal_flow = -Rk_ * (Psub_(idx_next_) - Psup_) +
    //                        effective_surfaces_Psub_left_.transpose() * mass_matrix_inv_left * pmid_.head(3) +
    //                        effective_surfaces_Psub_right_.transpose() * mass_matrix_inv_right * pmid_.tail(3);
    //     dissipated_power_flow_ = Rk_ * pow(Psub_(idx_next_) - Psup_, 2);
    //     dissipated_power_folds_ = pmid_.head(3).transpose() * mass_matrix_inv_left * dissipation_matrix_left_ *
    //                               mass_matrix_inv_left * pmid_.head(3);
    //     dissipated_power_folds_ += pmid_.tail(3).transpose() * mass_matrix_inv_right * dissipation_matrix_left_ *
    //                                mass_matrix_inv_right * pmid_.tail(3);
    //     dissipated_power_ = dissipated_power_flow_ + dissipated_power_folds_;

    //     external_power_sub_ = sub_glottal_flow * Psub_(idx_next_);
    //     external_power_sup_ = sup_glottal_flow * Psup_;
    //     external_power_ = external_power_sub_ + external_power_sup_;
    // }
    // Step 0: Advance state
    idx_now_ = idx_next_;
    idx_next_ = (idx_now_ + 1) % 2;

    auto& p_now = p_[idx_now_];
    auto& p_next = p_[idx_next_];
    auto& q_now = q_[idx_now_];
    auto& q_next = q_[idx_next_];

    Psub_centered_[idx_next_] = Pin;                                                        // P^{n+1}
    Psub_[idx_next_] = (Psub_centered_[idx_next_] + Psub_centered_[idx_now_]) * ftype(0.5); // P^{n+1/2}
    // Step 1: q_ update
    vfs_->MinvOp(p_now, Minv_p_);
    for (int i = 0; i < N; ++i) {
        q_next[i] = q_now[i] + dt_ * Minv_p_[i];
    }

    // Step 2: Rk_ and g_sav_ explicit computation
    vfs_->FillIntermediary(q_next);
    vfs_->EffectiveAreas(effective_surfaces_Psub_, effective_surfaces_Psup_);
    ComputeNonlinearDissipationCoefficient();
    ComputeSavVector();

    // Step 3: get resonator_ feedback coefficients
    std::tie(a_resonator_, b_resonator_) = resonator_->GetIOLinearDependencyCoefficients();

    const ftype inv_coupling = 1 / (Rk_ + 1 / b_resonator_);
    C0_feedback_ = inv_coupling * (a_resonator_ / b_resonator_ + Rk_ * Psub_[idx_next_] +
                                   ftype(0.5) * Dot(effective_surfaces_Psub_, Minv_p_));
    vfs_->MinvOp(effective_surfaces_Psup_, Minv_Psup_);
    for (int i = 0; i < N; ++i) {
        C1_feedback_[i] = inv_coupling * ftype(0.5) * Minv_Psup_[i];
    }

    // Step 4: solve for pnext using Woodburry
    vfs_->KOp(q_next, KOp_result_);
    vfs_->ROp(Minv_p_, ROp_result_);
    ftype g_dot_Minv_p = Dot(g_sav_, Minv_p_);
    for (int i = 0; i < N; ++i) {
        rhs_[i] = -KOp_result_[i] + 1 / dt_ * p_now[i] - ROp_result_[i] - dt_ / 4 * g_sav_[i] * g_dot_Minv_p -
                  g_sav_[i] * r_[idx_now_] - effective_surfaces_Psub_[i] * Psub_[idx_next_] -
                  effective_surfaces_Psup_[i] * C0_feedback_;
    }

    // U = [dt/4 * g, S_sup] (N x 2, stored as two columns), V = [Minv g ; C1^T] (2 x N, stored as two rows)
    vfs_->MinvOp(g_sav_, Minv_g_);
    for (int i = 0; i < N; ++i) {
        u_woodburry_[0][i] = dt_ * ftype(0.25) * g_sav_[i];
        u_woodburry_[1][i] = effective_surfaces_Psup_[i];
        v_woodburry_[0][i] = Minv_g_[i];
        v_woodburry_[1][i] = C1_feedback_[i];
    }

    // (I + V * A0_inv * U)^{-1}, explicit 2 x 2 inverse
    ftype m[2][2];
    for (int a = 0; a < 2; ++a) {
        for (int b = 0; b < 2; ++b) {
            m[a][b] = (a == b ? ftype(1) : ftype(0)) + A0_inv_ * Dot(v_woodburry_[a], u_woodburry_[b]);
        }
    }
    const ftype inv_det = 1 / (m[0][0] * m[1][1] - m[0][1] * m[1][0]);
    woodburry_inv_[0][0] = m[1][1] * inv_det;
    woodburry_inv_[0][1] = -m[0][1] * inv_det;
    woodburry_inv_[1][0] = -m[1][0] * inv_det;
    woodburry_inv_[1][1] = m[0][0] * inv_det;

    // p_next = A0_inv * rhs - A0_inv^2 * U * inv * (V * rhs)
    const ftype w0 = Dot(v_woodburry_[0], rhs_);
    const ftype w1 = Dot(v_woodburry_[1], rhs_);
    const ftype z0 = woodburry_inv_[0][0] * w0 + woodburry_inv_[0][1] * w1;
    const ftype z1 = woodburry_inv_[1][0] * w0 + woodburry_inv_[1][1] * w1;
    for (int i = 0; i < N; ++i) {
        p_next[i] = A0_inv_ * rhs_[i] - A0_inv_ * A0_inv_ * (u_woodburry_[0][i] * z0 + u_woodburry_[1][i] * z1);
    }

    // Step 5: r_ update
    // Minv is diagonal, hence linear: Minv (p_now + p_next) = Minv p_now + Minv p_next
    vfs_->MinvOp(p_next, Minv_p_next_);
    ftype g_dot_minv_sum = 0;
    for (int i = 0; i < N; ++i) {
        g_dot_minv_sum += g_sav_[i] * (Minv_p_[i] + Minv_p_next_[i]);
    }
    r_[idx_next_] = r_[idx_now_] + ftype(0.5) * dt_ * g_dot_minv_sum;

    // Step 6: Resonator update
    Psup_ = C0_feedback_ + Dot(C1_feedback_, p_next);
    sup_glottal_flow = (Psup_ - a_resonator_) / b_resonator_;
    // sup_glottal_flow
    //     = Rk_ * (Psub_(idx_next_) - Psup_)
    //       + 0.5 * effective_surfaces_Psup_.transpose() * mass_matrix_inv_
    //             * (p_(idx_now_, Eigen::placeholders::all) + p_(idx_next_, Eigen::placeholders::all)).transpose();
    resonator_->Process(sup_glottal_flow, Q_chirp);

    // The optional power-balance block (compute_powers_) is still commented out, as in the original.
};

template class Voice<BodyCoverPair<float>, float>;
template class Voice<BodyCoverPair<double>, double>;

} // namespace phonos