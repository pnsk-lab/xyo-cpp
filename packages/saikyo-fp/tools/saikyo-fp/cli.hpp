#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json.hpp"
#include "analysis.hpp"
#include "closed.hpp"
#include "codegen.hpp"
#include "engine.hpp"
#include "flow.hpp"
#include "fp_proof.hpp"
#include "invariants.hpp"
#include "piecewise.hpp"
#include "recurrence.hpp"
#include "saikyo_api.hpp"
#include "saturation.hpp"

namespace saikyo_fp_cli {

#ifndef SAIKYO_FP_VERSION
#define SAIKYO_FP_VERSION "0.0.0"
#endif

struct CliError : std::runtime_error {
    enum class Kind { usage, input, io, internal };
    Kind kind;
    CliError(Kind k, std::string msg)
        : std::runtime_error(std::move(msg)), kind(k) {}
};

[[noreturn]] inline void usage_error(std::string m) {
    throw CliError(CliError::Kind::usage, std::move(m));
}
[[noreturn]] inline void input_error(std::string m) {
    throw CliError(CliError::Kind::input, std::move(m));
}
[[noreturn]] inline void io_error(std::string m) {
    throw CliError(CliError::Kind::io, std::move(m));
}

struct GlobalOptions {
    bool json = false;
    bool time = false;
    bool quiet = false;
};

struct OptToken {
    std::string name;
    std::optional<std::string> value;
};

struct GridSpec {
    std::array<saikyo::Grid, saikyo::vars> d{};
    std::array<bool, saikyo::vars> specified{};
    bool any = false;
    GridSpec() {
        for (auto& g : d) g = saikyo::Grid{0, 0, 0};
    }
};

struct IntSpec {
    std::array<saikyo::analysis::DomainFact, saikyo::vars> d{};
    std::array<bool, saikyo::vars> specified{};
    bool any = false;
    IntSpec() {
        for (auto& x : d) x = saikyo::analysis::box(0, 0);
    }
};

struct Point {
    std::array<double, saikyo::vars> v{0.0, 0.0, 0.0, 0.0};
    std::array<bool, saikyo::vars> specified{};
    bool any = false;
};

struct Report {
    std::string command;
    std::string status;
    std::string method;
    std::string reason;
    std::string domain_json = "null";
    std::string witness_json = "null";
    std::string result_json = "null";
    std::vector<std::string> lines;
    std::vector<JField> stats_fields;

    void text(std::string key, std::string value) {
        lines.push_back(std::move(key) + ": " + std::move(value));
    }
    void stat_num(std::string key, uint64_t v);
    void stat_int(std::string key, int64_t v);
    void stat_bool(std::string key, bool v);
    void stat_str(std::string key, const std::string& v);
    void stat_raw(std::string key, std::string text, std::string json);
    std::string stats_json() const;
};

// --- common helpers -------------------------------------------------------
std::optional<OptToken> parse_option_token(const std::string& s);
std::string take_value(const OptToken& tok, const std::vector<std::string>& args,
                       size_t& i);
bool consume_global(const OptToken& tok, GlobalOptions& g,
                    const std::vector<std::string>& args, size_t& i);
uint64_t parse_u64_arg(std::string_view s, const std::string& what);
int64_t parse_i64_arg(std::string_view s, const std::string& what);
unsigned parse_u32_arg(std::string_view s, const std::string& what);
int parse_i32_arg(std::string_view s, const std::string& what);

void parse_grid_option(const std::string& value, GridSpec& spec);
void parse_int_option(const std::string& value, IntSpec& spec);
void parse_point_option(const std::string& value, Point& point);

std::string read_file(const std::string& path);

std::string hex64(uint64_t v);
std::string dec_i128(saikyo::I v);
std::string json_i128(saikyo::I v);
std::string format_double(double v);
std::string format_exact_number(double v);
std::string json_exact_number(double v);

const char* proof_status_name(saikyo::Proof::Status s);
int exit_code_for_proof(saikyo::Proof::Status s);
std::string upper_status(const std::string& s);
const char* error_kind_name(CliError::Kind k);

std::string grid_vars_json(const GridSpec& spec);
std::string int_vars_json(const IntSpec& spec);
std::string grid_domain_json(const GridSpec& spec);
std::string int_domain_json(const IntSpec& spec);
std::string full_fp_domain_json(bool finite);
std::string domain_fact_text(const saikyo::analysis::DomainFact& d);

void append_witness(Report& rep, const saikyo::Input& in,
                    std::optional<saikyo::U> lhs = {},
                    std::optional<saikyo::U> rhs = {});

void print_report(const Report& rep, const GlobalOptions& g, double elapsed_ms);
void print_error(bool json, const std::string& command, CliError::Kind kind,
                 const std::string& message);
void print_help();
void print_command_help(const char* group, const char* command);
std::string command_label(const std::vector<std::string>& args);

int run_cli(const std::vector<std::string>& args);

// --- command entry points ------------------------------------------------
int cmd_expr_prove(const std::vector<std::string>& args);
int cmd_expr_optimize(const std::vector<std::string>& args);
int cmd_expr_guard(const std::vector<std::string>& args);
int cmd_expr_classify(const std::vector<std::string>& args);
int cmd_expr_emit(const std::vector<std::string>& args);
int cmd_program_prove(const std::vector<std::string>& args);
int cmd_program_classify(const std::vector<std::string>& args);
int cmd_loop_analyze(const std::vector<std::string>& args);
int cmd_loop_partition(const std::vector<std::string>& args);

} // namespace saikyo_fp_cli
