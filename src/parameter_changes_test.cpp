#include "parameter_changes.h"

#include <cfloat>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <locale.h>

using reallm::FormatParameterChanges;
using reallm::ParameterChange;
using reallm::ParseParameterChanges;

// The text is part of saved projects, so it must never change.
static void ExpectSavedFormat()
{
    std::vector<ParameterChange> changes = {{"fx", 3, 0.5, 0.125},
                                            {"fx", 12, 0.1, 1.0 / 3.0},
                                            {"fx", 0, 0.0, 1.0},
                                            {"fx", 1, 1e-7, 1e-300},
                                            {"fx", -1, -2.5, 1e20}};
    std::string text = "3:0.5:0.125|12:0.10000000000000001:0.33333333333333331|0:0:1|"
                       "1:9.9999999999999995e-08:1e-300|-1:-2.5:1e+20|";
    EXPECT_EQ(FormatParameterChanges(changes), text);

    std::vector<ParameterChange> parsed = ParseParameterChanges(text);
    ASSERT_EQ(parsed.size(), changes.size());
    for (int i = 0; i < (int)changes.size(); i++)
    {
        EXPECT_EQ(parsed[i].parameterIndex, changes[i].parameterIndex);
        EXPECT_EQ(parsed[i].val1, changes[i].val1);
        EXPECT_EQ(parsed[i].val2, changes[i].val2);
    }
}

TEST(ParameterChangesTest, SavedFormat)
{
    ExpectSavedFormat();
}

TEST(ParameterChangesTest, SavedFormatDoesNotDependOnTheDecimalSeparator)
{
    // NOLINTBEGIN(concurrency-mt-unsafe): the test has only one thread
    if (!setlocale(LC_ALL, "fi-FI") && !setlocale(LC_ALL, "fi_FI.UTF-8"))
        GTEST_SKIP() << "This system has no locale with a decimal comma.";
    ExpectSavedFormat();
    setlocale(LC_ALL, "C");
    // NOLINTEND(concurrency-mt-unsafe)
}

TEST(ParameterChangesTest, NoChangesHaveNoText)
{
    EXPECT_EQ(FormatParameterChanges({}), "");
    EXPECT_TRUE(ParseParameterChanges("").empty());
}

TEST(ParameterChangesTest, DamagedTextEnds)
{
    for (const char* text : {"|", ":", "1:0.5", "x:0.5:1|", "1:0,5:1|"})
        EXPECT_TRUE(ParseParameterChanges(text).empty()) << text;
    EXPECT_EQ(ParseParameterChanges("1:0.5:1|2:0.").size(), 1U);
}
