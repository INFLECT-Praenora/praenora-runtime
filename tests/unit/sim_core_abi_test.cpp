// The simulation core service header (praenora/sdk/sim_core.h): its name, version and limits, the
// layout of the table, and agreement between the C and C++ views of it (sim_core_c99_check.c is
// compiled as C99 into this executable).
#include <praenora/sdk/sim_core.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

extern "C" {
// Defined in sim_core_c99_check.c. Returns 0 when every check passes, otherwise the number of the
// first failing check.
int praenora_sim_core_c99_check(void);
// Fills out[0..kLayoutCount) with sizes and offsets as the C compiler sees them, in the order of
// cpp_layout() below.
void praenora_sim_core_c99_layout(std::size_t* out);
}

namespace {

constexpr std::size_t kLayoutCount = 6;
constexpr std::size_t kFn = sizeof(void (*)(void));

void cpp_layout(std::size_t* out) {
    out[0] = sizeof(praenora_sim_core_v0);
    out[1] = offsetof(praenora_sim_core_v0, header);
    out[2] = offsetof(praenora_sim_core_v0, context);
    out[3] = offsetof(praenora_sim_core_v0, describe);
    out[4] = offsetof(praenora_sim_core_v0, simulate);
    out[5] = PRAENORA_SIM_CORE_V0_BASE_SIZE;
}

} // namespace

TEST(SimCoreAbi, MacrosHaveTheirValues) {
    EXPECT_STREQ(PRAENORA_SIM_CORE_SERVICE, "praenora.sim-core");
    EXPECT_EQ(std::strlen(PRAENORA_SIM_CORE_SERVICE), 17u);
    EXPECT_EQ(sizeof(PRAENORA_SIM_CORE_SERVICE) - 1, 17u);
    EXPECT_EQ(PRAENORA_SIM_CORE_SERVICE_MAJOR, 0u);
    EXPECT_EQ(PRAENORA_SIM_CORE_SERVICE_MINOR, 0u);
    EXPECT_EQ(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE, std::size_t{1048576});
    EXPECT_EQ(PRAENORA_SIM_CORE_MAX_REQUEST_SIZE, std::size_t{1} * 1024 * 1024);
    EXPECT_EQ(PRAENORA_SIM_CORE_MAX_MODEL_SIZE, std::size_t{8388608});
    EXPECT_EQ(PRAENORA_SIM_CORE_MAX_MODEL_SIZE, std::size_t{8} * 1024 * 1024);
    EXPECT_EQ(PRAENORA_SIM_CORE_MAX_POINTS, std::uint64_t{1000000});
}

TEST(SimCoreAbi, TableLayout) {
    // The common header, the context pointer, then two functions.
    EXPECT_EQ(offsetof(praenora_sim_core_v0, header), 0u);
    EXPECT_EQ(offsetof(praenora_sim_core_v0, context), sizeof(praenora_api_header));
    const std::size_t first = sizeof(praenora_api_header) + sizeof(void*);
    EXPECT_EQ(offsetof(praenora_sim_core_v0, describe), first);
    EXPECT_EQ(offsetof(praenora_sim_core_v0, simulate), first + kFn);
    EXPECT_EQ(sizeof(praenora_sim_core_v0), first + 2 * kFn);
    // The base size is the v0.0 table's: up to the end of simulate.
    EXPECT_EQ(PRAENORA_SIM_CORE_V0_BASE_SIZE, first + 2 * kFn);
    EXPECT_EQ(PRAENORA_SIM_CORE_V0_BASE_SIZE, sizeof(praenora_sim_core_v0));
}

TEST(SimCoreAbi, HeaderCompilesAsC99) {
    EXPECT_EQ(praenora_sim_core_c99_check(), 0);
    EXPECT_EQ(praenora_sim_core_c99_check(), 0) << "the check can run again in one process";
}

TEST(SimCoreAbi, CAndCppAgreeOnLayout) {
    std::size_t c[kLayoutCount] = {};
    std::size_t cpp[kLayoutCount] = {};
    praenora_sim_core_c99_layout(c);
    cpp_layout(cpp);
    for (std::size_t i = 0; i < kLayoutCount; ++i) {
        EXPECT_EQ(c[i], cpp[i]) << "layout entry " << i;
    }
}
