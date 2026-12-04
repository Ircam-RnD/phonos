#pragma once

#include <array>
#include <cmath>
#include <memory>
#include <string_view>
#include <tuple>
#include <vector>

#include "noise_generator.h"
#include "utility/maths.h"
#include "utility/smoothing.h"
#include "vocal_folds/body_cover_pair.h"
#include "vocal_folds/vf_pair_model.h"
#include "websterFDTD.h"

namespace phonos {

template<VFPairModel vf_pair, typename ftype>
class Voice {
private:
    // Folds physical parameters are in there
    std::shared_ptr<vf_pair> vfs_;

    // The effective surfaces must however be fold dependant if the folds have different geometries
    std::vector<ftype> effective_surfaces_Psub_, effective_surfaces_Psup_;

    std::vector<ftype> g_sav_, Fnl_;
    ftype Enl_, epsilon_sav_;
    bool const control_term_{true};
    ftype lambda_sav_{10};

    // ftype area_ratio_, area_min_;
    ftype mean_flow_, Rk_;

    ftype a_resonator_, b_resonator_;
    ftype C0_feedback_;
    std::vector<ftype> C1_feedback_;

    ftype A0_inv_;
    std::vector<ftype> KOp_result_;
    std::vector<ftype> ROp_result_;
    std::vector<ftype> rhs_;
    std::vector<std::vector<ftype>> v_woodburry_;
    std::vector<std::vector<ftype>> u_woodburry_;
    std::vector<std::vector<ftype>> woodburry_inv_;
    std::vector<ftype> Minv_p_, Minv_p_next_;
    std::vector<ftype> Minv_g_;
    std::vector<ftype> Minv_Psup_;

    // State
    std::vector<std::vector<ftype>> p_, q_;
    std::vector<ftype> pmid_, qmid_;
    std::vector<ftype> r_; // One SAV variable for both folds
    std::size_t idx_now_{0}, idx_next_{1};

    std::vector<ftype> Psub_, Psub_centered_;
    ftype Psup_;

    // Resonator
    ftype sub_glottal_flow{0}, sup_glottal_flow{0};
    std::shared_ptr<WebsterFDTD<ftype>> resonator_;

    // Solver parameters
    ftype sr_, dt_;

    // Intermediary computations
    void ComputeNonlinearDissipationCoefficient();
    void ComputeSavVector();

public:
    Voice(ftype samplerate, bool yielding_walls = false);
    void DspSetup(ftype sampleRate, Articulation* art = nullptr);

    void Process(ftype Pin, ftype Q_chirp = 0);

    // "Listening" functions
    inline std::vector<ftype> ReadFoldsDisplacement()
    {
        // Midpoint to evaluate on the same grid as inputs and momentums.
        return qmid_;
    };

    inline std::vector<ftype> ReadEffectiveOpenings()
    {
        // Midpoint to evaluate on the same grid as inputs and momentums.
        return vfs_->ReadEffectiveOpenings();
    };

    inline ftype ReadRadiatedPressure() { return resonator_->ReadRadiatedPressure(); }

    inline ftype ReadEpsilonSav() { return epsilon_sav_; }

    // // Flow variables
    inline ftype ReadSupGlottalFlow() { return sup_glottal_flow; };
    inline ftype ReadMeanGlottalFlow() { return mean_flow_; };
    inline ftype ReadPressureDrop() { return Psub_[idx_now_] - Psup_; };

    std::shared_ptr<WebsterFDTD<ftype>> get_resonator() { return resonator_; }
    std::shared_ptr<vf_pair> get_vocal_folds() { return vfs_; }

    void set_lambda_sav(const ftype& lambda_sav) { lambda_sav_ = std::clamp(lambda_sav, ftype(0), sr_); }
    inline ftype get_lambda_sav() { return lambda_sav_; }
};

} // namespace phonos
