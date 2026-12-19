#include "io/input_source.hpp"

#include <praenora/runtime/error.hpp>

namespace praenora::detail {

InputSource::~InputSource() = default;

const std::vector<Diagnostic>& InputSource::notes() const {
    static const std::vector<Diagnostic> none;
    return none;
}

const std::optional<SourceCounts>& InputSource::counts() const {
    static const std::optional<SourceCounts> none;
    return none;
}

const std::optional<SourceDescriptor>& InputSource::descriptor() const {
    static const std::optional<SourceDescriptor> none;
    return none;
}

void InputSource::write_files(const std::filesystem::path& /*work_root*/) const {}

std::unique_ptr<InputSource> make_input_source(const InputBinding& binding,
                                               const MessageTypeDef& port_type,
                                               const TimeBase& time) {
    if (binding.source == "observation-csv") {
        return make_observation_csv_source(binding, port_type, time);
    }
    if (binding.source == "json-document") {
        return make_json_document_source(binding, port_type);
    }
    if (binding.source == "model-files") {
        return make_model_files_source(binding, port_type);
    }
    throw Error(ErrorCode::INPUT_BINDING_INVALID,
                "input '" + binding.input + "': unknown source '" + binding.source +
                    "'; the sources are observation-csv, json-document and model-files");
}

} // namespace praenora::detail
