#include "reaper_version.h"

#include <gtest/gtest.h>
#include <locale.h>

TEST(ReaperVersionTest, ReadsMajorAndMinorVersion)
{
    EXPECT_EQ(reallm::ParseReaperVersion("7.86/x64"), 786);
    EXPECT_EQ(reallm::ParseReaperVersion("7.06"), 706);
    EXPECT_EQ(reallm::ParseReaperVersion("6.12c/linux-x86_64"), 612);
    EXPECT_EQ(reallm::ParseReaperVersion("10.01+dev1231/macOS-arm64"), 1001);
}

TEST(ReaperVersionTest, OneDigitAfterTheDotMeansTens)
{
    EXPECT_EQ(reallm::ParseReaperVersion("7.0"), 700);
    EXPECT_EQ(reallm::ParseReaperVersion("6.2/x64"), 620);
}

TEST(ReaperVersionTest, OtherTextIsNoVersion)
{
    EXPECT_EQ(reallm::ParseReaperVersion(""), 0);
    EXPECT_EQ(reallm::ParseReaperVersion("unknown"), 0);
}

TEST(ReaperVersionTest, DoesNotDependOnTheDecimalSeparator)
{
    // NOLINTBEGIN(concurrency-mt-unsafe): the test has only one thread
    if (!setlocale(LC_NUMERIC, "fi-FI") && !setlocale(LC_NUMERIC, "fi_FI.UTF-8"))
    {
        GTEST_SKIP() << "This system has no locale with a decimal comma.";
    }
    int version = reallm::ParseReaperVersion("7.86/x64");
    setlocale(LC_NUMERIC, "C");
    // NOLINTEND(concurrency-mt-unsafe)
    EXPECT_EQ(version, 786);
}
