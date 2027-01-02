#include "parameter_changes.h"

#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NUMBER_SIZE 64
#define MAX_NUMBER  1e300 // a larger one is damaged, and can read as infinite

namespace reallm
{

// Another plug-in can select a locale for REAPER where this is a comma.
static const char* GetDecimalSeparator()
{
    return localeconv()->decimal_point; // NOLINT(concurrency-mt-unsafe): REAPER calls this on its main thread
}

static void AppendNumber(double number, std::string* text)
{
    char digits[NUMBER_SIZE] = "";
    snprintf(digits, sizeof(digits), "%.17g", number); // enough to read back the same double
    const char* separator = GetDecimalSeparator();
    const char* fraction = strstr(digits, separator);
    if (!fraction)
    {
        *text += digits;
        return;
    }
    text->append(digits, fraction - digits);
    *text += '.';
    *text += fraction + strlen(separator);
}

void AppendParameterChange(const ParameterChange& change, std::string* text)
{
    char index[NUMBER_SIZE] = "";
    snprintf(index, sizeof(index), "%d:", change.parameterIndex);
    *text += index;
    AppendNumber(change.val1, text);
    *text += ':';
    AppendNumber(change.val2, text);
    *text += '|';
}

// Reads the number before the end character, and moves the position behind that. Returns false when the text is
// damaged.
static bool ReadNumber(const char** position, char end, double* number)
{
    int length = (int)strspn(*position, "+-.0123456789eE");
    if (length == 0 || length >= NUMBER_SIZE || (*position)[length] != end)
    {
        return false;
    }
    char digits[NUMBER_SIZE] = "";
    snprintf(digits, sizeof(digits), "%.*s", length, *position);
    *position += length + 1;

    char localDigits[2 * NUMBER_SIZE] = "";
    char* point = strchr(digits, '.');
    if (point)
    {
        *point = 0;
    }
    snprintf(
        localDigits,
        sizeof(localDigits),
        "%s%s%s",
        digits,
        point ? GetDecimalSeparator() : "",
        point ? point + 1 : ""
    );
    char* rest = nullptr;
    *number = strtod(localDigits, &rest);
    return *rest == 0 && fabs(*number) <= MAX_NUMBER;
}

static bool ReadIndex(const char** position, int* index)
{
    char* end = nullptr;
    long long number = strtoll(*position, &end, 10);
    if (end == *position || *end != ':' || number < INT_MIN || number > INT_MAX)
    {
        return false;
    }
    *index = (int)number;
    *position = end + 1;
    return true;
}

bool ReadParameterChange(const char** position, ParameterChange* change)
{
    return ReadIndex(position, &change->parameterIndex)
        && ReadNumber(position, ':', &change->val1)
        && ReadNumber(position, '|', &change->val2);
}
} // namespace reallm
