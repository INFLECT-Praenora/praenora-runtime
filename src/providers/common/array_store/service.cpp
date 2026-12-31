#include "array_store/service.hpp"

#include "array_store/cancel.hpp"
#include "array_store/cells.hpp"
#include "array_store/digest.hpp"
#include "array_store/failure.hpp"
#include "array_store/metadata.hpp"
#include "array_store/names.hpp"
#include "array_store/redact.hpp"
#include "array_store/store.hpp"
#include "array_store/view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace praenora::detail::array_store {

namespace fs = std::filesystem;

// What a session, its readers and its writers share.
struct SessionState {
    const Service& service;
    Directories directories;
    SessionOptions options;
    std::unique_ptr<EngineSession> engine;
    Slots digests; // the threads that compute digests
};

// A store, by the name with which it was given to the service, and its directory.
struct Named {
    std::string name;
    fs::path directory;
};

} // namespace praenora::detail::array_store

// The handles. Their types are declared in array_store.h, so they are no members of a namespace.
struct praenora_array_store_session {
    std::shared_ptr<praenora::detail::array_store::SessionState> state;
};

struct praenora_array_store_reader {
    std::shared_ptr<praenora::detail::array_store::SessionState> session;
    praenora::detail::array_store::Named store;
    std::map<std::string, praenora::detail::array_store::ArrayEntry> arrays;
};

struct praenora_array_store_buffer {
    std::shared_ptr<char> data;
    praenora::detail::array_store::Extents shape;
    std::vector<std::int64_t> strides;
};

struct praenora_array_store_writer {
    struct Array {
        std::uint32_t dtype;
        praenora::detail::array_store::Extents shape, chunks, files;
        std::unique_ptr<praenora::detail::array_store::EngineArray> engine;
    };
    enum class State { open, spoiled, committed };

    praenora_array_store_writer(std::shared_ptr<praenora::detail::array_store::SessionState> s,
                                std::string name, bool with_digest)
        : session(std::move(s)), staging(session->directories.work, name),
          store{std::move(name), staging.path()}, digest(with_digest) {}

    std::shared_ptr<praenora::detail::array_store::SessionState> session;
    praenora::detail::array_store::Staging staging;
    praenora::detail::array_store::Named store;
    bool digest;

    std::timed_mutex turn; // guards what follows
    State state = State::open;
    std::uint64_t metadata_size = 0;
    std::set<std::string> lower_names;
    std::map<std::string, Array> arrays; // closed before the staging directory is removed
};

namespace praenora::detail::array_store {

namespace {

using Session = praenora_array_store_session;
using Reader = praenora_array_store_reader;
using Writer = praenora_array_store_writer;
using Buffer = praenora_array_store_buffer;

// The address of a buffer is a multiple of it.
constexpr std::size_t kAlignment = 64;

// The first check of every call: handles, sinks and out pointers.
template <class... Pointers> void require(const char* what, const Pointers*... pointers) {
    if (((pointers == nullptr) || ...)) {
        fail(PRAENORA_STATUS_INVALID_ARGUMENT, std::string(what) + " is NULL");
    }
}

void require_sink(const char* what, const praenora_sink* sink) {
    if (!usable(sink)) {
        fail(PRAENORA_STATUS_INVALID_ARGUMENT, std::string(what) + " is NULL or cannot be written");
    }
}

// Throws the Failure for one of the engine, whose text names `store` instead of its directory.
[[noreturn]] void engine_failed(const Named& store, EngineFailure failure) {
    if (failure.code == PRAENORA_STATUS_OK) { // which is no failure's code
        failure.code = PRAENORA_STATUS_INTERNAL;
    }
    json details = {{"service", kService}};
    if (failure.code != PRAENORA_STATUS_CANCELLED) {
        details["engine_error"] =
            without_directory(failure.text.empty() ? failure.message : failure.text,
                              store.directory, store.name);
    }
    throw Failure{failure.code, std::string(kService) + ": " + failure.message,
                  std::move(details)};
}

// The text of a failure of std::filesystem, with its path as UTF-8. On Windows what() has the paths
// in the system's code page, in which without_directory() would not find them.
std::string text_of(const fs::filesystem_error& error) {
    std::string text = error.code().message();
    if (!error.path1().empty()) {
        text += ": " + error.path1().u8string();
    }
    return text;
}

// Calls a function of the engine, which works on `store` (an empty one when there is none yet), and
// turns whatever it throws into a Failure.
template <class Call> auto ask_engine(const Named& store, Call&& call) -> decltype(call()) {
    const char* const failed = "the engine failed";
    try {
        return call();
    } catch (const EngineFailure& failure) {
        engine_failed(store, failure);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const fs::filesystem_error& error) {
        engine_failed(store, {PRAENORA_STATUS_IO_ERROR, failed, text_of(error)});
    } catch (const std::exception& error) {
        engine_failed(store, {PRAENORA_STATUS_INTERNAL, failed, error.what()});
    } catch (...) {
        engine_failed(store, {PRAENORA_STATUS_INTERNAL, failed, "an unknown exception"});
    }
}

// Runs `body`, whose failures are about `store` and, when it is not empty by then, `array`, which
// `body` may fill in: their details say so.
template <class Body> void about(const Named& store, const std::string& array, Body&& body) {
    const auto rethrow = [&](Failure failure) {
        failure.details["store"] = store.name;
        if (!array.empty()) {
            failure.details["array"] = array;
        }
        throw Failure(std::move(failure));
    };
    try {
        body();
    } catch (const Failure& failure) {
        rethrow(failure);
    } catch (...) {
        rethrow(current_failure());
    }
}

std::string in_quotes(const std::string& name) { return "'" + name + "'"; }

StoredArray stored(const ArrayMetadata& array, fs::path directory) {
    return {std::move(directory), dump(array.engine),
            array.dtype,          array.shape,
            array.chunks,         array.shards.value_or(array.chunks),
            array.fill};
}

// ---------------------------------------------------------------------------------------------
// The service and its sessions.

praenora_status PRAENORA_CALL describe(void* context, praenora_sink* out_json) noexcept {
    if (context == nullptr || !usable(out_json)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    const std::string& text = static_cast<const Service*>(context)->description();
    return out_json->write(out_json->context, text.data(), text.size());
}

praenora_status PRAENORA_CALL open_session(void* context, const praenora_host_api* host,
                                           praenora_bytes create_json, praenora_bytes options_json,
                                           praenora_array_store_session** out_session,
                                           praenora_sink* error_json) noexcept {
    if (out_session != nullptr) {
        *out_session = nullptr;
    }
    return guarded(error_json, [&] {
        require("context", context);
        require("out_session", out_session);
        Poll(host).check();
        const auto& service = *static_cast<const Service*>(context);
        Directories directories = read_directories(create_json);
        directories.work = plain_directory(directories.work);
        const SessionOptions options = read_options(options_json);
        std::unique_ptr<EngineSession> engine =
            ask_engine({}, [&] { return service.engine().open_session(options.concurrency); });
        auto session = std::make_unique<Session>();
        session->state = std::shared_ptr<SessionState>(
            new SessionState{service, std::move(directories), options, std::move(engine),
                             Slots(options.concurrency)});
        *out_session = session.release();
    });
}

void PRAENORA_CALL close_session(praenora_array_store_session* session) noexcept { delete session; }

// ---------------------------------------------------------------------------------------------
// Readers.

// open_store() and open_path(), which differ in the document they take: `locate` reads it.
template <class Locate>
praenora_status open_reader(Session* session, const praenora_host_api* host, Reader** out_reader,
                            praenora_sink* info_json, praenora_sink* error_json,
                            Locate&& locate) noexcept {
    if (out_reader != nullptr) {
        *out_reader = nullptr;
    }
    return guarded(error_json, [&] {
        require("session", session);
        require("out_reader", out_reader);
        require_sink("info_json", info_json);
        const Poll poll(host);
        poll.check();
        auto reader = std::make_unique<Reader>();
        reader->session = session->state;
        std::optional<std::string> sha256;
        reader->store = locate(session->state->directories, sha256);
        reader->store.directory = plain_directory(reader->store.directory);
        about(reader->store, "", [&] {
            SessionState& state = *reader->session;
            StoreMetadata store =
                read_store(reader->store.directory, state.service.capabilities(), poll);
            if (sha256) {
                const std::string actual =
                    store_digest(reader->store.directory, state.digests, poll);
                if (actual != *sha256) {
                    fail(PRAENORA_STATUS_DATA_INVALID,
                         "the store's files are not those of its reference: the digest differs",
                         {{"reason", "digest"},
                          {"expected_sha256", *sha256},
                          {"actual_sha256", actual}});
                }
            }
            write_to(info_json, dump(info_document(store)), "the info");
            log_debug(host, std::string(kService) + ": opened the store " +
                                in_quotes(reader->store.name) + ", " +
                                std::to_string(store.arrays.size()) + " arrays" +
                                (sha256 ? ", its digest checked" : ""));
            reader->arrays = std::move(store.arrays);
        });
        *out_reader = reader.release();
    });
}

praenora_status PRAENORA_CALL open_store(praenora_array_store_session* session,
                                         const praenora_host_api* host,
                                         praenora_bytes reference_json,
                                         praenora_array_store_reader** out_reader,
                                         praenora_sink* info_json,
                                         praenora_sink* error_json) noexcept {
    return open_reader(session, host, out_reader, info_json, error_json,
                       [&](const Directories& directories, std::optional<std::string>& sha256) {
                           Reference reference = read_reference(reference_json);
                           sha256 = std::move(reference.sha256);
                           fs::path directory =
                               directories.work_root / fs::u8path(reference.location);
                           return Named{std::move(reference.location), std::move(directory)};
                       });
}

praenora_status PRAENORA_CALL open_path(praenora_array_store_session* session,
                                        const praenora_host_api* host, praenora_bytes path_json,
                                        praenora_array_store_reader** out_reader,
                                        praenora_sink* info_json,
                                        praenora_sink* error_json) noexcept {
    return open_reader(session, host, out_reader, info_json, error_json,
                       [&](const Directories& directories, std::optional<std::string>& sha256) {
                           Reference reference = read_path(path_json);
                           sha256 = std::move(reference.sha256);
                           fs::path directory = directories.base / fs::u8path(reference.location);
                           return Named{std::move(reference.location), std::move(directory)};
                       });
}

std::shared_ptr<char> aligned_memory(std::size_t size) {
    constexpr std::align_val_t alignment{kAlignment};
    return std::shared_ptr<char>(static_cast<char*>(::operator new(size, alignment)),
                                 [](char* memory) { ::operator delete(memory, alignment); });
}

// The bytes of the elements of `region`, checked against the limits of one read().
std::size_t bytes_to_read(const ArrayMetadata& array, const Region& region, std::uint64_t most) {
    const std::optional<std::uint64_t> size =
        byte_span(region.shape, praenora_dtype_size(array.dtype));
    if (element_count(region.shape) == std::uint64_t{0}) {
        if (!size) {
            exhausted("buffer", size, kMaxExtent,
                      "the region has no elements, but extents that the strides of a view cannot "
                      "hold: read less along its other axes");
        }
        return 0;
    }
    if (!size || *size > most) {
        exhausted("buffer", size, most,
                  "the region is larger than the session's max_buffer_bytes: read it in parts");
    }
    return static_cast<std::size_t>(*size);
}

// The memory of `buffer`, which holds the region that starts at `origin`, for `piece` of it.
TargetView part_of(const Buffer& buffer, const Extents& origin, const Region& piece) {
    char* const first = buffer.data.get() + byte_offset(piece.origin, origin, buffer.strides);
    return {std::shared_ptr<char>(buffer.data, first), buffer.strides};
}

void check_chunks(const Region& region, const Extents& chunks) {
    const std::optional<std::uint64_t> touched = chunks_touched(region, chunks);
    if (!touched || *touched > PRAENORA_ARRAY_STORE_MAX_CHUNKS) {
        exhausted("chunks", touched, PRAENORA_ARRAY_STORE_MAX_CHUNKS,
                  "the region touches too many chunks for one call: take it in parts");
    }
}

praenora_status PRAENORA_CALL read(praenora_array_store_reader* reader,
                                   const praenora_host_api* host, praenora_bytes request_json,
                                   praenora_array_store_buffer** out_buffer,
                                   praenora_array_view* out_view,
                                   praenora_sink* error_json) noexcept {
    if (out_buffer != nullptr) {
        *out_buffer = nullptr;
    }
    return guarded(error_json, [&] {
        require("reader", reader);
        require("out_buffer", out_buffer);
        check_out_view(out_view);
        Poll(host).check();
        const ReadRequest request = read_read_request(request_json);
        about(reader->store, request.array, [&] {
            const auto entry = reader->arrays.find(request.array);
            if (entry == reader->arrays.end()) {
                fail(PRAENORA_STATUS_NOT_FOUND,
                     "the store has no array " + in_quotes(request.array));
            }
            if (const auto* unreadable = std::get_if<Failure>(&entry->second)) {
                throw Failure(*unreadable);
            }
            const auto& array = std::get<ArrayMetadata>(entry->second);
            const Region region = region_to_read(request.origin, request.shape, array.shape);
            const std::size_t size =
                bytes_to_read(array, region, reader->session->options.max_buffer_bytes);
            check_chunks(region, array.chunks);

            auto buffer = std::make_unique<Buffer>();
            buffer->data = aligned_memory(std::max<std::size_t>(size, 1));
            buffer->shape = region.shape;
            buffer->strides = contiguous_strides(region.shape, praenora_dtype_size(array.dtype));
            if (size != 0) {
                const StoredArray files =
                    stored(array, reader->store.directory / fs::u8path(request.array));
                std::unique_ptr<EngineArray> engine;
                ask_engine(reader->store, [&] {
                    engine = reader->session->engine->open(files, EngineSession::Access::read);
                });
                const Poll poll(host);
                for_each_piece(region, files.shape, files.files, files.chunks,
                               praenora_dtype_size(array.dtype), kMaxPieceBytes, kMaxPieceFiles,
                               [&](const Region& piece) {
                                   poll.check();
                                   const TargetView target = part_of(*buffer, region.origin, piece);
                                   ask_engine(reader->store,
                                              [&] { engine->read(piece, target, host); });
                               });
            }
            log_debug(host, std::string(kService) + ": read " + std::to_string(size) +
                                " bytes of the array " + in_quotes(request.array) +
                                " of the store " + in_quotes(reader->store.name));
            fill_view(*out_view, array.dtype, static_cast<std::uint32_t>(buffer->shape.size()),
                      buffer->data.get(), buffer->shape.data(), buffer->strides.data());
            *out_buffer = buffer.release();
        });
    });
}

void PRAENORA_CALL release(praenora_array_store_buffer* buffer) noexcept { delete buffer; }

void PRAENORA_CALL close_reader(praenora_array_store_reader* reader) noexcept { delete reader; }

// ---------------------------------------------------------------------------------------------
// Writers.

// The turn of a call on a writer that is open, and the work that spoils the writer unless it is
// finished.
class Turn {
public:
    Turn(Writer& writer, const praenora_host_api* host)
        : writer_(writer), lock_(writer.turn, host) {
        if (!lock_.held()) {
            fail(PRAENORA_STATUS_CANCELLED, "the call was cancelled");
        }
        if (writer_.state != Writer::State::open) {
            const bool spoiled = writer_.state == Writer::State::spoiled;
            fail(PRAENORA_STATUS_INVALID_STATE,
                 spoiled ? "an earlier call on the writer failed, so its store cannot be used"
                         : "the store was committed, so it does not change any more",
                 {{"reason", spoiled ? "spoiled" : "committed"}});
        }
        // Until finish() says otherwise.
        writer_.state = Writer::State::spoiled;
    }

    void finish(Writer::State state) noexcept { writer_.state = state; }

private:
    Writer& writer_;
    praenora::providers::CancellableLock lock_;
};

// Adds the size of a zarr.json of the store to those before it.
void count_metadata(std::uint64_t& total, const json& document) {
    const std::uint64_t size = total + dump(document).size();
    if (size > PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE) {
        exhausted("metadata", size, PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE,
                  "the store's metadata files would hold more than 16 MiB");
    }
    total = size;
}

praenora_status PRAENORA_CALL create_store(praenora_array_store_session* session,
                                           const praenora_host_api* host,
                                           praenora_bytes store_json,
                                           praenora_array_store_writer** out_writer,
                                           praenora_sink* error_json) noexcept {
    if (out_writer != nullptr) {
        *out_writer = nullptr;
    }
    return guarded(error_json, [&] {
        require("session", session);
        require("out_writer", out_writer);
        Poll(host).check();
        const StoreRequest request = read_store_request(store_json);
        about({request.name, session->state->directories.work / fs::u8path(request.name)}, "", [&] {
            auto writer =
                std::make_unique<Writer>(session->state, request.name, request.digest);
            const json group = group_document(request.attributes);
            count_metadata(writer->metadata_size, group);
            write_json(writer->staging.path() / "zarr.json", group);
            log_debug(host,
                      std::string(kService) + ": created the store " + in_quotes(request.name));
            *out_writer = writer.release();
        });
    });
}

praenora_status PRAENORA_CALL create_array(praenora_array_store_writer* writer,
                                           const praenora_host_api* host, praenora_bytes array_json,
                                           praenora_sink* error_json) noexcept {
    return guarded(error_json, [&] {
        require("writer", writer);
        std::string name;
        about(writer->store, name, [&] {
            Turn turn(*writer, host);
            const Capabilities& capabilities = writer->session->service.capabilities();
            const ArrayRequest request = read_array_request(array_json, capabilities);
            name = request.name;
            if (!writer->lower_names.insert(lower_case(name)).second) {
                invalid("/name"_json_pointer,
                        "the store has an array " + in_quotes(name) +
                            " already, or one whose name differs only in the case of letters");
            }
            const json document = array_document(request);
            count_metadata(writer->metadata_size, document);
            const ArrayMetadata array =
                read_array_metadata(json::parse(dump(document)), capabilities);

            const fs::path directory = writer->staging.path() / fs::u8path(name);
            fs::create_directory(directory);
            write_json(directory / "zarr.json", document);
            StoredArray files = stored(array, directory);
            std::unique_ptr<EngineArray> engine = ask_engine(writer->store, [&] {
                return writer->session->engine->open(files, EngineSession::Access::write);
            });
            writer->arrays.emplace(name,
                                   Writer::Array{array.dtype, array.shape, array.chunks,
                                                 std::move(files.files), std::move(engine)});
            turn.finish(Writer::State::open);
        });
    });
}

praenora_status PRAENORA_CALL write(praenora_array_store_writer* writer,
                                    const praenora_host_api* host, praenora_bytes request_json,
                                    const praenora_array_view* view,
                                    praenora_sink* error_json) noexcept {
    return guarded(error_json, [&] {
        require("writer", writer);
        std::string name;
        about(writer->store, name, [&] {
            Turn turn(*writer, host);
            const WriteRequest request = read_write_request(request_json);
            name = request.array;
            const auto it = writer->arrays.find(name);
            if (it == writer->arrays.end()) {
                fail(PRAENORA_STATUS_NOT_FOUND, "the writer created no array " + in_quotes(name));
            }
            const Writer::Array& array = it->second;
            const SourceView source = check_view(view);
            if (source.dtype != array.dtype) {
                invalid_view("dtype", std::string("the view holds ") +
                                          praenora_dtype_name(source.dtype) + ", the array " +
                                          praenora_dtype_name(array.dtype));
            }
            if (source.shape.size() != array.shape.size()) {
                invalid_view("rank", "the view has " + std::to_string(source.shape.size()) +
                                         " axes, the array " + std::to_string(array.shape.size()));
            }
            const Region region = region_to_write(request.origin, source.shape, array.shape);
            check_chunks(region, array.chunks);

            const Poll poll(host);
            const std::size_t item = praenora_dtype_size(array.dtype);
            for_each_piece(region, array.shape, array.files, array.chunks, item, kMaxPieceBytes,
                           kMaxPieceFiles, [&](const Region& piece) {
                               poll.check();
                               const SourceView elements = part_of(source, region.origin, piece);
                               ask_engine(writer->store,
                                          [&] { array.engine->write(piece.origin, elements); });
                           });
            log_debug(host, std::string(kService) + ": wrote " +
                                std::to_string(element_count(region.shape).value_or(0) * item) +
                                " bytes to the array " + in_quotes(name) + " of the store " +
                                in_quotes(writer->store.name));
            turn.finish(Writer::State::open);
        });
    });
}

praenora_status PRAENORA_CALL commit(praenora_array_store_writer* writer,
                                     const praenora_host_api* host, praenora_sink* reference_json,
                                     praenora_sink* error_json) noexcept {
    return guarded(error_json, [&] {
        require("writer", writer);
        require_sink("reference_json", reference_json);
        about(writer->store, "", [&] {
            Turn turn(*writer, host);
            SessionState& state = *writer->session;
            writer->arrays.clear();
            json reference = {{"href", state.directories.prefix + "/" + writer->store.name}};
            if (writer->digest) {
                reference["directory_sha256"] =
                    store_digest(writer->staging.path(), state.digests, Poll(host));
            }
            const std::string text = dump(reference);
            const std::string message = std::string(kService) + ": published the store " + text;
            write_to(reference_json, text, "the store reference");
            writer->staging.publish();
            // Nothing after this fails, since the store is there now.
            turn.finish(Writer::State::committed);
            log_debug(host, message);
        });
    });
}

void PRAENORA_CALL close_writer(praenora_array_store_writer* writer) noexcept { delete writer; }

} // namespace

Service::Service(Capabilities capabilities, const std::string& engine_json,
                 std::unique_ptr<const Engine> engine)
    : capabilities_(std::move(capabilities)), engine_(std::move(engine)) {
    std::vector<std::string> dtypes;
    for (std::uint32_t dtype = 1; praenora_dtype_size(dtype) != 0; ++dtype) {
        dtypes.emplace_back(praenora_dtype_name(dtype));
    }
    std::sort(dtypes.begin(), dtypes.end());
    description_ = dump({{"service", kService},
                         {"version",
                          {{"major", PRAENORA_ARRAY_STORE_SERVICE_MAJOR},
                           {"minor", PRAENORA_ARRAY_STORE_SERVICE_MINOR}}},
                         {"engine", json::parse(engine_json)},
                         {"dtypes", dtypes},
                         {"codecs", capabilities_.codecs},
                         {"compressions", capabilities_.compressions},
                         {"sharding", capabilities_.sharding}});
    table_ = {{PRAENORA_ARRAY_STORE_SERVICE_MAJOR, PRAENORA_ARRAY_STORE_SERVICE_MINOR,
               static_cast<std::uint32_t>(sizeof table_), 0u},
              this,
              &array_store::describe,
              &array_store::open_session,
              &array_store::open_store,
              &array_store::open_path,
              &array_store::read,
              &array_store::release,
              &array_store::close_reader,
              &array_store::create_store,
              &array_store::create_array,
              &array_store::write,
              &array_store::commit,
              &array_store::close_writer,
              &array_store::close_session};
}

} // namespace praenora::detail::array_store
