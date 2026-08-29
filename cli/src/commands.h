#pragma once

#include <string>
#include <vector>

namespace sunset::cli {

struct Context {
    std::string program_name;
    std::string templates_dir;
    std::string cwd;
};

int cmd_make   (const Context& ctx, const std::vector<std::string>& args);
int cmd_package(const Context& ctx, const std::vector<std::string>& args);
int cmd_run    (const Context& ctx, const std::vector<std::string>& args);
int cmd_version(const Context& ctx, const std::vector<std::string>& args);
int cmd_info   (const Context& ctx, const std::vector<std::string>& args);
int cmd_list   (const Context& ctx, const std::vector<std::string>& args);
int cmd_clean  (const Context& ctx, const std::vector<std::string>& args);
int cmd_check  (const Context& ctx, const std::vector<std::string>& args);

void print_help(const std::string& program_name);

}  // namespace sunset::cli
