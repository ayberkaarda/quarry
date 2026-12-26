#include "engine/opt/failure.hpp"
#include "engine/opt/rewrite.hpp"

#include <algorithm>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;

class Folder {
  public:
    explicit Folder(const Evaluate& evaluate) : evaluate_(evaluate) {
        one_row_.size = 1;
        one_row_.selection = SelectionVector::all(1);
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    void fold(Expression& expression) const {
        if (expression.operation == Operation::constant || expression.operation == Operation::column)
            return;
        bool constant = true;
        for (Expression& argument : expression.arguments) {
            fold(argument);
            constant = constant && argument.operation == Operation::constant;
        }
        if (constant) {
            const auto value = evaluate_(expression, one_row_);
            if (value)
                expression = make_constant(first_of(*value, expression.type), expression.where);
            return;
        }
        if (expression.operation == Operation::logical_and || expression.operation == Operation::logical_or)
            shorten(expression);
        if (expression.operation == Operation::choose)
            drop_cases(expression);
    }

    /// Whether a condition is true for every row.
    static bool is(const Expression& expression, bool wanted) {
        return expression.operation == Operation::constant && expression.type.is(TypeId::boolean) &&
               expression.value.is_valid(0) && (expression.value.at<std::uint8_t>(0) != 0) == wanted;
    }

  private:
    /// The value alone, so that it does not keep more memory alive than it needs.
    static Vector first_of(const Vector& value, const Type& type) {
        if (!value.is_valid(0))
            return Vector::null(type);
        return dispatch(type.physical(), [&]<class T>() {
            if constexpr (std::is_same_v<T, std::string_view>) {
                return Vector::text(value.at<T>(0));
            } else {
                return Vector::constant(type, value.at<T>(0));
            }
        });
    }

    /// x AND true is x, and x AND false is false. The same with OR and the other way round.
    static void shorten(Expression& expression) {
        const bool neutral = expression.operation == Operation::logical_and;
        Expression& left = expression.arguments[0];
        Expression& right = expression.arguments[1];
        const auto become = [&](Expression& part) {
            Expression kept = std::move(part);
            expression = std::move(kept);
        };
        if (is(left, neutral) || (is(right, !neutral) && !can_fail(left))) {
            become(right);
        } else if (is(right, neutral) || is(left, !neutral)) {
            become(left);
        }
    }

    static void drop_cases(Expression& expression) {
        std::vector<Expression> kept;
        auto& arguments = expression.arguments;
        for (std::size_t index = 0; index + 1 < arguments.size(); index += 2) {
            const Expression& condition = arguments[index];
            if (is(condition, false) ||
                (condition.operation == Operation::constant && !condition.value.is_valid(0)))
                continue;
            if (is(condition, true)) {
                // Nobody gets to the cases after this one.
                kept.push_back(std::move(arguments[index + 1]));
                break;
            }
            kept.push_back(std::move(arguments[index]));
            kept.push_back(std::move(arguments[index + 1]));
        }
        if (kept.size() % 2 == 0)
            kept.push_back(std::move(arguments.back()));
        arguments = std::move(kept);
        if (arguments.size() == 1) {
            Expression only = std::move(arguments[0]);
            expression = std::move(only);
        }
    }

    const Evaluate& evaluate_;
    DataChunk one_row_;
};

// NOLINTNEXTLINE(misc-no-recursion)
void fold(Plan& plan, const Folder& folder) {
    for (const PlanPtr& input : plan.inputs)
        fold(*input, folder);
    for_each_expression(plan, [&](Expression& expression) { folder.fold(expression); });
    const auto drop = [](std::vector<Expression>& conditions) {
        std::erase_if(conditions, [](const Expression& condition) { return Folder::is(condition, true); });
    };
    if (auto* join = std::get_if<Join>(&plan.node))
        drop(join->conditions);
    if (auto* filter = std::get_if<Filter>(&plan.node)) {
        drop(filter->conditions);
        if (filter->conditions.empty()) {
            const PlanPtr input = std::move(plan.inputs[0]);
            plan = std::move(*input);
        }
    }
}

} // namespace

void fold_constants(Plan& plan, const Evaluate& evaluate) { fold(plan, Folder(evaluate)); }

} // namespace quarry::opt
