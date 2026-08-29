#include "commands.h"

#include <filesystem>
#include <iostream>
#include <string>

#include <spdlog/spdlog.h>

#ifndef SUNSET_TEMPLATES_DIR
#  define SUNSET_TEMPLATES_DIR "templates"
#endif

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    sunset::cli::Context ctx;
    ctx.program_name  = (argc > 0 && argv[0]) ? argv[0] : "sunset-gal";
    ctx.templates_dir = SUNSET_TEMPLATES_DIR;
    ctx.cwd           = fs::current_path().string();

    if (argc < 2) {
        sunset::cli::print_help(ctx.program_name);
        return 0;
    }

    const std::string sub = argv[1];
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc - 2));
    for (int i = 2; i < argc; ++i) args.emplace_back(argv[i]);

    if      (sub == "make" || sub == "init")
                               return sunset::cli::cmd_make(ctx, args);
    else if (sub == "build") {
        spdlog::warn("'build' is deprecated — forwarded to 'package' "
                     "(assets.rpa replaces the legacy assets.vpk).");
        return sunset::cli::cmd_package(ctx, args);
    }
    else if (sub == "package") return sunset::cli::cmd_package(ctx, args);
    else if (sub == "run")     return sunset::cli::cmd_run(ctx, args);
    else if (sub == "info")    return sunset::cli::cmd_info(ctx, args);
    else if (sub == "list")    return sunset::cli::cmd_list(ctx, args);
    else if (sub == "clean")   return sunset::cli::cmd_clean(ctx, args);
    else if (sub == "check")   return sunset::cli::cmd_check(ctx, args);
    else if (sub == "version" || sub == "-v" || sub == "--version") {
        return sunset::cli::cmd_version(ctx, args);
    }
    else if (sub == "help" || sub == "--help" || sub == "-h") {
        sunset::cli::print_help(ctx.program_name);
        return 0;
    } else {
        std::cerr << "Unknown command: " << sub << "\n";
        sunset::cli::print_help(ctx.program_name);
        return 1;
    }
}
