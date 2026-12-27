#include "engine/api/plan_json.hpp"

#include "engine/common/text.hpp"
#include "engine/sql/syntax.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

namespace quarry {

namespace {

/// Writes JSON from left to right and puts the commas.
class Writer {
  public:
    void open(char bracket) {
        separate();
        text_ += bracket;
        first_ = true;
    }
    void close(char bracket) {
        text_ += bracket;
        first_ = false;
    }
    Writer& key(std::string_view name) {
        separate();
        text_ += json_text(name) + ":";
        first_ = true; // no comma before the value
        return *this;
    }
    void value(std::string_view text) { raw(json_text(text)); }
    void value(const std::string& text) { value(std::string_view(text)); }
    void value(const char* text) { value(std::string_view(text)); }
    void value(bool truth) { raw(truth ? "true" : "false"); }
    void value(std::uint64_t number) { raw(std::format("{}", number)); }
    void null() { raw("null"); }
    /// Numbers of rows are whole, and more digits than these would say nothing.
    void rows(double number) {
        raw(number < 1e15 ? std::format("{:.0f}", number) : std::format("{:.6e}", number));
    }
    void number(double number) { raw(std::format("{:.6g}", number)); }
    void milliseconds(double nanoseconds) { number(nanoseconds / 1e6); }
    void milliseconds(std::chrono::nanoseconds time) { milliseconds(static_cast<double>(time.count())); }

    template <class List, class Each>
    void list(std::string_view name, const List& items, Each each) {
        key(name).open('[');
        for (const auto& item : items)
            each(item);
        close(']');
    }
    std::string take() { return std::move(text_); }

  private:
    void separate() {
        if (!first_)
            text_ += ',';
        first_ = false;
    }
    void raw(std::string_view text) {
        separate();
        text_ += text;
    }

    std::string text_;
    bool first_ = true;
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

    void write_actual(std::size_t index, const std::vector<std::size_t>& inputs) {
        const auto& traces = document_.trace->steps;
        const exec::StepTrace& trace = traces[index];
        out_.key("actual").open('{');
        out_.key("rows").value(trace.rows);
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
        out_.key("qError").number(
            q_error(document_.optimised.estimates[index].rows, static_cast<double>(trace.rows)));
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
            out_.key("step").value(relation.step);
            out_.key("tableRows").rows(relation.table_rows);
            out_.key("rows").rows(relation.rows);
            out_.key("dependent").value(relation.dependent);
            out_.list("needs", relation.needs, [&](const std::string& name) { out_.value(name); });
            out_.close('}');
        });
        write_notes(report.conditions);
        out_.key("algorithm").value(report.algorithm);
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
    Writer out_;
};

} // namespace

std::string plan_json(const PlanDocument& document) { return DocumentWriter(document).write(); }

double q_error(double estimated, double actual) {
    estimated = std::max(estimated, 1.0);
    actual = std::max(actual, 1.0);
    return std::max(estimated / actual, actual / estimated);
}

} // namespace quarry
