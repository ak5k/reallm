#include "parameter_changes.h"

#include <gtest/gtest.h>
#include <locale.h>

#include <string>
#include <vector>

using reallm::AppendParameterChange;
using reallm::ParameterChange;
using reallm::ReadParameterChange;

static std::vector<ParameterChange> ReadAll(const std::string& text)
{
    std::vector<ParameterChange> changes;
    const char* position = text.c_str();
    ParameterChange change = {};
    while (ReadParameterChange(&position, &change))
    {
        changes.push_back(change);
    }
    return changes;
}

// The text is part of saved projects, so it must never change.
static void ExpectSavedFormat()
{
    std::vector<ParameterChange> changes = {
        { 3,  0.5,     0.125},
        {12,  0.1, 1.0 / 3.0},
        { 0,  0.0,       1.0},
        { 1, 1e-7,    1e-300},
        {-1, -2.5,      1e20},
    };
    std::string expected =
        "3:0.5:0.125|12:0.10000000000000001:0.33333333333333331|0:0:1|"
        "1:9.9999999999999995e-08:1e-300|-1:-2.5:1e+20|";
    std::string text;
    for (const ParameterChange& change : changes)
    {
        AppendParameterChange(change, &text);
    }
    EXPECT_EQ(text, expected);

    std::vector<ParameterChange> parsed = ReadAll(text);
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
    {
        GTEST_SKIP() << "This system has no locale with a decimal comma.";
    }
    ExpectSavedFormat();
    setlocale(LC_ALL, "C");
    // NOLINTEND(concurrency-mt-unsafe)
}

TEST(ParameterChangesTest, DamagedTextEnds)
{
    for (const char* text : {"", "|", ":", "1:0.5", "x:0.5:1|", "1:0,5:1|", "1:0.5:1", "1:--1:1|", "1:0.5|1:"})
    {
        EXPECT_TRUE(ReadAll(text).empty()) << text;
    }
    EXPECT_EQ(ReadAll("1:0.5:1|2:0.").size(), 1U);
}

// A damaged number must not become a change of another parameter, or a value that no parameter has.
TEST(ParameterChangesTest, NumbersOutOfRangeEnd)
{
    for (const char* text :
         {"1e20:0.5:1|", "1.5:0.5:1|", "1e2:0.5:1|", "-:0.5:1|", "99999999999:0.5:1|", "1:1e999:1|", "1:0.5:-1e999|"})
    {
        EXPECT_TRUE(ReadAll(text).empty()) << text;
    }
}
