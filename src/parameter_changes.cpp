#include "parameter_changes.h"

#include <cstring>
#include <locale>
#include <sstream>

namespace reallm
{

// Streams, because printf and strtod use a decimal comma when another plug-in selects such a locale
// for REAPER.
std::string FormatParameterChanges(const std::vector<ParameterChange>& changes)
{
    if (changes.empty())
    {
        return "";
    }
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream.precision(17); // enough to read back the same double
    for (const ParameterChange& change : changes)
    {
        stream << change.parameterIndex << ':' << change.val1 << ':' << change.val2 << '|';
    }
    return stream.str();
}

std::vector<ParameterChange> ParseParameterChanges(const std::string& text)
{
    std::vector<ParameterChange> changes;
    std::istringstream stream(text);
    stream.imbue(std::locale::classic());
    ParameterChange change;
    char separators[4] = "";
    while (stream
           >> change.parameterIndex
           >> separators[0]
           >> change.val1
           >> separators[1]
           >> change.val2
           >> separators[2])
    {
        if (strcmp(separators, "::|") != 0)
        {
            break; // damaged
        }
        changes.push_back(change);
    }
    return changes;
}
} // namespace reallm
