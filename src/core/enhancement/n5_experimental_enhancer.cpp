#include "core/enhancement/n5_experimental_enhancer.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace qart::core::enhancement {
namespace {

void validatePlane(const cv::Mat& plane)
{
    if (plane.empty() || plane.dims != 2 || plane.type() != CV_8UC1) {
        throw std::invalid_argument(
            "N5ExperimentalEnhancer requires a nonempty 2D CV_8UC1 thermal plane"
        );
    }
}

cv::Mat normalizeUint8(const cv::Mat& input)
{
    cv::Mat output(input.rows, input.cols, CV_64FC1);
    for (int row = 0; row < input.rows; ++row) {
        const auto* source = input.ptr<unsigned char>(row);
        auto* destination = output.ptr<double>(row);
        for (int col = 0; col < input.cols; ++col) {
            destination[col] = static_cast<double>(source[col]) / 255.0;
        }
    }
    return output;
}

unsigned char quantizeValue(double value)
{
    if (!std::isfinite(value)) {
        throw std::runtime_error("N5ExperimentalEnhancer reconstruction contains nonfinite value");
    }
    const double scaled = std::clamp(value, 0.0, 1.0) * 255.0;
    const double lower = std::floor(scaled);
    const double fraction = scaled - lower;
    int rounded = static_cast<int>(lower);
    if (fraction > 0.5 || (fraction == 0.5 && rounded % 2 != 0)) {
        ++rounded;
    }
    return static_cast<unsigned char>(rounded);
}

cv::Mat quantizeUint8(const cv::Mat& input)
{
    cv::Mat output(input.rows, input.cols, CV_8UC1);
    for (int row = 0; row < input.rows; ++row) {
        const auto* source = input.ptr<double>(row);
        auto* destination = output.ptr<unsigned char>(row);
        for (int col = 0; col < input.cols; ++col) {
            destination[col] = quantizeValue(source[col]);
        }
    }
    return output;
}

cv::Mat boxMean64(const cv::Mat& input, int window)
{
    cv::Mat output;
    cv::boxFilter(
        input,
        output,
        CV_64FC1,
        cv::Size(window, window),
        cv::Point(-1, -1),
        true,
        cv::BORDER_REFLECT_101
    );
    return output;
}

cv::Mat guidedSelf64(const cv::Mat& source, int window, double epsOverride = -1.0)
{
    const cv::Mat meanI = boxMean64(source, window);
    const cv::Mat meanII = boxMean64(source.mul(source), window);
    cv::Mat varianceI = meanII - meanI.mul(meanI);
    cv::max(varianceI, 0.0, varianceI);

    double epsilon = epsOverride;
    if (epsilon < 0.0) {
        epsilon = cv::mean(varianceI)[0];
    }

    cv::Mat a(source.rows, source.cols, CV_64FC1);
    cv::Mat b(source.rows, source.cols, CV_64FC1);
    for (int row = 0; row < source.rows; ++row) {
        const auto* vRow = varianceI.ptr<double>(row);
        const auto* muRow = meanI.ptr<double>(row);
        auto* aRow = a.ptr<double>(row);
        auto* bRow = b.ptr<double>(row);
        for (int col = 0; col < source.cols; ++col) {
            const double denom = vRow[col] + epsilon;
            aRow[col] = denom > 0.0 ? (vRow[col] / denom) : 0.0;
            bRow[col] = (1.0 - aRow[col]) * muRow[col];
        }
    }

    const cv::Mat meanA = boxMean64(a, window);
    const cv::Mat meanB = boxMean64(b, window);

    cv::Mat base(source.rows, source.cols, CV_64FC1);
    for (int row = 0; row < source.rows; ++row) {
        const auto* srcRow = source.ptr<double>(row);
        const auto* aRow = meanA.ptr<double>(row);
        const auto* bRow = meanB.ptr<double>(row);
        auto* outRow = base.ptr<double>(row);
        for (int col = 0; col < source.cols; ++col) {
            const double product = aRow[col] * srcRow[col];
            outRow[col] = product + bRow[col];
        }
    }
    return base;
}

cv::Mat computeBaseEdgeGain(const cv::Mat& b1, double gainMax, double tau)
{
    cv::Mat gain(b1.rows, b1.cols, CV_64FC1, cv::Scalar(1.0));
    if (gainMax <= 1.0 || b1.rows < 2 || b1.cols < 2) {
        return gain;
    }

    const double tauSq = std::max(1e-8, tau * tau);
    const double delta = gainMax - 1.0;

    for (int row = 0; row < b1.rows; ++row) {
        const int rNext = std::min(b1.rows - 1, row + 1);
        const auto* cur = b1.ptr<double>(row);
        const auto* next = b1.ptr<double>(rNext);
        auto* gRow = gain.ptr<double>(row);

        for (int col = 0; col < b1.cols; ++col) {
            const int cNext = std::min(b1.cols - 1, col + 1);
            const double dx = cur[cNext] - cur[col];
            const double dy = next[col] - cur[col];
            const double gradSq = dx * dx + dy * dy;
            const double weight = gradSq / (gradSq + tauSq);
            gRow[col] = 1.0 + delta * weight;
        }
    }
    return gain;
}

void measureSaturation(const cv::Mat& gray8, double& lowPct, double& highPct)
{
    const double total = static_cast<double>(gray8.total());
    if (total <= 0.0) {
        lowPct = 0.0;
        highPct = 0.0;
        return;
    }
    std::size_t lowCount = 0;
    std::size_t highCount = 0;
    for (int r = 0; r < gray8.rows; ++r) {
        const auto* p = gray8.ptr<unsigned char>(r);
        for (int c = 0; c < gray8.cols; ++c) {
            if (p[c] == 0) ++lowCount;
            else if (p[c] == 255) ++highCount;
        }
    }
    lowPct = 100.0 * static_cast<double>(lowCount) / total;
    highPct = 100.0 * static_cast<double>(highCount) / total;
}

} // namespace

N5ExperimentalEnhancer::N5ExperimentalEnhancer(N5ExperimentalParameters params)
    : params_(std::move(params))
{
    if (params_.claheClipLimit <= 0.0) {
        throw std::invalid_argument("CLAHE clipLimit must be > 0");
    }
    if (params_.claheGridSize < 1) {
        throw std::invalid_argument("CLAHE gridSize must be >= 1");
    }
    if (params_.edgeGainMax < 1.0) {
        throw std::invalid_argument("edgeGainMax must be >= 1.0");
    }
}

std::string N5ExperimentalEnhancer::summaryLabel() const
{
    std::ostringstream oss;
    oss << "CLAHE(" << params_.claheClipLimit << ", " << params_.claheGridSize << "x" << params_.claheGridSize << ")";
    if (params_.enableR1Shrink && params_.r1ShrinkLambda > 0.0) {
        oss << " + R1Shrink(" << params_.r1ShrinkLambda << ")";
    }
    if (params_.enableEdgeGain && params_.edgeGainMax > 1.0) {
        oss << " + EdgeGain(B1, max=" << params_.edgeGainMax << ")";
    }
    switch (params_.branch) {
    case N5ExperimentalBranch::Stage1Only:
        oss << " -> U";
        break;
    case N5ExperimentalBranch::PostHalfBaseline:
        oss << " -> PostHalf(3x3,x0.5)";
        break;
    case N5ExperimentalBranch::GuidedDenoise:
        oss << " -> GuidedDenoise(r=2,eps=1e-3)";
        break;
    case N5ExperimentalBranch::BilateralDenoise:
        oss << " -> Bilateral(d=5,sc=18,ss=3)";
        break;
    }
    return oss.str();
}

N5ExperimentalResult N5ExperimentalEnhancer::enhance(const cv::Mat& plane) const
{
    validatePlane(plane);

    double minimum = 0.0;
    double maximum = 0.0;
    cv::minMaxLoc(plane, &minimum, &maximum);
    const bool constant = (minimum == maximum);

    if (constant) {
        N5ExperimentalResult res;
        res.outputImage = plane.clone();
        res.constantPreserved = true;
        measureSaturation(res.outputImage, res.stage1LowClipPercent, res.stage1HighClipPercent);
        res.outputLowClipPercent = res.stage1LowClipPercent;
        res.outputHighClipPercent = res.stage1HighClipPercent;
        return res;
    }

    // Stage 1: Guided Filter 7x7 -> Base B1 + Residual R1 -> CLAHE(B1) -> Reconstruct -> U
    const cv::Mat source = normalizeUint8(plane);
    const cv::Mat b1 = guidedSelf64(source, 7);
    const cv::Mat b1Uint8 = quantizeUint8(b1);

    auto clahe = cv::createCLAHE(
        params_.claheClipLimit,
        cv::Size(params_.claheGridSize, params_.claheGridSize)
    );
    cv::Mat cUint8;
    clahe->apply(b1Uint8, cUint8);
    const cv::Mat cNorm = normalizeUint8(cUint8);

    const cv::Mat gain = params_.enableEdgeGain
        ? computeBaseEdgeGain(b1, params_.edgeGainMax, params_.edgeGradTau)
        : cv::Mat();

    cv::Mat stage1Float(plane.rows, plane.cols, CV_64FC1);
    for (int row = 0; row < plane.rows; ++row) {
        const auto* srcRow = source.ptr<double>(row);
        const auto* b1Row = b1.ptr<double>(row);
        const auto* cRow = cNorm.ptr<double>(row);
        const double* gRow = params_.enableEdgeGain ? gain.ptr<double>(row) : nullptr;
        auto* outRow = stage1Float.ptr<double>(row);
        for (int col = 0; col < plane.cols; ++col) {
            double r1 = srcRow[col] - b1Row[col];
            if (params_.enableR1Shrink && params_.r1ShrinkLambda > 0.0) {
                const double absR1 = std::abs(r1);
                r1 = (absR1 > params_.r1ShrinkLambda)
                    ? std::copysign(absR1 - params_.r1ShrinkLambda, r1)
                    : 0.0;
            }
            const double g = gRow ? gRow[col] : 1.0;
            outRow[col] = cRow[col] + g * r1;
        }
    }

    cv::Mat u = quantizeUint8(stage1Float);

    N5ExperimentalResult result;
    result.constantPreserved = false;
    measureSaturation(u, result.stage1LowClipPercent, result.stage1HighClipPercent);

    // Parallel branches from U (independent, never chained)
    switch (params_.branch) {
    case N5ExperimentalBranch::Stage1Only:
        result.outputImage = std::move(u);
        break;

    case N5ExperimentalBranch::PostHalfBaseline: {
        const cv::Mat unit = normalizeUint8(u);
        const cv::Mat small = guidedSelf64(unit, 3);
        cv::Mat outFloat(plane.rows, plane.cols, CV_64FC1);
        for (int row = 0; row < plane.rows; ++row) {
            const auto* uRow = unit.ptr<double>(row);
            const auto* sRow = small.ptr<double>(row);
            auto* oRow = outFloat.ptr<double>(row);
            for (int col = 0; col < plane.cols; ++col) {
                const double r2 = uRow[col] - sRow[col];
                oRow[col] = uRow[col] - 0.5 * r2;
            }
        }
        result.outputImage = quantizeUint8(outFloat);
        break;
    }

    case N5ExperimentalBranch::GuidedDenoise: {
        // Fast O(N) edge-preserving guided filter on U (window 5x5, r=2, fixed small eps=1e-3).
        const cv::Mat unit = normalizeUint8(u);
        const cv::Mat smoothed = guidedSelf64(unit, 5, 1.0e-3);
        result.outputImage = quantizeUint8(smoothed);
        break;
    }

    case N5ExperimentalBranch::BilateralDenoise: {
        cv::Mat out;
        cv::bilateralFilter(u, out, 5, 18.0, 3.0, cv::BORDER_REFLECT_101);
        result.outputImage = std::move(out);
        break;
    }
    }

    measureSaturation(result.outputImage, result.outputLowClipPercent, result.outputHighClipPercent);
    return result;
}

} // namespace qart::core::enhancement
