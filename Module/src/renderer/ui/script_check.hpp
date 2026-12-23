#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace module::core::graphics::ui::script_check
{
enum class severity
{
    error,
    warning,
};

struct problem
{
    int line = 0;
    int column = 0;
    severity level = severity::error;
    std::string message;
};

struct report
{
    uint64_t tab = 0;
    uint64_t revision = 0;
    std::vector<problem> problems;
    std::string note;
};

void submit(uint64_t tab, uint64_t revision, std::string source);
std::shared_ptr<const report> latest();
uint64_t globals_version();
void set_known_globals(std::vector<std::string> names);
report check_now(const std::string& source);
}
