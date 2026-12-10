#ifndef VISUAL_THERMAL_CONCEPT_N5_EXPERIMENTAL_ENHANCER_H
#define VISUAL_THERMAL_CONCEPT_N5_EXPERIMENTAL_ENHANCER_H

#pragma once

#include <opencv2/core.hpp>

#include <string>

namespace qart::core::enhancement {

enum class N5ExperimentalBranch {
    Stage1Only,        // Output U directly (drop Post-Half)
    PostHalfBaseline,  // Branch A: Stage 1 -> U -> Post-Half 3x3 (x0.5)
    GuidedDenoise,     // Branch B1: Stage 1 -> U -> Guided Filter (r=2, eps=1e-3)
    BilateralDenoise   // Branch B2: Stage 1 -> U -> Bilateral Filter (d=5, sc=18, ss=3)
};

struct N5ExperimentalParameters {
    double claheClipLimit = 2.0;
    int claheGridSize = 8;
    bool enableEdgeGain = false;
    double edgeGainMax = 1.0;       // 1.0 = disabled; survey 1.2..1.5 on B1 gradient
    double edgeGradTau = 0.04;      // Smooth transition scale on |grad(B1)| in [0, 1]
    bool enableR1Shrink = false;    // Pre-reconstruction ICADI-style soft-threshold on R1
    double r1ShrinkLambda = 0.015;  // Soft-threshold amplitude in normalized [0, 1]
    N5ExperimentalBranch branch = N5ExperimentalBranch::Stage1Only;
};

struct N5ExperimentalResult {
    cv::Mat outputImage;
    bool constantPreserved = false;
    double stage1LowClipPercent = 0.0;
    double stage1HighClipPercent = 0.0;
    double outputLowClipPercent = 0.0;
    double outputHighClipPercent = 0.0;
};

// Isolated experimental N5 workbench enhancer on n5_branch.
// Never alters frozen N5ThermalEnhancer baseline or input geometry/coordinates.
class N5ExperimentalEnhancer final {
public:
    explicit N5ExperimentalEnhancer(N5ExperimentalParameters params = N5ExperimentalParameters{});

    [[nodiscard]]
    const N5ExperimentalParameters& parameters() const noexcept { return params_; }

    [[nodiscard]]
    std::string summaryLabel() const;

    [[nodiscard]]
    N5ExperimentalResult enhance(const cv::Mat& plane) const;

private:
    N5ExperimentalParameters params_;
};

} // namespace qart::core::enhancement

#endif // VISUAL_THERMAL_CONCEPT_N5_EXPERIMENTAL_ENHANCER_H
