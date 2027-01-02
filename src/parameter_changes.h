#pragma once

#include <string>

namespace reallm
{

struct ParameterChange
{
    int parameterIndex;
    double val1;
    double val2;
};

// Projects save the changes as the text "index:val1:val2|...".
void AppendParameterChange(const ParameterChange& change, std::string* text);

// Reads the next change, and moves the position behind it. Returns false at the end, or when the text is damaged.
bool ReadParameterChange(const char** position, ParameterChange* change);
} // namespace reallm
