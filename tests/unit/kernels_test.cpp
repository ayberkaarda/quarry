// Every kernel on random values: without nulls, with some and with nothing else,
// for all rows and for a selection, with columns and with constants. The expected
// values come from plain code for one row.
#include "engine/common/text.hpp"
#include "engine/exec/evaluate.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace quarry;
using bind::Expression;
using bind::Operation;

namespace {

constexpr std::size_t rows = 200;
constexpr Type boolean{TypeId::boolean};
constexpr Type bigint{TypeId::bigint};

using Cell = std::optional<std::int64_t>;
using Cells = std::vector<Cell>;

enum class Nulls : std::uint8_t { none, some, only };

Cells random_cells(std::mt19937& random, Nulls nulls, std::int64_t low, std::int64_t high) {
    std::uniform_int_distribution<std::int64_t> value(low, high);
    std::uniform_int_distribution<int> chance(0, 3);
    Cells cells;
    for (std::size_t row = 0; row < rows; ++row) {
        const bool null = nulls == Nulls::only || (nulls == Nulls::some && chance(random) == 0);
        cells.push_back(null ? Cell() : Cell(value(random)));
    }
    return cells;
}

/// The number as a value of the type. Texts have a fixed length, so that they
/// have the same order as the numbers.
std::string text_of(std::int64_t value, const Type& type) {
    if (type.is(TypeId::boolean))
        return value != 0 ? "true" : "false";
    if (type.is(TypeId::varchar))
        return std::format("{:06}", value + 100'000);
    std::string result;
    if (type.is(TypeId::date)) {
        write_value<std::int32_t>(result, type, static_cast<std::int32_t>(value));
    } else if (type.is(TypeId::timestamp)) {
        write_value<std::int64_t>(result, type, value);
    } else {
        result = std::to_string(value);
    }
    return result;
}

Vector make_vector(const Cells& cells, const Type& type) {
    Vector result = Vector::create(type, cells.size());
    const auto arena = std::make_shared<TextArena>();
    dispatch(type.physical(), [&]<class T>() {
        for (std::size_t row = 0; row < cells.size(); ++row) {
            if (!cells[row]) {
                result.mutable_validity()[row] = 0;
                continue;
            }
            const std::string text = text_of(*cells[row], type);
            T value = *read_value<T>(text, type);
            if constexpr (std::is_same_v<T, std::string_view>)
                value = arena->add(value);
            result.mutable_values<T>()[row] = value;
        }
    });
    result.keep(arena);
    return result;
}

Expression operation(Operation op, Type type, const std::vector<Type>& inputs) {
    Expression result;
    result.operation = op;
    result.type = type;
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        result.arguments.push_back(bind::make_column(index, inputs[index], {}));
    }
    return result;
}

/// Compares the kernel with `expected`, which gets the cells of one row.
void check(const Expression& expression, const std::vector<Cells>& inputs,
           const std::function<std::string(const std::vector<Cell>&)>& expected) {
    DataChunk chunk;
    chunk.size = rows;
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        chunk.columns.push_back(make_vector(inputs[index], expression.arguments[index].type));
    }
    std::vector<std::uint32_t> thirds;
    for (std::uint32_t row = 0; row < rows; row += 3)
        thirds.push_back(row);
    for (const SelectionVector& selection : {SelectionVector::all(rows), SelectionVector::of(thirds)}) {
        const auto result = exec::evaluate(expression, chunk, selection);
        REQUIRE(result);
        std::size_t wrong = 0;
        selection.for_each([&](std::size_t row) {
            std::vector<Cell> cells;
            for (const Cells& input : inputs)
                cells.push_back(input[row]);
            const std::string value = to_text(*result, row);
            const std::string wanted = expected(cells);
            if (value != wanted && wrong++ == 0) {
                FAIL_CHECK("row " << row << ": " << value << " instead of " << wanted);
            }
        });
    }
    // One constant for all rows.
    if (inputs.size() < 2)
        return;
    Expression with_constant = expression;
    DataChunk one;
    one.size = 1;
    const Cells first(1, inputs.back()[0]);
    Vector value = make_vector(first, expression.arguments.back().type);
    value.set_constant();
    with_constant.arguments.back() = bind::make_constant(value, {});
    const auto result = exec::evaluate(with_constant, chunk, SelectionVector::all(rows));
    REQUIRE(result);
    for (std::size_t row = 0; row < rows; ++row) {
        std::vector<Cell> cells;
        for (const Cells& input : inputs)
            cells.push_back(input[row]);
        cells.back() = first[0];
        if (to_text(*result, row) != expected(cells)) {
            FAIL_CHECK("row " << row << " with a constant: " << to_text(*result, row) << " instead of "
                              << expected(cells));
            break;
        }
    }
}

std::string truth(bool value) { return value ? "true" : "false"; }

constexpr std::array all_nulls = {Nulls::none, Nulls::some, Nulls::only};

} // namespace

TEST_CASE("arithmetic kernels", "[kernels]") {
    std::mt19937 random(1);
    const std::vector<Type> types = {Type{TypeId::integer}, bigint, Type::decimal(18, 0),
                                     Type::decimal(38, 0), Type{TypeId::real}};
    for (const Type& type : types) {
        const std::string end = type.is(TypeId::real) ? ".0" : "";
        for (const Nulls left : all_nulls) {
            for (const Nulls right : all_nulls) {
                const std::vector<Cells> inputs = {random_cells(random, left, -900, 900),
                                                   random_cells(random, right, 1, 900)};
                const auto run = [&](Operation op,
                                     const std::function<std::int64_t(std::int64_t, std::int64_t)>& compute) {
                    INFO(type.to_string() << " operation " << static_cast<int>(op));
                    check(operation(op, type, {type, type}), inputs, [&](const std::vector<Cell>& cells) {
                        if (!cells[0] || !cells[1])
                            return std::string("NULL");
                        // fmod keeps the sign of zero.
                        const std::int64_t value = compute(*cells[0], *cells[1]);
                        const bool minus =
                            type.is(TypeId::real) && op == Operation::modulo && value == 0 && *cells[0] < 0;
                        return (minus ? "-" : "") + std::to_string(value) + end;
                    });
                };
                run(Operation::add, std::plus<>());
                run(Operation::subtract, std::minus<>());
                run(Operation::multiply, std::multiplies<>());
                run(Operation::modulo, std::modulus<>());
            }
            const std::vector<Cells> input = {random_cells(random, left, -900, 900)};
            check(operation(Operation::negate, type, {type}), input, [&](const std::vector<Cell>& cells) {
                if (!cells[0])
                    return std::string("NULL");
                return (*cells[0] == 0 && !end.empty() ? "-" : "") + std::to_string(-*cells[0]) + end;
            });
            check(operation(Operation::absolute, type, {type}), input, [&](const std::vector<Cell>& cells) {
                return cells[0] ? std::to_string(std::abs(*cells[0])) + end : "NULL";
            });
        }
    }
}

TEST_CASE("comparison kernels", "[kernels]") {
    std::mt19937 random(2);
    const std::vector<Type> types = {boolean,
                                     Type{TypeId::integer},
                                     bigint,
                                     Type::decimal(9, 0),
                                     Type::decimal(30, 0),
                                     Type{TypeId::real},
                                     Type{TypeId::date},
                                     Type{TypeId::timestamp},
                                     Type{TypeId::varchar}};
    for (const Type& type : types) {
        INFO(type.to_string());
        const std::int64_t high = type.is(TypeId::boolean) ? 1 : 9;
        for (const Nulls nulls : all_nulls) {
            const std::vector<Cells> two = {random_cells(random, nulls, 0, high),
                                            random_cells(random, Nulls::some, 0, high)};
            const auto run = [&](Operation op,
                                 const std::function<bool(std::int64_t, std::int64_t)>& compute) {
                check(operation(op, boolean, {type, type}), two, [&](const std::vector<Cell>& cells) {
                    return cells[0] && cells[1] ? truth(compute(*cells[0], *cells[1])) : "NULL";
                });
            };
            run(Operation::equal, std::equal_to<>());
            run(Operation::not_equal, std::not_equal_to<>());
            run(Operation::less, std::less<>());
            run(Operation::less_equal, std::less_equal<>());
            run(Operation::greater, std::greater<>());
            run(Operation::greater_equal, std::greater_equal<>());

            check(operation(Operation::is_null, boolean, {type}), {two[0]},
                  [](const std::vector<Cell>& cells) { return truth(!cells[0]); });
            check(operation(Operation::null_if, type, {type, type}), two,
                  [&](const std::vector<Cell>& cells) {
                      if (!cells[0] || cells[0] == cells[1])
                          return std::string("NULL");
                      return text_of(*cells[0], type) + (type.is(TypeId::real) ? ".0" : "");
                  });
            for (const Nulls bounds : all_nulls) {
                const std::vector<Cells> three = {two[0], random_cells(random, bounds, 0, high),
                                                  random_cells(random, bounds, 0, high)};
                check(operation(Operation::between, boolean, {type, type, type}), three,
                      [](const std::vector<Cell>& cells) {
                          if (!cells[0])
                              return std::string("NULL");
                          if ((cells[1] && *cells[0] < *cells[1]) || (cells[2] && *cells[0] > *cells[2]))
                              return truth(false);
                          return cells[1] && cells[2] ? truth(true) : "NULL";
                      });
                check(operation(Operation::in_list, boolean, {type, type, type}), three,
                      [](const std::vector<Cell>& cells) {
                          if (!cells[0])
                              return std::string("NULL");
                          if (cells[0] == cells[1] || cells[0] == cells[2])
                              return truth(true);
                          return cells[1] && cells[2] ? truth(false) : "NULL";
                      });
            }
        }
    }
}

TEST_CASE("three-valued logic", "[kernels]") {
    std::mt19937 random(3);
    for (const Nulls left : all_nulls) {
        check(operation(Operation::logical_not, boolean, {boolean}), {random_cells(random, left, 0, 1)},
              [](const std::vector<Cell>& cells) { return cells[0] ? truth(*cells[0] == 0) : "NULL"; });
        for (const Nulls right : all_nulls) {
            const std::vector<Cells> inputs = {random_cells(random, left, 0, 1),
                                               random_cells(random, right, 0, 1)};
            check(operation(Operation::logical_and, boolean, {boolean, boolean}), inputs,
                  [](const std::vector<Cell>& cells) {
                      if (cells[0] == 0 || cells[1] == 0)
                          return truth(false);
                      return cells[0] && cells[1] ? truth(true) : "NULL";
                  });
            check(operation(Operation::logical_or, boolean, {boolean, boolean}), inputs,
                  [](const std::vector<Cell>& cells) {
                      if (cells[0] == 1 || cells[1] == 1)
                          return truth(true);
                      return cells[0] && cells[1] ? truth(false) : "NULL";
                  });
        }
    }
}

TEST_CASE("choosing kernels", "[kernels]") {
    std::mt19937 random(4);
    for (const Type& type : {bigint, Type{TypeId::varchar}}) {
        const auto text = [&](const Cell& cell) { return cell ? text_of(*cell, type) : "NULL"; };
        for (const Nulls nulls : all_nulls) {
            const Cells a = random_cells(random, nulls, 0, 5);
            const Cells b = random_cells(random, Nulls::some, 0, 5);
            const Cells c = random_cells(random, nulls, 0, 5);
            const Cells condition = random_cells(random, nulls, 0, 1);
            check(operation(Operation::coalesce, type, {type, type, type}), {a, b, c},
                  [&](const std::vector<Cell>& cells) {
                      return text(cells[0] ? cells[0] : cells[1] ? cells[1] : cells[2]);
                  });
            check(operation(Operation::choose, type, {boolean, type, type}), {condition, a, b},
                  [&](const std::vector<Cell>& cells) { return text(cells[0] == 1 ? cells[1] : cells[2]); });
            check(operation(Operation::match, type, {type, type, type, type}), {a, b, c, b},
                  [&](const std::vector<Cell>& cells) {
                      return text(cells[0] && cells[0] == cells[1] ? cells[2] : cells[3]);
                  });
        }
    }
}

TEST_CASE("casts", "[kernels]") {
    std::mt19937 random(5);
    const std::vector<Type> types = {Type{TypeId::integer}, bigint,
                                     Type::decimal(12, 3),  Type::decimal(30, 5),
                                     Type{TypeId::real},    Type{TypeId::varchar}};
    const auto written = [](std::int64_t value, const Type& type) {
        if (type.is(TypeId::varchar))
            return std::to_string(value);
        const std::string zeros = type.is(TypeId::real) ? ".0"
                                  : type.scale > 0      ? "." + std::string(type.scale, '0')
                                                        : "";
        return std::to_string(value) + zeros;
    };
    for (const Type& from : types) {
        if (from.is(TypeId::varchar))
            continue; // its cells have leading zeros
        for (const Type& to : types) {
            INFO(from.to_string() << " to " << to.to_string());
            for (const Nulls nulls : all_nulls) {
                check(operation(Operation::cast, to, {from}), {random_cells(random, nulls, -5'000, 5'000)},
                      [&](const std::vector<Cell>& cells) {
                          return cells[0] ? written(*cells[0], to.is(TypeId::varchar) ? from : to) : "NULL";
                      });
            }
        }
    }
}

TEST_CASE("rows that are not selected cannot fail", "[kernels]") {
    DataChunk chunk;
    chunk.size = 3;
    const Type integer{TypeId::integer};
    chunk.columns = {make_vector({1, 2'147'483'647, 3}, integer), make_vector({1, 1, 0}, integer)};
    const Expression sum = operation(Operation::add, integer, {integer, integer});
    const Expression rest = operation(Operation::modulo, integer, {integer, integer});
    const SelectionVector first = SelectionVector::of({0});
    CHECK(exec::evaluate(sum, chunk, first));
    CHECK(exec::evaluate(rest, chunk, first));
    CHECK(exec::evaluate(sum, chunk, SelectionVector::all(3)).error().message ==
          "2147483647 + 1 does not fit in INTEGER");
    CHECK(exec::evaluate(rest, chunk, SelectionVector::all(3)).error().message == "division by zero: 3 % 0");
}
