// The build tree's provider python for tests: its table of praenora.python@0, loaded and started
// once per process through the runtime's provider loader, and objects of the fixture classes of
// tests/fixtures/python-core made with it. For the tests of praenora_python_provider_tests, built
// with PRAENORA_WITH_PYTHON_ENVIRONMENT only.
#ifndef PRAENORA_TESTS_CONTRACT_PYTHON_PROVIDER_CLIENT_HPP
#define PRAENORA_TESTS_CONTRACT_PYTHON_PROVIDER_CLIENT_HPP

#include "provider/provider_loader.hpp"
#include "provider/provider_manifest.hpp"

#include "test_support.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/sdk/abi.h>
#include <praenora/sdk/python.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace praenora::test {

// The build tree's provider python: its manifest, in the directory where the build tree's runtime
// library looks for its installation's providers.
inline std::filesystem::path python_manifest_path() {
    return utf8_path(PRAENORA_TEST_PYTHON_PROVIDER_MANIFEST);
}

// The provider, loaded and started once per process, and its praenora.python@0 table.
inline const praenora_python_v0* python_service() {
    static const praenora_python_v0* const table = [] {
        const detail::ProviderManifest manifest =
            detail::load_provider_manifest(python_manifest_path());
        const detail::LoadedProvider& provider = detail::load_provider(
            manifest,
            {detail::ServiceVersion{PRAENORA_PYTHON_SERVICE, PRAENORA_PYTHON_SERVICE_MAJOR,
                                    PRAENORA_PYTHON_SERVICE_MINOR}},
            std::nullopt, nullptr);
        return static_cast<const praenora_python_v0*>(
            provider.service(PRAENORA_PYTHON_SERVICE, PRAENORA_PYTHON_SERVICE_MAJOR));
    }();
    return table;
}

#define ASSERT_PYTHON_SERVICE()                                                                    \
    do {                                                                                           \
        try {                                                                                      \
            ASSERT_NE(praenora::test::python_service(), nullptr)                                   \
                << "the provider offers no praenora.python@0 table";                               \
        } catch (const praenora::Error& error) {                                                   \
            FAIL() << "the provider python does not start: " << error.what() << " "                \
                   << error.details_json();                                                        \
        }                                                                                          \
    } while (false)

inline praenora_bytes bytes_of(std::string_view text) { return {text.data(), text.size()}; }

// A sink that keeps what it is given.
struct Capture {
    std::string bytes;
    praenora_sink sink{this, &Capture::write_fn};

    Capture() = default;
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

    static praenora_status PRAENORA_CALL write_fn(void* context, const char* data,
                                                  std::size_t size) {
        static_cast<Capture*>(context)->bytes.append(data, size);
        return PRAENORA_STATUS_OK;
    }
};

inline std::string python_fixtures_dir() {
    return (utf8_path(PRAENORA_TEST_FIXTURES_DIR) / "python-core").u8string();
}

// An object created through the service's table, released when it goes out of scope.
class PythonObject {
public:
    PythonObject(std::string_view name, std::string_view args, const praenora_host_api* host) {
        const praenora_python_v0& table = *python_service();
        const std::string path = python_fixtures_dir();
        Capture error;
        status_ = table.create_object(table.context, host, bytes_of(path), bytes_of(""),
                                      bytes_of(name), bytes_of(args), &object_, &error.sink);
        error_ = error.bytes;
    }
    ~PythonObject() { python_service()->release_object(object_); }
    PythonObject(const PythonObject&) = delete;
    PythonObject& operator=(const PythonObject&) = delete;

    praenora_status status() const { return status_; }
    const std::string& error() const { return error_; }

    // Calls `method` with `args`: the status, and the result or the error document.
    std::pair<praenora_status, std::string> call(std::string_view method,
                                                 std::string_view args) const {
        Capture result, error;
        const praenora_status status = python_service()->call(
            object_, bytes_of(method), bytes_of(args), &result.sink, &error.sink);
        return {status, status == PRAENORA_STATUS_OK ? result.bytes : error.bytes};
    }

private:
    praenora_status status_ = PRAENORA_STATUS_INTERNAL;
    praenora_python_object* object_ = nullptr;
    std::string error_;
};

} // namespace praenora::test

#endif // PRAENORA_TESTS_CONTRACT_PYTHON_PROVIDER_CLIENT_HPP
