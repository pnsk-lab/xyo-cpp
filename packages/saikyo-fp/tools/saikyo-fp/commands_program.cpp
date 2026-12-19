#include "cli.hpp"
#include "json.hpp"

#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace saikyo_fp_cli {

namespace {

saikyo::flow::Program parse_program_file(const std::string& path, const char* what) {
    std::string src = read_file(path);
    try {
        return saikyo::flow::parse(src);
    } catch (const std::exception& e) {
        throw CliError(CliError::Kind::input,
                       std::string(what) + " parse error: " + e.what());
    }
}

} // namespace

int cmd_program_prove(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "program.prove";
    GlobalOptions g;

    std::string lhs_file, rhs_file;
    bool have_lhs = false, have_rhs = false;
    GridSpec grid;
    saikyo::flow::Limits lim;
    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("program", "prove");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--lhs-file") {
            lhs_file = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs-file") {
            rhs_file = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--regions") {
            lim.regions = parse_u32_arg(take_value(*tok, args, i), "--regions");
        } else if (name == "--steps") {
            lim.steps = parse_u32_arg(take_value(*tok, args, i), "--steps");
        } else if (name == "--nodes") {
            lim.nodes = parse_u32_arg(take_value(*tok, args, i), "--nodes");
        } else if (name == "--unroll") {
            lim.unroll = parse_u32_arg(take_value(*tok, args, i), "--unroll");
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_lhs || !have_rhs)
        usage_error("--lhs-file and --rhs-file are required");
    if (!grid.any) usage_error("--grid is required");
    rep.domain_json = grid_domain_json(grid);

    auto p = parse_program_file(lhs_file, "--lhs-file");
    auto q = parse_program_file(rhs_file, "--rhs-file");
    auto res = saikyo::flow::prove(p, q, grid.d, lim);
    rep.status = proof_status_name(res.status);
    rep.method = "flow region proof";
    const auto& st = res.stats;
    rep.stat_num("regions", st.regions);
    rep.stat_num("symbolic", st.symbolic);
    rep.stat_num("points", st.points);
    rep.stat_num("splits", st.splits);
    rep.stat_num("branches", st.branches);
    rep.stat_num("summaries", st.summaries);
    rep.stat_num("elided", st.elided);
    rep.stat_num("unrolled", st.unrolled);
    rep.stat_num("reduced", st.reduced);
    if (res.status == saikyo::Proof::disproved)
        append_witness(rep, res.witness, res.p, res.q);
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    return exit_code_for_proof(res.status);
}

int cmd_program_classify(const std::vector<std::string>& args) {
    auto start = std::chrono::steady_clock::now();
    Report rep;
    rep.command = "program.classify";
    GlobalOptions g;

    std::string lhs_file, rhs_file;
    bool have_lhs = false, have_rhs = false;
    GridSpec grid;
    std::optional<saikyo::U> budget;
    for (size_t i = 0; i < args.size(); ++i) {
        auto tok = parse_option_token(args[i]);
        if (!tok) usage_error("unexpected positional argument: " + args[i]);
        const std::string& name = tok->name;
        if (name == "--help") {
            print_command_help("program", "classify");
            return 0;
        }
        if (consume_global(*tok, g, args, i)) continue;
        if (name == "--lhs-file") {
            lhs_file = take_value(*tok, args, i);
            have_lhs = true;
        } else if (name == "--rhs-file") {
            rhs_file = take_value(*tok, args, i);
            have_rhs = true;
        } else if (name == "--grid") {
            parse_grid_option(take_value(*tok, args, i), grid);
        } else if (name == "--budget") {
            budget = parse_u64_arg(take_value(*tok, args, i), "--budget");
        } else {
            usage_error("unknown option: " + name);
        }
    }
    if (!have_lhs || !have_rhs)
        usage_error("--lhs-file and --rhs-file are required");
    if (!grid.any) usage_error("--grid is required");
    rep.domain_json = grid_domain_json(grid);

    auto p = parse_program_file(lhs_file, "--lhs-file");
    auto q = parse_program_file(rhs_file, "--rhs-file");
    auto c = saikyo::flow::classify(p, q, grid.d, budget.value_or(65536));
    uint64_t safe = c.size >= c.bad + c.unknown ? c.size - c.bad - c.unknown : 0;
    rep.status = c.bad ? "bad" : (c.unknown ? "unknown" : "safe");
    rep.method = "flow grid classification";
    rep.stat_num("grid_size", c.size);
    rep.stat_num("safe", safe);
    rep.stat_num("bad", c.bad);
    rep.stat_num("unknown", c.unknown);
    rep.stat_num("zdd_nodes", c.zdd.reachable({c.bad_root, c.unknown_root}));
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start)
                    .count();
    print_report(rep, g, ms);
    if (c.bad) return 1;
    if (c.unknown) return 3;
    return 0;
}

} // namespace saikyo_fp_cli
