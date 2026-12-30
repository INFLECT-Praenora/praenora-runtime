// consumer-store: a module built outside praenora-runtime against the installed module SDK only,
// which uses the array store service through the SDK's C++ classes. It implements the test
// capability test.echo@0.1.0. Every invocation publishes three numbers in a new store, opens the
// store by its reference, reads the numbers back and writes {"store": <reference>, "sum": 42} to
// output out. The install test runs it with the installation's provider tensorstore.
#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/module.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace sdk = praenora::sdk;

class ConsumerStore final : public sdk::Module {
public:
    explicit ConsumerStore(const sdk::CreateContext& context) : stores_(context) {}

    std::string invoke(std::string_view) override {
        const std::vector<double> numbers = {1.5, 2.5, 38.0};
        sdk::StoreWriter writer = stores_.create("numbers-" + std::to_string(calls_++) + ".zarr");
        writer.write("numbers", sdk::ArrayView(numbers.data(), {numbers.size()}), {"index"});
        const std::string reference = writer.commit();

        const sdk::StoreReader reader = stores_.open(reference);
        const sdk::ArrayBuffer buffer = reader.read("numbers");
        const double* const values = buffer.view().data<const double>();
        double sum = 0.0;
        for (std::size_t i = 0; i < buffer.view().size(); ++i) {
            sum += values[i];
        }
        return R"({"outputs":{"out":{"data":{"store":)" + reference + R"(,"sum":)" +
               std::to_string(static_cast<int>(sum)) + "}}}}";
    }

private:
    sdk::ArrayStores stores_;
    int calls_ = 0;
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(ConsumerStore)
