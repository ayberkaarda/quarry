#include "engine/storage/encoding.hpp"

#include "engine/common/bytes.hpp"
#include "engine/common/calendar.hpp"
#include "engine/common/utf8.hpp"
#include "engine/common/values.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>

namespace quarry::storage {

namespace {

using Text = std::string_view;
template <class T>
inline constexpr bool is_text = std::is_same_v<T, Text>;
template <class T>
using Decoded = std::expected<T, std::string_view>;

constexpr std::string_view too_short = "the segment is too short";
constexpr std::string_view too_long = "the segment is longer than its values";

/// Equal means the same bytes here: 0.0 is not -0.0, and a NaN keeps its bits.
template <class T>
bool identical(const T& a, const T& b) {
    if constexpr (std::is_same_v<T, double>) {
        return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
    } else {
        return a == b;
    }
}
template <class T>
std::uint64_t hash_of(const T& value) {
    if constexpr (std::is_same_v<T, double>) {
        return hash(std::bit_cast<std::uint64_t>(value));
    } else {
        return hash(value);
    }
}

// ---- bits

std::uint8_t bits_of(std::uint64_t largest) { return static_cast<std::uint8_t>(std::bit_width(largest)); }
std::uint8_t bits_of(const UInt128& largest) {
    return static_cast<std::uint8_t>(largest.high != 0 ? 64 + std::bit_width(largest.high)
                                                       : std::bit_width(largest.low));
}
constexpr std::uint64_t packed_size(std::uint64_t count, std::uint64_t bits) {
    return (count * bits + 7) / 8;
}

/// Appends `count` numbers with `bits` bits each, the lowest bit first. The bits
/// that are left in the last byte are zero.
template <class Get>
void pack(std::string& out, std::size_t count, unsigned bits, Get&& get) {
    if (bits == 0)
        return;
    std::size_t at = out.size();
    out.resize(at + static_cast<std::size_t>(packed_size(count, bits)));
    std::uint64_t word = 0;
    unsigned used = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint64_t value = get(index);
        word |= value << used;
        if (used + bits < 64) {
            used += bits;
            continue;
        }
        store(out.data() + at, word);
        at += 8;
        word = used == 0 ? 0 : value >> (64 - used);
        used = used + bits - 64;
    }
    for (; at < out.size(); ++at, word >>= 8U)
        out[at] = static_cast<char>(word & 0xffU);
}

/// The way back. The bytes are copied once, with zeros behind them, so that every
/// number can be read as a whole word.
class Unpacker {
  public:
    Unpacker(std::string_view bytes, unsigned bits) : bits_(bits) {
        if (bits_ == 0)
            return;
        bytes_.reserve(bytes.size() + 16);
        bytes_ = bytes;
        bytes_.append(16, '\0');
        mask_ = bits_ == 64 ? UINT64_MAX : (std::uint64_t{1} << bits_) - 1;
    }

    /// Calls `use(index, number)` for each number.
    template <class Use>
    void for_each(std::size_t count, Use&& use) const {
        if (bits_ == 0) {
            for (std::size_t index = 0; index < count; ++index)
                use(index, std::uint64_t{0});
            return;
        }
        std::uint64_t at = 0;
        for (std::size_t index = 0; index < count; ++index, at += bits_) {
            const char* const from = bytes_.data() + static_cast<std::size_t>(at / 8);
            const auto shift = static_cast<unsigned>(at % 8);
            std::uint64_t value = load<std::uint64_t>(from) >> shift;
            if (shift != 0 && bits_ + shift > 64)
                value |= std::uint64_t{static_cast<unsigned char>(from[8])} << (64 - shift);
            use(index, value & mask_);
        }
    }

  private:
    std::string bytes_;
    unsigned bits_;
    std::uint64_t mask_ = 0;
};

/// Takes `count` packed numbers of at most `most` bits each.
Decoded<Unpacker> take_packed(ByteReader& reader, std::size_t count, unsigned bits, unsigned most = 64) {
    if (bits > most)
        return std::unexpected("a number has too many bits");
    const std::string_view bytes = reader.take_bytes(packed_size(count, bits));
    if (reader.failed())
        return std::unexpected(too_short);
    const auto used = static_cast<unsigned>(std::uint64_t{count} * bits % 8);
    if (used != 0 && (static_cast<unsigned char>(bytes.back()) >> used) != 0)
        return std::unexpected("there are bits behind the last value");
    return Unpacker(bytes, bits);
}

// ---- which values a type can have

template <class T>
bool all_possible(const Type& type, const T* values, std::size_t count) {
    const auto within = [&](T low, T high) {
        bool good = true;
        for (std::size_t index = 0; index < count; ++index)
            good = good && values[index] >= low && values[index] <= high;
        return good;
    };
    if constexpr (std::is_same_v<T, std::uint8_t>) {
        return within(0, 1);
    } else if constexpr (std::is_same_v<T, std::int32_t>) {
        return !type.is(TypeId::date) || within(calendar::first_day, calendar::last_day);
    } else if constexpr (std::is_same_v<T, std::int64_t>) {
        if (type.is(TypeId::timestamp)) {
            return within(calendar::first_day * calendar::microseconds_per_day,
                          (calendar::last_day + std::int64_t{1}) * calendar::microseconds_per_day - 1);
        }
        if (!type.is(TypeId::decimal))
            return true;
        const auto limit = static_cast<std::int64_t>(power_of_ten(type.width).low());
        return within(1 - limit, limit - 1);
    } else if constexpr (std::is_same_v<T, Int128>) {
        const Int128 limit = power_of_ten(type.width);
        return std::all_of(values, values + count, [&](const Int128& value) {
            return value < limit && checked_negate(limit).value_or(Int128()) < value;
        });
    } else if constexpr (is_text<T>) {
        return std::all_of(values, values + count,
                           [](Text text) { return utf8::find_invalid(text) == text.size(); });
    } else {
        return true;
    }
}

bool is_ascii(std::string_view bytes) {
    std::uint64_t seen = 0;
    while (bytes.size() >= 8) {
        seen |= load<std::uint64_t>(bytes);
        bytes.remove_prefix(8);
    }
    for (const char byte : bytes)
        seen |= static_cast<unsigned char>(byte);
    return (seen & 0x8080'8080'8080'8080U) == 0;
}

// ---- a list of values, the body of `plain`

template <class T>
void put_list(std::string& out, std::span<const T> values) {
    if constexpr (is_text<T>) {
        std::size_t shortest = values.empty() ? 0 : values[0].size();
        std::size_t longest = 0;
        std::size_t total = 0;
        for (const Text text : values) {
            shortest = std::min(shortest, text.size());
            longest = std::max(longest, text.size());
            total += text.size();
        }
        const std::uint8_t bits = bits_of(std::uint64_t{longest - shortest});
        put(out, static_cast<std::uint32_t>(shortest));
        put(out, bits);
        pack(out, values.size(), bits, [&](std::size_t index) { return values[index].size() - shortest; });
        out.reserve(out.size() + total);
        for (const Text text : values)
            out += text;
    } else {
        const std::size_t at = out.size();
        out.resize(at + values.size() * stored_size<T>);
        for (std::size_t index = 0; index < values.size(); ++index)
            store(out.data() + at + index * stored_size<T>, values[index]);
    }
}

template <class T>
Decoded<Vector> take_list(ByteReader& reader, const Type& type, std::size_t count,
                          const Vector::Owner& owner) {
    if constexpr (is_text<T>) {
        const auto shortest = reader.take<std::uint32_t>();
        const auto bits = reader.take<std::uint8_t>();
        const auto lengths = take_packed(reader, count, bits, 32);
        if (!lengths)
            return std::unexpected(lengths.error());
        std::uint64_t total = 0;
        lengths->for_each(count, [&](std::size_t, std::uint64_t length) { total += shortest + length; });
        const std::string_view bytes = reader.take_bytes(total);
        if (reader.failed())
            return std::unexpected(too_short);
        Vector result = Vector::create(type, count);
        Text* const texts = result.mutable_values<Text>();
        std::size_t at = 0;
        lengths->for_each(count, [&](std::size_t index, std::uint64_t length) {
            const std::size_t size = static_cast<std::size_t>(length) + shortest;
            texts[index] = size == 0 ? Text() : bytes.substr(at, size);
            at += size;
        });
        if (!is_ascii(bytes) && !all_possible(type, texts, count))
            return std::unexpected("a text is not UTF-8");
        result.keep(owner);
        return result;
    } else {
        const std::string_view bytes = reader.take_bytes(std::uint64_t{count} * stored_size<T>);
        if (reader.failed())
            return std::unexpected(too_short);
        Vector result = Vector::create(type, count);
        T* const values = result.mutable_values<T>();
        for (std::size_t index = 0; index < count; ++index)
            values[index] = load<T>(bytes.substr(index * stored_size<T>));
        if (!all_possible(type, values, count))
            return std::unexpected("a value is outside of the range of its type");
        return result;
    }
}

// ---- distances for frame of reference

template <class T>
inline constexpr bool has_distance = !is_text<T> && !std::is_same_v<T, double>;

template <class T>
std::uint64_t as_word(T value) {
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(value));
}
template <class T>
auto distance(const T& from, const T& to) {
    if constexpr (std::is_same_v<T, Int128>) {
        const std::uint64_t low = to.low() - from.low();
        const std::uint64_t borrow = to.low() < from.low() ? 1 : 0;
        return UInt128{low, static_cast<std::uint64_t>(to.high()) - static_cast<std::uint64_t>(from.high()) -
                                borrow};
    } else {
        return as_word(to) - as_word(from);
    }
}

// ---- writing

/// The first number that each different value got.
template <class T>
class Numbers {
  public:
    explicit Numbers(std::size_t most) : slots_(std::bit_ceil(std::max<std::size_t>(most, 8) * 2), empty) {}

    /// The number of the value. A new one gets the next number.
    std::uint32_t add(const T& value) {
        const std::size_t mask = slots_.size() - 1;
        std::size_t slot = static_cast<std::size_t>(hash_of(value)) & mask;
        while (slots_[slot] != empty && !identical(values_[slots_[slot]], value))
            slot = (slot + 1) & mask;
        if (slots_[slot] == empty) {
            slots_[slot] = static_cast<std::uint32_t>(values_.size());
            values_.push_back(value);
        }
        return slots_[slot];
    }
    [[nodiscard]] const std::vector<T>& values() const { return values_; }

  private:
    static constexpr std::uint32_t empty = UINT32_MAX;
    std::vector<std::uint32_t> slots_;
    std::vector<T> values_;
};

template <class T>
class Writer {
  public:
    explicit Writer(std::span<const T> values) : values_(values) {
        if constexpr (has_distance<T>) {
            if (!values.empty()) {
                const auto [low, high] = std::minmax_element(values.begin(), values.end());
                smallest_ = *low;
                bits_ = bits_of(distance(*low, *high));
            }
        }
    }

    [[nodiscard]] std::expected<std::string, std::string_view> write(Encoding encoding) const {
        switch (encoding) {
        case Encoding::constant:
            return constant();
        case Encoding::run_length:
            return run_length();
        case Encoding::frame_of_reference:
            return frame_of_reference();
        case Encoding::dictionary:
            return dictionary();
        default:
            break;
        }
        std::string out;
        put_list(out, values_);
        return out;
    }

    /// Exact for plain, constant and frame of reference. The number of runs and of
    /// different values comes from a sample.
    [[nodiscard]] Estimates estimate() const {
        Estimates result;
        result.fill(no_estimate);
        const auto count = std::uint64_t{values_.size()};
        const double width = plain_bytes() / static_cast<double>(std::max<std::uint64_t>(count, 1));
        result[number(Encoding::plain)] = static_cast<std::uint64_t>(plain_bytes());
        if (values_.empty())
            return result;
        if (std::ranges::all_of(values_, [&](const T& value) { return identical(value, values_[0]); }))
            result[number(Encoding::constant)] = constant_size();
        if constexpr (has_distance<T>)
            result[number(Encoding::frame_of_reference)] = stored_size<T> + 1 + packed_size(count, bits_);
        const Sample sample = look();
        const auto bytes = [](double size) { return static_cast<std::uint64_t>(size); };
        const double run_bits = std::bit_width(static_cast<std::uint64_t>(
            static_cast<double>(count) / sample.runs)); // the average run needs about as many
        result[number(Encoding::run_length)] = bytes(5 + sample.runs * (width + run_bits / 8));
        const std::uint8_t code_bits = bits_of(static_cast<std::uint64_t>(sample.distinct) - 1);
        result[number(Encoding::dictionary)] =
            bytes(5 + sample.distinct * width) + packed_size(count, code_bits);
        return result;
    }

    static constexpr std::size_t number(Encoding encoding) { return static_cast<std::size_t>(encoding); }

  private:
    struct Sample {
        double runs;     // in all rows
        double distinct; // in all rows
    };

    /// The first value without a length in front of it.
    [[nodiscard]] std::uint64_t constant_size() const {
        if constexpr (is_text<T>) {
            return values_[0].size();
        } else {
            return stored_size<T>;
        }
    }

    [[nodiscard]] double plain_bytes() const {
        if constexpr (is_text<T>) {
            std::size_t shortest = values_.empty() ? 0 : values_[0].size();
            std::size_t longest = 0;
            std::uint64_t total = 0;
            for (const Text text : values_) {
                shortest = std::min(shortest, text.size());
                longest = std::max(longest, text.size());
                total += text.size();
            }
            const std::uint8_t bits = bits_of(std::uint64_t{longest - shortest});
            return static_cast<double>(5 + total + packed_size(values_.size(), bits));
        } else {
            return static_cast<double>(values_.size() * stored_size<T>);
        }
    }

    /// Looks at blocks of neighbours that are spread over the segment.
    [[nodiscard]] Sample look() const {
        static constexpr std::size_t blocks = 16;
        static constexpr std::size_t block_size = 256;
        const std::size_t count = values_.size();
        const bool all = count <= blocks * block_size;
        const std::size_t used = all ? 1 : blocks;
        const std::size_t size = all ? count : block_size;
        Numbers<T> numbers(used * size);
        std::vector<std::uint32_t> seen;
        std::size_t changes = 0;
        for (std::size_t block = 0; block < used; ++block) {
            const std::size_t begin = used == 1 ? 0 : block * (count - size) / (used - 1);
            for (std::size_t index = begin; index < begin + size; ++index) {
                const std::uint32_t found = numbers.add(values_[index]);
                if (found == seen.size())
                    seen.push_back(0);
                ++seen[found];
                if (index > begin && !identical(values_[index], values_[index - 1]))
                    ++changes;
            }
        }
        const auto distinct = static_cast<double>(seen.size());
        if (all)
            return {static_cast<double>(changes + 1), distinct};
        const double pairs = static_cast<double>(used * (size - 1));
        const double runs = 1 + static_cast<double>(changes) / pairs * static_cast<double>(count - 1);
        // A value that came once in the sample stands for others that did not come.
        const auto once = static_cast<double>(std::ranges::count(seen, 1U));
        const double factor = std::sqrt(static_cast<double>(count) / static_cast<double>(used * size));
        return {runs, std::min(distinct - once + factor * once, static_cast<double>(count))};
    }

    [[nodiscard]] std::expected<std::string, std::string_view> constant() const {
        if (values_.empty() ||
            !std::ranges::all_of(values_, [&](const T& value) { return identical(value, values_[0]); }))
            return std::unexpected("the values are not all the same");
        std::string out;
        if constexpr (is_text<T>) {
            out = values_[0];
        } else {
            put(out, values_[0]);
        }
        return out;
    }

    [[nodiscard]] std::expected<std::string, std::string_view> run_length() const {
        std::vector<T> runs;
        std::vector<std::uint32_t> lengths; // one less than the number of rows
        std::uint32_t longest = 0;
        for (const T& value : values_) {
            if (!runs.empty() && identical(runs.back(), value)) {
                longest = std::max(longest, ++lengths.back());
            } else {
                runs.push_back(value);
                lengths.push_back(0);
            }
        }
        std::string out;
        const std::uint8_t bits = bits_of(std::uint64_t{longest});
        put(out, static_cast<std::uint32_t>(runs.size()));
        put(out, bits);
        pack(out, lengths.size(), bits, [&](std::size_t index) { return std::uint64_t{lengths[index]}; });
        put_list(out, std::span<const T>(runs));
        return out;
    }

    [[nodiscard]] std::expected<std::string, std::string_view> frame_of_reference() const {
        if constexpr (has_distance<T>) {
            if (values_.empty())
                return std::unexpected("there is no value");
            std::string out;
            put(out, smallest_);
            put(out, bits_);
            if constexpr (std::is_same_v<T, Int128>) {
                const unsigned low = std::min<unsigned>(bits_, 64);
                pack(out, values_.size(), low,
                     [&](std::size_t index) { return distance(smallest_, values_[index]).low; });
                pack(out, values_.size(), bits_ - low,
                     [&](std::size_t index) { return distance(smallest_, values_[index]).high; });
            } else {
                pack(out, values_.size(), bits_,
                     [&](std::size_t index) { return distance(smallest_, values_[index]); });
            }
            return out;
        } else {
            return std::unexpected("the type has no distance between values");
        }
    }

    [[nodiscard]] std::expected<std::string, std::string_view> dictionary() const {
        Numbers<T> numbers(values_.size());
        std::vector<std::uint32_t> codes;
        codes.reserve(values_.size());
        for (const T& value : values_)
            codes.push_back(numbers.add(value));
        const std::vector<T>& entries = numbers.values();
        const std::uint8_t bits = bits_of(std::uint64_t{entries.empty() ? 0 : entries.size() - 1});
        std::string out;
        put(out, static_cast<std::uint32_t>(entries.size()));
        put_list(out, std::span<const T>(entries));
        put(out, bits);
        pack(out, codes.size(), bits, [&](std::size_t index) { return std::uint64_t{codes[index]}; });
        return out;
    }

    std::span<const T> values_;
    T smallest_{};
    std::uint8_t bits_ = 0;
};

// ---- reading

Vector one_for_all(Vector value) {
    value.set_constant();
    return value;
}

template <class T>
Decoded<DecodedValues> read_constant(ByteReader& reader, const Type& type, std::size_t count,
                                     const Vector::Owner& owner) {
    if (count == 0)
        return std::unexpected("there is a value, but no row for it");
    if constexpr (is_text<T>) {
        Vector value = Vector::create(type, 1);
        const std::string_view text = reader.take_bytes(reader.rest().size());
        value.mutable_values<Text>()[0] = text.empty() ? Text() : text;
        if (utf8::find_invalid(text) != text.size())
            return std::unexpected("a text is not UTF-8");
        value.keep(owner);
        return DecodedValues{one_for_all(std::move(value)), 1, nullptr};
    } else {
        auto value = take_list<T>(reader, type, 1, owner);
        if (!value)
            return std::unexpected(value.error());
        return DecodedValues{one_for_all(std::move(*value)), 1, nullptr};
    }
}

template <class T>
Decoded<DecodedValues> read_runs(ByteReader& reader, const Type& type, std::size_t count,
                                 const Vector::Owner& owner) {
    const auto runs = reader.take<std::uint32_t>();
    const auto bits = reader.take<std::uint8_t>();
    if (runs > count)
        return std::unexpected("there are more runs than rows");
    const auto lengths = take_packed(reader, runs, bits, 32);
    if (!lengths)
        return std::unexpected(lengths.error());
    std::uint64_t total = runs;
    lengths->for_each(runs, [&](std::size_t, std::uint64_t length) { total += length; });
    if (total != count)
        return std::unexpected("the runs have another number of rows");
    auto entries = take_list<T>(reader, type, runs, owner);
    if (!entries)
        return std::unexpected(entries.error());
    auto codes = std::make_shared<std::vector<std::uint32_t>>();
    codes->reserve(count);
    lengths->for_each(runs, [&](std::size_t run, std::uint64_t length) {
        codes->insert(codes->end(), static_cast<std::size_t>(length) + 1, static_cast<std::uint32_t>(run));
    });
    return DecodedValues{std::move(*entries), runs, std::move(codes)};
}

template <class T>
Decoded<DecodedValues> read_distances(ByteReader& reader, const Type& type, std::size_t count) {
    if constexpr (has_distance<T>) {
        const T base = reader.take<T>();
        const auto bits = reader.take<std::uint8_t>();
        Vector result = Vector::create(type, count);
        T* const values = result.mutable_values<T>();
        bool fits = true;
        if constexpr (std::is_same_v<T, Int128>) {
            const auto low = take_packed(reader, count, std::min<unsigned>(bits, 64));
            const auto high = take_packed(reader, count, bits > 64 ? bits - 64U : 0U);
            if (!low || !high)
                return std::unexpected(low ? high.error() : low.error());
            const UInt128 most = distance(base, Int128::max());
            std::vector<std::uint64_t> words(count);
            low->for_each(count, [&](std::size_t index, std::uint64_t word) { words[index] = word; });
            high->for_each(count, [&](std::size_t index, std::uint64_t word) {
                const UInt128 step{words[index], word};
                fits = fits && step <= most;
                const std::uint64_t sum = base.low() + step.low;
                const std::uint64_t carry = sum < step.low ? 1 : 0;
                values[index] = Int128(
                    static_cast<std::int64_t>(static_cast<std::uint64_t>(base.high()) + step.high + carry),
                    sum);
            });
        } else {
            const auto steps = take_packed(reader, count, bits);
            if (!steps)
                return std::unexpected(steps.error());
            const std::uint64_t most = distance(base, std::numeric_limits<T>::max());
            std::uint64_t largest = 0;
            steps->for_each(count, [&](std::size_t index, std::uint64_t step) {
                largest = std::max(largest, step);
                values[index] = static_cast<T>(as_word(base) + step);
            });
            fits = largest <= most;
        }
        if (!fits || !all_possible(type, values, count))
            return std::unexpected("a value is outside of the range of its type");
        return DecodedValues{std::move(result), count, nullptr};
    } else {
        return std::unexpected("the type cannot have this encoding");
    }
}

template <class T>
Decoded<DecodedValues> read_dictionary(ByteReader& reader, const Type& type, std::size_t count,
                                       const Vector::Owner& owner) {
    const auto size = reader.take<std::uint32_t>();
    if (size > count)
        return std::unexpected("the dictionary has more values than there are rows");
    auto entries = take_list<T>(reader, type, size, owner);
    if (!entries)
        return std::unexpected(entries.error());
    const auto packed = take_packed(reader, count, reader.take<std::uint8_t>(), 32);
    if (!packed)
        return std::unexpected(packed.error());
    auto codes = std::make_shared<std::vector<std::uint32_t>>(count);
    std::uint64_t largest = 0;
    packed->for_each(count, [&](std::size_t index, std::uint64_t code) {
        largest = std::max(largest, code);
        (*codes)[index] = static_cast<std::uint32_t>(code);
    });
    if (count > 0 && largest >= size)
        return std::unexpected("a row has a number that is not in the dictionary");
    return DecodedValues{std::move(*entries), size, std::move(codes)};
}

template <class T>
Decoded<DecodedValues> read(ByteReader& reader, const Type& type, Encoding encoding, std::size_t count,
                            const Vector::Owner& owner) {
    switch (encoding) {
    case Encoding::plain:
        break;
    case Encoding::constant:
        return read_constant<T>(reader, type, count, owner);
    case Encoding::run_length:
        return read_runs<T>(reader, type, count, owner);
    case Encoding::frame_of_reference:
        return read_distances<T>(reader, type, count);
    case Encoding::dictionary:
        return read_dictionary<T>(reader, type, count, owner);
    }
    auto values = take_list<T>(reader, type, count, owner);
    if (!values)
        return std::unexpected(values.error());
    return DecodedValues{std::move(*values), count, nullptr};
}

} // namespace

std::string_view name(Encoding encoding) {
    switch (encoding) {
    case Encoding::plain:
        return "plain";
    case Encoding::constant:
        return "constant";
    case Encoding::run_length:
        return "run length";
    case Encoding::frame_of_reference:
        return "frame of reference";
    case Encoding::dictionary:
        break;
    }
    return "dictionary";
}

std::expected<std::string, std::string_view> encode_as(Encoding encoding, const Vector& values,
                                                       std::size_t count) {
    return dispatch(values.type().physical(), [&]<class T>() {
        return Writer<T>(std::span<const T>(values.values<T>(), count)).write(encoding);
    });
}

EncodedValues encode(const Vector& values, std::size_t count) {
    return dispatch(values.type().physical(), [&]<class T>() {
        const Writer<T> writer(std::span<const T>(values.values<T>(), count));
        EncodedValues result;
        result.estimates = writer.estimate();
        std::array<Encoding, encoding_count> order = all_encodings;
        const auto estimate = [&](Encoding encoding) {
            return result.estimates[static_cast<std::size_t>(encoding)];
        };
        std::ranges::stable_sort(order, {}, estimate); // plain wins if nothing is smaller
        bool found = false;
        for (const Encoding encoding : order) {
            if (estimate(encoding) == no_estimate || (found && result.bytes.size() <= estimate(encoding)))
                break;
            auto bytes = writer.write(encoding);
            const bool better = bytes && (!found || bytes->size() < result.bytes.size());
            const Encoding worse = better ? result.encoding : encoding;
            if (found || !better)
                result.rejected |= static_cast<std::uint8_t>(1U << static_cast<unsigned>(worse));
            if (better) {
                result.encoding = encoding;
                result.bytes = std::move(*bytes);
                found = true;
            }
        }
        return result;
    });
}

std::expected<DecodedValues, std::string_view>
decode(const Type& type, Encoding encoding, std::string_view bytes, std::size_t count, Vector::Owner owner) {
    return dispatch(type.physical(), [&]<class T>() -> Decoded<DecodedValues> {
        ByteReader reader(bytes);
        auto values = read<T>(reader, type, encoding, count, owner);
        if (!values)
            return values;
        if (reader.failed())
            return std::unexpected(too_short);
        if (!reader.at_end())
            return std::unexpected(too_long);
        return values;
    });
}

bool is_possible(const Type& type, const Vector& values, std::size_t count) {
    return dispatch(type.physical(),
                    [&]<class T>() { return all_possible(type, values.values<T>(), count); });
}

} // namespace quarry::storage
