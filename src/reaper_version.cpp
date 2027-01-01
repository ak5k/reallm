#include "reaper_version.h"

#include <ctype.h>
#include <stdlib.h>

namespace reallm
{

int ParseReaperVersion(const char* text)
{
    char* rest = nullptr;
    int major = strtol(text, &rest, 10);
    if (rest[0] != '.' || !isdigit((unsigned char)rest[1]))
    {
        return 0;
    }
    int tens = rest[1] - '0';
    int ones = isdigit((unsigned char)rest[2]) ? rest[2] - '0' : 0;
    return (major * 100) + (tens * 10) + ones;
}
} // namespace reallm
