#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

#include "noise_generator.h"
#include "utility/smoothing.h"
#include "vocal_folds/body_cover_vf.h"

namespace phonos {

enum FoldIdentifier { kRight, kLeft, kBoth };

template<typename ftype>
class BodyCoverPair {
public:
    // Necessary interface for the solver
    using scalar_type = ftype;
    using vec_type = std::vector<ftype>;
    using mat_type = std::vector<std::vector<ftype>>;
    using state_type = vec_type;      // Either q or p (size N)
    using half_state_type = vec_type; // Quantities common to both folds (size half_N)

private:
    static constexpr int N{6};
    static constexpr int half_N{3};
    static constexpr int n_elong{4};

    // Both folds
    std::shared_ptr<BodyCoverVF<ftype>> left_vf_, right_vf_;

    // Matrices and intermediary quantities
    vec_type mass_matrix_inv_;                                   // Diagonal, both folds (size N)
    mat_type stiffness_matrix_left_, dissipation_matrix_left_;   // Left fold only (half_N x half_N)
    mat_type stiffness_matrix_right_, dissipation_matrix_right_; // Right fold only (half_N x half_N)
    vec_type elongations_;                                       //

    // The following quantities need to be defined only once for both folds, as they are related to the fluid flow
    vec_type masses_interpenetrations_, areas_below_masses_, smoothed_is_opened_, masses_interpenetrations_derivatives_;

    // Intermediary variables
    ftype area_ratio_{0}, area_min_{0};
    ftype mean_flow_{0};

    ftype inter_0_pow_alpha_{0}, inter_1_pow_alpha_{0}, inter_0_pow_alpha_1_{0}, inter_1_pow_alpha_1_{0};

    /// ----------------------------------- Class specific members ----------------------------------------- ///
    // Fluid parameters
    ftype noise_ratio_{0};
    ftype rho0_{1.2}, c0_{340}, kt_{1.3};
    // Contact parameters
    ftype contact_stiffness_{15}, alpha_contact_stiffness_{1.3};

    // Smoothing at channel closure
    ftype epsilon_smooth_{1e-5};

    // Noise generator
    NoiseGenerator noise_generator_ = NoiseGenerator(NoiseColor::Pink);

    /// ----------------------------------- Small linear algebra helpers ----------------------------------- ///

    // result = E^T * diag(d) * E, with E the (4 x 3) elongation matrix and d of size 4
    static mat_type ElongationTransposeDiagElongation(const vec_type& d)
    {
        const auto& E = BodyCoverVF<ftype>::elongation_matrix_;
        mat_type result(half_N, vec_type(half_N, ftype(0)));
        for (int i = 0; i < half_N; ++i) {
            for (int j = 0; j < half_N; ++j) {
                ftype sum = 0;
                for (int k = 0; k < n_elong; ++k) {
                    sum += E[k][i] * d[k] * E[k][j];
                }
                result[i][j] = sum;
            }
        }
        return result;
    }

    // elongations_ = E * q[offset : offset + half_N]
    void ComputeElongations(const state_type& state_q, int offset)
    {
        const auto& E = BodyCoverVF<ftype>::elongation_matrix_;
        elongations_.assign(n_elong, ftype(0));
        for (int k = 0; k < n_elong; ++k) {
            ftype sum = 0;
            for (int j = 0; j < half_N; ++j) {
                sum += E[k][j] * state_q[offset + j];
            }
            elongations_[k] = sum;
        }
    }

    // Nonlinear energy of one fold, from the current elongations_
    ftype FoldEnl(const vec_type& stiffnesses, ftype eta_stiffness) const
    {
        ftype sum = 0;
        for (int k = 0; k < n_elong; ++k) {
            const ftype e2 = elongations_[k] * elongations_[k];
            sum += stiffnesses[k] * e2 * e2;
        }
        return ftype(0.25) * eta_stiffness * sum;
    }

    // Nonlinear force of one fold, written to out[offset : offset + half_N], from the current elongations_
    void FoldFnl(const vec_type& stiffnesses, ftype eta_stiffness, state_type& out, int offset) const
    {
        const auto& E = BodyCoverVF<ftype>::elongation_matrix_;
        for (int i = 0; i < half_N; ++i) {
            ftype sum = 0;
            for (int k = 0; k < n_elong; ++k) {
                const ftype e = elongations_[k];
                sum += E[k][i] * stiffnesses[k] * e * e * e;
            }
            out[offset + i] = eta_stiffness * sum;
        }
    }

    // out[offset : offset + half_N] = M * x[offset : offset + half_N], with M of size (half_N x half_N)
    static void BlockMatVec(const mat_type& M, const state_type& x, state_type& out, int offset)
    {
        for (int i = 0; i < half_N; ++i) {
            ftype sum = 0;
            for (int j = 0; j < half_N; ++j) {
                sum += M[i][j] * x[offset + j];
            }
            out[offset + i] = sum;
        }
    }

    void RecomputeMatrices(bool update_from_muscles)
    {
        if (update_from_muscles) {
            left_vf_->ComputeParametersFromMuscularActivity();
            right_vf_->ComputeParametersFromMuscularActivity();
        } else {
            left_vf_->FillDissipationCoefficients();
            right_vf_->FillDissipationCoefficients();
        }

        const vec_type left_masses = left_vf_->masses();
        const vec_type right_masses = right_vf_->masses();
        for (int i = 0; i < half_N; ++i) {
            mass_matrix_inv_[i] = ftype(1) / left_masses[i];
            mass_matrix_inv_[half_N + i] = ftype(1) / right_masses[i];
        }

        stiffness_matrix_left_ = ElongationTransposeDiagElongation(left_vf_->stiffnesses());
        stiffness_matrix_right_ = ElongationTransposeDiagElongation(right_vf_->stiffnesses());

        dissipation_matrix_left_ = ElongationTransposeDiagElongation(left_vf_->dissipation_coefficients());
        dissipation_matrix_right_ = ElongationTransposeDiagElongation(right_vf_->dissipation_coefficients());

        // The left vocal fold is arbitrary taken as reference to update contact stiffness
        contact_stiffness_ = 3 * left_vf_->stiffnesses()[1]; // Also arbitrary upper stiffness
    }

    // Applies a setter to the requested fold(s)
    template<typename F>
    void ApplyToFolds(FoldIdentifier fold_id, F&& f)
    {
        switch (fold_id) {
        case kLeft: f(*left_vf_); break;
        case kRight: f(*right_vf_); break;
        default:
            f(*left_vf_);
            f(*right_vf_);
            break;
        }
    }

public:
    static inline constexpr int get_N() { return N; };
    static inline constexpr int get_half_N() { return half_N; };

    BodyCoverPair():
        mass_matrix_inv_(N, ftype(0)),
        stiffness_matrix_left_(half_N, vec_type(half_N, ftype(0))),
        dissipation_matrix_left_(half_N, vec_type(half_N, ftype(0))),
        stiffness_matrix_right_(half_N, vec_type(half_N, ftype(0))),
        dissipation_matrix_right_(half_N, vec_type(half_N, ftype(0))),
        elongations_(n_elong, ftype(0)),
        masses_interpenetrations_(half_N, ftype(0)),
        areas_below_masses_(half_N, ftype(0)),
        smoothed_is_opened_(half_N, ftype(0)),
        masses_interpenetrations_derivatives_(half_N, ftype(0))
    {
        left_vf_ = std::make_shared<BodyCoverVF<ftype>>();
        right_vf_ = std::make_shared<BodyCoverVF<ftype>>();

        RecomputeMatrices(true);
    };

    void FillIntermediary(const state_type& state_q)
    {
        const vec_type left_rest = left_vf_->rest_positions();
        const vec_type right_rest = right_vf_->rest_positions();
        const vec_type left_lengths = left_vf_->lengths();
        const vec_type right_lengths = right_vf_->lengths();

        for (int i = 0; i < half_N; ++i) {
            const ftype interpenetration = state_q[i] - left_rest[i] + state_q[half_N + i] - right_rest[i];

            // `softplus` is the scalar version of the smoothing function in utility/smoothing.h
            areas_below_masses_[i] =
                ftype(0.5) * (left_lengths[i] + right_lengths[i]) * softplus(-interpenetration, epsilon_smooth_);
            smoothed_is_opened_[i] = (ftype(1) - std::tanh(interpenetration / epsilon_smooth_)) / 2;

            masses_interpenetrations_[i] = (interpenetration > 0) ? interpenetration : ftype(0);
        }

        inter_0_pow_alpha_ = std::pow(masses_interpenetrations_[0], alpha_contact_stiffness_);
        inter_1_pow_alpha_ = std::pow(masses_interpenetrations_[1], alpha_contact_stiffness_);
        inter_0_pow_alpha_1_ = masses_interpenetrations_[0] * inter_0_pow_alpha_;
        inter_1_pow_alpha_1_ = masses_interpenetrations_[1] * inter_1_pow_alpha_;
    };

    void EffectiveAreas(state_type& out_area_P_sub, state_type& out_area_P_sup)
    {
        area_ratio_ = areas_below_masses_[1] / (areas_below_masses_[0] + ftype(1e-14));
        out_area_P_sub.assign(N, ftype(0));
        out_area_P_sup.assign(N, ftype(0));

        const vec_type left_lengths = left_vf_->lengths();
        const vec_type right_lengths = right_vf_->lengths();
        const vec_type left_thick = left_vf_->thicknesses();
        const vec_type right_thick = right_vf_->thicknesses();

        if (area_ratio_ > 1) {
            for (int i = 0; i < half_N; ++i) {
                out_area_P_sup[i] = left_lengths[i] * left_thick[i] * smoothed_is_opened_[i];
                out_area_P_sup[half_N + i] = right_lengths[i] * right_thick[i] * smoothed_is_opened_[i];
            }

            // The body mass should never be exposed to fluid pressure
            out_area_P_sup[2] = 0;
            out_area_P_sup[half_N + 2] = 0;
        } else {
            const ftype ratio_sq = area_ratio_ * area_ratio_;

            out_area_P_sub[0] = left_lengths[0] * left_thick[0] * (1 - ratio_sq) * smoothed_is_opened_[0];
            out_area_P_sup[0] = left_lengths[0] * left_thick[0] * ratio_sq * smoothed_is_opened_[0];
            out_area_P_sup[1] = left_lengths[1] * left_thick[1] * smoothed_is_opened_[1];

            out_area_P_sub[half_N] = right_lengths[0] * right_thick[0] * (1 - ratio_sq) * smoothed_is_opened_[0];
            out_area_P_sup[half_N] = right_lengths[0] * right_thick[0] * ratio_sq * smoothed_is_opened_[0];
            out_area_P_sup[half_N + 1] = right_lengths[1] * right_thick[1] * smoothed_is_opened_[1];
        }
    };

    ftype ComputeFlow(const ftype& Psub, const ftype& Psup)
    {
        area_min_ = std::min(areas_below_masses_[0], areas_below_masses_[1]);
        mean_flow_ = area_min_ * std::sqrt(2 / (kt_ * rho0_) * std::abs(Psub - Psup)) * sgn(Psub - Psup);
        return mean_flow_ * (1 + noise_ratio_ * (noise_generator_.Process() + 1) / 2.f);
    };

    ftype Enl(const state_type& state_q, bool recompute_intermediary = false)
    {
        if (recompute_intermediary) {
            FillIntermediary(state_q);
        }
        ftype Enl = 0;

        // Left fold
        ComputeElongations(state_q, 0);
        Enl += FoldEnl(left_vf_->stiffnesses(), left_vf_->eta_stiffness());

        // Right fold
        ComputeElongations(state_q, half_N);
        Enl += FoldEnl(right_vf_->stiffnesses(), right_vf_->eta_stiffness());

        // Contact
        Enl += contact_stiffness_ * (inter_0_pow_alpha_1_ + inter_1_pow_alpha_1_) / (alpha_contact_stiffness_ + 1);

        return Enl;
    };

    void Fnl(const state_type& state_q, state_type& out, bool recompute_intermediary = false)
    {
        if (recompute_intermediary) {
            FillIntermediary(state_q);
        }
        if (out.size() != static_cast<std::size_t>(N)) {
            out.assign(N, ftype(0));
        }

        // Left fold
        ComputeElongations(state_q, 0);
        FoldFnl(left_vf_->stiffnesses(), left_vf_->eta_stiffness(), out, 0);

        // Right fold
        ComputeElongations(state_q, half_N);
        FoldFnl(right_vf_->stiffnesses(), right_vf_->eta_stiffness(), out, half_N);

        // Contact
        out[0] += contact_stiffness_ * inter_0_pow_alpha_;
        out[1] += contact_stiffness_ * inter_1_pow_alpha_;
        out[3] += contact_stiffness_ * inter_0_pow_alpha_;
        out[4] += contact_stiffness_ * inter_1_pow_alpha_;
    };

    void KOp(const state_type& state_q, state_type& out)
    {
        if (out.size() != static_cast<std::size_t>(N)) {
            out.assign(N, ftype(0));
        }
        BlockMatVec(stiffness_matrix_left_, state_q, out, 0);
        BlockMatVec(stiffness_matrix_right_, state_q, out, half_N);
    };
    void ROp(const state_type& state_p, state_type& out)
    {
        if (out.size() != static_cast<std::size_t>(N)) {
            out.assign(N, ftype(0));
        }
        BlockMatVec(dissipation_matrix_left_, state_p, out, 0);
        BlockMatVec(dissipation_matrix_right_, state_p, out, half_N);
    };
    state_type MinvOp(const state_type& state_p)
    {
        state_type out(N);
        for (int i = 0; i < N; ++i) {
            out[i] = mass_matrix_inv_[i] * state_p[i];
        }
        return out;
    };

    half_state_type ReadEffectiveOpenings() { return areas_below_masses_; };

    /// ----------------------------------- Control functions ----------------------------------------- ///
    void set_rest_positions(const half_state_type& rest_positions, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_rest_positions(rest_positions); });
    };
    void set_rest_positions(const ftype& lower, const ftype& upper, const ftype& body, FoldIdentifier fold_id = kBoth)
    {
        set_rest_positions(half_state_type{lower, upper, body}, fold_id);
    };

    void set_masses(const half_state_type& masses, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_masses(masses); });
        RecomputeMatrices(false);
    };
    void set_masses(const ftype& lower, const ftype& upper, const ftype& body, FoldIdentifier fold_id = kBoth)
    {
        set_masses(half_state_type{lower, upper, body}, fold_id);
    };

    void set_length(const ftype& length, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_length(length); });
    };

    void set_thicknesses(const half_state_type& thicknesses, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_thicknesses(thicknesses); });
        RecomputeMatrices(false);
    };
    void set_thicknesses(const ftype& lower, const ftype& upper, const ftype& body, FoldIdentifier fold_id = kBoth)
    {
        set_thicknesses(half_state_type{lower, upper, body}, fold_id);
    };

    void set_stiffnesses(const vec_type& stiffnesses, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_stiffnesses(stiffnesses); });
        RecomputeMatrices(false);
    };
    void set_stiffnesses(const ftype& lower,
                         const ftype& upper,
                         const ftype& body,
                         const ftype& coupling,
                         FoldIdentifier fold_id = kBoth)
    {
        set_stiffnesses(vec_type{lower, upper, body, coupling}, fold_id);
    };

    void set_eta_stiffness(const ftype& eta_stiffness, FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) { vf.set_eta_stiffness(eta_stiffness); });
    }
    void set_contact_stiffness(const ftype& contact_stiffness)
    {
        contact_stiffness_ = std::clamp(contact_stiffness, ftype(0), ftype(1e3));
    }
    void set_alpha_contact_stiffness(const ftype& alpha_contact_stiffness)
    {
        alpha_contact_stiffness_ = std::clamp(alpha_contact_stiffness, ftype(1), ftype(5));
    }

    void set_muscles_activation(const ftype& ct_activity,
                                const ftype& ta_activity,
                                const ftype& lc_activity,
                                FoldIdentifier fold_id = kBoth)
    {
        ApplyToFolds(fold_id, [&](BodyCoverVF<ftype>& vf) {
            vf.SetCricothyroidActivity(ct_activity);
            vf.SetThyroarytenoidActivity(ta_activity);
            vf.SetCricoarytenoidActivity(lc_activity);
        });
        RecomputeMatrices(true);
    };

    // void set_xi(const ftype xi, FoldIdentifier fold_id = kBoth)
    // {
    //     switch (fold_id) {
    //     case kLeft: left_vf_.xi_ = std::clamp(xi, ftype(0), ftype(1e12)); break;
    //     case kRight: right_vf_.xi_ = std::clamp(xi, ftype(0), ftype(1e12)); break;
    //     default:
    //         left_vf_.xi_ = std::clamp(xi, ftype(0), ftype(1e12));

    //         right_vf_.xi_ = std::clamp(xi, ftype(0), ftype(1e12));
    //         break;
    //     }
    // }

    void set_c0(const ftype& c0) { c0_ = std::clamp(c0, ftype(300), ftype(380)); }
    void set_rho0(const ftype& rho0) { rho0_ = std::clamp(rho0, ftype(1), ftype(15)); }
    void set_kt(const ftype& kt) { kt_ = std::clamp(kt, ftype(1), ftype(2)); }

    void set_epsilon_smooth(const ftype& epsilon_smooth)
    {
        epsilon_smooth_ = std::clamp(epsilon_smooth, ftype(1e-6), ftype(1e-2));
    }
    void set_noise_ratio(const ftype& noise_ratio) { noise_ratio_ = std::clamp(noise_ratio, ftype(0), ftype(1)); }
    void set_gender(Gender gender)
    {
        left_vf_->set_gender(gender);
        right_vf_->set_gender(gender);
    }

    // Getters
    inline half_state_type get_rest_positions(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->rest_positions() : left_vf_->rest_positions();
    };

    inline half_state_type get_masses(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->masses() : left_vf_->masses();
    };

    inline half_state_type get_lengths(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->lengths() : left_vf_->lengths();
    };
    inline half_state_type get_thicknesses(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->thicknesses() : left_vf_->thicknesses();
    };
    inline vec_type get_stiffnesses(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->stiffnesses() : left_vf_->stiffnesses();
    };
    inline ftype get_eta_stiffness(FoldIdentifier fold_id = kBoth)
    {
        return (fold_id == kRight) ? right_vf_->eta_stiffness() : left_vf_->eta_stiffness();
    }

    inline ftype get_contact_stiffness() { return contact_stiffness_; }
    inline ftype get_alpha_contact_stiffness() { return alpha_contact_stiffness_; }
    // inline ftype get_xi(FoldIdentifier fold_id = kBoth)
    // {
    //     if (fold_id == kRight) {
    //         return right_vf_.xi_;
    //     } else {
    //         return left_vf_.xi_;
    //     }
    // }

    inline ftype get_c0() { return c0_; }
    inline ftype get_rho0() { return rho0_; }
    inline ftype get_kt() { return kt_; }

    inline ftype get_epsilon_smooth() { return epsilon_smooth_; }
    inline ftype get_noise_ratio() { return noise_ratio_; }

    inline Gender get_gender() { return left_vf_->get_gender(); }
};

} // namespace phonos