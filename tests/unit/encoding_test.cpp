#include "engine/common/bytes.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/encoding.hpp"
#include "random_values.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <initializer_list>
#include <memory>
#include <string>

using namespace quarry;
using namespace quarry::storage;
using namespace quarry::test;

namespace {

/// The values that a column of one type has when nothing is null.
Vector vector_of(const std::shared_ptr<const Column>& column) {
    return Column::slice(column, 0, column->size());
}

/// The value of a row, wherever the encoding has put it.
std::size_t entry_of(const DecodedValues& values, std::size_t row) {
    return values.codes ? (*values.codes)[row] : row;
}

bool same_values(const Vector& before, const DecodedValues& after, std::size_t count) {
    for (std::size_t row = 0; row < count; ++row) {
        if (!same_bits(before, row, after.entries, entry_of(after, row)))
            return false;
    }
    return true;
}

template <class T>
Vector numbers(Type type, const std::vector<T>& values) {
    const auto column = std::make_shared<Column>(type);
    for (const T value : values)
        column->append_value(value);
    return Column::slice(column, 0, column->size());
}

Encoding chosen(const Vector& values, std::size_t count) { return encode(values, count).encoding; }

std::string hex(std::string_view bytes) {
    static constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    for (const char byte : bytes) {
        const auto value = static_cast<unsigned char>(byte);
        text += digits[value >> 4U];
        text += digits[value & 15U];
    }
    return text;
}

} // namespace

TEST_CASE("the checksum gives the published values") {
    CHECK(checksum("") == 0);
    CHECK(checksum("123456789") == 0xe306'9283U);
    // RFC 3720, appendix B.4
    CHECK(checksum(std::string(32, '\0')) == 0x8a91'36aaU);
    CHECK(checksum(std::string(32, '\xff')) == 0x62a8'ab43U);
    std::string rising;
    std::string falling;
    for (char byte = 0; byte < 32; ++byte) {
        rising += byte;
        falling.insert(0, 1, byte);
    }
    CHECK(checksum(rising) == 0x46dd'794eU);
    CHECK(checksum(falling) == 0x113f'db5cU);
}

TEST_CASE("numbers are stored with the lowest byte first") {
    std::string bytes;
    put(bytes, std::uint32_t{0x0102'0304});
    put(bytes, std::int64_t{-2});
    put(bytes, Int128(1, 2));
    put(bytes, -0.0);
    CHECK(hex(bytes) == "04030201feffffffffffffff0200000000000000010000000000000000000000000000"
                        "80");
    ByteReader reader(bytes);
    CHECK(reader.take<std::uint32_t>() == 0x0102'0304);
    CHECK(reader.take<std::int64_t>() == -2);
    CHECK(reader.take<Int128>() == Int128(1, 2));
    CHECK(std::signbit(reader.take<double>()));
    CHECK(reader.at_end());
    CHECK(!reader.failed());
    CHECK(reader.take<std::uint8_t>() == 0);
    CHECK(reader.failed());
}

TEST_CASE("a count that has no room is refused before it is used") {
    std::string bytes;
    put(bytes, std::uint32_t{3});
    bytes += "12345678";
    CHECK(ByteReader(bytes).take_count(2) == 3);
    CHECK(ByteReader(bytes).take_count(3) == 0);
}

TEST_CASE("every encoding gives back the same bits") {
    Random random(20'261'226);
    for (const Type& type : all_types) {
        for (const Shape shape : all_shapes) {
            for (const std::size_t rows : std::initializer_list<std::size_t>{1, 2, 7, 64, 1'000, 5'000}) {
                if (type.is(TypeId::null))
                    continue;
                const Vector values = vector_of(random_column(random, type, shape, Nulls::none, rows));
                CAPTURE(type.to_string(), static_cast<int>(shape), rows);
                const std::string plain = *encode_as(Encoding::plain, values, rows);
                for (const Encoding encoding : all_encodings) {
                    CAPTURE(name(encoding));
                    const auto bytes = encode_as(encoding, values, rows);
                    if (!bytes)
                        continue;
                    const auto after = decode(type, encoding, *bytes, rows, nullptr);
                    REQUIRE(after);
                    REQUIRE(same_values(values, *after, rows));
                }
                const EncodedValues best = encode(values, rows);
                REQUIRE(best.bytes.size() <= plain.size());
                const auto after = decode(type, best.encoding, best.bytes, rows, nullptr);
                REQUIRE(after);
                REQUIRE(same_values(values, *after, rows));
            }
        }
    }
}

TEST_CASE("bytes of a segment that are missing or too many are noticed") {
    Random random(7);
    for (const Type& type : all_types) {
        if (type.is(TypeId::null))
            continue;
        for (const Shape shape : {Shape::few, Shape::extremes}) {
            static constexpr std::size_t rows = 40;
            const Vector values = vector_of(random_column(random, type, shape, Nulls::none, rows));
            for (const Encoding encoding : all_encodings) {
                const auto bytes = encode_as(encoding, values, rows);
                // The text of a constant has no length of its own.
                if (!bytes || (encoding == Encoding::constant && type.is(TypeId::varchar)))
                    continue;
                CAPTURE(type.to_string(), name(encoding));
                for (std::size_t size = 0; size < bytes->size(); ++size)
                    REQUIRE(!decode(type, encoding, bytes->substr(0, size), rows, nullptr));
                REQUIRE(!decode(type, encoding, *bytes + '\0', rows, nullptr));
            }
        }
    }
}

TEST_CASE("the writer takes the encoding that is smallest") {
    const Type bigint{TypeId::bigint};
    std::vector<std::int64_t> values(10'000);
    CHECK(chosen(numbers(bigint, values), values.size()) == Encoding::constant);
    for (std::size_t row = 0; row < values.size(); ++row)
        values[row] = static_cast<std::int64_t>(row / 1'000) * 1'000'000'007;
    CHECK(chosen(numbers(bigint, values), values.size()) == Encoding::run_length);
    for (std::size_t row = 0; row < values.size(); ++row)
        values[row] = 1'000'000 + static_cast<std::int64_t>(row * 37 % 1'000);
    CHECK(chosen(numbers(bigint, values), values.size()) == Encoding::frame_of_reference);
    for (std::size_t row = 0; row < values.size(); ++row)
        values[row] = static_cast<std::int64_t>(row * 7 % 5) * 1'000'000'000'000;
    CHECK(chosen(numbers(bigint, values), values.size()) == Encoding::dictionary);
    Random random(1);
    for (std::int64_t& value : values)
        value = static_cast<std::int64_t>(random());
    CHECK(chosen(numbers(bigint, values), values.size()) == Encoding::plain);
}

TEST_CASE("the exact estimates are exact") {
    Random random(5);
    for (const Type& type : all_types) {
        for (const Shape shape : all_shapes) {
            for (const std::size_t rows : std::initializer_list<std::size_t>{1, 2, 3, 50}) {
                const auto column = random_column(random, type, shape, Nulls::none, rows);
                const Vector values = Column::slice(column, 0, rows);
                const EncodedValues result = encode(values, rows);
                CAPTURE(type.to_string(), static_cast<int>(shape), rows);
                for (const Encoding encoding :
                     {Encoding::plain, Encoding::constant, Encoding::frame_of_reference}) {
                    const auto bytes = encode_as(encoding, values, rows);
                    const std::uint64_t estimate = result.estimates[static_cast<std::size_t>(encoding)];
                    CHECK(estimate == (bytes ? bytes->size() : no_estimate));
                }
            }
        }
    }
    const EncodedValues radio = encode(Vector::text("radio"), 1);
    CHECK(radio.encoding == Encoding::constant);
    CHECK(radio.bytes == "radio");
}

TEST_CASE("a sample that was wrong does not decide") {
    // The blocks of the sample see few values, the rows between them have many.
    static constexpr std::size_t rows = 100'000;
    Random random(3);
    std::vector<double> values(rows, 0.25);
    for (std::size_t row = 0; row < rows; ++row) {
        const std::size_t place = row % ((rows - 256) / 15);
        if (place > 300)
            values[row] = static_cast<double>(random());
    }
    const Vector vector = numbers(Type{TypeId::real}, values);
    const EncodedValues result = encode(vector, rows);
    CHECK(result.encoding == Encoding::plain);
    CHECK(result.rejected != 0);
    CHECK(result.estimates[static_cast<std::size_t>(Encoding::run_length)] < result.bytes.size());
    CHECK(result.estimates[static_cast<std::size_t>(Encoding::constant)] == no_estimate);
}

TEST_CASE("values that a type cannot have are refused") {
    const auto refused = [](Type type, auto value) {
        std::string bytes;
        put(bytes, value);
        return !decode(type, Encoding::plain, bytes, 1, nullptr) &&
               !decode(type, Encoding::constant, bytes, 1, nullptr);
    };
    CHECK(refused(Type{TypeId::boolean}, std::uint8_t{2}));
    CHECK(refused(Type{TypeId::date}, std::int32_t{2'932'897}));
    CHECK(refused(Type{TypeId::timestamp}, INT64_MAX));
    CHECK(refused(Type::decimal(4, 1), std::int64_t{10'000}));
    CHECK(refused(Type::decimal(4, 1), std::int64_t{-10'000}));
    CHECK(refused(Type::decimal(38, 0), power_of_ten(38)));
    CHECK(refused(Type::decimal(38, 0), Int128::min()));
    CHECK(!refused(Type{TypeId::date}, std::int32_t{2'932'896}));
    CHECK(!decode(Type{TypeId::varchar}, Encoding::constant, "\xff", 1, nullptr));

    // 2,147,483,647 and one more.
    std::string bytes;
    put(bytes, INT32_MAX);
    put(bytes, std::uint8_t{1});
    put(bytes, std::uint8_t{1});
    CHECK(!decode(Type{TypeId::integer}, Encoding::frame_of_reference, bytes, 1, nullptr));
    bytes.back() = 0;
    CHECK(decode(Type{TypeId::integer}, Encoding::frame_of_reference, bytes, 1, nullptr));
    bytes.back() = 2; // a bit behind the only value
    CHECK(!decode(Type{TypeId::integer}, Encoding::frame_of_reference, bytes, 1, nullptr));
}
