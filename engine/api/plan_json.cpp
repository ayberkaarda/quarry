#include "engine/api/plan_json.hpp"

#include "engine/common/json.hpp"
#include "engine/sql/syntax.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

namespace quarry {

namespace {

/// All steps in the order in which they are listed.
// NOLINTNEXTLINE(misc-no-recursion)
void add_steps(const bind::Plan& plan, std::vector<const bind::Plan*>& steps) {
    steps.push_back(&plan);
    for (const bind::PlanPtr& input : plan.inputs)
        add_steps(*input, steps);
}

/// How far a step came, and how many rows a LIMIT above has taken away before they reached it.
struct Ending {
    std::string_view name;
    std::uint64_t left_out = 0;
};

/// Finds out which steps a LIMIT has ended early. The executor does not say it: a LIMIT that is full ends
/// everything below it that passes rows on, down to the steps that had to read all of their input first.
class Endings {
  public:
    Endings(const bind::Plan& plan, const exec::QueryTrace& trace)
        : traces_(trace.steps), has_error_(trace.has_error) {
        add(plan, false);
    }
    /// Not of a temporary: before C++23 a loop over the result does not keep it alive, and not all compilers do
    /// it now.
    [[nodiscard]] const std::vector<Ending>& all() const& { return all_; }
    void all() const&& = delete;

  private:
    /// `is_over`: a LIMIT above this step has all the rows that it wants. Gives the number of the step.
    // NOLINTNEXTLINE(misc-no-recursion)
    std::size_t add(const bind::Plan& plan, bool is_over) {
        const std::size_t number = all_.size();
        const exec::StepTrace& trace = traces_[number];
        const auto* const limit = std::get_if<bind::Limit>(&plan.node);
        const bool is_full = limit != nullptr && limit->count && trace.rows >= *limit->count;
        // Every step that begins has a worker, also if there are no rows.
        const bool has_run = trace.workers > 0 || is_full;
        const auto* const scan = std::get_if<bind::Scan>(&plan.node);
        // Row groups without a wanted row are not read, but it is known what is in them.
        const std::uint64_t skipped = trace.file ? trace.file->rows_skipped : 0;
        bool gave_all = is_full || (scan != nullptr && trace.rows + skipped == scan->table->rows);
        all_.emplace_back();
        const bool keeps_rows = std::holds_alternative<bind::Aggregate>(plan.node) ||
                                std::holds_alternative<bind::Sort>(plan.node);
        const bool inputs_are_over = is_full || (is_over && (!has_run || !keeps_rows));
        std::uint64_t input_rows = 0;
        bool inputs_gave_all = true;
        for (std::size_t index = 0; index < plan.inputs.size(); ++index) {
            // The right side of a join is read before the first row comes out.
            const bool is_right = index == 1 && std::holds_alternative<bind::Join>(plan.node);
            const std::size_t input =
                add(*plan.inputs[index], is_right ? is_over && !has_run : inputs_are_over);
            input_rows += traces_[input].rows + all_[input].left_out;
            inputs_gave_all = inputs_gave_all && all_[input].name == complete;
        }
        // These give each row that they get, and a LIMIT goes below them.
        if (std::holds_alternative<bind::Project>(plan.node) ||
            std::holds_alternative<bind::UnionAll>(plan.node)) {
            all_[number].left_out = input_rows - std::min(input_rows, trace.rows);
            gave_all = inputs_gave_all;
        }
        // This looks at a chunk completely before it takes the next one, but for one with an error.
        if (std::holds_alternative<bind::Filter>(plan.node))
            gave_all = inputs_gave_all && !has_error_;
        all_[number].name = !is_over || gave_all ? complete : has_run ? "stopped" : "not run";
        return number;
    }

    static constexpr std::string_view complete = "complete";
    const std::vector<exec::StepTrace>& traces_;
    bool has_error_;
    std::vector<Ending> all_;
};

class DocumentWriter {
  public:
    explicit DocumentWriter(const PlanDocument& document) : document_(document) {
        for (std::size_t place = 0; place < document.query.size(); ++place) {
            if (document.query[place] == '\n')
                line_ends_.push_back(place);
        }
    }

    std::string write() {
        const auto& settings = document_.settings;
        out_.open('{');
        out_.key("version").value(std::uint64_t{plan_json_version});
        out_.key("query").value(document_.query);
        out_.key("settings").open('{');
        out_.key("disabledRules").open('[');
        for (const opt::RuleInfo& rule : opt::all_rules()) {
            if (!(settings.rules.*rule.enabled))
                out_.value(rule.name);
        }
        out_.close(']');
        out_.key("statistics").value(opt::name_of(settings.statistics));
        out_.list("joinOrders", settings.join_orders, [&](const std::string& order) { out_.value(order); });
        out_.close('}');
        out_.list("syntax", sql::syntax_of(document_.syntax), [&](const sql::SyntaxNode& node) {
            out_.open('{');
            out_.key("kind").value(node.kind);
            out_.key("text").value(node.text);
            out_.key("depth").value(std::uint64_t{node.depth});
            out_.key("where");
            write_place(node.where);
            out_.close('}');
        });
        write_steps();
        write_decisions(document_.optimised.decisions);
        out_.key("measured");
        if (document_.trace == nullptr)
            out_.null();
        else
            write_measured(*document_.trace);
        out_.close('}');
        return out_.take();
    }

  private:
    void write_measured(const exec::QueryTrace& trace) {
        out_.open('{');
        out_.key("milliseconds").milliseconds(document_.time);
        out_.key("threads").value(std::uint64_t{document_.threads});
        out_.key("memoryLimit");
        document_.memory_limit == 0 ? out_.null() : out_.value(document_.memory_limit);
        out_.list("pipelines", trace.pipelines, [&](const exec::PipelineTrace& pipeline) {
            out_.open('{');
            out_.list("steps", pipeline.steps, [&](std::size_t step) { out_.value(std::uint64_t{step}); });
            out_.key("morsels").value(pipeline.morsels);
            out_.key("workers").value(std::uint64_t{pipeline.workers});
            out_.key("begin").milliseconds(pipeline.begin);
            out_.key("end").milliseconds(pipeline.end);
            out_.list("slices", pipeline.slices, [&](const exec::MorselSlice& slice) {
                out_.open('{');
                out_.key("worker").value(std::uint64_t{slice.worker});
                out_.key("firstMorsel").value(slice.first);
                out_.key("morsels").value(slice.count);
                out_.key("begin").milliseconds(slice.begin);
                out_.key("end").milliseconds(slice.end);
                out_.close('}');
            });
            out_.close('}');
        });
        out_.close('}');
    }

    void write_line(const bind::PlanLine& line) {
        out_.open('{');
        out_.key("operation").value(line.operation);
        out_.key("text").value(line.text);
        out_.key("depth").value(std::uint64_t{line.depth});
        write_places(line);
        out_.close('}');
    }

    void write_places(const bind::PlanLine& line) {
        out_.list("places", line.places, [&](const SourceRange& place) { write_place(place); });
    }

    void write_steps() {
        const auto& lines = document_.optimised.lines;
        const std::size_t count = lines.size();
        std::vector<std::optional<std::size_t>> parents(count);
        std::vector<std::vector<std::size_t>> inputs(count);
        std::vector<std::size_t> open;
        for (std::size_t index = 0; index < count; ++index) {
            open.resize(lines[index].depth);
            if (!open.empty()) {
                parents[index] = open.back();
                inputs[open.back()].push_back(index);
            }
            open.push_back(index);
        }
        std::vector<const bind::Plan*> plans;
        add_steps(*document_.optimised.plan, plans);
        if (document_.trace != nullptr) {
            const Endings endings(*document_.optimised.plan, *document_.trace);
            endings_ = endings.all();
        }
        out_.key("steps").open('[');
        for (std::size_t index = 0; index < count; ++index) {
            const opt::StepEstimate& estimate = document_.optimised.estimates[index];
            out_.open('{');
            out_.key("id").value(std::uint64_t{index});
            out_.key("parent");
            if (const auto& parent = parents[index])
                out_.value(std::uint64_t{*parent});
            else
                out_.null();
            out_.key("depth").value(std::uint64_t{lines[index].depth});
            out_.key("operation").value(lines[index].operation);
            out_.key("text").value(lines[index].text);
            out_.key("side");
            const auto& parent_step = parents[index];
            if (parent_step && std::holds_alternative<bind::Join>(plans[*parent_step]->node))
                out_.value(inputs[*parent_step][0] == index ? "left" : "right");
            else
                out_.null();
            write_node(*plans[index]);
            write_places(lines[index]);
            out_.key("estimate").open('{');
            out_.key("rows").rows(estimate.rows);
            out_.key("milliseconds").milliseconds(estimate.nanoseconds);
            out_.key("basis").value(name_of(estimate.basis));
            write_notes(estimate.notes);
            out_.close('}');
            if (document_.trace == nullptr) {
                out_.key("actual").null();
                out_.key("qError").null();
            } else {
                write_actual(index, inputs[index]);
            }
            out_.close('}');
        }
        out_.close(']');
    }

    void write_node(const bind::Plan& plan) {
        out_.key("table");
        if (const auto* const scan = std::get_if<bind::Scan>(&plan.node)) {
            out_.open('{');
            out_.key("name").value(scan->table->name);
            out_.key("alias").value(scan->alias);
            out_.close('}');
        } else {
            out_.null();
        }
        out_.key("limit");
        const auto* const limit = std::get_if<bind::Limit>(&plan.node);
        const auto* const sort = std::get_if<bind::Sort>(&plan.node);
        if (limit != nullptr) {
            write_limit(limit->count, limit->offset);
        } else if (sort != nullptr && sort->most) {
            write_limit(sort->most, 0);
        } else {
            out_.null();
        }
    }

    void write_limit(std::optional<std::uint64_t> rows, std::uint64_t offset) {
        out_.open('{');
        out_.key("rows");
        rows ? out_.value(*rows) : out_.null();
        out_.key("offset").value(offset);
        out_.close('}');
    }

    void write_actual(std::size_t index, const std::vector<std::size_t>& inputs) {
        const auto& traces = document_.trace->steps;
        const exec::StepTrace& trace = traces[index];
        out_.key("actual").open('{');
        out_.key("rows").value(trace.rows);
        out_.key("ending").value(endings_[index].name);
        out_.key("leftOut").value(endings_[index].left_out);
        out_.key("inputRows").open('[');
        for (const std::size_t input : inputs)
            out_.value(traces[input].rows);
        out_.close(']');
        out_.key("chunks").value(trace.chunks);
        out_.key("milliseconds").milliseconds(trace.time);
        out_.key("workers").value(std::uint64_t{trace.workers});
        out_.key("memory");
        if (const auto& memory = trace.memory) {
            out_.open('{');
            out_.key("peakBytes").value(memory->peak);
            out_.key("spilledBytes").value(memory->spilled);
            out_.key("partitions").value(memory->partitions);
            out_.key("spilledPartitions").value(memory->spilled_partitions);
            out_.close('}');
        } else {
            out_.null();
        }
        out_.key("file");
        if (const auto& file = trace.file) {
            out_.open('{');
            out_.key("groupsRead").value(file->groups_read);
            out_.key("groupsSkipped").value(file->groups_skipped);
            out_.key("segmentsRead").value(file->segments_read);
            out_.key("segmentsSkipped").value(file->segments_skipped);
            out_.key("bytesRead").value(file->bytes_read);
            out_.close('}');
        } else {
            out_.null();
        }
        out_.close('}');
        out_.key("qError").number(q_error(document_.optimised.estimates[index].rows,
                                          static_cast<double>(trace.rows + endings_[index].left_out)));
    }

    void write_notes(const std::vector<opt::ShareNote>& notes) {
        out_.list("conditions", notes, [&](const opt::ShareNote& note) {
            out_.open('{');
            out_.key("condition").value(note.condition);
            out_.key("share").number(note.share);
            out_.key("basis").value(name_of(note.basis));
            out_.close('}');
        });
    }

    void write_decisions(const opt::Decisions& decisions) {
        out_.key("decisions").open('{');
        out_.key("milliseconds").milliseconds(decisions.time);
        out_.list("written", decisions.written, [&](const bind::PlanLine& line) { write_line(line); });
        out_.list("rules", decisions.rules, [&](const opt::RuleReport& report) { write_rule(report); });
        out_.list("joins", decisions.joins, [&](const opt::JoinReport& report) { write_joins(report); });
        out_.close('}');
    }

    void write_rule(const opt::RuleReport& report) {
        out_.open('{');
        out_.key("name").value(report.rule->name);
        out_.key("title").value(report.rule->title);
        out_.key("description").value(report.rule->description);
        out_.key("enabled").value(report.enabled);
        out_.key("milliseconds").milliseconds(report.time);
        out_.list("changes", report.changes, [&](const opt::RuleChange& change) {
            out_.open('{');
            out_.key("text").value(change.text);
            out_.key("where");
            change.where ? write_place(*change.where) : out_.null();
            out_.close('}');
        });
        const auto lines = [&](std::string_view name, const std::vector<bind::PlanLine>& plan) {
            if (plan.empty()) {
                out_.key(name).null();
            } else {
                out_.list(name, plan, [&](const bind::PlanLine& line) { write_line(line); });
            }
        };
        lines("before", report.before);
        lines("after", report.after);
        out_.close('}');
    }

    void write_place(const SourceRange& where) {
        const auto line = static_cast<std::uint64_t>(std::ranges::lower_bound(line_ends_, where.begin) -
                                                     line_ends_.begin());
        out_.open('{');
        out_.key("begin").value(std::uint64_t{where.begin});
        out_.key("end").value(std::uint64_t{where.end});
        out_.key("line").value(line + 1);
        out_.close('}');
    }

    void write_joins(const opt::JoinReport& report) {
        out_.open('{');
        out_.list("relations", report.relations, [&](const opt::JoinReport::Relation& relation) {
            out_.open('{');
            out_.key("name").value(relation.name);
            out_.key("table");
            relation.table.empty() ? out_.null() : out_.value(relation.table);
            out_.key("step").value(relation.step);
            out_.key("tableRows").rows(relation.table_rows);
            out_.key("rows").rows(relation.rows);
            out_.key("dependent").value(relation.dependent);
            out_.list("needs", relation.needs, [&](const std::string& name) { out_.value(name); });
            out_.close('}');
        });
        write_notes(report.conditions);
        out_.key("algorithm").value(report.algorithm);
        out_.key("exhaustive").value(report.exhaustive);
        out_.key("considered").rows(report.considered);
        out_.list("orders", report.orders, [&](const opt::OrderReport& order) {
            out_.open('{');
            out_.key("order").value(order.order);
            out_.key("milliseconds").milliseconds(order.nanoseconds);
            out_.key("mostRows").rows(order.most_rows);
            out_.key("chosen").value(order.chosen);
            out_.key("written").value(order.written);
            out_.key("reason").value(order.reason);
            out_.close('}');
        });
        out_.key("note");
        report.note.empty() ? out_.null() : out_.value(report.note);
        out_.close('}');
    }

    const PlanDocument& document_;
    std::vector<std::size_t> line_ends_;
    std::vector<Ending> endings_; // of the steps, if the query has run
    JsonWriter out_;
};

} // namespace

std::string plan_json(const PlanDocument& document) { return DocumentWriter(document).write(); }

std::vector<std::uint64_t> rows_left_out(const bind::Plan& plan, const exec::QueryTrace& trace) {
    std::vector<std::uint64_t> result;
    const Endings endings(plan, trace);
    for (const Ending& ending : endings.all())
        result.push_back(ending.left_out);
    return result;
}

double q_error(double estimated, double actual) {
    estimated = std::max(estimated, 1.0);
    actual = std::max(actual, 1.0);
    return std::max(estimated / actual, actual / estimated);
}

} // namespace quarry
