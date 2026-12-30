// The service checks of the array store service praenora.array-store@0
// (include/praenora/sdk/array_store.h, docs/specs/array-store-service.md): a parameterized
// GoogleTest suite, ArrayStoreService, that loads a provider of the service through the runtime's
// provider loader and exercises its table: describe against the manifest, arrays of every data
// type, rank and stride there and back, regions and fill values, the bytes of a store that do not
// depend on how it was written, references and digests, the stores of other software, damaged
// ones, writes that fail, the states and the turns of a writer, publishing, NULL and refusing
// sinks, NULL and short host APIs, cancellation at every poll and of calls that take long, limits,
// and concurrent calls.
//
// The checks (array_store_service_checks.cpp) know nothing of a particular provider or engine:
// what a provider may leave out, its compressions and shards, they take from its describe(). A
// provider is checked by instantiating the suite in a source file of its own:
//
//   INSTANTIATE_TEST_SUITE_P(MyProvider, ArrayStoreService, ::testing::Values(my_case()),
//                            praenora::test::array_store_case_name);
//
// array_store_service_test.cpp instantiates it for the fixture provider test-array-store.
#ifndef PRAENORA_TESTS_CONTRACT_ARRAY_STORE_SERVICE_CHECKS_HPP
#define PRAENORA_TESTS_CONTRACT_ARRAY_STORE_SERVICE_CHECKS_HPP

#include "array_store_client.hpp"

#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <ostream>
#include <string>

namespace praenora::test {

// One parameter set of the service checks: a provider.
struct ArrayStoreCase {
    // The parameter set's name in the test names: letters, digits and '_' only.
    std::string name;
    // The manifest of the provider of praenora.array-store@0 that is checked.
    std::filesystem::path manifest;
};

// For tests of a provider beyond the checks: loads the provider of `manifest` (once per process, as
// the runtime always does) and returns its praenora.array-store@0 table, or NULL when it offers
// none. Throws praenora::Error when the provider does not load.
const praenora_array_store_v0* load_array_store_table(const std::filesystem::path& manifest);

// Shown in test failures instead of the bytes of the struct.
void PrintTo(const ArrayStoreCase& array_store_case, std::ostream* out);

// The test-name suffix of a parameter set: its name.
std::string array_store_case_name(const ::testing::TestParamInfo<ArrayStoreCase>& info);

// The suite. SetUp() loads the parameter set's provider, takes its praenora.array-store@0 table,
// reads its describe() document and opens a session for a step.
class ArrayStoreService : public ::testing::TestWithParam<ArrayStoreCase> {
protected:
    void SetUp() override;

    // Whether the provider's describe() lists `name` in `list`.
    bool offers(const char* list, const std::string& name) const;

    // The calls below check that they succeed.
    array_store::Writer create_store(const array_store::json& store) const;
    void create_array(const array_store::Writer& writer, const array_store::json& array) const;
    void write(const array_store::Writer& writer, const array_store::json& request,
               const array_store::View& view) const;
    // Publishes the store and returns its reference.
    array_store::json commit(const array_store::Writer& writer) const;
    array_store::Reader open(const array_store::json& reference) const;
    // What open_store() says of the store.
    array_store::json info(const array_store::json& reference) const;
    array_store::Array read(const array_store::Reader& reader,
                            const array_store::json& request) const;

    // Expects a failed call with this status and its error document: canonical JSON of the
    // pmp-error shape that names the service and no directory of the step; and, when `details` is
    // an object, each of its members in the document's details.
    void expect_failure(const array_store::Call& call, praenora_status status,
                        const array_store::json& details = {}) const;
    // Expects that no text of `document` holds a directory of the step, in whatever way an engine
    // may quote it.
    void expect_no_directory(const array_store::json& document) const;
    // Expects that the writer is spoiled, by a commit() that says so.
    void expect_spoiled(const array_store::Writer& writer) const;

    // The staging directory of the one writer that there is, found among what is in the work
    // directory, for a test that makes something go wrong in it.
    std::filesystem::path staging() const;

    array_store::Step step_;
    array_store::Client calls_{nullptr};
    array_store::json description_;
    array_store::Session session_;
};

} // namespace praenora::test

#endif // PRAENORA_TESTS_CONTRACT_ARRAY_STORE_SERVICE_CHECKS_HPP
