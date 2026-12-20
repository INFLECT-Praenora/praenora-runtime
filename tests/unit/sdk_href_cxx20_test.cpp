// The SDK's href.hpp compiled as C++20, which deprecates std::filesystem::u8path: a module built
// as C++20 with warnings as errors can include it, and read_href() reads a file whose path is not
// ASCII. This executable alone is compiled as C++20 (tests/CMakeLists.txt).
#include <praenora/sdk/href.hpp>

#include "temp_dir.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>

static_assert(__cplusplus > 201703L, "this test is compiled as C++20");
#if !defined(__cpp_lib_char8_t)
#error "this test needs the char8_t of C++20"
#endif

namespace fs = std::filesystem;
namespace sdk = praenora::sdk;

TEST(SdkHref, Cxx20ReadsAFileOfANonAsciiName) {
    praenora::test::ScratchDir scratch;
    const std::string bytes = "<sbml/>";
    // "ä/m ö.xml": a path made from char8_t is read as UTF-8.
    const fs::path relative(u8"\u00e4/m \u00f6.xml");
    fs::create_directories(scratch.path() / relative.parent_path());
    {
        std::ofstream file(scratch.path() / relative, std::ios::binary);
        file << bytes;
    }
    EXPECT_EQ(sdk::read_href("\xC3\xA4/m \xC3\xB6.xml", sdk::sha256_hex(bytes), scratch.path()),
              bytes);
    EXPECT_EQ(sdk::read_href("data:,%3Csbml/%3E", sdk::sha256_hex(bytes), scratch.path()), bytes);
}
