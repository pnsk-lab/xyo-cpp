#include "cli.hpp"
#include "json.hpp"

#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace saikyo_fp_cli {

namespace {

saikyo::flow::Program load_program(const std::string& path) {
    std::string src = read_file(path);
    try {
        return saikyo::flow::parse(src);
    } catch (const std::exception& e) {
        throw CliError(CliError::Kind::input,
                       std::string("program parse error: ") + e.what());
    }
}

std::string vars_json_from_inputs(
        const std::array<saikyo::analysis::DomainFact, saikyo::vars>& inputs) {
    IntSpec tmp;
    tmp.d = inputs;
    for (unsigned i = 0; i < saikyo::vars; ++i) tmp.specified[i] = true;
    return int_vars_json(tmp);
}

struct Attempt {
    bool proved = false;
    bool eval_failed = false;
    std::string reason;
    Report report;
    std::optional<double> eval;
};

Attempt try_closed(const saikyo::flow::Program& program, const saikyo::Domain& domain,
                   saikyo::U budget, const std::optional<Point>& eval) {
    Attempt out;
    out.report.method = "closed";
    try {
        saikyo::closed::Compiled comp(program, domain, budget);
        auto cert = comp.certificate();
        out.proved = cert.proved;
        out.reason = cert.reason;
        out.report.stat_num("max_iterations", cert.max_iterations);
        out.report.stat_num("intervals", cert.stats.intervals);
        out.report.stat_num("splits", cert.stats.splits);
        out.report.stat_num("small_points", cert.stats.small_points);
        out.report.stat_num("obligations", cert.stats.obligations);
        if (cert.proved) {
            out.report.stat_num("period", cert.annihilator.period);
            out.report.stat_num("degree", cert.annihilator.degree);
            if (eval) {
                auto v = comp.run(eval->v);
                if (v) out.eval = *v;
                else out.eval_failed = true;
            }
        }
    } catch (const saikyo::recurrence::Unknown& e) {
        out.proved = false;
        out.reason = e.what();
    }
    return out;
}

Attempt try_recurrence(const saikyo::flow::Program& program, const saikyo::Domain& domain,
                       const std::optional<Point>& eval) {
    Attempt out;
    out.report.method = "recurrence";
    try {
        saikyo::recurrence::Compiled comp(program, domain);
        auto cert = comp.certificate();
        out.proved = cert.proved;
        out.reason = cert.reason;
        out.report.stat_num("max_iterations", cert.max_iterations);
        out.report.stat_num("blocks", cert.blocks);
        out.report.stat_num("matrix_period", cert.matrix_period);
        if (cert.proved && eval) {
            auto v = comp.run(eval->v);
            if (v) out.eval = *v;
            else out.eval_failed = true;
        }
    } catch (const saikyo::recurrence::Unknown& e) {
        out.proved = false;
        out.reason = e.what();
    }
    return out;
}

Attempt try_polynomial(const saikyo::flow::Program& program,
                       const saikyo::analysis::Inputs& inputs,
                       saikyo::U budget, unsigned degree,
                       const std::optional<Point>& eval) {
    Attempt out;
    out.report.method = "polynomial";
    auto cert = saikyo::invariants::certify(program, inputs, {}, budget);
    out.proved = cert.proved;
    out.reason = cert.reason;
    out.report.stat_num("max_iterations", cert.max_iterations);
    out.report.stat_num("max_order", cert.stats.max_order);
    out.report.stat_num("intervals", cert.stats.intervals);
    out.report.stat_num("splits", cert.stats.splits);
    out.report.stat_num("obligations", cert.stats.obligations);
    if (cert.proved) {
        auto inv = saikyo::invariants::discover(program, cert, degree);
        out.report.stat_num("invariants_conserved", inv.conserved.size());
        out.report.stat_num("invariants_equations", inv.equations.size());
        out.report.stat_bool("invariants_complete", inv.complete);
        if (!inv.reason.empty()) out.report.stat_str("invariants_reason", inv.reason);
        if (eval) {
            auto v = saikyo::invariants::evaluate(cert, eval->v);
            if (v) out.eval = *v;
            else out.eval_failed = true;
        }
    }
    return out;
}

Attempt try_piecewise(const saikyo::flow::Program& program,
                      const saikyo::analysis::Inputs& inputs,
                      saikyo::U intervals, unsigned phases,
                      const std::optional<Point>& eval) {
    Attempt out;
    out.report.method = "piecewise";
    saikyo::piecewise::Limits lim;
    lim.intervals = intervals;
    lim.phases = phases;
    auto cert = saikyo::piecewise::certify(program, inputs, lim);
    out.proved = cert.proved;
    out.reason = cert.reason;
    out.report.stat_num("max_iterations", cert.max_iterations);
    out.report.stat_num("phases", cert.phases.size());
    out.report.stat_num("queries", cert.queries);
    out.report.stat_num("intervals", cert.stats.intervals);
    out.report.stat_num("splits", cert.stats.splits);
    out.report.stat_num("obligations", cert.stats.obligations);
    out.report.stat_num("max_order", cert.stats.max_order);
    if (cert.proved && eval) {
        auto v = saikyo::piecewise::evaluate(cert, eval->v);
        if (v) out.eval = *v;
        else out.eval_failed = true;
    }
    return out;
}

bool valid_method(const std::string& m) {
    return m == "auto" || m == "closed" || m == "recurrence" ||
           m == "polynomial" || m == "piecewise";
}

} // namespace

int cmd_loop_analyze(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    GlobalOptions g;
    std::string program_file;
    bool have_program = false;
    std::string method = "auto";
    GridSpec grid;
    IntSpec ints;
    std::optional<saikyo::U> budget, intervals;
    std::optional<unsigned> phases, degree;
    Point eval_point;
    bool have_eval = false;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) {
            if (have_program) usage_error("multiple program files");
            program_file = args[i];
            have_program = true;
            continue;
        }
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("loop", "analyze");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--program-file") {
            if (have_program) usage_error("multiple program files");
            program_file = take_value(*tok, args, i);
            have_program = true;
        } else if (name == "--method") {
            method = take_value(*tok, args, i);
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--int") {
            parse_int_option(take_value(*tok, args, i), ints);
        } else if (name == "--budget") {
            budget = parse_u64_arg(take_value(*tok, args, i), "--budget");
        } else if (name == "--intervals") {
            intervals = parse_u64_arg(take_value(*tok, args, i), "--intervals");
        } else if (name == "--phases") {
            phases = parse_u32_arg(take_value(*tok, args, i), "--phases");
        } else if (name == "--discover-degree") {
            degree = parse_u32_arg(take_value(*tok, args, i), "--discover-degree");
        } else if (name == "--eval") {
            parse_point_option(take_value(*tok, args, i), eval_point);
            have_eval = true;
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_program) usage_error("program file is required");
    if (!valid_method(method)) usage_error("unknown --method: " + method);

    if (method == "auto") {
        if (!grid.any && !ints.any)
            usage_error("--method auto requires --grid or --int");
    } else if (method == "closed") {
        if (!grid.any) usage_error("--method closed requires --grid");
        if (ints.any) usage_error("--int is not valid with --method closed");
        if (intervals || phases || degree)
            usage_error("--intervals/--phases/--discover-degree are not valid with --method closed");
    } else if (method == "recurrence") {
        if (!grid.any) usage_error("--method recurrence requires --grid");
        if (ints.any) usage_error("--int is not valid with --method recurrence");
        if (budget || intervals || phases || degree)
            usage_error("--budget/--intervals/--phases/--discover-degree are not valid with --method recurrence");
    } else if (method == "polynomial") {
        if (!ints.any) usage_error("--method polynomial requires --int");
        if (grid.any) usage_error("--grid is not valid with --method polynomial");
        if (intervals || phases)
            usage_error("--intervals/--phases are not valid with --method polynomial");
    } else { // piecewise
        if (!ints.any) usage_error("--method piecewise requires --int");
        if (grid.any) usage_error("--grid is not valid with --method piecewise");
        if (budget || degree)
            usage_error("--budget/--discover-degree are not valid with --method piecewise");
    }

    auto program = load_program(program_file);
    std::optional<Point> eval;
    if (have_eval) eval = eval_point;

    saikyo::U closedBudget = budget.value_or(4096);
    saikyo::U invBudget = budget.value_or(4096);
    saikyo::U pwIntervals = intervals.value_or(20000);
    unsigned pwPhases = phases.value_or(64);
    unsigned invDegree = degree.value_or(3);

    std::vector<std::string> order;
    if (method == "auto") {
        if (grid.any) {
            order.push_back("closed");
            order.push_back("recurrence");
        }
        if (ints.any) {
            order.push_back("polynomial");
            order.push_back("piecewise");
        }
    } else {
        order.push_back(method);
    }

    Attempt chosen;
    bool have_chosen = false;
    Attempt last;
    bool have_last = false;
    std::string reasons;
    for (const auto& m : order) {
        Attempt a;
        if (m == "closed") a = try_closed(program, grid.d, closedBudget, eval);
        else if (m == "recurrence") a = try_recurrence(program, grid.d, eval);
        else if (m == "polynomial")
            a = try_polynomial(program, ints.d, invBudget, invDegree, eval);
        else a = try_piecewise(program, ints.d, pwIntervals, pwPhases, eval);
        if (a.proved) {
            chosen = std::move(a);
            have_chosen = true;
            break;
        }
        if (!reasons.empty()) reasons += "; ";
        reasons += m + ": " + (a.reason.empty() ? "UNKNOWN" : a.reason);
        if (method != "auto") {
            last = std::move(a);
            have_last = true;
        }
    }

    Report rep;
    rep.command = "loop.analyze";
    if (have_chosen) {
        rep = std::move(chosen.report);
        rep.command = "loop.analyze";
        rep.domain_json = (rep.method == "closed" || rep.method == "recurrence")
                              ? grid_domain_json(grid)
                              : int_domain_json(ints);
        rep.status = "proved";
        if (have_eval) {
            if (chosen.eval_failed) {
                rep.status = "unknown";
                rep.reason = "evaluation rejected by certificate (outside domain or invalid value)";
            } else if (chosen.eval) {
                rep.text("eval", format_exact_number(*chosen.eval));
                rep.result_json = jobj({{"eval", json_exact_number(*chosen.eval)}});
            } else {
                rep.status = "unknown";
                rep.reason = "evaluation result unavailable";
            }
        }
    } else {
        if (method != "auto" && have_last) {
            rep = std::move(last.report);
            rep.command = "loop.analyze";
            rep.domain_json = (method == "closed" || method == "recurrence")
                                  ? grid_domain_json(grid)
                                  : int_domain_json(ints);
            rep.status = "unknown";
            rep.reason = last.reason.empty() ? reasons : last.reason;
        } else {
            rep.method = method == "auto" ? "auto" : method;
            rep.status = "unknown";
            rep.reason = reasons;
            rep.stat_num("attempts", order.size());
            if (grid.any && ints.any) {
                rep.domain_json = jobj({{"kind", jstr("auto")},
                                        {"dyadic", grid_domain_json(grid)},
                                        {"int", int_domain_json(ints)}});
            } else if (grid.any) {
                rep.domain_json = grid_domain_json(grid);
            } else {
                rep.domain_json = int_domain_json(ints);
            }
        }
    }

    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return rep.status == "proved" ? 0 : 3;
}

int cmd_loop_partition(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "loop.partition";
    GlobalOptions g;

    std::string program_file;
    bool have_program = false;
    IntSpec ints;
    std::optional<unsigned> boxes, phases;
    std::optional<saikyo::U> intervals;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) {
            if (have_program) usage_error("multiple program files");
            program_file = args[i];
            have_program = true;
            continue;
        }
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("loop", "partition");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--program-file") {
            if (have_program) usage_error("multiple program files");
            program_file = take_value(*tok, args, i);
            have_program = true;
        } else if (name == "--int") {
            parse_int_option(take_value(*tok, args, i), ints);
        } else if (name == "--boxes") {
            boxes = parse_u32_arg(take_value(*tok, args, i), "--boxes");
        } else if (name == "--intervals") {
            intervals = parse_u64_arg(take_value(*tok, args, i), "--intervals");
        } else if (name == "--phases") {
            phases = parse_u32_arg(take_value(*tok, args, i), "--phases");
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_program) usage_error("program file is required");
    if (!ints.any) usage_error("--int is required");
    rep.domain_json = int_domain_json(ints);

    auto program = load_program(program_file);
    saikyo::piecewise::PartitionLimits lim;
    lim.boxes = boxes.value_or(128);
    lim.phase.intervals = intervals.value_or(20000);
    lim.phase.phases = phases.value_or(64);
    auto part = saikyo::piecewise::partition(program, ints.d, lim);
    rep.status = part.complete ? "complete" : "incomplete";
    rep.method = "piecewise partition";
    rep.stat_bool("complete", part.complete);
    rep.stat_num("visited", part.visited);
    rep.stat_num("proved", part.proved.size());
    rep.stat_num("unknown", part.unknown.size());
    std::vector<std::string> proved_json, unknown_json;
    for (const auto& c : part.proved)
        proved_json.push_back(vars_json_from_inputs(c.inputs));
    for (const auto& c : part.unknown)
        unknown_json.push_back(vars_json_from_inputs(c.inputs));
    rep.result_json = jobj({{"proved", jarr(proved_json)},
                            {"unknown", jarr(unknown_json)}});
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return part.complete ? 0 : 3;
}

} // namespace saikyo_fp_cli
