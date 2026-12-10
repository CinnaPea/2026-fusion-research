#include "core/enhancement/msgf_thermal_enhancer.h"
#include "core/enhancement/n5_experimental_enhancer.h"
#include "core/enhancement/n5_thermal_enhancer.h"
#include "core/enhancement/thermal_input.h"
#include "core/enhancement/thermal_quality_metrics.h"

#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

using qart::core::enhancement::MsgfThermalEnhancer;
using qart::core::enhancement::N5ExperimentalBranch;
using qart::core::enhancement::N5ExperimentalEnhancer;
using qart::core::enhancement::N5ExperimentalParameters;
using qart::core::enhancement::N5ThermalEnhancer;
using qart::core::enhancement::computePairQualityMetrics;
using qart::core::enhancement::computePlaneQualityStats;
using qart::core::enhancement::prepareThermalUint8Plane;

struct PartitionSpec {
    std::string name;
    std::filesystem::path dir;
    std::size_t limit = 0; // 0 = all
};

std::vector<std::filesystem::path> collectImages(const PartitionSpec& spec)
{
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::exists(spec.dir, ec) || !std::filesystem::is_directory(spec.dir, ec)) {
        return files;
    }
    for (const auto& entry : std::filesystem::directory_iterator(spec.dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        auto ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".bmp" || ext == ".tif") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    if (spec.limit > 0 && files.size() > spec.limit) {
        std::vector<std::filesystem::path> sampled;
        sampled.reserve(spec.limit);
        const double step = static_cast<double>(files.size()) / static_cast<double>(spec.limit);
        for (std::size_t i = 0; i < spec.limit; ++i) {
            const auto idx = std::min<std::size_t>(
                files.size() - 1,
                static_cast<std::size_t>(std::floor(i * step))
            );
            sampled.push_back(files[idx]);
        }
        files = std::move(sampled);
    }
    return files;
}

struct VariantAcc {
    std::string name;
    long n = 0;
    double sumTimeMs = 0.0;
    double sumMean = 0.0;
    double sumStd = 0.0;
    double sumIe = 0.0;
    double sumAg = 0.0;
    double sumPiqe = 0.0;
    double sumPsnr = 0.0;
    long finitePsnr = 0;
    double sumMae = 0.0;
    double sumMaxD = 0.0;
    double sumLowClip = 0.0;
    double sumHighClip = 0.0;

    void addRaw(const cv::Mat& gray8)
    {
        const auto s = computePlaneQualityStats(gray8);
        if (!s.valid) return;
        n++;
        sumMean += s.mean;
        sumStd += s.stdDev;
        sumIe += s.informationEntropy;
        sumAg += s.averageGradient;
        sumPiqe += s.piqe;
        std::size_t lc = 0, hc = 0;
        for (int r = 0; r < gray8.rows; ++r) {
            const auto* p = gray8.ptr<unsigned char>(r);
            for (int c = 0; c < gray8.cols; ++c) {
                if (p[c] == 0) ++lc;
                else if (p[c] == 255) ++hc;
            }
        }
        const double tot = static_cast<double>(gray8.total());
        sumLowClip += 100.0 * static_cast<double>(lc) / tot;
        sumHighClip += 100.0 * static_cast<double>(hc) / tot;
    }

    void addOut(const cv::Mat& inGray8, const cv::Mat& outGray8, double ms)
    {
        const auto m = computePairQualityMetrics(inGray8, outGray8);
        if (!m.valid) return;
        n++;
        sumTimeMs += ms;
        sumMean += m.output.mean;
        sumStd += m.output.stdDev;
        sumIe += m.output.informationEntropy;
        sumAg += m.output.averageGradient;
        sumPiqe += m.output.piqe;
        if (std::isfinite(m.psnr)) {
            sumPsnr += m.psnr;
            finitePsnr++;
        }
        sumMae += m.mae;
        sumMaxD += static_cast<double>(m.maxAbsDiff);
        std::size_t lc = 0, hc = 0;
        for (int r = 0; r < outGray8.rows; ++r) {
            const auto* p = outGray8.ptr<unsigned char>(r);
            for (int c = 0; c < outGray8.cols; ++c) {
                if (p[c] == 0) ++lc;
                else if (p[c] == 255) ++hc;
            }
        }
        const double tot = static_cast<double>(outGray8.total());
        sumLowClip += 100.0 * static_cast<double>(lc) / tot;
        sumHighClip += 100.0 * static_cast<double>(hc) / tot;
    }

    void print() const
    {
        if (n == 0) return;
        const double dn = static_cast<double>(n);
        const double psnr = finitePsnr > 0 ? sumPsnr / static_cast<double>(finitePsnr) : 0.0;
        std::cout << std::left << std::setw(32) << name
                  << std::right << std::setw(5) << n
                  << std::fixed << std::setprecision(2)
                  << std::setw(8) << (sumTimeMs / dn)
                  << std::setw(7) << (sumMean / dn)
                  << std::setw(7) << (sumStd / dn)
                  << std::setprecision(3)
                  << std::setw(7) << (sumIe / dn)
                  << std::setprecision(2)
                  << std::setw(7) << (sumAg / dn)
                  << std::setw(7) << (sumPiqe / dn)
                  << std::setw(8) << (finitePsnr > 0 ? psnr : 0.0)
                  << std::setw(7) << (sumMae / dn)
                  << std::setw(7) << (sumMaxD / dn)
                  << std::setw(7) << (sumLowClip / dn)
                  << std::setw(7) << (sumHighClip / dn)
                  << '\n';
    }
};

} // namespace

int main()
{
    const std::filesystem::path rawRoot = "/Users/soncris/QART_Datasets/raw";
    const std::vector<PartitionSpec> partitions = {
        {"roadscene_crop", rawRoot / "roadscene" / "cropinfrared", 221},
        {"roadscene_full", rawRoot / "roadscene" / "infrared", 221},
        {"msrs_train", rawRoot / "msrs" / "train" / "ir", 150},
        {"msrs_test", rawRoot / "msrs" / "test" / "ir", 361},
        {"llvip_test", rawRoot / "llvip" / "infrared" / "test", 120},
        {"flir_val", rawRoot / "flir" / "images_thermal_val" / "data", 120},
    };

    struct ExpDef {
        std::string label;
        N5ExperimentalParameters params;
    };

    const std::vector<ExpDef> experiments = {
        {"Stage1Only (U, drop PostHalf)", [] {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"U -> GuidedDenoise(r2,1e-3)", [] {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::GuidedDenoise;
            return p;
        }()},
        {"U -> Bilateral(d5,sc18,ss3)", [] {
            N5ExperimentalParameters p;
            p.branch = N5ExperimentalBranch::BilateralDenoise;
            return p;
        }()},
        {"Pre-U ICADI R1Shrink(0.015)->U", [] {
            N5ExperimentalParameters p;
            p.enableR1Shrink = true;
            p.r1ShrinkLambda = 0.015;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"CLAHE clip=1.0 (8x8) -> U", [] {
            N5ExperimentalParameters p;
            p.claheClipLimit = 1.0;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"CLAHE clip=1.5 (8x8) -> U", [] {
            N5ExperimentalParameters p;
            p.claheClipLimit = 1.5;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"CLAHE grid=4x4 (clip=2.0) -> U", [] {
            N5ExperimentalParameters p;
            p.claheGridSize = 4;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"EdgeGain(B1, max=1.3) -> U", [] {
            N5ExperimentalParameters p;
            p.enableEdgeGain = true;
            p.edgeGainMax = 1.3;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"EdgeGain(B1, max=1.5) -> U", [] {
            N5ExperimentalParameters p;
            p.enableEdgeGain = true;
            p.edgeGainMax = 1.5;
            p.branch = N5ExperimentalBranch::Stage1Only;
            return p;
        }()},
        {"CLAHE(1.5,8x8) -> PostHalf", [] {
            N5ExperimentalParameters p;
            p.claheClipLimit = 1.5;
            p.branch = N5ExperimentalBranch::PostHalfBaseline;
            return p;
        }()},
    };

    std::cout << "Metrics note: PIQE is custom Venkatanath et al. (2015) C++ implementation "
                 "(thermal_quality_metrics.cpp).\n"
                 "AG = canonical finite-difference Average Gradient; LowC%/HighC% = % pixels at 0 / 255.\n\n";

    std::vector<VariantAcc> overall(3 + experiments.size());
    overall[0].name = "BYPASS (Input)";
    overall[1].name = "N5 Baseline (Stage1+PostHalf)";
    overall[2].name = "MSGF-TIR";
    for (std::size_t e = 0; e < experiments.size(); ++e) {
        overall[3 + e].name = experiments[e].label;
    }

    for (const auto& spec : partitions) {
        const auto files = collectImages(spec);
        if (files.empty()) continue;

        std::vector<VariantAcc> partAcc(overall.size());
        for (std::size_t k = 0; k < overall.size(); ++k) {
            partAcc[k].name = overall[k].name;
        }

        N5ThermalEnhancer n5Base;
        MsgfThermalEnhancer msgf;

        for (const auto& path : files) {
            const cv::Mat raw = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
            if (raw.empty() || raw.depth() != CV_8U
                || (raw.channels() != 1 && raw.channels() != 3 && raw.channels() != 4)) {
                continue;
            }
            const cv::Mat prepared = prepareThermalUint8Plane(raw);
            partAcc[0].addRaw(prepared);
            overall[0].addRaw(prepared);

            {
                const auto t0 = std::chrono::steady_clock::now();
                const auto res = n5Base.enhance(prepared);
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
                partAcc[1].addOut(prepared, res.outputImage, ms);
                overall[1].addOut(prepared, res.outputImage, ms);
            }
            {
                const auto t0 = std::chrono::steady_clock::now();
                const auto res = msgf.enhance(prepared);
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
                partAcc[2].addOut(prepared, res.outputImage, ms);
                overall[2].addOut(prepared, res.outputImage, ms);
            }
            for (std::size_t e = 0; e < experiments.size(); ++e) {
                N5ExperimentalEnhancer exp(experiments[e].params);
                const auto t0 = std::chrono::steady_clock::now();
                const auto res = exp.enhance(prepared);
                const auto t1 = std::chrono::steady_clock::now();
                const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
                partAcc[3 + e].addOut(prepared, res.outputImage, ms);
                overall[3 + e].addOut(prepared, res.outputImage, ms);
            }
        }

        std::cout << "=== Partition: " << spec.name << " (" << partAcc[0].n << " images) ===\n";
        std::cout << std::left << std::setw(32) << "Method"
                  << std::right << std::setw(5) << "N"
                  << std::setw(8) << "Time"
                  << std::setw(7) << "Mean"
                  << std::setw(7) << "Std"
                  << std::setw(7) << "IE"
                  << std::setw(7) << "AG"
                  << std::setw(7) << "PIQE"
                  << std::setw(8) << "PSNR"
                  << std::setw(7) << "MAE"
                  << std::setw(7) << "MaxD"
                  << std::setw(7) << "LowC%"
                  << std::setw(7) << "HighC%"
                  << '\n'
                  << std::string(113, '-') << '\n';
        for (const auto& acc : partAcc) {
            acc.print();
        }
        std::cout << '\n';
    }

    std::cout << "=== OVERALL COMBINED ===\n";
    std::cout << std::string(113, '=') << '\n';
    for (const auto& acc : overall) {
        acc.print();
    }
    return 0;
}
