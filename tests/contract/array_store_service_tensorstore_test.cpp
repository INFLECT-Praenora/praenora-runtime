// The service checks of praenora.array-store@0 (array_store_service_checks.hpp) against the
// provider tensorstore (src/providers/tensorstore), built with PRAENORA_WITH_TENSORSTORE.
#include "array_store_service_checks.hpp"

namespace praenora::test {

INSTANTIATE_TEST_SUITE_P(Tensorstore, ArrayStoreService,
                         ::testing::Values(ArrayStoreCase{"Zarr",
                                                          PRAENORA_TEST_TENSORSTORE_MANIFEST}),
                         array_store_case_name);

} // namespace praenora::test
