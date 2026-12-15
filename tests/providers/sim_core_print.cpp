// praenora_sim_core_print: loads a provider of praenora.sim-core@0 through the runtime's provider
// loader, runs one simulation of a fixed request and prints what describe and simulate wrote,
// verbatim, so that two processes can be compared byte for byte
// (tests/providers/run_twice.cmake).
//
//   praenora_sim_core_print <provider manifest> <model kind> <model> <duration> [<observables>]
//
// The request: {"model": {"kind": <model kind>}, "duration": <duration>, "interval": <duration> /
// 4}, so a grid of 5 points, with "observables" when <observables> is given (the model's ids,
// separated by commas), and every other member left out. For the kinds sbml and antimony, <model>
// is the file that holds the model's text; for composite and curated it is the model's id (the
// model's bytes are empty).
//
// The output, every line ending in a line feed: "describe <document>", then "simulate <kind>:
// result <document>". Exit code 0 when both calls succeeded, 1 otherwise, with the problem on
// standard error.
#include "provider/provider_loader.hpp"
#include "provider/provider_manifest.hpp"

#include <praenora/runtime/error.hpp>
#include <praenora/sdk/sim_core.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

using nlohmann::json;

class TextSink {
public:
    praenora_sink* get() noexcept { return &sink_; }
    const std::string& text() const noexcept { return text_; }

private:
    static praenora_status PRAENORA_CALL write(void* context, const char* data,
                                               std::size_t size) noexcept {
        try {
            static_cast<TextSink*>(context)->text_.append(data == nullptr ? "" : data, size);
        } catch (...) {
            return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
        }
        return PRAENORA_STATUS_OK;
    }

    std::string text_;
    praenora_sink sink_{this, &TextSink::write};
};

praenora_bytes bytes(std::string_view text) { return praenora_bytes{text.data(), text.size()}; }

void print(std::string_view text) { std::fwrite(text.data(), 1, text.size(), stdout); }

int run(int argc, char** argv) {
    if (argc != 5 && argc != 6) {
        std::cerr << "usage: praenora_sim_core_print <provider manifest> <model kind> <model> "
                     "<duration> [<observables>]\n";
        return 2;
    }
    const std::filesystem::path manifest_path = std::filesystem::u8path(argv[1]);
    const std::string kind = argv[2];
    const double duration = std::stod(argv[4]);
    json model = {{"kind", kind}};
    std::string text;
    if (kind == "sbml" || kind == "antimony") {
        std::ifstream model_file(std::filesystem::u8path(argv[3]), std::ios::binary);
        if (!model_file) {
            throw std::runtime_error(std::string("cannot read the model file ") + argv[3]);
        }
        text.assign(std::istreambuf_iterator<char>(model_file), std::istreambuf_iterator<char>());
    } else {
        model["id"] = argv[3];
    }
    json request_document = {
        {"model", model}, {"duration", duration}, {"interval", duration / 4.0}};
    if (argc == 6) {
        json observables = json::array();
        const std::string names = argv[5];
        for (std::size_t start = 0; start <= names.size();) {
            const std::size_t end = std::min(names.find(',', start), names.size());
            observables.push_back(names.substr(start, end - start));
            start = end + 1;
        }
        request_document["observables"] = std::move(observables);
    }
    const std::string request = request_document.dump();

    const praenora::detail::ProviderManifest manifest =
        praenora::detail::load_provider_manifest(manifest_path);
    const praenora::detail::LoadedProvider& provider = praenora::detail::load_provider(
        manifest,
        {praenora::detail::ServiceVersion{PRAENORA_SIM_CORE_SERVICE,
                                          PRAENORA_SIM_CORE_SERVICE_MAJOR,
                                          PRAENORA_SIM_CORE_SERVICE_MINOR}},
        std::nullopt, nullptr);
    const auto* table = static_cast<const praenora_sim_core_v0*>(
        provider.service(PRAENORA_SIM_CORE_SERVICE, PRAENORA_SIM_CORE_SERVICE_MAJOR));
    if (table == nullptr) {
        throw std::runtime_error("the provider offers no praenora.sim-core@0 table");
    }

    TextSink described;
    const praenora_status described_status = table->describe(table->context, described.get());
    if (described_status != PRAENORA_STATUS_OK) {
        throw std::runtime_error("describe failed with status " +
                                 std::to_string(described_status));
    }
    print("describe " + described.text() + "\n");

    TextSink result, error;
    const praenora_status status = table->simulate(table->context, nullptr, bytes(request),
                                                   bytes(text), result.get(), error.get());
    if (status != PRAENORA_STATUS_OK) {
        throw std::runtime_error("simulate failed with status " + std::to_string(status) + ": " +
                                 error.text());
    }
    print("simulate " + kind + ": result " + result.text() + "\n");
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
        std::cerr << "praenora_sim_core_print: " << error.what() << " " << error.details_json()
                  << "\n";
    } catch (const std::exception& error) {
        std::cerr << "praenora_sim_core_print: " << error.what() << "\n";
    }
    return 1;
}
