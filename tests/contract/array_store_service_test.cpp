// The service checks of praenora.array-store@0 (array_store_service_checks.hpp) against the fixture
// provider test-array-store, whose engine keeps each chunk in a file of its elements as they are:
// it reads the codec "bytes" and offers no compression and no shards.
#include "array_store_service_checks.hpp"

#include "provider_fixtures.hpp"

namespace praenora::test {

INSTANTIATE_TEST_SUITE_P(TestArrayStore, ArrayStoreService,
                         ::testing::Values(ArrayStoreCase{
                             "Files", fixture_provider_manifest("test-array-store")}),
                         array_store_case_name);

} // namespace praenora::test
