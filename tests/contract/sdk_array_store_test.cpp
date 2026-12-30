// The SDK's C++ classes for the array store service (praenora/sdk/array_store.hpp) with providers
// of the service: what a module writes with them is what it reads with them, and a refusal of the
// provider is the exception a module gets. What the classes pass to the table, call by call, is in
// unit/sdk_array_store_test.cpp.
#include "array_store_service_checks.hpp"

#include "provider_fixtures.hpp"

#include <praenora/sdk/array_store.hpp>
#include <praenora/sdk/testing.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace praenora::test {

namespace {

using nlohmann::json;
using Extents = std::vector<std::uint64_t>;

class SdkArrayStoresWithAProvider : public ::testing::TestWithParam<ArrayStoreCase> {
protected:
    void SetUp() override {
        const praenora_array_store_v0* table = load_array_store_table(GetParam().manifest);
        ASSERT_NE(table, nullptr);
        host_.register_service(PRAENORA_ARRAY_STORE_SERVICE, 0, table);
        create_ = step_.create().dump();
        stores_.emplace(sdk::CreateContext{module_host_, create_});
    }

    // Publishes the store `name` with the array `field`, the numbers 0 to 11 as 3 rows of 4.
    json publish(const std::string& name) {
        std::vector<double> values(12);
        std::iota(values.begin(), values.end(), 0.0);
        sdk::StoreWriter writer = stores_->create(name);
        writer.write("field", sdk::ArrayView(values.data(), {3, 4}), {"time", "cell"},
                     R"({"units":"mM"})");
        return json::parse(writer.commit());
    }

    static std::vector<double> values_of(const sdk::ArrayBuffer& buffer) {
        const double* const first = buffer.view().data<double>();
        return std::vector<double>(first, first + buffer.view().size());
    }

    array_store::Step step_;
    std::string create_;
    sdk::testing::FakeHost host_;
    sdk::Host module_host_{host_.api()};
    std::optional<sdk::ArrayStores> stores_;
};

} // namespace

TEST_P(SdkArrayStoresWithAProvider, ReadsWhatItWrote) {
    const json reference = publish("field.zarr");
    EXPECT_EQ(reference.at("href"), "analysis/field.zarr");
    EXPECT_EQ(reference.at("directory_sha256").get<std::string>().size(), 64u);

    const sdk::StoreReader reader = stores_->open(reference.dump());
    const json field = json::parse(reader.info()).at("arrays").at("field");
    EXPECT_EQ(field.at("dtype"), "float64");
    EXPECT_EQ(field.at("dimensions"), json({"time", "cell"}));
    EXPECT_EQ(field.at("attributes"), json({{"units", "mM"}}));

    const sdk::ArrayBuffer whole = reader.read("field");
    EXPECT_EQ(whole.view().shape(), (Extents{3, 4}));
    EXPECT_EQ(whole.view().strides(), (std::vector<std::int64_t>{32, 8}));
    EXPECT_EQ(values_of(whole), (std::vector<double>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}));
    EXPECT_EQ(values_of(reader.read("field", {1, 2})), (std::vector<double>{6, 7, 10, 11}));
    EXPECT_EQ(values_of(reader.read("field", {1, 0}, {1, 3})), (std::vector<double>{4, 5, 6}));

    EXPECT_EQ(json::parse(stores_->describe()).at("service"), "praenora.array-store");
}

TEST_P(SdkArrayStoresWithAProvider, WritesPartsAndSlicesOfTheModulesMemory) {
    const json reference = publish("field.zarr");
    const sdk::ArrayBuffer field = stores_->open(reference.dump()).read("field");
    sdk::StoreOptions undigested;
    undigested.digest = false;
    sdk::StoreWriter writer = stores_->create("parts.zarr", undigested);
    // The columns of the field as the rows of another array, one at a time.
    writer.create_array("columns", PRAENORA_DTYPE_FLOAT64, {4, 3}, {"cell", "time"});
    for (std::uint64_t cell = 0; cell < 4; ++cell) {
        const sdk::ArrayView column = sdk::slice(field.view(), 1, cell);
        const sdk::ArrayView row(column.data<const double>(), {1, 3}, {0, column.strides()[0]});
        writer.write_region("columns", row, {cell, 0});
    }
    const json parts = json::parse(writer.commit());
    EXPECT_EQ(parts, json({{"href", "analysis/parts.zarr"}}));
    EXPECT_EQ(values_of(stores_->open(parts.dump()).read("columns")),
              (std::vector<double>{0, 4, 8, 1, 5, 9, 2, 6, 10, 3, 7, 11}));
}

TEST_P(SdkArrayStoresWithAProvider, OpensAPathOfTheParameters) {
    const json reference = publish("field.zarr");
    std::filesystem::rename(step_.work() / "field.zarr", step_.base() / "given.zarr");
    EXPECT_EQ(values_of(stores_->open_path("given.zarr").read("field", {2, 3})),
              std::vector<double>{11});
    const std::string digest = reference.at("directory_sha256").get<std::string>();
    EXPECT_NO_THROW(static_cast<void>(stores_->open_path("given.zarr", digest)));
    try {
        static_cast<void>(stores_->open_path("given.zarr", std::string(64, '0')));
        FAIL() << "a wrong digest was accepted";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_DATA_INVALID);
        EXPECT_EQ(json::parse(error.details_json()).at("actual_sha256"), digest);
    }
}

TEST_P(SdkArrayStoresWithAProvider, ThrowsWhatTheProviderSays) {
    const json reference = publish("field.zarr");
    const sdk::StoreReader reader = stores_->open(reference.dump());
    try {
        static_cast<void>(reader.read("none"));
        FAIL() << "an array that is not there was read";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_NOT_FOUND);
        EXPECT_NE(std::string(error.what()).find("none"), std::string::npos) << error.what();
        const json details = json::parse(error.details_json());
        EXPECT_EQ(details.at("service"), "praenora.array-store");
        EXPECT_EQ(details.at("array"), "none");
    }
    // A text that is no object is the service's to refuse.
    try {
        sdk::StoreOptions options;
        options.attributes_json = "[1]";
        static_cast<void>(stores_->create("x.zarr", options));
        FAIL() << "attributes that are no object were accepted";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_INVALID_ARGUMENT);
        EXPECT_EQ(json::parse(error.details_json()).at("pointer"), "/attributes");
    }
    host_.request_cancel();
    try {
        static_cast<void>(reader.read("field"));
        FAIL() << "a cancelled call returned";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_CANCELLED);
    }
}

TEST_P(SdkArrayStoresWithAProvider, ABufferOutlivesItsStoreAndItsSession) {
    const json reference = publish("field.zarr");
    std::optional<sdk::ArrayBuffer> kept;
    kept.emplace(stores_->open(reference.dump()).read("field"));
    stores_.reset();
    kept->view().data<double>()[0] = 42;
    EXPECT_EQ(values_of(*kept), (std::vector<double>{42, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}));
}

TEST_P(SdkArrayStoresWithAProvider, AStoreThatIsNotCommittedIsRemoved) {
    {
        const double value = 1;
        sdk::StoreWriter writer = stores_->create("left.zarr");
        writer.write("x", sdk::ArrayView(&value, Extents{}), {});
        EXPECT_FALSE(step_.listing().empty());
    }
    EXPECT_TRUE(step_.listing().empty());
}

INSTANTIATE_TEST_SUITE_P(TestArrayStore, SdkArrayStoresWithAProvider,
                         ::testing::Values(ArrayStoreCase{
                             "Files", fixture_provider_manifest("test-array-store")}),
                         array_store_case_name);
#ifdef PRAENORA_TEST_TENSORSTORE_MANIFEST
INSTANTIATE_TEST_SUITE_P(Tensorstore, SdkArrayStoresWithAProvider,
                         ::testing::Values(ArrayStoreCase{"Zarr",
                                                          PRAENORA_TEST_TENSORSTORE_MANIFEST}),
                         array_store_case_name);
#endif

} // namespace praenora::test
