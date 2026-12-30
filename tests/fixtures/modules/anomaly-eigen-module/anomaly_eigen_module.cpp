// anomaly-eigen-module: reads an array from a store, works on it with Eigen and publishes a new
// store. It computes what anomaly-module does from the store whose reference is the member `store`
// of input in, and its output out is {"store": <store reference>}.
#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/eigen.hpp>
#include <praenora/sdk/module.hpp>

#include <Eigen/Core>
#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace {

namespace sdk = praenora::sdk;
using nlohmann::json;
using Field = Eigen::Array<double, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>;
using Row = Eigen::Array<double, 1, Eigen::Dynamic>;

class AnomalyModule final : public sdk::Module {
public:
    explicit AnomalyModule(const sdk::CreateContext& context) : stores_(context) {}

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = json::parse(invocation_json);
        const json& input = invocation.at("inputs").at("in").at("data");

        // Zarr to Eigen: one copy, from the chunks into the buffer that `field` maps.
        const sdk::StoreReader source = stores_.open(input.at("store").dump());
        const sdk::ArrayBuffer buffer = source.read("concentration"); // [time, cell]
        const auto field = sdk::as_eigen<const double>(buffer.view());

        // Ordinary Eigen on that memory. Stores are row-major, so add up row by row.
        const auto times = static_cast<double>(field.rows());
        Row mean = Row::Zero(field.cols());
        for (Eigen::Index t = 0; t < field.rows(); ++t) {
            mean += field.row(t);
        }
        mean /= times;
        Row deviation = Row::Zero(field.cols());
        for (Eigen::Index t = 0; t < field.rows(); ++t) {
            deviation += (field.row(t) - mean).square();
        }
        deviation = (deviation / times).sqrt();
        const Field anomaly = (field.rowwise() - mean).rowwise() / deviation;

        // Eigen to Zarr: written from Eigen's own memory.
        const std::string name = "anomaly-" + std::to_string(invocation.at("tick").get<int>());
        sdk::StoreWriter result = stores_.create(name + ".zarr");
        result.write("mean", sdk::view_of(mean), {"cell"}, R"({"units":"mM"})");
        result.write("deviation", sdk::view_of(deviation), {"cell"}, R"({"units":"mM"})");
        result.write("anomaly", sdk::view_of(anomaly), {"time", "cell"});

        // {"href": "<step>/anomaly-0.zarr", "directory_sha256": "..."}: what the next step opens.
        json output;
        output["outputs"]["out"]["data"]["store"] = json::parse(result.commit());
        return output.dump();
    }

private:
    sdk::ArrayStores stores_; // this instance's session; nothing is shared between instances
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(AnomalyModule)
