// fx-files: reads and writes files in the directories of its create document, for the tests of a
// step's directories (docs/specs/protocol.md#create-document). It keeps the create document's
// `directories` {base, work, work_root}, and fails create() with INVALID_ARGUMENT when they are
// not there, or not three strings. Parameters:
//   - read: a file that create() reads whole (relative to `base` when the path is relative, as
//     written when it is absolute), or fails with INVALID_ARGUMENT "fx-files: cannot read <path>";
//   - write: a plain file name, created in the step's work directory at the instance's first
//     invoke, holding what `read` read, or "written by <step>" without it; INVALID_STATE
//     "fx-files: <path> exists already" when it is there already;
//   - report_directories (default false): every output carries the create document's
//     `directories`, which only the tests that look at them ask for.
// Each invoke returns {"outputs":{"out":{"data":{...}}}}, whose data holds, each only when it
// applies: `text`, what `read` read; `href`, "<step>/<write>", the file written, relative to the
// work root; `read_back`, the file that the string `href` of the data of input `in` names,
// relative to the work root; and `directories`. Only std::filesystem and file streams: every
// platform.
#include <praenora/sdk/module.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace {

namespace sdk = praenora::sdk;
namespace fs = std::filesystem;
using nlohmann::json;

fs::path utf8_path(const std::string& text) { return fs::u8path(text); }

std::string utf8_text(const fs::path& path) { return path.u8string(); }

// The whole of `file`; INVALID_ARGUMENT when it is no file or cannot be read.
std::string read_whole(const fs::path& file) {
    std::error_code ec;
    std::ifstream in;
    if (fs::is_regular_file(file, ec)) {
        in.open(file, std::ios::binary);
    }
    std::string text;
    if (in.is_open()) {
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (!in.is_open() || in.bad()) {
        throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                         "fx-files: cannot read " + utf8_text(file));
    }
    return text;
}

json parse(std::string_view text, const char* what) {
    try {
        return json::parse(text.begin(), text.end());
    } catch (const json::parse_error& e) {
        throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                         std::string("fx-files: ") + what + " is not JSON: " + e.what());
    }
}

class FilesModule final : public sdk::Module {
public:
    explicit FilesModule(const sdk::CreateContext& context) {
        const json create = parse(context.create_json, "the create document");
        const auto directories = create.find("directories");
        if (directories == create.end() || !directories->is_object() ||
            !is_string(*directories, "base") || !is_string(*directories, "work") ||
            !is_string(*directories, "work_root")) {
            throw sdk::Error(PRAENORA_STATUS_INVALID_ARGUMENT,
                             "fx-files: the create document has no directories {base, work, "
                             "work_root}");
        }
        directories_ = *directories;
        step_ = create.value("step", std::string());
        const json parameters = create.value("parameters", json::object());
        write_ = parameters.value("write", std::string());
        report_directories_ = parameters.value("report_directories", false);
        if (parameters.contains("read")) {
            fs::path file = utf8_path(parameters.at("read").get<std::string>());
            if (file.is_relative()) {
                file = utf8_path(directories_.at("base").get<std::string>()) / file;
            }
            text_ = read_whole(file);
            read_ = true;
        }
    }

    std::string invoke(std::string_view invocation_json) override {
        const json invocation = parse(invocation_json, "the invocation document");
        json data = json::object();
        if (read_) {
            data["text"] = text_;
        }
        if (!write_.empty()) {
            if (!written_) {
                write_file();
                written_ = true;
            }
            data["href"] = href_;
        }
        const json* href = input_href(invocation);
        if (href != nullptr) {
            const fs::path file = utf8_path(directories_.at("work_root").get<std::string>()) /
                                  utf8_path(href->get<std::string>());
            data["read_back"] = read_whole(file);
        }
        if (report_directories_) {
            data["directories"] = directories_;
        }
        json result;
        result["outputs"]["out"]["data"] = std::move(data);
        return result.dump();
    }

private:
    static bool is_string(const json& object, const char* name) {
        const auto member = object.find(name);
        return member != object.end() && member->is_string();
    }

    // The string href of the data of input `in`, if any.
    static const json* input_href(const json& invocation) {
        const auto inputs = invocation.find("inputs");
        if (inputs == invocation.end() || !inputs->is_object()) {
            return nullptr;
        }
        const auto in = inputs->find("in");
        if (in == inputs->end() || !in->is_object()) {
            return nullptr;
        }
        const auto data = in->find("data");
        if (data == in->end() || !data->is_object()) {
            return nullptr;
        }
        const auto href = data->find("href");
        return href != data->end() && href->is_string() ? &*href : nullptr;
    }

    // Creates <work>/<write>, which must not be there yet, and writes what was read into it.
    void write_file() {
        const fs::path file = utf8_path(directories_.at("work").get<std::string>()) /
                              utf8_path(write_);
        std::error_code ec;
        if (fs::exists(fs::symlink_status(file, ec))) {
            throw sdk::Error(PRAENORA_STATUS_INVALID_STATE,
                             "fx-files: " + utf8_text(file) + " exists already");
        }
        std::ofstream out(file, std::ios::binary);
        out << (read_ ? text_ : "written by " + step_);
        out.close();
        if (!out) {
            throw sdk::Error(PRAENORA_STATUS_IO_ERROR, "fx-files: cannot write " + utf8_text(file));
        }
        href_ = step_ + "/" + write_;
    }

    json directories_;
    std::string step_;
    std::string write_;
    bool report_directories_ = false;
    bool read_ = false;
    std::string text_;
    bool written_ = false;
    std::string href_;
};

} // namespace

PRAENORA_SDK_DEFINE_MODULE(FilesModule)
