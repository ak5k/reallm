#pragma once

#include <string>
#include <vector>

namespace reallm
{

class ParameterChange
{
public:
    std::string fxName;
    int parameterIndex{0};
    double val1{0.0};
    double val2{0.0};
};

// Turns the changes, without their fx names, into the text "index:val1:val2|..." that projects
// save.
std::string FormatParameterChanges(const std::vector<ParameterChange>& changes);

std::vector<ParameterChange> ParseParameterChanges(const std::string& text);
} // namespace reallm
