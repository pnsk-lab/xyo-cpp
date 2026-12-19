#include "cli.hpp"

#include <cfenv>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(size_t(argc > 0 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    bool json = false;
    for (const auto& a : args) {
        if (a == "--json") {
            json = true;
            break;
        }
    }
    const std::string label = saikyo_fp_cli::command_label(args);

    std::fesetround(FE_TONEAREST);
    try {
        return saikyo_fp_cli::run_cli(args);
    } catch (const saikyo_fp_cli::CliError& e) {
        saikyo_fp_cli::print_error(json, label, e.kind, e.what());
        return 2;
    } catch (const std::invalid_argument& e) {
        saikyo_fp_cli::print_error(json, label, saikyo_fp_cli::CliError::Kind::input,
                                   e.what());
        return 2;
    } catch (const std::length_error& e) {
        saikyo_fp_cli::print_error(json, label, saikyo_fp_cli::CliError::Kind::input,
                                   e.what());
        return 2;
    } catch (const std::exception& e) {
        saikyo_fp_cli::print_error(json, label, saikyo_fp_cli::CliError::Kind::internal,
                                   e.what());
        return 2;
    } catch (...) {
        saikyo_fp_cli::print_error(json, label, saikyo_fp_cli::CliError::Kind::internal,
                                   "unknown error");
        return 2;
    }
}
