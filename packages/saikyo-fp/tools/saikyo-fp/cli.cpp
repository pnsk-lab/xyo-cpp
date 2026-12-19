#include "cli.hpp"
#include "json.hpp"

#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <sstream>

namespace saikyo_fp_cli {

void Report::stat_num(std::string key, uint64_t v) {
    std::string s = std::to_string(v);
    text(key, s);
    stats_fields.push_back(JField{key, s});
}
void Report::stat_int(std::string key, int64_t v) {
    std::string s = std::to_string(v);
    text(key, s);
    stats_fields.push_back(JField{key, s});
}
void Report::stat_bool(std::string key, bool v) {
    text(key, v ? "true" : "false");
    stats_fields.push_back(JField{key, jbool(v)});
}
void Report::stat_str(std::string key, const std::string& v) {
    text(key, v);
    stats_fields.push_back(JField{key, jstr(v)});
}
void Report::stat_raw(std::string key, std::string text_value, std::string json_value) {
    text(key, text_value);
    stats_fields.push_back(JField{key, std::move(json_value)});
}
std::string Report::stats_json() const {
    return jobj(stats_fields);
}

std::optional<OptToken> parse_option_token(const std::string& s) {
    if (s.size() < 2 || s[0] != '-' || s[1] != '-') return std::nullopt;
    size_t eq = s.find('=');
    OptToken t;
    if (eq == std::string::npos) {
        t.name = s;
    } else {
        t.name = s.substr(0, eq);
        t.value = s.substr(eq + 1);
    }
    return t;
}

std::string take_value(const OptToken& tok, const std::vector<std::string>& args,
                       size_t& i) {
    if (tok.value) return *tok.value;
    if (i + 1 >= args.size()) usage_error("missing value for " + tok.name);
    ++i;
    return args[i];
}

bool consume_global(const OptToken& tok, GlobalOptions& g,
                    const std::vector<std::string>&, size_t&) {
    if (tok.name == "--json") {
        if (tok.value) usage_error("--json takes no value");
        g.json = true;
        return true;
    }
    if (tok.name == "--time") {
        if (tok.value) usage_error("--time takes no value");
        g.time = true;
        return true;
    }
    if (tok.name == "--quiet") {
        if (tok.value) usage_error("--quiet takes no value");
        g.quiet = true;
        return true;
    }
    return false;
}

uint64_t parse_u64_arg(std::string_view s, const std::string& what) {
    if (s.empty()) usage_error("empty integer for " + what);
    uint64_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || p != s.data() + s.size())
        usage_error("invalid unsigned integer for " + what + ": " + std::string(s));
    return v;
}
int64_t parse_i64_arg(std::string_view s, const std::string& what) {
    if (s.empty()) usage_error("empty integer for " + what);
    int64_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || p != s.data() + s.size())
        usage_error("invalid integer for " + what + ": " + std::string(s));
    return v;
}
unsigned parse_u32_arg(std::string_view s, const std::string& what) {
    uint64_t v = parse_u64_arg(s, what);
    if (v > UINT_MAX) usage_error("integer out of range for " + what + ": " + std::string(s));
    return unsigned(v);
}
int parse_i32_arg(std::string_view s, const std::string& what) {
    int64_t v = parse_i64_arg(s, what);
    if (v < INT_MIN || v > INT_MAX)
        usage_error("integer out of range for " + what + ": " + std::string(s));
    return int(v);
}

static std::vector<std::string> split_char(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        if (p == std::string_view::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

static int var_index(char v, const std::string& what) {
    size_t i = std::string_view("xyzw").find(v);
    if (i == std::string_view::npos)
        usage_error(std::string("unknown variable for ") + what + ": " + v);
    return int(i);
}

void parse_grid_option(const std::string& value, GridSpec& spec) {
    size_t eq = value.find('=');
    if (eq != 1 || value.size() < 3)
        usage_error("invalid --grid syntax (expected VAR=LO:HI:Q): " + value);
    int idx = var_index(value[0], "--grid");
    auto parts = split_char(std::string_view(value).substr(eq + 1), ':');
    if (parts.size() != 3)
        usage_error("invalid --grid syntax (expected VAR=LO:HI:Q): " + value);
    int64_t lo = parse_i64_arg(parts[0], "--grid lo");
    int64_t hi = parse_i64_arg(parts[1], "--grid hi");
    int q = parse_i32_arg(parts[2], "--grid q");
    if (spec.specified[size_t(idx)])
        usage_error(std::string("duplicate --grid for variable ") + value[0]);
    auto next = spec.d;
    next[size_t(idx)] = saikyo::Grid{lo, hi, q};
    try {
        saikyo::validate(next);
    } catch (const std::invalid_argument& e) {
        throw CliError(CliError::Kind::input, std::string("invalid --grid: ") + e.what());
    }
    spec.d = next;
    spec.specified[size_t(idx)] = true;
    spec.any = true;
}

void parse_int_option(const std::string& value, IntSpec& spec) {
    size_t eq = value.find('=');
    if (eq != 1 || value.size() < 3)
        usage_error("invalid --int syntax (expected VAR=LO:HI[:RES:MOD]): " + value);
    int idx = var_index(value[0], "--int");
    auto parts = split_char(std::string_view(value).substr(eq + 1), ':');
    if (parts.size() != 2 && parts.size() != 4)
        usage_error("invalid --int syntax (expected VAR=LO:HI[:RES:MOD]): " + value);
    int64_t lo = parse_i64_arg(parts[0], "--int lo");
    int64_t hi = parse_i64_arg(parts[1], "--int hi");
    int64_t res = 0, mod = 1;
    if (parts.size() == 4) {
        res = parse_i64_arg(parts[2], "--int residue");
        mod = parse_i64_arg(parts[3], "--int modulus");
    }
    if (spec.specified[size_t(idx)])
        usage_error(std::string("duplicate --int for variable ") + value[0]);
    try {
        spec.d[size_t(idx)] = saikyo::analysis::box(
            saikyo::I(lo), saikyo::I(hi), saikyo::I(res), saikyo::I(mod));
    } catch (const std::invalid_argument& e) {
        throw CliError(CliError::Kind::input, std::string("invalid --int: ") + e.what());
    }
    spec.specified[size_t(idx)] = true;
    spec.any = true;
}

void parse_point_option(const std::string& value, Point& point) {
    auto parts = split_char(value, ',');
    if (parts.empty()) usage_error("empty --eval point");
    for (const auto& part : parts) {
        size_t eq = part.find('=');
        if (eq != 1 || part.size() < 3)
            usage_error("invalid --eval syntax (expected x=INT,y=INT,...): " + part);
        int idx = var_index(part[0], "--eval");
        int64_t v = parse_i64_arg(part.substr(eq + 1), "--eval value");
        constexpr int64_t lim = int64_t(1) << 53;
        if (v < -lim || v > lim)
            usage_error("--eval value outside exact integer range: " + part);
        if (point.specified[size_t(idx)])
            usage_error(std::string("duplicate --eval variable ") + part[0]);
        point.v[size_t(idx)] = double(v);
        point.specified[size_t(idx)] = true;
        point.any = true;
    }
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CliError(CliError::Kind::io, "cannot open file: " + path);
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) throw CliError(CliError::Kind::io, "cannot read file: " + path);
    return ss.str();
}

std::string hex64(uint64_t v) {
    char buf[16];
    auto [p, ec] = std::to_chars(buf, buf + 16, v, 16);
    (void)ec;
    std::string s = "0x";
    s.append(size_t(16 - (p - buf)), '0');
    s.append(buf, p);
    return s;
}

std::string dec_i128(saikyo::I v) {
    bool neg = v < 0;
    unsigned __int128 u = neg
        ? (unsigned __int128)(-(v + 1)) + 1
        : (unsigned __int128)v;
    char buf[64];
    size_t n = 0;
    do {
        buf[n++] = char('0' + unsigned(u % 10));
        u /= 10;
    } while (u);
    if (neg) buf[n++] = '-';
    std::string out;
    out.reserve(n);
    for (size_t i = n; i; --i) out.push_back(buf[i - 1]);
    return out;
}

std::string json_i128(saikyo::I v) {
    saikyo::I lim = saikyo::I(1) << 53;
    if (v >= -lim && v <= lim) return dec_i128(v);
    return jstr(dec_i128(v));
}

std::string format_double(double v) {
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss.precision(17);
    ss << v;
    return ss.str();
}

static bool exact_int_value(double v, int64_t& out) {
    constexpr int64_t lim = int64_t(1) << 53;
    if (!std::isfinite(v) || std::trunc(v) != v) return false;
    if (v < -double(lim) || v > double(lim)) return false;
    out = int64_t(v);
    return true;
}

std::string format_exact_number(double v) {
    int64_t i = 0;
    if (exact_int_value(v, i)) return std::to_string(i);
    return format_double(v);
}

std::string json_exact_number(double v) {
    int64_t i = 0;
    if (exact_int_value(v, i)) return jint(i);
    return jstr(format_double(v));
}

const char* proof_status_name(saikyo::Proof::Status s) {
    switch (s) {
    case saikyo::Proof::proved: return "proved";
    case saikyo::Proof::disproved: return "disproved";
    case saikyo::Proof::unknown: return "unknown";
    }
    return "unknown";
}

int exit_code_for_proof(saikyo::Proof::Status s) {
    if (s == saikyo::Proof::proved) return 0;
    if (s == saikyo::Proof::disproved) return 1;
    return 3;
}

std::string upper_status(const std::string& s) {
    if (s == "proved") return "PROVED";
    if (s == "disproved") return "DISPROVED";
    if (s == "unknown") return "UNKNOWN";
    if (s == "improved") return "IMPROVED";
    if (s == "no_improvement") return "NO_IMPROVEMENT";
    if (s == "safe") return "SAFE";
    if (s == "bad") return "BAD";
    if (s == "complete") return "COMPLETE";
    if (s == "incomplete") return "INCOMPLETE";
    if (s == "error") return "ERROR";
    return s;
}

const char* error_kind_name(CliError::Kind k) {
    switch (k) {
    case CliError::Kind::usage: return "usage";
    case CliError::Kind::input: return "input";
    case CliError::Kind::io: return "io";
    case CliError::Kind::internal: return "internal";
    }
    return "internal";
}

std::string grid_vars_json(const GridSpec& spec) {
    std::vector<JField> fields;
    for (unsigned i = 0; i < saikyo::vars; ++i) {
        const auto& g = spec.d[i];
        fields.push_back({std::string(1, "xyzw"[i]),
                          jobj({{"lo", jint(g.lo)},
                                {"hi", jint(g.hi)},
                                {"q", jint(g.q)}})});
    }
    return jobj(fields);
}

std::string int_vars_json(const IntSpec& spec) {
    std::vector<JField> fields;
    for (unsigned i = 0; i < saikyo::vars; ++i) {
        const auto& d = spec.d[i];
        fields.push_back({std::string(1, "xyzw"[i]),
                          jobj({{"lo", json_i128(d.range.lo)},
                                {"hi", json_i128(d.range.hi)},
                                {"residue", json_i128(d.congruence.residue)},
                                {"modulus", json_i128(d.congruence.modulus)}})});
    }
    return jobj(fields);
}

std::string grid_domain_json(const GridSpec& spec) {
    return jobj({{"kind", jstr("dyadic")}, {"vars", grid_vars_json(spec)}});
}
std::string int_domain_json(const IntSpec& spec) {
    return jobj({{"kind", jstr("int")}, {"vars", int_vars_json(spec)}});
}
std::string full_fp_domain_json(bool finite) {
    return jobj({{"kind", jstr("all-binary64")}, {"finite", jbool(finite)}});
}

std::string domain_fact_text(const saikyo::analysis::DomainFact& d) {
    if (d.empty) return "empty";
    return dec_i128(d.range.lo) + ":" + dec_i128(d.range.hi) + ":" +
           dec_i128(d.congruence.residue) + ":" + dec_i128(d.congruence.modulus);
}

void append_witness(Report& rep, const saikyo::Input& in,
                    std::optional<saikyo::U> lhs, std::optional<saikyo::U> rhs) {
    std::string line;
    std::vector<JField> fields;
    for (unsigned i = 0; i < saikyo::vars; ++i) {
        std::string k(1, "xyzw"[i]);
        std::string v = hex64(in[i]);
        if (!line.empty()) line += " ";
        line += k + "=" + v;
        fields.push_back({k, jstr(v)});
    }
    if (lhs) {
        std::string v = hex64(*lhs);
        line += " lhs=" + v;
        fields.push_back({"lhs", jstr(v)});
    }
    if (rhs) {
        std::string v = hex64(*rhs);
        line += " rhs=" + v;
        fields.push_back({"rhs", jstr(v)});
    }
    rep.text("witness", line);
    rep.witness_json = jobj(fields);
}

void print_report(const Report& rep, const GlobalOptions& g, double elapsed_ms) {
    if (g.json) {
        std::vector<JField> fields{
            {"schema", jstr("saikyo-fp.cli.v1")},
            {"command", jstr(rep.command)},
            {"status", jstr(rep.status)},
            {"method", jstr(rep.method)},
            {"reason", jstr(rep.reason)},
            {"domain", rep.domain_json},
            {"stats", rep.stats_json()},
            {"witness", rep.witness_json},
            {"result", rep.result_json},
        };
        if (g.time) fields.push_back({"time_ms", format_double(elapsed_ms)});
        std::cout << jobj(fields) << '\n';
        return;
    }
    std::cout << "status: " << upper_status(rep.status) << '\n';
    if (!g.quiet) {
        if (!rep.method.empty()) std::cout << "method: " << rep.method << '\n';
        if (!rep.reason.empty()) std::cout << "reason: " << rep.reason << '\n';
        for (const auto& l : rep.lines) std::cout << l << '\n';
    }
    if (g.time) std::cout << "elapsed_ms: " << format_double(elapsed_ms) << '\n';
}

void print_error(bool json, const std::string& command, CliError::Kind kind,
                 const std::string& message) {
    if (json) {
        std::string err = jobj({{"kind", jstr(error_kind_name(kind))},
                                {"message", jstr(message)}});
        std::cout << jobj({{"schema", jstr("saikyo-fp.cli.v1")},
                           {"command", jstr(command)},
                           {"status", jstr("error")},
                           {"method", jstr("")},
                           {"reason", jstr(message)},
                           {"domain", jnull()},
                           {"stats", "{}"},
                           {"witness", jnull()},
                           {"result", jnull()},
                           {"error", err}})
                  << '\n';
    }
    std::cerr << "error: " << message << '\n';
}

struct UsageEntry {
    const char* group;
    const char* command;
    const char* usage;
};

static const UsageEntry kUsage[] = {
    {"expr", "prove",
     "usage: saikyo-fp expr prove --lhs EXPR --rhs EXPR\n"
     "       (--grid VAR=LO:HI:Q ... | --int VAR=LO:HI[:RES:MOD] ... | --full-fp)\n"
     "       [--budget N] [--max-regions N] [--passes N] [--sat-budget N]\n"
     "       [--finite] [--sat-only] [--json] [--time] [--quiet]\n"},
    {"expr", "optimize",
     "usage: saikyo-fp expr optimize --expr EXPR (--grid ... | --int ...)\n"
     "       [--budget N] [--passes N] [--sat-budget N] [--json] [--time]\n"},
    {"expr", "guard",
     "usage: saikyo-fp expr guard --lhs EXPR --rhs EXPR --int ...\n"
     "       [--max-regions N] [--depth N] [--residue-bits N] [--sat-budget N]\n"
     "       [--json] [--time] [--quiet]\n"},
    {"expr", "classify",
     "usage: saikyo-fp expr classify --lhs EXPR --rhs EXPR --grid ...\n"
     "       [--json] [--time] [--quiet]\n"},
    {"expr", "emit",
     "usage: saikyo-fp expr emit --lhs EXPR --rhs EXPR --grid ... [--output FILE]\n"
     "       [--time]\n"},
    {"program", "prove",
     "usage: saikyo-fp program prove --lhs-file A.sai --rhs-file B.sai --grid ...\n"
     "       [--regions N] [--steps N] [--nodes N] [--unroll N]\n"
     "       [--json] [--time] [--quiet]\n"},
    {"program", "classify",
     "usage: saikyo-fp program classify --lhs-file A.sai --rhs-file B.sai --grid ...\n"
     "       [--budget N] [--json] [--time] [--quiet]\n"},
    {"loop", "analyze",
     "usage: saikyo-fp loop analyze FILE\n"
     "       --method auto|closed|recurrence|polynomial|piecewise\n"
     "       [--grid ...] [--int ...] [--budget N] [--intervals N] [--phases N]\n"
     "       [--discover-degree N] [--eval x=INT,y=INT,...] [--json] [--time]\n"},
    {"loop", "partition",
     "usage: saikyo-fp loop partition FILE --int ...\n"
     "       [--boxes N] [--intervals N] [--phases N] [--json] [--time]\n"},
};

static const char* kGlobalHelp = R"(usage: saikyo-fp <group> <command> [options]
       saikyo-fp help [group [command]]
       saikyo-fp version

commands:
  expr prove      式の等価性を証明する
  expr optimize   式の書き換え候補を探索し証明する
  expr guard      実行時ガードを推論する
  expr classify   dyadic grid を SAFE/BAD に分類する
  expr emit       証明済み式の C++ ガード/本体を出力する
  program prove   2 つの .sai プログラムの等価性を証明する
  program classify プログラム入力を分類する
  loop analyze    ループの closed/recurrence/polynomial/piecewise 証明
  loop partition  piecewise の入力分割証明

domain:
  --grid VAR=LO:HI:Q   dyadic grid (value = k * 2^Q)
  --int VAR=LO:HI[:RES:MOD]  integer range + congruence
  unspecified variables default to 0; at least one domain option is required

exit codes: 0 proved/ok, 1 disproved/bad, 2 error, 3 unknown/incomplete
common options: --json, --time, --quiet, --help
)";

void print_help() {
    std::cout << kGlobalHelp;
}

void print_command_help(const char* group, const char* command) {
    if (group && command) {
        for (const auto& e : kUsage) {
            if (std::string_view(e.group) == group &&
                std::string_view(e.command) == command) {
                std::cout << e.usage;
                return;
            }
        }
    } else if (group) {
        bool found = false;
        for (const auto& e : kUsage) {
            if (std::string_view(e.group) == group) {
                std::cout << e.usage;
                found = true;
            }
        }
        if (found) return;
    }
    print_help();
}

std::string command_label(const std::vector<std::string>& args) {
    if (args.empty()) return "";
    if (args.size() >= 2 &&
        (args[0] == "expr" || args[0] == "program" || args[0] == "loop"))
        return args[0] + "." + args[1];
    return args[0];
}

int run_cli(const std::vector<std::string>& args) {
    if (args.empty()) {
        print_help();
        return 0;
    }
    const std::string& first = args[0];
    if (first == "help" || first == "--help" || first == "-h") {
        if (args.size() >= 3) print_command_help(args[1].c_str(), args[2].c_str());
        else if (args.size() == 2) print_command_help(args[1].c_str(), nullptr);
        else print_help();
        return 0;
    }
    if (first == "version" || first == "--version") {
        std::cout << "saikyo-fp " << SAIKYO_FP_VERSION << '\n';
        return 0;
    }
    if (args.size() < 2) usage_error("missing command");
    const std::string& group = args[0];
    const std::string& command = args[1];
    std::vector<std::string> rest(args.begin() + 2, args.end());
    if (group == "expr") {
        if (command == "prove") return cmd_expr_prove(rest);
        if (command == "optimize") return cmd_expr_optimize(rest);
        if (command == "guard") return cmd_expr_guard(rest);
        if (command == "classify") return cmd_expr_classify(rest);
        if (command == "emit") return cmd_expr_emit(rest);
    } else if (group == "program") {
        if (command == "prove") return cmd_program_prove(rest);
        if (command == "classify") return cmd_program_classify(rest);
    } else if (group == "loop") {
        if (command == "analyze") return cmd_loop_analyze(rest);
        if (command == "partition") return cmd_loop_partition(rest);
    }
    usage_error("unknown command: " + group + " " + command);
}

} // namespace saikyo_fp_cli
