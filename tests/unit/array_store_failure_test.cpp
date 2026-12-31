// How a call of praenora.array-store@0 fails, in every provider that shares this code
// (src/providers/common/array_store/failure.hpp; docs/specs/array-store-service.md,
// "Conventions"): the status, the error document, the sinks, and the text of the documents.
#include "array_store/failure.hpp"

#include <praenora/sdk/abi.h>
#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace store = praenora::detail::array_store;
using store::Failure;
using store::json;

// A sink that answers `answer` and keeps what it was given.
struct Sink {
    explicit Sink(praenora_status status = PRAENORA_STATUS_OK) : answer(status) {
        sink.context = this;
        sink.write = [](void* context, const char* data, std::size_t size) -> praenora_status {
            auto& self = *static_cast<Sink*>(context);
            ++self.writes;
            self.text.append(data, size);
            return self.answer;
        };
    }
    json document() const { return json::parse(text); }

    praenora_status answer;
    int writes = 0;
    std::string text;
    praenora_sink sink{};
};

// The status that a call ends with whose body is `body`, and its error document.
std::pair<praenora_status, json> run(const std::function<void()>& body) {
    Sink error;
    const praenora_status status = store::guarded(&error.sink, body);
    return {status, error.writes == 0 ? json() : error.document()};
}

} // namespace

TEST(ArrayStoreFailure, ACallThatSucceedsWritesNoErrorDocument) {
    const auto [status, document] = run([] {});
    EXPECT_EQ(status, PRAENORA_STATUS_OK);
    EXPECT_TRUE(document.is_null());
}

TEST(ArrayStoreFailure, WhatIsThrownBecomesAStatusAndADocument) {
    const auto failed = run([] {
        store::fail(PRAENORA_STATUS_NOT_FOUND, "nothing there", {{"array", "x"}});
    });
    EXPECT_EQ(failed.first, PRAENORA_STATUS_NOT_FOUND);
    EXPECT_EQ(failed.second,
              json::parse(R"({"code":4,"message":"praenora.array-store: nothing there",
                              "details":{"array":"x","service":"praenora.array-store"}})"))
        << failed.second.dump();
    const auto invalid =
        run([] { store::invalid(json::json_pointer("/a/0"), "/a/0 is wrong"); });
    EXPECT_EQ(invalid.first, PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_EQ(invalid.second.at("details").at("pointer"), "/a/0");
    // Its size is given only when it is known.
    const auto limit = [](std::optional<std::uint64_t> size) {
        return run([&] { store::exhausted("chunk", size, 10, "too large"); }).second.at("details");
    };
    EXPECT_EQ(limit(11), (json{{"limit", "chunk"}, {"maximum", 10}, {"size", 11},
                               {"service", "praenora.array-store"}}));
    EXPECT_FALSE(limit(std::nullopt).contains("size"));
}

TEST(ArrayStoreFailure, WhatOtherCodeThrowsIsAStatusToo) {
    const auto memory = run([] { throw std::bad_alloc(); });
    EXPECT_EQ(memory.first, PRAENORA_STATUS_RESOURCE_EXHAUSTED);
    EXPECT_FALSE(memory.second.at("details").contains("limit"));
    const auto exception = run([] { throw std::runtime_error("broken"); });
    EXPECT_EQ(exception.first, PRAENORA_STATUS_INTERNAL);
    EXPECT_EQ(exception.second.at("message"), "praenora.array-store: broken");
    EXPECT_EQ(run([] { throw 1; }).first, PRAENORA_STATUS_INTERNAL);
    // One of std::filesystem says what failed, not where: its what() names a directory of the run.
    const std::error_code denied = std::make_error_code(std::errc::permission_denied);
    const auto file = run([&] { throw std::filesystem::filesystem_error("stat", "run", denied); });
    EXPECT_EQ(file.first, PRAENORA_STATUS_IO_ERROR);
    EXPECT_EQ(file.second.at("message"), "praenora.array-store: " + denied.message());
}

TEST(ArrayStoreFailure, WithoutASinkForTheErrorNothingRuns) {
    bool ran = false;
    const auto body = [&] { ran = true; };
    EXPECT_EQ(store::guarded(nullptr, body), PRAENORA_STATUS_INVALID_ARGUMENT);
    praenora_sink none{};
    EXPECT_EQ(store::guarded(&none, body), PRAENORA_STATUS_INVALID_ARGUMENT);
    EXPECT_FALSE(ran);
}

TEST(ArrayStoreFailure, ASinkThatRefusesEndsTheCallWithItsStatus) {
    // Also a status that the ABI does not know.
    for (const praenora_status refusal : {PRAENORA_STATUS_IO_ERROR, praenora_status{1234}}) {
        Sink out(refusal);
        const auto [status, document] = run([&] { store::write_to(&out.sink, "x", "the info"); });
        EXPECT_EQ(status, refusal);
        EXPECT_EQ(document.at("code"), refusal);
        EXPECT_EQ(out.text, "x");
        // An error document that is refused leaves the status as it is.
        Sink error(refusal);
        EXPECT_EQ(store::guarded(&error.sink,
                                 [] { store::fail(PRAENORA_STATUS_NOT_FOUND, "nothing there"); }),
                  PRAENORA_STATUS_NOT_FOUND);
        EXPECT_EQ(error.writes, 1);
    }
    Sink out;
    EXPECT_NO_THROW(store::write_to(&out.sink, "x", "the info"));
}

TEST(ArrayStoreFailure, DocumentsAreValidUtf8) {
    // Such as a message of the operating system, or a file's name.
    const auto [status, document] =
        run([] { store::fail(PRAENORA_STATUS_IO_ERROR, "a\xFF" "b", {{"engine_error", "\xC3"}}); });
    EXPECT_EQ(status, PRAENORA_STATUS_IO_ERROR);
    EXPECT_EQ(document.at("message"), "praenora.array-store: a\xEF\xBF\xBD" "b");
    EXPECT_EQ(document.at("details").at("engine_error"), "\xEF\xBF\xBD");
    EXPECT_EQ(store::dump(json{{"b", "\xC3\xA4"}, {"a", 1}}), "{\"a\":1,\"b\":\"\xC3\xA4\"}");
}

TEST(ArrayStoreFailure, ValidUtf8IsTold) {
    using namespace std::string_view_literals;
    for (const std::string_view text :
         {""sv, "a\0b"sv, "\xC2\x80"sv, "\xDF\xBF"sv, "\xE0\xA0\x80"sv, "\xED\x9F\xBF"sv,
          "\xEE\x80\x80"sv, "\xEF\xBF\xBF"sv, "\xF0\x90\x80\x80"sv, "\xF4\x8F\xBF\xBF"sv}) {
        EXPECT_TRUE(store::is_utf8(text)) << json(text).dump(-1, ' ', true);
    }
    // Overlong forms, surrogates, code points above U+10FFFF, sequences that are cut short or
    // whose bytes are out of place.
    for (const std::string_view text :
         {"\x80"sv, "\xC0\x80"sv, "\xC1\xBF"sv, "\xE0\x9F\xBF"sv, "\xF0\x8F\xBF\xBF"sv,
          "\xED\xA0\x80"sv, "\xED\xBF\xBF"sv, "\xF4\x90\x80\x80"sv, "\xF5\x80\x80\x80"sv,
          "\xFF"sv, "\xC3"sv, "\xE2\x82"sv, "\xF0\x9F\x98"sv, "\xC3\x41"sv, "\xE2\x82\x41"sv,
          "\xF0\x9F\x98\x41"sv, "a\xE2\x41\x80"sv}) {
        EXPECT_FALSE(store::is_utf8(text)) << testing::PrintToString(text);
    }
}

TEST(ArrayStoreFailure, DebugMessagesAreLoggedWhereTheHostWantsThem) {
    struct Host {
        std::int32_t enabled = 1;
        std::vector<std::string> messages;
        praenora_host_api api{};
    } host;
    host.api.struct_size = static_cast<std::uint32_t>(sizeof host.api);
    host.api.context = &host;
    host.api.log_enabled = [](void* context, std::int32_t level) -> std::int32_t {
        return level == PRAENORA_LOG_DEBUG ? static_cast<Host*>(context)->enabled : 0;
    };
    host.api.log = [](void* context, std::int32_t level, const char* data, std::size_t size) {
        EXPECT_EQ(level, PRAENORA_LOG_DEBUG);
        static_cast<Host*>(context)->messages.emplace_back(data, size);
    };
    store::log_debug(&host.api, "one");
    EXPECT_EQ(host.messages, std::vector<std::string>{"one"});
    // Not wanted, or not possible.
    host.enabled = 0;
    store::log_debug(&host.api, "two");
    host.enabled = 1;
    praenora_host_api partial = host.api;
    partial.log = nullptr;
    store::log_debug(&partial, "three");
    partial = host.api;
    partial.log_enabled = nullptr;
    store::log_debug(&partial, "four");
    partial = host.api;
    partial.struct_size = static_cast<std::uint32_t>(offsetof(praenora_host_api, log_enabled));
    store::log_debug(&partial, "five");
    store::log_debug(nullptr, "six");
    EXPECT_EQ(host.messages.size(), 1u);
}
