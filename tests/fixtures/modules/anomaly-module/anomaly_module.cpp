// anomaly-module: a module that uses the array store service praenora.array-store@0 through the
// SDK's C++ classes (praenora/sdk/array_store.hpp), end to end through the runtime and a provider.
//
// Each invoke() opens a store and reads its array `concentration`, of the axes time and cell and
// of type float64; computes each cell's mean and standard deviation over time, and how far each
// element is from its cell's mean, in standard deviations; and publishes them as the arrays
// `mean`, `deviation` and `anomaly` of the new store anomaly-<tick>.zarr, with the array it read as
// `concentration` again, so that the store is an input for another step of this module. The output
// out is {"store": <store reference>, "mean": [<each cell's mean>]}.
//
// The store it reads is the one whose reference is the member `store` of input in, or, when there
// is none, the one that the parameter `path` names (with the parameter `directory_sha256`, when it
// is given). The parameter `digest`, true by default, says whether its own references carry a
// digest.
//
// Its loops are plain C++; anomaly-eigen-module does the same with Eigen.
#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/module.hpp>

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace sdk = praenora::sdk;
using nlohmann::json;

class AnomalyModule final : public sdk::Module {
public:
    explicit AnomalyModule(const sdk::CreateContext& context) : stores_(context) {
        const json create = json::parse(context.create_json);
        const json parameters = create.value("parameters", json::object());
        path_ = parameters.value("path", std::string());
        directory_sha256_ = parameters.value("directory_sha256", std::string());
        options_.digest = parameters.value("digest", true);
    }

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = json::parse(invocation_json);
        const sdk::StoreReader source = open_source(invocation);
        const sdk::ArrayBuffer buffer = source.read("concentration");
        const sdk::ArrayView& field = buffer.view();
        if (field.rank() != 2 || field.extent(0) == 0) {
            throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                             "anomaly-module: concentration needs the axes time and cell");
        }
        const double* const elements = field.data<const double>();
        const auto times = static_cast<std::size_t>(field.extent(0));
        const auto cells = static_cast<std::size_t>(field.extent(1));

        std::vector<double> mean(cells), deviation(cells), anomaly(times * cells);
        for (std::size_t t = 0; t < times; ++t) {
            for (std::size_t c = 0; c < cells; ++c) {
                mean[c] += elements[t * cells + c];
            }
        }
        for (double& value : mean) {
            value /= static_cast<double>(times);
        }
        for (std::size_t t = 0; t < times; ++t) {
            for (std::size_t c = 0; c < cells; ++c) {
                const double difference = elements[t * cells + c] - mean[c];
                deviation[c] += difference * difference;
            }
        }
        for (double& value : deviation) {
            value = std::sqrt(value / static_cast<double>(times));
        }
        for (std::size_t t = 0; t < times; ++t) {
            for (std::size_t c = 0; c < cells; ++c) {
                anomaly[t * cells + c] = (elements[t * cells + c] - mean[c]) / deviation[c];
            }
        }

        const std::string name = "anomaly-" + std::to_string(invocation.value("tick", 0));
        sdk::StoreWriter result = stores_.create(name + ".zarr", options_);
        result.write("mean", sdk::ArrayView(mean.data(), {cells}), {"cell"}, kUnits);
        result.write("deviation", sdk::ArrayView(deviation.data(), {cells}), {"cell"}, kUnits);
        result.write("anomaly", sdk::ArrayView(anomaly.data(), {times, cells}), {"time", "cell"});
        result.write("concentration", field, {"time", "cell"}, kUnits);

        json output;
        output["outputs"]["out"]["data"] = {{"store", json::parse(result.commit())},
                                            {"mean", mean}};
        return output.dump();
    }

private:
    static constexpr const char* kUnits = R"({"units":"mM"})";

    sdk::StoreReader open_source(const json& invocation) const {
        const json::json_pointer pointer("/inputs/in/data/store");
        if (invocation.contains(pointer)) {
            return stores_.open(invocation.at(pointer).dump());
        }
        return stores_.open_path(path_, directory_sha256_);
    }

    sdk::ArrayStores stores_;
    sdk::StoreOptions options_;
    std::string path_, directory_sha256_;
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(AnomalyModule)
