#include "array_store/store.hpp"

#include "array_store/names.hpp"
#include "array_store/parse.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace praenora::detail::array_store {

namespace {

namespace fs = std::filesystem;

constexpr const char* kMetadataFile = "zarr.json";
constexpr const char* kWorkDirectory = "the step's work directory";

// On Windows a directory cannot be renamed while something reads a file of it, such as an indexing
// service or a virus scanner that was told of the new files; it lets go soon.
#ifdef _WIN32
constexpr bool kRetryRename = true;
#else
constexpr bool kRetryRename = false;
#endif

[[noreturn]] void io_error(const std::string& message, json details = json::object()) {
    fail(PRAENORA_STATUS_IO_ERROR, message, std::move(details));
}

[[noreturn]] void invalid_metadata(const std::string& message) {
    fail(PRAENORA_STATUS_DATA_INVALID, message, {{"reason", "metadata"}});
}

// Reads the zarr.json files of one store, which together may hold
// PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE bytes.
class MetadataFiles {
public:
    explicit MetadataFiles(const Poll& poll) : poll_(poll) {}

    // The text of the zarr.json in `directory`, or nothing when there is none. It is that of the
    // array `array`, or of the store itself when `array` is empty.
    std::optional<std::string> read(const fs::path& directory, const std::string& array) {
        poll_.check();
        const std::string what =
            array.empty() ? "the store's zarr.json" : "the zarr.json of '" + array + "'";
        const json details = array.empty() ? json::object() : json{{"array", array}};
        const fs::path file = directory / kMetadataFile;
        std::error_code ec;
        const fs::file_status status = fs::status(file, ec);
        if (status.type() == fs::file_type::not_found) {
            return std::nullopt;
        }
        if (ec || !fs::is_regular_file(status)) {
            io_error("cannot read " + what + ": " + (ec ? ec.message() : "it is no regular file"),
                     details);
        }
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            io_error("cannot open " + what, details);
        }
        // No more than one byte beyond what is left, whatever the file grows to meanwhile.
        const std::uint64_t left = PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE - used_;
        std::string text;
        char block[65536];
        while (in && text.size() <= left) {
            const std::uint64_t most =
                std::min<std::uint64_t>(sizeof block, left + 1 - text.size());
            in.read(block, static_cast<std::streamsize>(most));
            text.append(block, static_cast<std::size_t>(in.gcount()));
        }
        if (text.size() > left) {
            exhausted("metadata", std::nullopt, PRAENORA_ARRAY_STORE_MAX_METADATA_SIZE,
                      "the store's metadata files hold more than 16 MiB");
        }
        if (!in.eof()) {
            io_error("cannot read " + what, details);
        }
        used_ += text.size();
        return text;
    }

private:
    const Poll& poll_;
    std::uint64_t used_ = 0;
};

// Parses a zarr.json, with the rules of a call's documents.
json parse_metadata(const std::string& text) {
    try {
        return parse_object(text, "zarr.json");
    } catch (const Failure& failure) {
        throw Failure{PRAENORA_STATUS_DATA_INVALID, failure.message,
                      json{{"service", kService}, {"reason", "metadata"}}};
    }
}

// Whether something has the name `path`, which lies in the directory that `where` names.
bool is_there(const fs::path& path, const char* where) {
    std::error_code ec;
    const fs::file_type type = fs::symlink_status(path, ec).type();
    if (type == fs::file_type::none) {
        io_error(std::string("cannot read ") + where + ": " + ec.message());
    }
    return type != fs::file_type::not_found;
}

json read_group(const fs::path& directory, MetadataFiles& files) {
    std::error_code ec;
    const fs::file_status status = fs::status(directory, ec);
    if (status.type() == fs::file_type::not_found) {
        fail(PRAENORA_STATUS_NOT_FOUND, "there is no such store");
    }
    if (status.type() == fs::file_type::none) {
        io_error("cannot read the store's directory: " + ec.message());
    }
    if (!fs::is_directory(status)) {
        invalid_metadata("the store is not a directory");
    }
    const std::optional<std::string> text = files.read(directory, std::string());
    if (!text) {
        const auto has = [&](const char* name) {
            return is_there(directory / name, "the store's directory");
        };
        if (has(".zgroup") || has(".zarray") || has(".zmetadata")) {
            fail(PRAENORA_STATUS_UNSUPPORTED, "the store has Zarr format 2, which is not read",
                 {{"reason", "zarr-format"}});
        }
        invalid_metadata("the directory has no zarr.json, so it is no Zarr v3 store");
    }
    return read_group_metadata(parse_metadata(*text));
}

// The names of the directories that may be arrays of the store, sorted.
std::vector<std::string> member_names(const fs::path& directory, const Poll& poll) {
    std::vector<std::string> names;
    std::error_code ec;
    fs::directory_iterator it(directory, ec);
    for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
        poll.check();
        std::optional<std::string> name = file_name(it->path());
        if (!name || name->front() == '.' || name->substr(0, 2) == "__" || !is_utf8(*name)) {
            continue;
        }
        // A link that leads nowhere is not found, and no array.
        std::error_code status_error;
        const fs::file_status status = it->status(status_error);
        if (status.type() == fs::file_type::none) {
            io_error("cannot read '" + *name + "' of the store: " + status_error.message());
        }
        if (fs::is_directory(status)) {
            names.push_back(*std::move(name));
        }
    }
    if (ec) {
        io_error("cannot list the store's directory: " + ec.message());
    }
    std::sort(names.begin(), names.end());
    return names;
}

// The array whose zarr.json is `text`, or nothing when it is that of a group.
std::optional<ArrayEntry> read_entry(const std::string& text, const Capabilities& capabilities) {
    try {
        const json document = parse_metadata(text);
        const auto type = document.find("node_type");
        if (type != document.end() && *type == "group") {
            return std::nullopt;
        }
        if (type == document.end() || *type != "array") {
            invalid_metadata("'node_type' is neither \"array\" nor \"group\"");
        }
        return read_array_metadata(document, capabilities);
    } catch (const Failure& failure) {
        return failure;
    }
}

bool taken(const std::error_code& ec) {
    return ec == std::errc::file_exists || ec == std::errc::directory_not_empty ||
           ec == std::errc::not_a_directory;
}

[[noreturn]] void name_exists(const std::string& name) {
    fail(PRAENORA_STATUS_INVALID_STATE,
         "something named '" + name + "' exists in " + kWorkDirectory,
         {{"reason", "exists"}});
}

} // namespace

fs::path plain_directory(const fs::path& directory) {
    fs::path plain;
    for (const fs::path& part : directory) {
        if (part == "." || part == "..") {
            std::error_code ec;
            const fs::path resolved = fs::canonical(directory, ec);
            return ec ? directory : resolved;
        }
        if (!part.empty()) { // what follows a separator at the end
            plain /= part;
        }
    }
    return plain;
}

StoreMetadata read_store(const fs::path& directory, const Capabilities& capabilities,
                         const Poll& poll) {
    MetadataFiles files(poll);
    StoreMetadata store;
    store.attributes = read_group(directory, files);
    for (const std::string& name : member_names(directory, poll)) {
        const std::optional<std::string> text =
            files.read(directory / fs::u8path(name), name);
        if (!text) {
            continue;
        }
        if (std::optional<ArrayEntry> entry = read_entry(*text, capabilities)) {
            store.arrays.emplace(name, *std::move(entry));
        }
    }
    return store;
}

void write_json(const fs::path& file, const json& document) {
    const std::string text = dump(document);
    std::ofstream out(file, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) {
        io_error("cannot write a " + file.filename().u8string() + " of the store");
    }
}

Staging::Staging(fs::path work, std::string name) : work_(std::move(work)), name_(std::move(name)) {
    if (is_there(work_ / fs::u8path(name_), kWorkDirectory)) {
        name_exists(name_);
    }
    // The first number that nothing has: another writer, or what a killed process left behind, may
    // have some. create_directory() says whether it was this call that made the directory.
    for (unsigned number = 0;; ++number) {
        path_ = work_ / fs::u8path("." + name_ + ".staging-" + std::to_string(number));
        std::error_code ec;
        if (fs::create_directory(path_, ec)) {
            return;
        }
        if (ec && ec != std::errc::file_exists) {
            io_error(std::string("cannot create a directory in ") + kWorkDirectory + ": " +
                     ec.message());
        }
    }
}

Staging::~Staging() {
    if (!published_) {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
}

void Staging::publish() {
    const fs::path target = work_ / fs::u8path(name_);
    for (int attempt = 1;; ++attempt) {
        // rename() of POSIX replaces an empty directory.
        if (is_there(target, kWorkDirectory)) {
            name_exists(name_);
        }
        std::error_code ec;
        fs::rename(path_, target, ec);
        if (!ec) {
            published_ = true;
            return;
        }
        if (taken(ec)) {
            name_exists(name_);
        }
        if (kRetryRename && ec == std::errc::permission_denied && attempt < 40) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        io_error("cannot give the store its name: " + ec.message());
    }
}

} // namespace praenora::detail::array_store
