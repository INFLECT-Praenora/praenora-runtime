// The fixture provider test-array-store: the reference provider of the array store service
// praenora.array-store@0 (include/praenora/sdk/array_store.h). Its engine is a page of code: each
// chunk is a file that holds its elements as they are, so it reads the codec "bytes" alone and
// offers no compression and no shards. Everything else, the documents, the metadata, the stores
// and their digests, is the code that every provider of the service shares
// (src/providers/common/array_store). The service checks run against it in every build.
#include "provider_fixture.h"

#include "array_store/cells.hpp"
#include "array_store/engine.hpp"
#include "array_store/service.hpp"
#include "cancellable_lock.hpp"

#include <praenora/sdk/array_store.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace praenora::detail::array_store;

bool machine_is_little() {
    const std::uint16_t one = 1;
    unsigned char first = 0;
    std::memcpy(&first, &one, 1);
    return first == 1;
}

// Copies elements of `item` bytes between two arrays of one shape, each with strides of its own.
void copy_elements(char* to, const std::vector<std::int64_t>& to_strides, const char* from,
                   const std::vector<std::int64_t>& from_strides, const Extents& shape,
                   std::size_t item, std::size_t axis = 0) {
    if (axis == shape.size()) {
        std::memcpy(to, from, item);
        return;
    }
    for (std::uint64_t i = 0; i < shape[axis]; ++i) {
        const auto index = static_cast<std::int64_t>(i);
        copy_elements(to + index * to_strides[axis], to_strides, from + index * from_strides[axis],
                      from_strides, shape, item, axis + 1);
    }
}

// The offset in a contiguous array, whose strides are given, of the element `at`, counted from
// `origin`.
std::int64_t offset(const Extents& at, const Extents& origin,
                    const std::vector<std::int64_t>& strides) {
    std::int64_t result = 0;
    for (std::size_t k = 0; k < at.size(); ++k) {
        result += static_cast<std::int64_t>(at[k] - origin[k]) * strides[k];
    }
    return result;
}

class FilesArray final : public EngineArray {
public:
    explicit FilesArray(const StoredArray& array)
        : array_(array), item_(praenora_dtype_size(array.dtype)),
          chunk_strides_(contiguous_strides(array.chunks, item_)) {
        const auto metadata = nlohmann::json::parse(array.metadata);
        const auto& keys = metadata.at("chunk_key_encoding");
        prefix_ = keys.at("name") == "default";
        separator_ = keys.at("configuration").at("separator").get<std::string>();
        const auto& bytes = metadata.at("codecs").at(0);
        const auto configuration = bytes.value("configuration", nlohmann::json::object());
        swapped_ = (configuration.value("endian", "little") == "little") != machine_is_little();
    }

    void read(const Region& region, const std::shared_ptr<char>& target,
              const praenora_host_api* host) override {
        const std::vector<std::int64_t> strides = contiguous_strides(region.shape, item_);
        for_each_cell(region, array_.chunks, [&](const Extents& index, const Region& part) {
            if (praenora::providers::cancel_requested(host)) {
                throw EngineFailure{PRAENORA_STATUS_CANCELLED, "the call was cancelled", ""};
            }
            const std::string chunk = load(index);
            copy_elements(target.get() + offset(part.origin, region.origin, strides), strides,
                          chunk.data() + offset(part.origin, start(index), chunk_strides_),
                          chunk_strides_, part.shape, item_);
        });
    }

    void write(const Extents& origin, const SourceView& source) override {
        const Region region{origin, source.shape};
        for_each_cell(region, array_.chunks, [&](const Extents& index, const Region& part) {
            std::string chunk = load(index);
            copy_elements(chunk.data() + offset(part.origin, start(index), chunk_strides_),
                          chunk_strides_,
                          source.data + offset(part.origin, origin, source.strides),
                          source.strides, part.shape, item_);
            store(index, std::move(chunk));
        });
    }

private:
    Extents start(const Extents& index) const {
        Extents result(index);
        for (std::size_t k = 0; k < index.size(); ++k) {
            result[k] *= array_.chunks[k];
        }
        return result;
    }

    fs::path file(const Extents& index) const {
        std::string key = prefix_ ? "c" : index.empty() ? "0" : "";
        for (const std::uint64_t number : index) {
            key += (key.empty() ? "" : separator_) + std::to_string(number);
        }
        return array_.directory / fs::u8path(key);
    }

    std::string empty_chunk() const {
        std::string chunk;
        std::size_t count = 1;
        for (const std::uint64_t extent : array_.chunks) {
            count *= static_cast<std::size_t>(extent);
        }
        for (std::size_t i = 0; i < count; ++i) {
            chunk += array_.fill;
        }
        return chunk;
    }

    // Turns the bytes of each number of `chunk` around where the file's order is not the machine's.
    void swap(std::string& chunk) const {
        const bool complex =
            array_.dtype == PRAENORA_DTYPE_COMPLEX64 || array_.dtype == PRAENORA_DTYPE_COMPLEX128;
        const std::size_t number = complex ? item_ / 2 : item_;
        for (std::size_t i = 0; swapped_ && i < chunk.size(); i += number) {
            std::reverse(chunk.data() + i, chunk.data() + i + number);
        }
    }

    std::string load(const Extents& index) const {
        std::string chunk = empty_chunk();
        const fs::path path = file(index);
        std::error_code ec;
        const fs::file_status status = fs::status(path, ec);
        if (status.type() == fs::file_type::not_found) {
            return chunk;
        }
        std::ifstream in(path, std::ios::binary);
        if (!fs::is_regular_file(status) || !in) {
            throw EngineFailure{PRAENORA_STATUS_IO_ERROR, "cannot read a chunk", path.u8string()};
        }
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (text.size() != chunk.size()) {
            throw EngineFailure{PRAENORA_STATUS_DATA_INVALID, "a chunk cannot be decoded",
                                path.u8string() + " holds " + std::to_string(text.size()) +
                                    " bytes, not " + std::to_string(chunk.size())};
        }
        swap(text);
        return text;
    }

    // A chunk of fill values alone has no file, however it came to hold them.
    void store(const Extents& index, std::string chunk) const {
        const fs::path path = file(index);
        if (chunk == empty_chunk()) {
            fs::remove(path);
            return;
        }
        swap(chunk);
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        out.close();
        if (!out) {
            throw EngineFailure{PRAENORA_STATUS_IO_ERROR, "cannot write a chunk", path.u8string()};
        }
    }

    StoredArray array_;
    std::size_t item_;
    std::vector<std::int64_t> chunk_strides_;
    bool prefix_ = true, swapped_ = false;
    std::string separator_;
};

class FilesSession final : public EngineSession {
public:
    std::unique_ptr<EngineArray> open(const StoredArray& array, Access) override {
        return std::make_unique<FilesArray>(array);
    }
};

class FilesEngine final : public Engine {
public:
    std::unique_ptr<EngineSession> open_session(unsigned) const override {
        return std::make_unique<FilesSession>();
    }
};

const Service& service() {
    static const Service instance({{"bytes"}, {"none"}, false}, PRAENORA_PROVIDER_ENGINE,
                                  std::make_unique<FilesEngine>());
    return instance;
}

// ---------------------------------------------------------------------------------------------
// The provider.

praenora_status PRAENORA_CALL start(const praenora_provider_host* host, praenora_sink*) noexcept {
    try {
        service();
    } catch (...) {
        return PRAENORA_STATUS_INTERNAL;
    }
    provider_fixture_log(host, PRAENORA_LOG_INFO, "test-array-store started");
    return PRAENORA_STATUS_OK;
}

const void* PRAENORA_CALL get_service(const char* name, std::size_t name_size,
                                      std::uint32_t major) noexcept {
    if (major == PRAENORA_ARRAY_STORE_SERVICE_MAJOR &&
        provider_fixture_name_is(name, name_size, PRAENORA_ARRAY_STORE_SERVICE)) {
        return service().table();
    }
    return nullptr;
}

const praenora_provider_api_v0 provider_table = {
    {PRAENORA_PROVIDER_ABI_MAJOR, PRAENORA_PROVIDER_ABI_MINOR,
     static_cast<std::uint32_t>(sizeof(praenora_provider_api_v0)), 0u},
    &provider_fixture_describe,
    &start,
    &get_service,
};

} // namespace

const praenora_provider_api_v0* PRAENORA_CALL praenora_provider_get_api(void) {
    return &provider_table;
}
