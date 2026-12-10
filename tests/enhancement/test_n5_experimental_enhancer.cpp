#include "core/enhancement/n5_experimental_enhancer.h"
#include "core/enhancement/n5_thermal_enhancer.h"

#include <opencv2/core.hpp>

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<typename Operation>
void requireInvalidInput(Operation operation)
{
    try {
        operation();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("N5ExperimentalEnhancer accepted invalid input");
}

} // namespace

int main()
{
    using qart::core::enhancement::N5ExperimentalBranch;
    using qart::core::enhancement::N5ExperimentalEnhancer;
    using qart::core::enhancement::N5ExperimentalParameters;
    using qart::core::enhancement::N5ThermalEnhancer;

    try {
        requireInvalidInput([] {
            N5ExperimentalParameters p;
            p.claheClipLimit = 0.0;
            (void)N5ExperimentalEnhancer(p);
        });
        requireInvalidInput([] {
            N5ExperimentalParameters p;
            p.claheGridSize = 0;
            (void)N5ExperimentalEnhancer(p);
        });
        requireInvalidInput([] {
            N5ExperimentalParameters p;
            p.edgeGainMax = 0.9;
            (void)N5ExperimentalEnhancer(p);
        });

        cv::Mat source(48, 64, CV_8UC1);
        cv::RNG rng(42);
        rng.fill(source, cv::RNG::UNIFORM, 10, 230);
        const cv::Mat sourceClone = source.clone();

        // 1. Constant preservation across all branches.
        const cv::Mat constant(32, 32, CV_8UC1, cv::Scalar(127));
        for (auto branch : {
                 N5ExperimentalBranch::Stage1Only,
                 N5ExperimentalBranch::PostHalfBaseline,
                 N5ExperimentalBranch::GuidedDenoise,
                 N5ExperimentalBranch::BilateralDenoise
             }) {
            N5ExperimentalParameters p;
            p.branch = branch;
            N5ExperimentalEnhancer enhancer(p);
            const auto res = enhancer.enhance(constant);
            require(res.constantPreserved, "constantPreserved must be true");
            require(cv::norm(res.outputImage, constant, cv::NORM_INF) == 0.0,
                    "constant pixels modified");
        }

        // 2. PostHalfBaseline matches frozen N5ThermalEnhancer on uint8 input.
        {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::PostHalfBaseline;
            N5ExperimentalEnhancer expBase(p);
            N5ThermalEnhancer frozenN5;
            const auto a = expBase.enhance(source);
            const auto b = frozenN5.enhance(source);
            require(cv::norm(a.outputImage, b.outputImage, cv::NORM_INF) == 0.0,
                    "PostHalfBaseline diverged from N5ThermalEnhancer");
        }

        // 3. Stage1Only, GuidedDenoise, BilateralDenoise, EdgeGain, R1Shrink, CLAHE variants
        //    all return CV_8UC1 with identical geometry and never mutate source.
        std::vector<N5ExperimentalParameters> configs;
        {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::Stage1Only;
            configs.push_back(p);
        }
        {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::GuidedDenoise;
            configs.push_back(p);
        }
        {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::BilateralDenoise;
            configs.push_back(p);
        }
        {
            N5ExperimentalParameters p;
            p.claheClipLimit = 1.5;
            p.claheGridSize = 4;
            p.enableEdgeGain = true;
            p.edgeGainMax = 1.3;
            p.enableR1Shrink = true;
            p.branch = N5ExperimentalBranch::Stage1Only;
            configs.push_back(p);
        }

        for (const auto& cfg : configs) {
            N5ExperimentalEnhancer enhancer(cfg);
            const auto res = enhancer.enhance(source);
            require(res.outputImage.type() == CV_8UC1
                        && res.outputImage.size() == source.size()
                        && res.outputImage.data != source.data,
                    "Output geometry/type/aliasing violation");
            require(cv::norm(source, sourceClone, cv::NORM_INF) == 0.0,
                    "Input image mutated");
            require(!enhancer.summaryLabel().empty(), "summaryLabel empty");
        }

        std::cout << "N5 experimental enhancer contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
