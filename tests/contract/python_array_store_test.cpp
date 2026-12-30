// praenora.array-store@0 from Python: praenora.sdk's classes ArrayStore, ArraySession, StoreReader
// and StoreWriter and the native functions below them, with the provider python and a provider of
// the array store service. The checks are the methods of the fixture class core_fixtures.arrays:
// Arrays (tests/fixtures/python-core), one test for each; every test runs with every provider that
// the build has, and expects besides that each session, reader, writer and buffer that the provider
// handed out was closed once when the Python object is gone. Built with
// PRAENORA_WITH_PYTHON_ENVIRONMENT only.
#include "array_store_client.hpp"
#include "provider_fixtures.hpp"
#include "python_provider_client.hpp"

#include <praenora/sdk/array_store.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace detail = praenora::detail;
using nlohmann::json;
using praenora::test::PythonObject;
using praenora::test::array_store::Host;
using praenora::test::array_store::Step;

// The table of a provider with counts of the objects that it handed out and that are not closed
// yet, and a function that is called on entry to each of the provider's functions but describe().
// One is in use at a time, since the functions on a handle are not told which table they are of.
class WatchedTable {
public:
    explicit WatchedTable(const praenora_array_store_v0* provider) : provider_(provider) {
        table_.header = provider->header;
        table_.context = provider->context;
        table_.describe = &describe;
        table_.open_session = &open_session;
        table_.open_store = &open_store;
        table_.open_path = &open_path;
        table_.read = &read;
        table_.release = &release;
        table_.close_reader = &close_reader;
        table_.create_store = &create_store;
        table_.create_array = &create_array;
        table_.write = &write;
        table_.commit = &commit;
        table_.close_writer = &close_writer;
        table_.close_session = &close_session;
        in_use() = this;
    }
    WatchedTable(const WatchedTable&) = delete;
    WatchedTable& operator=(const WatchedTable&) = delete;

    const praenora_array_store_v0* table() const noexcept { return &table_; }

    // Whether another thread that calls describe() again and again goes on now, waiting for it: two
    // calls of its show it, since one may have left the interpreter before.
    bool others_run() const {
        const int before = describes;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (describes < before + 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return describes >= before + 2;
    }

    std::function<void(const std::string& function)> on_call;
    std::atomic<int> sessions{0}, readers{0}, writers{0}, buffers{0}, describes{0};

private:
    static WatchedTable*& in_use() {
        static WatchedTable* table = nullptr;
        return table;
    }
    static const praenora_array_store_v0& enter(const char* function) {
        WatchedTable& self = *in_use();
        if (self.on_call) {
            self.on_call(function);
        }
        return *self.provider_;
    }
    // Counts what a function handed out.
    template <class Handle>
    static praenora_status made(praenora_status status, Handle** out,
                                std::atomic<int> WatchedTable::*count) {
        if (out != nullptr && *out != nullptr) {
            ++(in_use()->*count);
        }
        return status;
    }

    static praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out) {
        ++in_use()->describes;
        return in_use()->provider_->describe(context, out);
    }
    static praenora_status PRAENORA_CALL open_session(void* context, const praenora_host_api* host,
                                                      praenora_bytes create, praenora_bytes options,
                                                      praenora_array_store_session** out,
                                                      praenora_sink* error) {
        return made(enter("open_session").open_session(context, host, create, options, out, error),
                    out, &WatchedTable::sessions);
    }
    static praenora_status PRAENORA_CALL open_store(praenora_array_store_session* session,
                                                    const praenora_host_api* host,
                                                    praenora_bytes reference,
                                                    praenora_array_store_reader** out,
                                                    praenora_sink* info, praenora_sink* error) {
        return made(enter("open_store").open_store(session, host, reference, out, info, error), out,
                    &WatchedTable::readers);
    }
    static praenora_status PRAENORA_CALL open_path(praenora_array_store_session* session,
                                                   const praenora_host_api* host,
                                                   praenora_bytes path,
                                                   praenora_array_store_reader** out,
                                                   praenora_sink* info, praenora_sink* error) {
        return made(enter("open_path").open_path(session, host, path, out, info, error), out,
                    &WatchedTable::readers);
    }
    static praenora_status PRAENORA_CALL read(praenora_array_store_reader* reader,
                                              const praenora_host_api* host, praenora_bytes request,
                                              praenora_array_store_buffer** out,
                                              praenora_array_view* view, praenora_sink* error) {
        const praenora_status status =
            enter("read").read(reader, host, request, out, view, error);
        // A provider may leave out the memory of an array without elements.
        if (status == PRAENORA_STATUS_OK &&
            std::count(view->shape, view->shape + view->rank, std::uint64_t{0}) != 0) {
            view->data = nullptr;
        }
        return made(status, out, &WatchedTable::buffers);
    }
    static praenora_status PRAENORA_CALL create_store(praenora_array_store_session* session,
                                                      const praenora_host_api* host,
                                                      praenora_bytes store,
                                                      praenora_array_store_writer** out,
                                                      praenora_sink* error) {
        return made(enter("create_store").create_store(session, host, store, out, error), out,
                    &WatchedTable::writers);
    }
    static praenora_status PRAENORA_CALL create_array(praenora_array_store_writer* writer,
                                                      const praenora_host_api* host,
                                                      praenora_bytes array, praenora_sink* error) {
        return enter("create_array").create_array(writer, host, array, error);
    }
    static praenora_status PRAENORA_CALL write(praenora_array_store_writer* writer,
                                               const praenora_host_api* host,
                                               praenora_bytes request,
                                               const praenora_array_view* view,
                                               praenora_sink* error) {
        return enter("write").write(writer, host, request, view, error);
    }
    static praenora_status PRAENORA_CALL commit(praenora_array_store_writer* writer,
                                                const praenora_host_api* host,
                                                praenora_sink* reference, praenora_sink* error) {
        return enter("commit").commit(writer, host, reference, error);
    }
    static void PRAENORA_CALL release(praenora_array_store_buffer* buffer) {
        enter("release").release(buffer);
        --in_use()->buffers;
    }
    static void PRAENORA_CALL close_reader(praenora_array_store_reader* reader) {
        enter("close_reader").close_reader(reader);
        --in_use()->readers;
    }
    static void PRAENORA_CALL close_writer(praenora_array_store_writer* writer) {
        enter("close_writer").close_writer(writer);
        --in_use()->writers;
    }
    static void PRAENORA_CALL close_session(praenora_array_store_session* session) {
        enter("close_session").close_session(session);
        --in_use()->sessions;
    }

    const praenora_array_store_v0* provider_;
    praenora_array_store_v0 table_{};
};

// A provider of the service, by the name of its test cases.
struct Provider {
    std::string name;
    fs::path manifest;
};

void PrintTo(const Provider& provider, std::ostream* out) { *out << provider.name; }

const praenora_array_store_v0* load(const fs::path& manifest) {
    const detail::LoadedProvider& provider = detail::load_provider(
        detail::load_provider_manifest(manifest),
        {detail::ServiceVersion{PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR,
                                PRAENORA_ARRAY_STORE_SERVICE_MINOR}},
        std::nullopt, nullptr);
    return static_cast<const praenora_array_store_v0*>(
        provider.service(PRAENORA_ARRAY_STORE_SERVICE, PRAENORA_ARRAY_STORE_SERVICE_MAJOR));
}

class PythonArrayStore : public ::testing::TestWithParam<Provider> {
protected:
    void SetUp() override {
        ASSERT_PYTHON_SERVICE();
        try {
            // Tables are kept, as those of the runtime are: Python objects point to them.
            static auto* const tables = new std::deque<WatchedTable>;
            watched_ = &tables->emplace_back(load(GetParam().manifest));
        } catch (const praenora::Error& error) {
            FAIL() << "the provider does not load: " << error.what() << " " << error.details_json();
        }
        host_.serve(PRAENORA_ARRAY_STORE_SERVICE, watched_->table());
        json document = step_.create();
        document["step"] = "analysis";
        object_.emplace("core_fixtures.arrays:Arrays", document.dump(), host_.api());
        ASSERT_EQ(object_->status(), PRAENORA_STATUS_OK) << object_->error();
    }

    void TearDown() override {
        if (!object_ || object_->status() != PRAENORA_STATUS_OK) {
            return;
        }
        check("collect"); // the cycles of the check's exceptions
        object_.reset();
        EXPECT_EQ(watched_->sessions, 0);
        EXPECT_EQ(watched_->readers, 0);
        EXPECT_EQ(watched_->writers, 0);
        EXPECT_EQ(watched_->buffers, 0);
    }

    // Runs the check `method` of the Python object.
    void check(const std::string& method) {
        const auto [status, text] = object_->call(method, "null");
        if (status != PRAENORA_STATUS_OK) {
            const json error = json::parse(text, nullptr, false);
            std::string message = text, trace;
            if (error.is_object() && error.contains("details")) {
                message = error.value("message", text);
                for (const json& line : error["details"].value("traceback", json::array())) {
                    trace += line.get<std::string>() + "\n";
                }
            }
            ADD_FAILURE() << method << ": " << message.substr(0, 2000) << "\n" << trace;
        }
    }

    Step step_;
    Host host_;
    WatchedTable* watched_ = nullptr;
    std::optional<PythonObject> object_;
};

std::vector<Provider> providers() {
    std::vector<Provider> all{
        {"TestArrayStore", praenora::test::fixture_provider_manifest("test-array-store")}};
#if defined(PRAENORA_TEST_TENSORSTORE_MANIFEST)
    all.push_back({"Tensorstore", praenora::test::utf8_path(PRAENORA_TEST_TENSORSTORE_MANIFEST)});
#endif
    return all;
}

} // namespace

INSTANTIATE_TEST_SUITE_P(Providers, PythonArrayStore, ::testing::ValuesIn(providers()),
                         [](const auto& info) { return info.param.name; });

TEST_P(PythonArrayStore, EveryDataType) { check("every_data_type"); }
TEST_P(PythonArrayStore, TheMemoryOfARead) { check("memory_of_a_read"); }
TEST_P(PythonArrayStore, EveryLayout) { check("every_layout"); }
TEST_P(PythonArrayStore, OddShapes) { check("odd_shapes"); }
TEST_P(PythonArrayStore, ValuesWithoutNumpy) { check("values_without_numpy"); }
TEST_P(PythonArrayStore, ValuesThatAreRefused) { check("values_that_are_refused"); }
TEST_P(PythonArrayStore, Regions) { check("regions"); }
TEST_P(PythonArrayStore, LargeArrays) { check("large_arrays"); }
TEST_P(PythonArrayStore, FillValues) { check("fill_values"); }
TEST_P(PythonArrayStore, StorageOptions) { check("storage_options"); }
TEST_P(PythonArrayStore, StoresByReferenceAndPath) { check("stores_by_reference_and_path"); }
TEST_P(PythonArrayStore, ErrorsOfTheService) { check("errors_of_the_service"); }
TEST_P(PythonArrayStore, DocumentsThatAreRefused) { check("documents_that_are_refused"); }
TEST_P(PythonArrayStore, ClosedObjects) { check("closed_objects"); }
TEST_P(PythonArrayStore, NotPicklable) { check("not_picklable"); }
TEST_P(PythonArrayStore, Threads) { check("threads"); }
TEST_P(PythonArrayStore, ThreadsWithOneWriter) { check("threads_with_one_writer"); }
TEST_P(PythonArrayStore, NothingIsKept) { check("nothing_is_kept"); }
TEST_P(PythonArrayStore, TheBufferProtocol) { check("buffer_protocol"); }
TEST_P(PythonArrayStore, Misuse) { check("misuse"); }
TEST_P(PythonArrayStore, Datasets) { check("datasets"); }
TEST_P(PythonArrayStore, MissingValues) { check("missing_values"); }
TEST_P(PythonArrayStore, DatasetsAreLoadedOneVariableAtATime) { check("datasets_that_are_loaded"); }
TEST_P(PythonArrayStore, DatasetsOfZarrPython) { check("datasets_of_zarr_python"); }
TEST_P(PythonArrayStore, FillValueAttributes) { check("fill_value_attributes"); }
TEST_P(PythonArrayStore, DatasetsThatAreRefused) { check("datasets_that_are_refused"); }
TEST_P(PythonArrayStore, StoresThatAreNoDataset) { check("stores_that_are_no_dataset"); }
TEST_P(PythonArrayStore, ArraysThatCannotBeRead) { check("arrays_that_cannot_be_read"); }

// What Python keeps is closed with it; an ndarray is not the module's object alone, so its buffer
// is released when the last array over it is gone.
TEST_P(PythonArrayStore, TheEndOfTheObjectClosesEverything) {
    check("leave_open");
    EXPECT_EQ(watched_->sessions, 1);
    EXPECT_EQ(watched_->readers, 1);
    EXPECT_EQ(watched_->writers, 1);
    EXPECT_EQ(watched_->buffers, 1);
    EXPECT_EQ(step_.listing().size(), 2u);
    object_.reset();
    EXPECT_EQ(watched_->sessions, 0);
    EXPECT_EQ(watched_->readers, 0);
    EXPECT_EQ(watched_->writers, 0);
    EXPECT_EQ(watched_->buffers, 0);
    EXPECT_EQ(step_.listing(), std::vector<std::string>{"a.zarr"}); // and no staging directory
}

// The interpreter's lock is free while a function of the service runs: each waits here until
// another thread of the interpreter has called describe() after the function was entered.
TEST_P(PythonArrayStore, EveryCallReleasesTheLock) {
    std::mutex mutex;
    std::vector<std::string> waited, alone;
    watched_->on_call = [&](const std::string& function) {
        const bool others_ran = watched_->others_run();
        const std::lock_guard<std::mutex> lock(mutex);
        (others_ran ? waited : alone).push_back(function);
    };
    check("one_of_each_call");
    watched_->on_call = nullptr;
    EXPECT_EQ(alone, std::vector<std::string>{});
    EXPECT_EQ(waited, (std::vector<std::string>{
                          "open_session", "create_store", "create_array", "write", "commit",
                          "close_writer", "open_store", "read", "release", "close_reader",
                          "open_path", "close_reader", "close_session"}));
}

// Python code can close an object while another thread still uses it, which the C interface
// forbids: the provider's reader is closed when the call that uses it has ended, and the
// interpreter's lock is free meanwhile. The check closes the reader once the file `reading` is
// there, and then calls describe() on that thread to the end.
TEST_P(PythonArrayStore, ClosedOnceTheLastCallEnded) {
    std::vector<std::string> calls;
    std::mutex mutex;
    watched_->on_call = [&](const std::string& function) {
        if (function == "read") {
            std::ofstream(step_.base() / "reading").close();
        }
        if (function == "read" || function == "close_reader") {
            EXPECT_TRUE(watched_->others_run()) << "no other thread ran during " << function;
            EXPECT_EQ(watched_->readers, 1);
        }
        const std::lock_guard<std::mutex> lock(mutex);
        calls.push_back(function);
    };
    check("close_during_a_read");
    watched_->on_call = nullptr;
    const std::vector<std::string> last(calls.end() - 4, calls.end());
    EXPECT_EQ(last,
              (std::vector<std::string>{"open_store", "read", "close_reader", "release"}));
}

// The calls ask the host of the module's call whether it was cancelled, and log to it.
TEST_P(PythonArrayStore, CallsUseTheHostOfTheCall) {
    check("leave_open");
    EXPECT_GT(host_.polls(), 0);
    bool published = false;
    for (const std::string& line : host_.logged()) {
        published = published || line.find("a.zarr") != std::string::npos;
    }
    EXPECT_TRUE(published);
    host_.cancel_after(0);
    check("cancelled");
}
