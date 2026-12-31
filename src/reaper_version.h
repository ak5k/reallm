#pragma once

namespace reallm
{

// Turns the text of GetAppVersion(), such as "7.06/x64", into 706. Returns 0 for other text.
int ParseReaperVersion(const char* text);
} // namespace reallm
