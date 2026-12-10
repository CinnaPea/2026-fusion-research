#include "application/application_controller.h"

#include "core/datasets/llvip_adapter.h"
#include "core/datasets/msrs_adapter.h"
#include "core/datasets/roadscene_adapter.h"
#include "core/datasets/m3fd_adapter.h"
#include "core/datasets/tno_adapter.h"
#include "core/datasets/dvtod_adapter.h"
#include "core/domain/datasets/dataset_partition_id.h"
#include "core/domain/imaging/image_dimensions.h"
#include "core/manifests/csv_validation_manifest_reader.h"
#include "core/manifests/validation_manifest.h"
#include "core/imaging/opencv_image_decoder.h"
#include "core/validation/pair_validator.h"
#include "core/visualization/preview_pair_selector.h"
#include "core/visualization/preview_selection.h"
#include "core/datasets/canonical_pair_lookup.h"
#include "core/manifests/csv_validation_manifest_writer.h"
#include "core/manifests/validation_manifest_row.h"
#include "core/enhancement/thermal_input.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace qart::application {

namespace {

using core::domain::datasets::DatasetPair;
using core::domain::datasets::DatasetPartitionId;
using core::domain::validation::PairValidationPolicy;
using core::domain::validation::PairValidationResult;
using core::imaging::OpenCvImageDecoder;
using core::validation::PairValidator;
using core::visualization::PreviewPairSelector;
using core::visualization::PreviewSelection;
using core::visualization::PreviewSelectionRequest;
using core::manifests::CsvValidationManifestWriter;
using core::manifests::ValidationManifest;
using core::manifests::ValidationManifestRow;


std::vector<DatasetPair> discoverWithAdapter(
    const core::datasets::DatasetAdapter& adapter,
    const std::filesystem::path& datasetRoot
)
{
    adapter.validateLayout(datasetRoot);

    std::vector<DatasetPair> discoveredPairs;
    for (const auto& partition : adapter.supportedPartitions()) {
        auto pairs = adapter.discoverPairs(datasetRoot, partition);
        discoveredPairs.insert(
            discoveredPairs.end(),
            pairs.begin(),
            pairs.end()
        );
    }

    return discoveredPairs;
}

} // namespace

ThermalProcessingResult ApplicationController::processThermal(
    const cv::Mat& decodedThermal,
    ThermalProcessingMode mode)
{
    if (
        mode != ThermalProcessingMode::Bypass
        && mode != ThermalProcessingMode::N5PostHalf
        && mode != ThermalProcessingMode::N5Stage1Experimental
        && mode != ThermalProcessingMode::N5DenoiseExperimental
        && mode != ThermalProcessingMode::MsgfExperimental
    ) {
        throw std::invalid_argument(
            "Unsupported thermal processing mode"
        );
    }

    const cv::Mat prepared =
        core::enhancement::prepareThermalUint8Plane(
            decodedThermal
        );

    if (mode == ThermalProcessingMode::Bypass) {
        return {
            core::enhancement::bypassThermal(prepared),
            ThermalProcessingMode::Bypass
        };
    }

    if (mode == ThermalProcessingMode::N5Stage1Experimental) {
        if (!n5Stage1Enhancer_) {
            core::enhancement::N5ExperimentalParameters p;
            p.branch = core::enhancement::N5ExperimentalBranch::Stage1Only;
            n5Stage1Enhancer_ = std::make_unique<
                core::enhancement::N5ExperimentalEnhancer
            >(p);
        }

        auto enhanced = n5Stage1Enhancer_->enhance(prepared);

        return {
            std::move(enhanced.outputImage),
            ThermalProcessingMode::N5Stage1Experimental
        };
    }

    if (mode == ThermalProcessingMode::N5DenoiseExperimental) {
        if (!n5DenoiseEnhancer_) {
            core::enhancement::N5ExperimentalParameters p;
            p.branch = core::enhancement::N5ExperimentalBranch::GuidedDenoise;
            n5DenoiseEnhancer_ = std::make_unique<
                core::enhancement::N5ExperimentalEnhancer
            >(p);
        }

        auto enhanced = n5DenoiseEnhancer_->enhance(prepared);

        return {
            std::move(enhanced.outputImage),
            ThermalProcessingMode::N5DenoiseExperimental
        };
    }

    if (mode == ThermalProcessingMode::MsgfExperimental) {
        if (!msgfEnhancer_) {
            msgfEnhancer_ = std::make_unique<
                core::enhancement::MsgfThermalEnhancer
            >();
        }

        auto enhanced = msgfEnhancer_->enhance(prepared);

        return {
            std::move(enhanced.outputImage),
            ThermalProcessingMode::MsgfExperimental
        };
    }

    if (!n5Enhancer_) {
        n5Enhancer_ = std::make_unique<
            core::enhancement::N5ThermalEnhancer
        >();
    }

    auto enhanced = n5Enhancer_->enhance(prepared);

    return {
        std::move(enhanced.outputImage),
        ThermalProcessingMode::N5PostHalf
    };
}

bool ApplicationController::loadDataset(
    const std::filesystem::path& inputPath,
    const std::string& requestedDatasetId
)
{
    clearDatasetSession();
    datasetRoot_ = resolveDatasetRoot(inputPath);

    std::vector<DatasetPair> discoveredPairs;
    std::string detectedDatasetId;

    if (requestedDatasetId.empty() || requestedDatasetId == "llvip") {
        try {
            core::datasets::LLVIPAdapter adapter;
            discoveredPairs = discoverWithAdapter(adapter, datasetRoot_);
            detectedDatasetId = adapter.datasetId();
        } catch (...) {
            discoveredPairs.clear();
            detectedDatasetId.clear();
        }
    }

    if (
        discoveredPairs.empty()
        && (requestedDatasetId.empty() || requestedDatasetId == "msrs")
    ) {
        try {
            core::datasets::MSRSAdapter adapter;
            discoveredPairs = discoverWithAdapter(adapter, datasetRoot_);
            detectedDatasetId = adapter.datasetId();
        } catch (...) {
            discoveredPairs.clear();
            detectedDatasetId.clear();
        }
    }

    if (
        discoveredPairs.empty()
        && (requestedDatasetId.empty() || requestedDatasetId == "roadscene")
    ) {
        try {
            core::datasets::RoadSceneAdapter adapter;
            discoveredPairs = discoverWithAdapter(adapter, datasetRoot_);
            detectedDatasetId = adapter.datasetId();
        } catch (...) {
            discoveredPairs.clear();
            detectedDatasetId.clear();
        }
    }

    if (
        discoveredPairs.empty()
        && (
            requestedDatasetId.empty()
            || requestedDatasetId == "m3fd"
        )
    ) {
            try {
                core::datasets::M3FDAdapter adapter;

                discoveredPairs =
                    discoverWithAdapter(
                        adapter,
                        datasetRoot_
                    );

                detectedDatasetId =
                    adapter.datasetId();
            }
            catch (...) {
                discoveredPairs.clear();
                detectedDatasetId.clear();
            }
    }

    if (
        discoveredPairs.empty()
        && (
            requestedDatasetId.empty()
            || requestedDatasetId == "tno"
        )
    ) {
            try {
                core::datasets::TNOAdapter adapter;

                discoveredPairs =
                    discoverWithAdapter(
                        adapter,
                        datasetRoot_
                    );

                detectedDatasetId =
                    adapter.datasetId();
            }
            catch (...) {
                discoveredPairs.clear();
                detectedDatasetId.clear();
            }
    }

    if (
        discoveredPairs.empty()
        && (
            requestedDatasetId.empty()
            || requestedDatasetId == "dvtod"
        )
    ) {
        try {
            core::datasets::DVTODAdapter adapter;

            discoveredPairs =
                discoverWithAdapter(
                    adapter,
                    datasetRoot_
                );

            detectedDatasetId =
                adapter.datasetId();
        }
        catch (...) {
            discoveredPairs.clear();
            detectedDatasetId.clear();
        }
    }

    if (discoveredPairs.empty()) {
        clearDatasetSession();
        datasetRoot_ = resolveDatasetRoot(inputPath);
        return false;
    }

    std::string manifestRelativePath;
    std::vector<DatasetPartitionId> configuredPartitions;

    if (detectedDatasetId == "llvip") {
        manifestRelativePath =
            "manifests/llvip/llvip_validation_schema_2_0.csv";
        configuredPartitions = {
            DatasetPartitionId("train"),
            DatasetPartitionId("test")
        };
    } else if (detectedDatasetId == "msrs") {
        manifestRelativePath =
            "manifests/msrs/msrs_validation_schema_2_0.csv";
        configuredPartitions = {
            DatasetPartitionId("train"),
            DatasetPartitionId("test")
        };
    } else if (detectedDatasetId == "roadscene") {
        manifestRelativePath =
            "manifests/roadscene/roadscene_validation_schema_2_0.csv";
        configuredPartitions = {
            DatasetPartitionId("all")
        };
    } else if (detectedDatasetId == "m3fd") {
        manifestRelativePath =
            "manifests/m3fd/"
            "m3fd_validation_schema_2_0.csv";

        configuredPartitions = {
            DatasetPartitionId("all")
        };
    } else if (detectedDatasetId == "tno") {
        manifestRelativePath =
            "manifests/tno/"
            "tno_validation_schema_2_0.csv";

        configuredPartitions = {
            DatasetPartitionId("all")
        };
    } else if (detectedDatasetId == "dvtod") {
        manifestRelativePath =
            "manifests/dvtod/"
            "dvtod_validation_schema_2_0.csv";

        configuredPartitions = {
            DatasetPartitionId("train"),
            DatasetPartitionId("val")
        };
    } else {
        throw std::runtime_error(
            "Unsupported detected dataset ID: " + detectedDatasetId
        );
    }

    currentDatasetId_ = detectedDatasetId;
    discoveredPairs_ = std::move(discoveredPairs);

    datasetConfiguration_.emplace(
        "2.0",
        currentDatasetId_,
        datasetRoot_,
        manifestRelativePath,
        configuredPartitions,
        validationPolicyForDataset(currentDatasetId_)
    );

    loadCanonicalValidationManifest();
    return true;
}

void ApplicationController::clearDatasetSession() noexcept
{
    currentDatasetId_.clear();
    discoveredPairs_.clear();
    datasetConfiguration_.reset();
    manifestResults_.clear();
    canonicalManifestError_.clear();
    validatedResultsCache_.clear();
    manualSelectionQueue_.clear();
}

const std::filesystem::path&
ApplicationController::datasetRoot() const noexcept
{
    return datasetRoot_;
}

const std::string&
ApplicationController::currentDatasetId() const noexcept
{
    return currentDatasetId_;
}

const std::vector<DatasetPair>&
ApplicationController::discoveredPairs() const noexcept
{
    return discoveredPairs_;
}

std::filesystem::path ApplicationController::resolveDatasetRoot(
    const std::filesystem::path& inputPath
) {
    if (!std::filesystem::exists(inputPath)) {
        return inputPath;
    }

    std::filesystem::path current = inputPath;
    if (std::filesystem::is_regular_file(current)) {
        current = current.parent_path();
    }

    std::error_code error;
    current = std::filesystem::canonical(current, error);
    if (error) {
        current = inputPath;
        if (std::filesystem::is_regular_file(current)) {
            current = current.parent_path();
        }
    }

    if (
        std::filesystem::exists(current / "raw")
        && std::filesystem::is_directory(current / "raw")
    ) {
        return current;
    }

    if (current.filename() == "raw" && current.has_parent_path()) {
        return current.parent_path();
    }

    std::string folderName = current.filename().string();
    std::transform(
        folderName.begin(),
        folderName.end(),
        folderName.begin(),
        [](const unsigned char character) {
            return static_cast<char>(std::tolower(character));
        }
    );

    if (
        folderName == "llvip"
        || folderName == "msrs"
        || folderName == "roadscene"
        || folderName == "m3fd"
        || folderName == "tno"
        || folderName == "dvtdo"
        || folderName == "dvtod"
    ) {
        if (current.has_parent_path()) {
            const std::filesystem::path parent = current.parent_path();
            if (parent.filename() == "raw" && parent.has_parent_path()) {
                return parent.parent_path();
            }
            return parent;
        }
    }

    std::filesystem::path search = current;
    while (true) {
        if (
            std::filesystem::exists(search / "raw")
            && std::filesystem::is_directory(search / "raw")
        ) {
            return search;
        }

        if (
            !search.has_parent_path()
            || search == search.parent_path()
        ) {
            break;
        }

        search = search.parent_path();
    }

    return current;
}

PairValidationPolicy ApplicationController::validationPolicyForDataset(
    const std::string& datasetId
) {
    const std::vector<std::string> supportedExtensions = {
        ".jpg",
        ".jpeg",
        ".png",
        ".bmp"
    };

    if (datasetId == "llvip") {
        return {
            supportedExtensions,
            supportedExtensions,
            core::domain::imaging::ImageDimensions(1280, 1024),
            core::domain::imaging::ImageDimensions(1280, 1024)
        };
    }

    if (datasetId == "msrs") {
        return {
            supportedExtensions,
            supportedExtensions,
            core::domain::imaging::ImageDimensions(640, 480),
            core::domain::imaging::ImageDimensions(640, 480)
        };
    }

    if (datasetId == "dvtod") {
        const std::vector<std::string> jpgOnly = {
            ".jpg"
        };

        return {
            jpgOnly,
            jpgOnly,
            core::domain::imaging::ImageDimensions(1920, 1080),
            core::domain::imaging::ImageDimensions(640, 512)
        };
    }

    return {
        supportedExtensions,
        supportedExtensions,
        std::nullopt,
        std::nullopt
    };
}

std::vector<PairValidationResult>
ApplicationController::previewCandidates(
    const std::vector<DatasetPair>& pairs
) const
{
    if (!canonicalManifestError_.empty()) {
        throw std::runtime_error(canonicalManifestError_);
    }

    if (!datasetConfiguration_.has_value() || manifestResults_.empty()) {
        throw std::runtime_error(
            "Mode B/C requires a complete canonical Schema 2.0 manifest."
        );
    }

    std::vector<PairValidationResult> results;
    results.reserve(pairs.size());

    for (const auto& pair : pairs) {
        const auto manifested = manifestResults_.find(pair.pairId());
        if (manifested == manifestResults_.end()) {
            throw std::runtime_error(
                "Canonical manifest is missing filtered pair ID: "
                + pair.pairId()
            );
        }
        results.push_back(manifested->second);
    }

    return results;
}

void ApplicationController::loadCanonicalValidationManifest()
{
    manifestResults_.clear();
    canonicalManifestError_.clear();

    if (!datasetConfiguration_.has_value()) {
        canonicalManifestError_ =
            "Canonical dataset configuration is unavailable.";
        return;
    }

    const std::filesystem::path manifestPath =
        datasetConfiguration_->resolveManifestPath();

    if (!std::filesystem::is_regular_file(manifestPath)) {
        canonicalManifestError_ =
            "Canonical manifest does not exist at configured path: "
            + manifestPath.string();
        return;
    }

    try {
        core::manifests::CsvValidationManifestReader reader;
        const ValidationManifest manifest =
            reader.read(manifestPath);
        const auto results = manifest.toResults();

        std::unordered_map<std::string, const DatasetPair*> discoveredById;
        discoveredById.reserve(discoveredPairs_.size());
        for (const auto& pair : discoveredPairs_) {
            discoveredById.emplace(pair.pairId(), &pair);
        }

        std::unordered_set<std::string> manifestIds;
        manifestIds.reserve(results.size());

        for (const auto& result : results) {
            if (result.pair().datasetId() != datasetConfiguration_->datasetId()) {
                throw std::runtime_error(
                    "Canonical manifest contains a pair from another dataset: "
                    + result.pair().pairId()
                );
            }

            const auto discovered =
                discoveredById.find(result.pair().pairId());
            if (
                discovered == discoveredById.end()
                || *discovered->second != result.pair()
            ) {
                throw std::runtime_error(
                    "Canonical manifest pair metadata is stale or non-canonical: "
                    + result.pair().pairId()
                );
            }

            manifestIds.insert(result.pair().pairId());
        }

        if (manifestIds.size() != discoveredById.size()) {
            throw std::runtime_error(
                "Canonical manifest is incomplete or stale for the current dataset "
                "(manifest pairs=" + std::to_string(manifestIds.size())
                + ", discovered pairs="
                + std::to_string(discoveredById.size()) + ")."
            );
        }

        for (auto result : results) {
            manifestResults_.emplace(
                result.pair().pairId(),
                std::move(result)
            );
        }
    } catch (const std::exception& exception) {
        manifestResults_.clear();
        canonicalManifestError_ =
            "Cannot load complete canonical manifest '"
            + manifestPath.string() + "': " + exception.what();
    }
}

    PairValidationResult ApplicationController::validatePairAtRoot(
        const std::filesystem::path& datasetRoot,
        const DatasetPair& pair
    )
    {
        if (datasetRoot.empty()) {
            throw std::invalid_argument(
                "Cannot validate pair: dataset root is empty."
            );
        }

        OpenCvImageDecoder decoder;
        const PairValidationPolicy policy =
            validationPolicyForDataset(pair.datasetId());

        PairValidator validator(decoder, policy);
        return validator.validatePair(datasetRoot, pair);
    }

        PairValidationResult ApplicationController::getOrValidatePair(
            const DatasetPair& pair
        )
    {
        if (const auto cached = validatedResultsCache_.find(pair.pairId()); cached != validatedResultsCache_.end()) {
            return cached->second;
        }

        PairValidationResult result =
            validatePairAtRoot(datasetRoot_, pair);

        validatedResultsCache_.emplace(pair.pairId(), result);
        return result;
    }

    void ApplicationController::cacheValidationResult(
        const PairValidationResult& result
    )
    {
        validatedResultsCache_.insert_or_assign(
            result.pair().pairId(),
            result
        );
    }

    std::optional<PairValidationResult>
    ApplicationController::findCachedValidationResult(
        const std::string& pairId
    ) const
    {
        const auto it = validatedResultsCache_.find(pairId);
        if (it == validatedResultsCache_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    PreviewSelection
    ApplicationController::selectAutomaticPreview(
        const std::vector<DatasetPair>& filteredPairs,
        const int countPerPartition
    ) const
    {
        const std::vector<PairValidationResult> candidateResults =
            previewCandidates(filteredPairs);

        const PreviewSelectionRequest request(
            countPerPartition,
            {}
        );

        PreviewPairSelector selector;

        return selector.select(
            candidateResults,
            request
        );
    }

    PreviewSelection
    ApplicationController::selectQueuedPreview(
        const std::vector<DatasetPair>& filteredPairs,
        const int countPerPartition,
        const std::string& selectedPartition
    ) const
    {
        const std::vector<PairValidationResult> candidateResults =
            previewCandidates(filteredPairs);

        std::vector<std::string> explicitPairIds;

        for (const auto& manualPair : manualSelectionQueue_) {
            if (
                selectedPartition.empty()
                || manualPair.partitionId().value()
                    == selectedPartition
            ) {
                explicitPairIds.push_back(
                    manualPair.pairId()
                );
            }
        }

        const PreviewSelectionRequest request(
            countPerPartition,
            explicitPairIds
        );

        PreviewPairSelector selector;

        return selector.select(
            candidateResults,
            request
        );
    }

    bool ApplicationController::addManualSelection(
        const DatasetPair& pair
    )
    {
        for (const auto& existing : manualSelectionQueue_) {
            if (existing.pairId() == pair.pairId()) {
                return false;
            }
        }

        manualSelectionQueue_.push_back(pair);
        return true;
    }

        void ApplicationController::clearManualSelectionQueue() noexcept
    {
        manualSelectionQueue_.clear();
    }

        bool ApplicationController::isManuallyQueued(
            const std::string& pairId
        ) const noexcept
    {
        for (const auto& pair : manualSelectionQueue_) {
            if (pair.pairId() == pairId) {
                return true;
            }
        }

        return false;
    }

        std::size_t
        ApplicationController::manualSelectionCount() const noexcept
    {
        return manualSelectionQueue_.size();
    }

    SingleImageLookupResult
    ApplicationController::lookupCanonicalImage(
        const std::filesystem::path& imagePath
    )
    {
        const std::filesystem::path resolvedRoot =
            resolveDatasetRoot(imagePath);

        std::error_code relativeError;

        const std::filesystem::path relativeToRoot =
            std::filesystem::relative(
                imagePath,
                resolvedRoot,
                relativeError
            );

        std::vector<std::string> pathComponents;

        if (!relativeError) {
            for (const auto& component : relativeToRoot) {
                std::string value = component.string();

                std::transform(
                    value.begin(),
                    value.end(),
                    value.begin(),
                    [](const unsigned char character) {
                        return static_cast<char>(
                            std::tolower(character)
                        );
                    }
                );

                pathComponents.push_back(
                    std::move(value)
                );
            }
        }

        std::string detectedDataset;

        if (
            pathComponents.size() >= 3
            && pathComponents[0] == "raw"
        ) {
            const std::string& candidate =
                pathComponents[1];

            if (
                candidate == "llvip"
                || candidate == "msrs"
                || candidate == "roadscene"
                || candidate == "m3fd"
                || candidate == "tno"
            ) {
                detectedDataset = candidate;
            }
            else if (candidate == "dvtdo") {
                detectedDataset = "dvtod";
            }
        }

        if (detectedDataset.empty()) {
            return SingleImageLookupResult{
                SingleImageLookupStatus::UnsupportedDataset,
                resolvedRoot,
                {},
                std::nullopt,
                false
            };
        }

        const bool datasetSessionChanged =
            datasetRoot_ != resolvedRoot
            || currentDatasetId_ != detectedDataset
            || discoveredPairs_.empty();

        if (datasetSessionChanged) {
            const bool loaded =
                loadDataset(
                    resolvedRoot,
                    detectedDataset
                );

            if (!loaded) {
                return SingleImageLookupResult{
                    SingleImageLookupStatus::DatasetLoadFailed,
                    resolvedRoot,
                    detectedDataset,
                    std::nullopt,
                    true
                };
            }
        }

        const auto pair =
            core::datasets::CanonicalPairLookup::
                findByImagePath(
                    resolvedRoot,
                    imagePath,
                    discoveredPairs_
                );

        if (!pair.has_value()) {
            return SingleImageLookupResult{
                SingleImageLookupStatus::NonCanonicalInput,
                resolvedRoot,
                detectedDataset,
                std::nullopt,
                datasetSessionChanged
            };
        }

        return SingleImageLookupResult{
            SingleImageLookupStatus::Resolved,
            resolvedRoot,
            detectedDataset,
            pair,
            datasetSessionChanged
        };
    }

    std::size_t ApplicationController::validateAllPairs(
        const std::function<
            void(std::size_t completed, std::size_t total)
        >& progressCallback
    )
    {
        validatedResultsCache_.clear();

        const std::size_t total =
            discoveredPairs_.size();

        for (
            std::size_t index = 0;
            index < total;
            ++index
        ) {
            (void)getOrValidatePair(
                discoveredPairs_[index]
            );

            if (progressCallback) {
                progressCallback(
                    index + 1,
                    total
                );
            }
        }

        return total;
    }

    std::filesystem::path ApplicationController::defaultValidationReportPath() const
    {
        return datasetRoot_
            / "validation_manifest_report.csv";
    }

    ValidationExportResult ApplicationController::exportValidationReport(
        const std::vector<ValidationExportItem>& items,
        const std::filesystem::path& outputPath
    )
    {
        std::vector<ValidationManifestRow> rows;
        rows.reserve(items.size());

        for (const auto& item : items) {
            const PairValidationResult result =
                item.validationResult.has_value()
                    ? *item.validationResult
                    : getOrValidatePair(
                          item.pair
                      );

            rows.push_back(
                ValidationManifestRow::fromResult(
                    result
                )
            );
        }

        const ValidationManifest manifest(
            "2.0",
            rows
        );

        CsvValidationManifestWriter writer;

        const std::filesystem::path writtenPath =
            writer.write(
                manifest,
                outputPath.string(),
                true
            );

        return ValidationExportResult{
            writtenPath,
            rows.size()
        };
    }
} // namespace qart::application
