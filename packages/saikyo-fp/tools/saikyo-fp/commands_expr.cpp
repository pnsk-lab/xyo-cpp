#include "cli.hpp"
#include "json.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace saikyo_fp_cli {

namespace {

saikyo::Id parse_expr(saikyo::Arena& a, const std::string& s, const char* what) {
    try {
        return saikyo::parse(a, s);
    } catch (const std::exception& e) {
        throw CliError(CliError::Kind::input,
                       std::string(what) + ": " + e.what());
    }
}

const char* fp_status_name(saikyo::fp::Result::Status s) {
    switch (s) {
    case saikyo::fp::Result::Proved: return "proved";
    case saikyo::fp::Result::Disproved: return "disproved";
    case saikyo::fp::Result::Unknown: return "unknown";
    }
    return "unknown";
}

int fp_exit_code(saikyo::fp::Result::Status s) {
    if (s == saikyo::fp::Result::Proved) return 0;
    if (s == saikyo::fp::Result::Disproved) return 1;
    return 3;
}

} // namespace

int cmd_expr_prove(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "expr.prove";
    GlobalOptions g;

    std::string lhs, rhs;
    bool have_lhs = false, have_rhs = false;
    GridSpec grid;
    IntSpec ints;
    bool full_fp = false, finite = false, sat_only = false;
    std::optional<saikyo::U> budget, sat_budget;
    std::optional<unsigned> passes, max_regions;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("expr", "prove");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--lhs") {
            lhs = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs") {
            rhs = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--int") {
            parse_int_option(take_value(*tok, args, i), ints);
        } else if (name == "--full-fp") {
            if (tok->value) usage_error("--full-fp takes no value");
            full_fp = true;
        } else if (name == "--finite") {
            if (tok->value) usage_error("--finite takes no value");
            finite = true;
        } else if (name == "--sat-only") {
            if (tok->value) usage_error("--sat-only takes no value");
            sat_only = true;
        } else if (name == "--budget") {
            budget = parse_u64_arg(take_value(*tok, args, i), "--budget");
        } else if (name == "--max-regions") {
            max_regions = parse_u32_arg(take_value(*tok, args, i), "--max-regions");
        } else if (name == "--passes") {
            passes = parse_u32_arg(take_value(*tok, args, i), "--passes");
        } else if (name == "--sat-budget") {
            sat_budget = parse_u64_arg(take_value(*tok, args, i), "--sat-budget");
        } else {
            usage_error("unknown option: " + name);
        }
    }

    if (!have_lhs || !have_rhs) usage_error("--lhs and --rhs are required");
    int modes = (grid.any ? 1 : 0) + (ints.any ? 1 : 0) + (full_fp ? 1 : 0);
    if (modes != 1)
        usage_error("specify exactly one of --grid, --int, --full-fp");

    if (full_fp) {
        if (max_regions || passes || sat_budget)
            usage_error("--max-regions/--passes/--sat-budget are not valid with --full-fp");
    } else if (grid.any) {
        if (finite || sat_only)
            usage_error("--finite and --sat-only require --full-fp");
        if (passes || sat_budget)
            usage_error("--passes and --sat-budget require --int");
    } else {
        if (finite || sat_only)
            usage_error("--finite and --sat-only require --full-fp");
        if (max_regions) usage_error("--max-regions requires --grid");
        if (budget) usage_error("--budget requires --grid or --full-fp");
    }

    saikyo::Arena a;
    saikyo::Id p = parse_expr(a, lhs, "--lhs");
    saikyo::Id q = parse_expr(a, rhs, "--rhs");

    int code = 3;
    if (full_fp) {
        rep.domain_json = full_fp_domain_json(finite);
        auto res = saikyo::fp::prove(a, p, q, finite,
                                     budget.value_or(50000000),
                                     !sat_only, !sat_only);
        rep.status = fp_status_name(res.status);
        rep.method = res.method;
        rep.stat_num("work", res.work);
        rep.stat_num("conflicts", res.conflicts);
        rep.stat_num("clauses", res.clauses);
        if (res.status == saikyo::fp::Result::Disproved)
            append_witness(rep, res.witness, res.left, res.right);
        code = fp_exit_code(res.status);
    } else if (grid.any) {
        rep.domain_json = grid_domain_json(grid);
        auto d = grid.d;
        auto res = saikyo::prove(a, p, q, d,
                                 budget.value_or(100000),
                                 max_regions.value_or(1024));
        rep.status = proof_status_name(res.status);
        rep.method = "engine region proof";
        rep.stat_num("regions", res.regions);
        rep.stat_num("checked", res.checked);
        if (res.status == saikyo::Proof::disproved) {
            auto l = a.eval(p, res.witness);
            auto r = a.eval(q, res.witness);
            append_witness(rep, res.witness, l, r);
        }
        code = exit_code_for_proof(res.status);
    } else {
        rep.domain_json = int_domain_json(ints);
        saikyo::analysis::Request r;
        r.left = p;
        r.right = q;
        r.inputs = ints.d;
        if (passes) r.passes = *passes;
        if (sat_budget) r.sat_budget = *sat_budget;
        auto res = saikyo::analysis::prove(a, r);
        rep.status = proof_status_name(res.status);
        rep.method = res.method;
        const auto& st = res.state.stats;
        rep.stat_num("passes", st.passes);
        rep.stat_num("updates", st.updates);
        rep.stat_num("backward", st.backward);
        rep.stat_num("crt", st.crt);
        rep.stat_num("rounded", st.rounded);
        rep.stat_num("polynomial_reductions", st.polynomial_reductions);
        rep.stat_num("sat_calls", res.sat_calls);
        rep.stat_num("dependencies", res.dependencies);
        rep.stat_bool("fixed_point", st.fixed_point);
        rep.stat_bool("infeasible", res.state.infeasible);
        if (res.status == saikyo::Proof::disproved) {
            auto l = a.eval(r.left, res.witness);
            auto rv = a.eval(r.right, res.witness);
            append_witness(rep, res.witness, l, rv);
        }
        code = exit_code_for_proof(res.status);
    }

    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return code;
}

int cmd_expr_optimize(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "expr.optimize";
    GlobalOptions g;

    std::string expr;
    bool have_expr = false;
    GridSpec grid;
    IntSpec ints;
    std::optional<saikyo::U> budget;
    std::optional<unsigned> passes;
    std::optional<saikyo::U> sat_budget;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("expr", "optimize");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--expr") {
            expr = take_value(*tok, args, i);
            have_expr = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--int") {
            parse_int_option(take_value(*tok, args, i), ints);
        } else if (name == "--budget") {
            budget = parse_u64_arg(take_value(*tok, args, i), "--budget");
        } else if (name == "--passes") {
            passes = parse_u32_arg(take_value(*tok, args, i), "--passes");
        } else if (name == "--sat-budget") {
            sat_budget = parse_u64_arg(take_value(*tok, args, i), "--sat-budget");
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_expr) usage_error("--expr is required");
    if ((grid.any ? 1 : 0) + (ints.any ? 1 : 0) != 1)
        usage_error("specify exactly one of --grid or --int");
    if (budget && budget.value() > 0xffffffffULL)
        usage_error("--budget is too large");
    if (grid.any && (passes || sat_budget))
        usage_error("--passes and --sat-budget require --int");

    saikyo::Arena a;
    saikyo::Id root = parse_expr(a, expr, "--expr");
    std::vector<JField> result;
    bool improved = false;

    if (grid.any) {
        rep.domain_json = grid_domain_json(grid);
        auto d = grid.d;
        unsigned limit = unsigned(budget.value_or(256));
        auto orig_text = a.str(root);
        auto opt = saikyo::optimize(a, root, d, limit);
        auto before = a.cost(root);
        auto after = a.cost(opt.best);
        improved = after < before;
        rep.status = improved ? "improved" : "no_improvement";
        rep.method = "engine symbolic rewrite";
        std::string optimized = a.str(opt.best);
        rep.text("original", orig_text);
        rep.text("optimized", optimized);
        rep.text("cost_before", std::to_string(before));
        rep.text("cost_after", std::to_string(after));
        rep.text("explored", std::to_string(opt.explored));
        rep.text("accepted", std::to_string(opt.accepted));
        result = {{"original", jstr(orig_text)},
                  {"optimized", jstr(optimized)},
                  {"cost_before", juint(before)},
                  {"cost_after", juint(after)},
                  {"explored", juint(opt.explored)},
                  {"accepted", juint(opt.accepted)}};
    } else {
        rep.domain_json = int_domain_json(ints);
        saikyo::analysis::Request r;
        r.left = root;
        r.right = root;
        r.inputs = ints.d;
        if (passes) r.passes = *passes;
        if (sat_budget) r.sat_budget = *sat_budget;
        unsigned limit = unsigned(budget.value_or(128));
        auto orig_text = a.str(root);
        auto before = a.cost(root);
        auto cand = saikyo::analysis::optimize(a, r, limit);
        improved = cand.has_value();
        rep.status = improved ? "improved" : "no_improvement";
        rep.method = "reduced-product candidate search";
        std::string optimized = cand ? a.str(cand->replacement) : orig_text;
        auto after = cand ? cand->after_cost : before;
        auto before_cost = cand ? cand->before_cost : before;
        rep.text("original", orig_text);
        rep.text("optimized", optimized);
        rep.text("cost_before", std::to_string(before_cost));
        rep.text("cost_after", std::to_string(after));
        result = {{"original", jstr(orig_text)},
                  {"optimized", jstr(optimized)},
                  {"cost_before", juint(before_cost)},
                  {"cost_after", juint(after)}};
    }
    rep.result_json = jobj(result);
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return improved ? 0 : 3;
}

int cmd_expr_guard(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "expr.guard";
    GlobalOptions g;

    std::string lhs, rhs;
    bool have_lhs = false, have_rhs = false;
    IntSpec ints;
    std::optional<unsigned> max_regions, depth, residue_bits;
    std::optional<saikyo::U> sat_budget;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("expr", "guard");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--lhs") {
            lhs = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs") {
            rhs = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--int") {
            parse_int_option(take_value(*tok, args, i), ints);
        } else if (name == "--max-regions") {
            max_regions = parse_u32_arg(take_value(*tok, args, i), "--max-regions");
        } else if (name == "--depth") {
            depth = parse_u32_arg(take_value(*tok, args, i), "--depth");
        } else if (name == "--residue-bits") {
            residue_bits = parse_u32_arg(take_value(*tok, args, i), "--residue-bits");
        } else if (name == "--sat-budget") {
            sat_budget = parse_u64_arg(take_value(*tok, args, i), "--sat-budget");
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_lhs || !have_rhs) usage_error("--lhs and --rhs are required");
    if (!ints.any) usage_error("--int is required");
    rep.domain_json = int_domain_json(ints);

    saikyo::Arena a;
    saikyo::Id p = parse_expr(a, lhs, "--lhs");
    saikyo::Id q = parse_expr(a, rhs, "--rhs");
    saikyo::analysis::Request r;
    r.left = p;
    r.right = q;
    r.inputs = ints.d;
    saikyo::saturation::GuardLimits lim;
    if (max_regions) lim.regions = *max_regions;
    if (depth) lim.depth = *depth;
    if (residue_bits) lim.residue_bits = *residue_bits;
    if (sat_budget) lim.sat_budget = *sat_budget;
    auto guard = saikyo::saturation::infer_guard(a, r, lim);

    bool usable = guard.complete && !guard.safe.empty();
    rep.status = usable ? "complete" : "incomplete";
    rep.method = "reduced-product guard inference";
    rep.stat_bool("complete", guard.complete);
    rep.stat_num("safe", guard.safe.size());
    rep.stat_num("unknown", guard.unknown.size());
    rep.stat_num("checks", guard.checks);

    auto region_vars = [&](const std::array<saikyo::analysis::DomainFact,
                                               saikyo::vars>& inputs) {
        IntSpec tmp;
        tmp.d = inputs;
        for (unsigned k = 0; k < saikyo::vars; ++k) tmp.specified[k] = true;
        return int_vars_json(tmp);
    };

    std::vector<std::string> safe_json;
    for (const auto& c : guard.safe) {
        safe_json.push_back(region_vars(c.request.inputs));
        std::string line;
        for (unsigned k = 0; k < saikyo::vars; ++k) {
            if (!line.empty()) line += " ";
            line += std::string(1, "xyzw"[k]) + "=" +
                    domain_fact_text(c.request.inputs[k]);
        }
        rep.text("safe", line);
    }
    std::vector<std::string> unknown_json;
    for (const auto& req : guard.unknown) {
        unknown_json.push_back(region_vars(req.inputs));
    }
    std::vector<JField> res{
        {"complete", jbool(guard.complete)},
        {"safe_count", juint(guard.safe.size())},
        {"unknown_count", juint(guard.unknown.size())},
        {"checks", juint(guard.checks)},
        {"safe", jarr(safe_json)},
        {"unknown", jarr(unknown_json)},
    };
    rep.result_json = jobj(res);
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return usable ? 0 : 3;
}

int cmd_expr_classify(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "expr.classify";
    GlobalOptions g;

    std::string lhs, rhs;
    bool have_lhs = false, have_rhs = false;
    GridSpec grid;
    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("expr", "classify");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--lhs") {
            lhs = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs") {
            rhs = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_lhs || !have_rhs) usage_error("--lhs and --rhs are required");
    if (!grid.any) usage_error("--grid is required");
    rep.domain_json = grid_domain_json(grid);

    saikyo::Arena a;
    saikyo::Id p = parse_expr(a, lhs, "--lhs");
    saikyo::Id q = parse_expr(a, rhs, "--rhs");
    auto c = saikyo::classify(a, p, q, grid.d);
    uint64_t safe = c.size >= c.bad ? c.size - c.bad : 0;
    rep.status = c.bad ? "bad" : "safe";
    rep.method = "dyadic-domain enumeration + ZDD";
    rep.stat_num("grid_size", c.size);
    rep.stat_num("safe", safe);
    rep.stat_num("bad", c.bad);
    rep.stat_num("unknown", 0);
    rep.stat_num("zdd_nodes", c.zdd.reachable({c.zdd.root}));
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return c.bad ? 1 : 0;
}

int cmd_expr_emit(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    GlobalOptions g;
    std::string lhs, rhs;
    bool have_lhs = false, have_rhs = false;
    GridSpec grid;
    std::string output;

    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("expr", "emit");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) {
            if (g.json) usage_error("expr emit does not support --json");
            continue;
        }
        if (name == "--lhs") {
            lhs = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs") {
            rhs = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--output") {
            output = take_value(*tok, args, i);
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_lhs || !have_rhs) usage_error("--lhs and --rhs are required");
    if (!grid.any) usage_error("--grid is required");

    saikyo::Arena a;
    saikyo::Id p = parse_expr(a, lhs, "--lhs");
    saikyo::Id q = parse_expr(a, rhs, "--rhs");
    auto d = grid.d;
    if (p != q && !saikyo::symbolic(a, p, q, d)) {
        std::cerr << "error: expression pair is not proved\n";
        return 3;
    }
    std::string code;
    try {
        code = saikyo::emit(a, p, q, d);
    } catch (const std::invalid_argument& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 3;
    }
    if (output.empty() || output == "-") {
        std::cout << code;
    } else {
        std::ofstream out(output, std::ios::binary);
        if (!out) throw CliError(CliError::Kind::io, "cannot open output file: " + output);
        out << code;
        if (!out) throw CliError(CliError::Kind::io, "cannot write output file: " + output);
    }
    if (g.time) {
        double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start)
                        .count();
        std::cerr << "elapsed_ms: " << format_double(ms) << '\n';
    }
    return 0;
}

} // namespace saikyo_fp_cli
