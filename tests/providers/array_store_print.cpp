// praenora_array_store_print: loads a provider of praenora.array-store@0 through the runtime's
// provider loader, publishes a store, reads it back and prints what the calls wrote, verbatim, so
// that two processes can be compared byte for byte (tests/providers/run_twice.cmake). The digest
// in the store's reference covers every byte of its files.
//
//   praenora_array_store_print <provider manifest> <compression> <rows> <columns>
//
// The store has one array for each data type, of <rows> by <columns> elements in chunks of 7 by
// 1000, compressed with <compression> (a compression.name of create_array()), and, where the
// provider offers shards, one more array with them. It lies in a temporary directory that the
// tool removes.
//
// The output, every line ending in a line feed: "describe <document>", "reference <document>",
// "info <document>" and, for each array, "read <name> <SHA-256 of its elements>". Exit code 0 when
// every call succeeded, 1 otherwise, with the problem on standard error. The calls include a
// describe() while the process exits: the table lives until the process ends, for a module's thread
// that is still in a call then. On POSIX systems it comes after what the provider's library
// registered for the exit ran. On Windows a library's objects are destroyed later, when no other
// thread runs any more, so there it shows nothing of them.
#include "array_store_client.hpp"

#include "core/sha256.hpp"
#include "provider/provider_loader.hpp"
#include "provider/provider_manifest.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/sdk/array_store.h>

#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

namespace detail = praenora::detail;
using namespace praenora::test::array_store;

const Call& checked(const char* what, const Call& call) {
    if (!call.ok()) {
        std::ostringstream message;
        message << what << " failed: " << call;
        throw std::runtime_error(message.str());
    }
    return call;
}

void print(const std::string& line) {
    std::fwrite((line + "\n").data(), 1, line.size() + 1, stdout);
}

// What describe() gave, and gives when the process exits.
struct Described {
    const praenora_array_store_v0* table = nullptr;
    std::string document;
};

Described& described_first() {
    static auto* const described = new Described; // never destroyed: used until exit
    return *described;
}

void describe_at_exit() {
    const Described& first = described_first();
    if (first.table == nullptr) {
        return;
    }
    const Call again = Client(first.table).describe();
    if (!again.ok() || again.out != first.document) {
        std::fputs("praenora_array_store_print: describe() while the process exits is not what it "
                   "was before\n",
                   stderr);
        std::fflush(nullptr);
        std::_Exit(1);
    }
}

int run(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "usage: praenora_array_store_print <provider manifest> <compression> <rows> "
                     "<columns>\n";
        return 2;
    }
    const std::string compression = argv[2];
    const std::uint64_t rows = std::stoull(argv[3]), columns = std::stoull(argv[4]);

    // Before the provider is loaded, so that it runs after what the library registers (POSIX).
    if (std::atexit(&describe_at_exit) != 0) {
        throw std::runtime_error("cannot register a function for the exit");
    }
    const detail::ProviderManifest manifest =
        detail::load_provider_manifest(std::filesystem::u8path(argv[1]));
    const detail::LoadedProvider& provider = detail::load_provider(
        manifest,
        {detail::ServiceVersion{PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
                                PRAENORA_ARRAY_STORE_SERVICE_MINOR}},
        std::nullopt, nullptr);
    const auto* table = static_cast<const praenora_array_store_v0*>(
        provider.service(PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR));
    if (table == nullptr) {
        throw std::runtime_error("the provider offers no praenora.array-store@0 table");
    }
    const Client calls(table);
    const Call described = checked("describe", calls.describe());
    print("describe " + described.out);
    described_first() = {table, described.out};

    const Step step;
    Session session;
    Writer writer;
    checked("open_session", calls.open_session(session, step.create()));
    checked("create_store", calls.create_store(session, writer, json{{"name", "store"}}));
    // Small numbers in every type, whose bytes compress: 0 to 96 in the lowest byte of a part.
    std::vector<std::complex<double>> memory(static_cast<std::size_t>(rows * columns));
    auto* const bytes = reinterpret_cast<unsigned char*>(memory.data());
    std::vector<std::string> names;
    const auto add = [&](std::uint32_t dtype, const std::string& name, const json& more) {
        const std::size_t item = praenora_dtype_size(dtype);
        for (std::size_t i = 0; i < memory.size() * item; ++i) {
            bytes[i] = static_cast<unsigned char>(
                i % item != 0 ? 0 : dtype == PRAENORA_DTYPE_BOOL ? i / item % 2 : i / item % 97);
        }
        json array = {{"name", name},
                      {"dtype", praenora_dtype_name(dtype)},
                      {"shape", {rows, columns}},
                      {"chunks", {7, 1000}},
                      {"compression", {{"name", compression}}}};
        array.update(more);
        checked("create_array", calls.create_array(writer, array));
        const View view(dtype, memory.data(), {rows, columns});
        checked("write", calls.write(writer, json{{"array", name}}, view.get()));
        names.push_back(name);
    };
    for (std::uint32_t dtype = 1; praenora_dtype_size(dtype) != 0; ++dtype) {
        add(dtype, praenora_dtype_name(dtype), json::object());
    }
    if (described.document().value("sharding", false)) {
        add(PRAENORA_DTYPE_FLOAT64, "sharded", {{"shards", {14, 3000}}});
    }
    const Call committed = checked("commit", calls.commit(writer));
    print("reference " + committed.out);

    Reader reader;
    print("info " +
          checked("open_store", calls.open_store(session, reader, committed.document())).out);
    for (const std::string& name : names) {
        Array array;
        checked("read", calls.read(reader, array, json{{"array", name}}));
        print("read " + name + " " + detail::sha256_hex(array.bytes()));
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // Line feeds as they are: the two runs' outputs are compared byte for byte.
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    try {
        return run(argc, argv);
    } catch (const praenora::Error& error) {
        std::cerr << "praenora_array_store_print: " << error.what() << " " << error.details_json()
                  << "\n";
    } catch (const std::exception& error) {
        std::cerr << "praenora_array_store_print: " << error.what() << "\n";
    }
    return 1;
}
