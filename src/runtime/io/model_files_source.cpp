// The model-files source: the files of a model set, read once, copied into the work root when the
// run starts and delivered every tick as a pmp.model-set whose hrefs and digests the runtime
// computes.
#include "io/input_source.hpp"

#include "core/paths.hpp"
#include "core/sha256.hpp"
#include "document/json_util.hpp"

#include <praenora/runtime/error.hpp>

#include <fstream>
#include <system_error>
#include <utility>

namespace praenora::detail {

namespace {

using nlohmann::json;

// The message type a model-files input carries.
constexpr const char* kModelSet = "pmp.model-set";
constexpr const char* kModelSetVersion = "0.1.0";

// `bytes` as "<n> MiB" when it is a whole number of MiB, else "<n> bytes".
std::string size_text(std::uintmax_t bytes) {
    constexpr std::uintmax_t mib = std::uintmax_t{1} << 20;
    if (bytes != 0 && bytes % mib == 0) {
        return std::to_string(bytes / mib) + " MiB";
    }
    return std::to_string(bytes) + " bytes";
}

// Refuses a model file of `size` bytes when that is more than `max_bytes`.
void check_model_size(std::uintmax_t size, std::uintmax_t max_bytes, const std::string& origin) {
    if (size <= max_bytes) {
        return;
    }
    SourceLocation location;
    location.file = origin;
    throw Error(ErrorCode::TARGET_DATA_INVALID,
                "the model file is larger than " + size_text(max_bytes) + " (" +
                    std::to_string(size) + " bytes)",
                std::move(location));
}

class ModelFilesSource final : public InputSource {
public:
    ModelFilesSource(const InputBinding& binding, const MessageTypeDef& port_type,
                     std::uintmax_t max_bytes)
        : input_(binding.input) {
        const std::string type = port_type.id + "@" + to_string(port_type.version);
        if (type != std::string(kModelSet) + "@" + kModelSetVersion) {
            throw Error(ErrorCode::INPUT_BINDING_INVALID,
                        std::string("a model-files input carries ") + kModelSet + "@" +
                            kModelSetVersion + ", not " + type);
        }
        json models = json::array();
        for (const auto& [id, path] : binding.models) { // std::map: byte order of the ids
            ModelFile model;
            model.id = id;
            model.file_name = path_to_utf8(path.filename()); // as configured: a link's own name
            model.bytes = read_model(path, max_bytes);       // links followed
            models.push_back(
                {{"id", id},
                 {"href", "inputs/" + binding.input + "/" + id + "/" + model.file_name},
                 {"sha256", sha256_hex(model.bytes)}});
            models_.push_back(std::move(model));
        }
        payload_ = {{"models", std::move(models)}};
        check_type(port_type);
        digest_ = sha256_hex(canonical_json(payload_));
    }

    json batch(std::uint64_t /*tick*/, double /*window_start*/, double /*window_end*/) override {
        return payload_;
    }

    bool replay() const override { return false; }

    bool exhausted_after(double /*window_end*/) const override { return true; }

    const std::string& digest() const override { return digest_; }

    // The copies, written as they were read: the bytes the model set's sha256 digests are of.
    void write_files(const std::filesystem::path& work_root) const override {
        namespace fs = std::filesystem;
        for (const ModelFile& model : models_) {
            const fs::path directory =
                work_root / "inputs" / path_from_utf8(input_) / path_from_utf8(model.id);
            const fs::path file = directory / path_from_utf8(model.file_name);
            std::error_code ec;
            fs::create_directories(directory, ec);
            if (ec) {
                copy_failed(file, ec.message());
            }
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                copy_failed(file, "it cannot be opened for writing");
            }
            out.write(model.bytes.data(), static_cast<std::streamsize>(model.bytes.size()));
            out.close();
            if (out.fail()) {
                copy_failed(file, "writing it failed");
            }
        }
    }

private:
    // A model as it was read, kept for the copies the run writes.
    struct ModelFile {
        std::string id;
        std::string file_name; // UTF-8, the last segment of the model's href
        std::string bytes;
    };

    // The bytes of the model file `path`, refused by its size before it is read and again after.
    static std::string read_model(const std::filesystem::path& path, std::uintmax_t max_bytes) {
        const std::string origin = path_to_utf8(path);
        // A size that cannot be taken is left to the read, which reports why.
        std::error_code ec;
        const std::uintmax_t size = std::filesystem::file_size(path, ec);
        if (!ec) {
            check_model_size(size, max_bytes, origin);
        }
        std::string bytes;
        try {
            bytes = read_file_bytes(path);
        } catch (const Error& e) {
            SourceLocation location;
            location.file = origin;
            throw Error(ErrorCode::TARGET_DATA_UNAVAILABLE,
                        std::string("cannot read the model file: ") + e.what(),
                        std::move(location));
        }
        check_model_size(bytes.size(), max_bytes, origin); // the file may have grown meanwhile
        return bytes;
    }

    [[noreturn]] static void copy_failed(const std::filesystem::path& file,
                                         const std::string& reason) {
        // The message is built before `location` is moved: the order in which a call's arguments
        // are evaluated is unspecified (GCC evaluates them from the last).
        SourceLocation location;
        location.file = path_to_utf8(file);
        std::string message = "cannot write the model file copy '" + location.file + "': " + reason;
        throw Error(ErrorCode::IO_ERROR, std::move(message), std::move(location));
    }

    // Checks the model set against the input's message type, as a json-document is checked.
    void check_type(const MessageTypeDef& port_type) const {
        const auto issues = port_type.compiled->validate(payload_);
        if (issues.empty()) {
            return;
        }
        const auto& first = issues.front();
        json list = json::array();
        for (const auto& issue : issues) {
            list.push_back({{"pointer", issue.pointer}, {"message", issue.message}});
        }
        std::string message = "the model set does not satisfy message type " + port_type.id + "@" +
                              to_string(port_type.version) + ": " +
                              (first.pointer.empty() ? std::string("(root)") : first.pointer) +
                              ": " + first.message;
        if (issues.size() > 1) {
            message += " (and " + std::to_string(issues.size() - 1) + " more problem" +
                       (issues.size() > 2 ? "s" : "") + ")";
        }
        throw Error(ErrorCode::INPUT_BINDING_INVALID, message, SourceLocation{},
                    json{{"issues", std::move(list)}}.dump());
    }

    std::string input_; // the workflow input, the directory of the copies in inputs/
    std::vector<ModelFile> models_;
    json payload_;
    std::string digest_;
};

} // namespace

std::unique_ptr<InputSource> make_model_files_source(const InputBinding& binding,
                                                     const MessageTypeDef& port_type,
                                                     std::uintmax_t max_bytes) {
    try {
        return std::make_unique<ModelFilesSource>(binding, port_type, max_bytes);
    } catch (const Error& e) {
        throw Error(e.code(), "input '" + binding.input + "': " + e.what(), e.location(),
                    e.details_json());
    }
}

bool model_file_name_fits_an_href(std::string_view file_name) {
    return !file_name.empty() && file_name.size() <= 255 &&
           file_name.find_first_of("\\\n\r") == std::string_view::npos;
}

} // namespace praenora::detail
