// The SDK's href helper (href.hpp): read_href() over the cases that the Python helper
// (praenora.sdk.read_href) is tested against too, tests/fixtures/hrefs/cases.json, and sha256_hex()
// over the FIPS 180-4 test vectors. Included first, href.hpp proves that it is self-contained.
#include <praenora/sdk/href.hpp>

#include <praenora/sdk/status.h>

#include "temp_dir.hpp"
#include "test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace fs = std::filesystem;
namespace sdk = praenora::sdk;
using praenora::test::ScratchDir;

namespace {

void write_file(const fs::path& path, std::string_view bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(out.good()) << path.u8string();
}

nlohmann::json load_cases() {
    std::ifstream in(praenora::test::fixture_path("hrefs/cases.json"), std::ios::binary);
    return nlohmann::json::parse(in);
}

// Whether `text` is well-formed UTF-8 (no overlong forms or surrogates are looked for: the test
// asks only that no character is cut).
bool is_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::size_t length = 1;
        if (lead >= 0xF0 && lead <= 0xF4) {
            length = 4;
        } else if (lead >= 0xE0) {
            length = 3;
        } else if (lead >= 0xC2) {
            length = 2;
        } else if (lead >= 0x80) {
            return false;
        }
        if (lead > 0xF4 || i + length > text.size()) {
            return false;
        }
        for (std::size_t k = 1; k < length; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0U) != 0x80U) {
                return false;
            }
        }
        i += length;
    }
    return true;
}

} // namespace

TEST(SdkHref, MaxBytesIs64MiB) { static_assert(sdk::href_max_bytes == 67108864U, "64 MiB"); }

TEST(SdkHref, SharedCases) {
    const nlohmann::json cases = load_cases();
    ASSERT_FALSE(cases.at("cases").empty());
    for (const auto& c : cases.at("cases")) {
        const auto name = c.at("name").get<std::string>();
        SCOPED_TRACE(name);
        const auto href = c.at("href").get<std::string>();
        const auto& expect = c.at("expect");
        std::string sha256(64, '0');
        if (c.contains("sha256")) {
            sha256 = c.at("sha256").get<std::string>();
        } else if (expect.contains("text")) {
            sha256 = sdk::sha256_hex(expect.at("text").get<std::string>());
        }
        const std::uintmax_t max_bytes =
            c.contains("max_bytes") ? c.at("max_bytes").get<std::uintmax_t>() : sdk::href_max_bytes;
        ScratchDir scratch;
        const fs::path work_root = scratch.path() / "work";
        fs::create_directories(work_root);
        if (c.contains("files")) {
            for (const auto& [relative, text] : c.at("files").items()) {
                write_file(work_root / fs::u8path(relative), text.get<std::string>());
            }
        }
        if (expect.contains("text")) {
            try {
                EXPECT_EQ(sdk::read_href(href, sha256, work_root, max_bytes),
                          expect.at("text").get<std::string>());
            } catch (const sdk::Error& error) {
                ADD_FAILURE() << praenora_status_name(error.code()) << ": " << error.what();
            }
        } else {
            const auto status = expect.at("status").get<std::string>();
            try {
                (void)sdk::read_href(href, sha256, work_root, max_bytes);
                ADD_FAILURE() << "no error, expected " << status;
            } catch (const sdk::Error& error) {
                EXPECT_EQ(praenora_status_name(error.code()), status) << error.what();
                EXPECT_EQ(error.details_json(), "{}");
            }
        }
    }
}

TEST(SdkHref, Sha256KnownVectors) {
    EXPECT_EQ(sdk::sha256_hex(""),
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(sdk::sha256_hex("abc"),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(sdk::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    EXPECT_EQ(sdk::sha256_hex(std::string(1000000, 'a')),
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(SdkHref, Sha256BlockBoundaries) {
    // 55 bytes fit one block with the padding, 56 and 63 need a second, 64 fill one exactly.
    EXPECT_EQ(sdk::sha256_hex(std::string(55, 'a')),
              "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    EXPECT_EQ(sdk::sha256_hex(std::string(56, 'a')),
              "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
    EXPECT_EQ(sdk::sha256_hex(std::string(63, 'a')),
              "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34");
    EXPECT_EQ(sdk::sha256_hex(std::string(64, 'a')),
              "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
}

TEST(SdkHref, MessageNamesTheHref) {
    ScratchDir scratch;
    try {
        (void)sdk::read_href("a/none.xml", std::string(64, '0'), scratch.path());
        FAIL() << "no error";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_NOT_FOUND);
        const std::string message = error.what();
        EXPECT_EQ(message.rfind("read_href: ", 0), 0U) << message;
        EXPECT_NE(message.find("'a/none.xml'"), std::string::npos) << message;
    }
}

TEST(SdkHref, MessageShortensLongHrefOnACharacter) {
    // "data:," and 57 'x' are 63 bytes, so the two bytes of the 'ä' are the 64th and the 65th:
    // the first 64 bytes would cut it, and the message shows the 63 before it.
    const std::string shown = "data:," + std::string(57, 'x');
    const std::string href = shown + "\xC3\xA4" + std::string(50, 'y');
    ScratchDir scratch;
    try {
        (void)sdk::read_href(href, std::string(64, '0'), scratch.path());
        FAIL() << "no error";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_DATA_INVALID);
        const std::string message = error.what();
        // The message ends with the href as it shows it, quoted.
        ASSERT_GE(message.size(), shown.size() + 5) << message;
        EXPECT_EQ(message.substr(message.size() - shown.size() - 5), "'" + shown + "...'")
            << message;
        EXPECT_EQ(message.find('\xC3'), std::string::npos) << message;
        EXPECT_TRUE(is_utf8(message)) << message;
    }
}

TEST(SdkHref, MessageShowsControlCharactersAsQuestionMarks) {
    // U+0000 to U+001F and U+007F are shown as '?', one byte each, so that U+0000 cannot end
    // what() early and a line break cannot split a log record. An `href` with a line break is of
    // neither form.
    const struct {
        std::string href;
        praenora_status code;
        std::string shown;
    } cases[] = {
        {std::string("data:,a\0b\nc\x1F", 12) + "d\x7F" + "e", PRAENORA_STATUS_INVALID_ARGUMENT,
         "'data:,a?b?c?d?e'"},
        {std::string("a/b\0c", 5), PRAENORA_STATUS_INVALID_ARGUMENT, "'a/b?c'"},
        // The 64th byte is a line feed: shown as '?' within the first 64 bytes.
        {"data:," + std::string(57, 'x') + "\n" + std::string(50, 'y'),
         PRAENORA_STATUS_INVALID_ARGUMENT, "'data:," + std::string(57, 'x') + "?...'"},
    };
    ScratchDir scratch;
    for (const auto& item : cases) {
        try {
            (void)sdk::read_href(item.href, std::string(64, '0'), scratch.path());
            ADD_FAILURE() << "no error";
        } catch (const sdk::Error& error) {
            EXPECT_EQ(error.code(), item.code);
            const std::string message = error.what();
            ASSERT_GE(message.size(), item.shown.size()) << message;
            EXPECT_EQ(message.substr(message.size() - item.shown.size()), item.shown) << message;
        }
    }
}

TEST(SdkHref, MessageKeepsAnHrefOf64Bytes) {
    const std::string href = "data:," + std::string(58, 'x');
    ASSERT_EQ(href.size(), 64U);
    ScratchDir scratch;
    try {
        (void)sdk::read_href(href, std::string(64, '0'), scratch.path());
        FAIL() << "no error";
    } catch (const sdk::Error& error) {
        const std::string message = error.what();
        ASSERT_GE(message.size(), href.size() + 2) << message;
        EXPECT_EQ(message.substr(message.size() - href.size() - 2), "'" + href + "'") << message;
        EXPECT_EQ(message.find("..."), std::string::npos) << message;
    }
}

TEST(SdkHref, RelativeHrefLengthCountsCharacters) {
    // 4096 characters in 8033 bytes: 31 segments of 127 'ä' (254 bytes each), the '/'
    // between them, and a last segment of 128 'a'. One character more, of either kind, is refused.
    std::string href;
    for (int segment = 0; segment < 31; ++segment) {
        for (int k = 0; k < 127; ++k) {
            href += "\xC3\xA4";
        }
        href += '/';
    }
    href += std::string(128, 'a');
    ASSERT_EQ(href.size(), 8033U);
    EXPECT_EQ(sdk::detail::href_form_error(href), "");
    EXPECT_NE(sdk::detail::href_form_error(href + "\xC3\xA4"), "");
    EXPECT_NE(sdk::detail::href_form_error(href + "a"), "");
}

TEST(SdkHref, SegmentLengthCountsBytes) {
    // Checked on the form alone: a file of a 255-byte name may be past a file system's limit on the
    // length of a whole path, so the shared cases refuse 256 bytes but do not open 255.
    EXPECT_EQ(sdk::detail::href_form_error("a/" + std::string(255, 'a')), "");
    EXPECT_NE(sdk::detail::href_form_error("a/" + std::string(256, 'a')), "");
    EXPECT_EQ(sdk::detail::href_form_error(std::string(255, 'a') + "/m.xml"), "");
    EXPECT_NE(sdk::detail::href_form_error(std::string(256, 'a') + "/m.xml"), "");
    // 127 'ä' and an 'a' are 255 bytes in 128 characters; 128 'ä' are 256 bytes.
    std::string umlauts;
    for (int k = 0; k < 127; ++k) {
        umlauts += "\xC3\xA4";
    }
    EXPECT_EQ(sdk::detail::href_form_error("a/" + umlauts + "a"), "");
    EXPECT_NE(sdk::detail::href_form_error("a/" + umlauts + "\xC3\xA4"), "");
}

TEST(SdkHref, SymlinkIsFollowed) {
#ifdef _WIN32
    GTEST_SKIP() << "symbolic links need a privilege on Windows";
#else
    ScratchDir scratch;
    const fs::path work_root = scratch.path() / "work";
    const fs::path outside = scratch.path() / "store" / "m.xml";
    write_file(outside, "<sbml/>");
    fs::create_directories(work_root / "a");
    fs::create_symlink(outside, work_root / "a" / "link.xml");
    EXPECT_EQ(sdk::read_href("a/link.xml", sdk::sha256_hex("<sbml/>"), work_root), "<sbml/>");
#endif
}

TEST(SdkHref, FileSizeLimitIsInclusive) {
    // A file of exactly the limit is read; with a limit one byte smaller it is refused.
    ScratchDir scratch;
    write_file(scratch.path() / "a" / "m.bin", std::string(1024, 'm'));
    const std::string digest = sdk::sha256_hex(std::string(1024, 'm'));
    EXPECT_EQ(sdk::read_href("a/m.bin", digest, scratch.path(), 1024).size(), 1024U);
    try {
        (void)sdk::read_href("a/m.bin", digest, scratch.path(), 1023);
        FAIL() << "no error";
    } catch (const sdk::Error& error) {
        EXPECT_EQ(error.code(), PRAENORA_STATUS_RESOURCE_EXHAUSTED) << error.what();
    }
}
