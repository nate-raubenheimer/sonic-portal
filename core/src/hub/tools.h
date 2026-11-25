// The tools the hub lists in tools/list. Internal to sp-core.
#pragma once
#include <span>
#include <string_view>

namespace sp::hub {

struct ToolDescription {
    std::string_view name;
    std::string_view title;
    std::string_view description;   // what the agent reads to use the tool, units included
    std::string_view input_schema;  // JSON: schemas/tools/<name>.input.json without its $schema, $id, title and description
    bool read_only = false;
};

// In tools/list order. A tool is listed only once the hub serves it, so the agent never calls a stub.
std::span<const ToolDescription> served_tools();

} // namespace sp::hub
