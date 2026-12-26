// Any bytes as a .qry file. The checksums are made right first, so that the code behind
// them is reached. Whatever can be decoded has to survive being written and read again.
#include "engine/common/bytes.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace quarry;
using namespace quarry::storage;

void require(bool condition, const char* problem) {
    if (condition)
        return;
    std::fprintf(stderr, "%s\n", problem);
    std::abort();
}

class TextSink : public ByteSink {
  public:
    Result<void> write(std::string_view bytes) override {
        text += bytes;
        return {};
    }
    std::string text;
};

/// Both ends of the file as they have to be. The checksums of segments stay wrong.
void repair(std::string& bytes) {
    std::string header(header_magic);
    put(header, format_version);
    put(header, checksum(header));
    std::ranges::copy(header, bytes.begin());
    const std::size_t end = bytes.size() - trailer_size;
    const std::size_t room = end - header_size;
    auto length = load<std::uint32_t>(bytes.data() + end);
    if (length > room)
        length = static_cast<std::uint32_t>(length % (room + 1));
    store(bytes.data() + end, length);
    store(bytes.data() + end + 4,
          checksum(std::string_view(bytes).substr(end - length, std::size_t{length} + 4)));
    std::ranges::copy(trailer_magic, bytes.begin() + static_cast<std::ptrdiff_t>(end + 8));
}

bool same_bits(const Column& a, const Column& b) {
    if (a.size() != b.size())
        return false;
    return dispatch(a.type().physical(), [&]<class T>() {
        for (std::size_t row = 0; row < a.size(); ++row) {
            if (a.is_valid(row) != b.is_valid(row))
                return false;
            const T& left = a.values<T>()[row];
            const T& right = b.values<T>()[row];
            if constexpr (std::is_same_v<T, double>) {
                if (a.is_valid(row) &&
                    std::bit_cast<std::uint64_t>(left) != std::bit_cast<std::uint64_t>(right))
                    return false;
            } else {
                if (a.is_valid(row) && left != right)
                    return false;
            }
        }
        return true;
    });
}

/// The rows of a table without a look at the checksums. Null if something is wrong with them.
TablePtr decode_all(const Table& table, const std::string& bytes) {
    static constexpr std::size_t most = 20;
    const StoredTable& stored = *table.stored;
    auto result = std::make_shared<Table>(table);
    result->stored = nullptr;
    result->statistics = nullptr;
    bool good = true;
    for (std::size_t column = 0; column < stored.data.size(); ++column) {
        auto data = std::make_shared<Column>(stored.columns[column].type);
        for (std::size_t group = 0; group < std::min(most, stored.groups()); ++group) {
            const Segment& segment = stored.data[column].segments[group];
            require(segment.offset + segment.size <= bytes.size(), "a segment is outside of the file");
            const auto values = stored.decode_segment(
                column, group, bytes.substr(static_cast<std::size_t>(segment.offset), segment.size));
            if (!values) {
                require(values.error().code == ErrorCode::damaged, "the error has another reason");
                good = false;
                continue;
            }
            data->append(values->rows(0, segment.rows), SelectionVector::all(segment.rows));
        }
        result->data.push_back(std::move(data));
    }
    return good && stored.groups() <= most ? result : nullptr;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::string bytes(reinterpret_cast<const char*>(data), size); // NOLINT(*-reinterpret-cast)
    static_cast<void>(open_tables(memory_source(bytes)));
    if (size < header_size + trailer_size)
        return 0;
    repair(bytes);
    const auto tables = open_tables(memory_source(bytes));
    if (!tables)
        return 0;
    std::vector<TablePtr> decoded;
    for (const TablePtr& table : *tables) {
        static_cast<void>(verify(*table->stored));
        if (auto rows = decode_all(*table, bytes); rows && table->rows * table->columns.size() < 500'000)
            decoded.push_back(std::move(rows));
    }
    TextSink sink;
    TableWriter writer(sink);
    for (const TablePtr& table : decoded)
        require(writer.write(*table).has_value(), "a table that was read cannot be written");
    require(writer.finish().has_value(), "the list of tables cannot be written");
    const auto again = open_tables(memory_source(std::move(sink.text)));
    require(again && again->size() == decoded.size(), "a file that was written cannot be opened");
    for (std::size_t index = 0; index < decoded.size(); ++index) {
        const Table& before = *decoded[index];
        const TablePtr& after = (*again)[index];
        require(verify(*after->stored).has_value(), "a file that was written is damaged");
        const auto rows = in_memory(after);
        require(rows && (*rows)->rows == before.rows && (*rows)->columns == before.columns,
                "a table has another shape");
        for (std::size_t column = 0; column < before.data.size(); ++column)
            require(same_bits(*before.data[column], *(*rows)->data[column]), "a value has changed");
    }
    return 0;
}
