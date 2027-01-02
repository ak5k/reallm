#include "network.h"

#include <algorithm>
#include <vector>

#include <gtest/gtest.h>

using reallm::Network;
using reallm::NetworkPaths;

typedef std::vector<std::vector<int>> Paths;

static Paths FindPaths(Network* network, int fromNode, int toNode)
{
    NetworkPaths found;
    network->findPaths(fromNode, toNode, 1000, &found);

    Paths paths;
    int start = 0;
    for (int end : found.ends)
    {
        paths.emplace_back(found.nodes.begin() + start, found.nodes.begin() + end);
        start = end;
    }
    return paths;
}

static std::vector<int> SortBetween(Network* network, const std::vector<int>& inputs, const std::vector<int>& outputs)
{
    std::vector<int> sorted = {99}; // from an earlier call
    network->sortBetween(inputs, outputs, &sorted);
    return sorted;
}

TEST(NetworkTest, ResetRemovesTheLinks)
{
    Network network;
    network.reset(3);
    network.addLink(0, 1);
    network.addLink(1, 2);
    network.reset(4);
    network.addLink(0, 3);

    EXPECT_EQ(FindPaths(&network, 0, 2), Paths{});
    EXPECT_EQ(
        FindPaths(&network, 0, 3),
        (Paths{
            {0, 3}
    })
    );
}

TEST(NetworkTest, UnconnectedNodesHaveNoPath)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);

    EXPECT_EQ(FindPaths(&network, 1, 3), Paths{});
    EXPECT_EQ(FindPaths(&network, 2, 1), Paths{});
}

TEST(NetworkTest, NodeHasPathToItself)
{
    Network network;
    network.reset(6);

    EXPECT_EQ(FindPaths(&network, 1, 1), (Paths{{1}}));
}

TEST(NetworkTest, SplitAndMergeReturnsAllPaths)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);
    network.addLink(1, 3);
    network.addLink(2, 4);
    network.addLink(3, 2);
    network.addLink(4, 5);

    EXPECT_EQ(
        FindPaths(&network, 1, 5),
        (Paths{
            {1, 2, 4, 5},
            {1, 3, 2, 4, 5}
    })
    );
}

TEST(NetworkTest, DuplicateLinksGiveOnePath)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);
    network.addLink(1, 2);

    EXPECT_EQ(
        FindPaths(&network, 1, 2),
        (Paths{
            {1, 2}
    })
    );
}

TEST(NetworkTest, LoopsEnd)
{
    Network network;
    network.reset(6);
    network.addLink(1, 1);
    network.addLink(1, 2);
    network.addLink(2, 1);
    network.addLink(2, 3);

    EXPECT_EQ(
        FindPaths(&network, 1, 3),
        (Paths{
            {1, 2, 3}
    })
    );
}

TEST(NetworkTest, FindPathsStopsAtMaximum)
{
    Network network;
    network.reset(40);
    for (int from = 0; from < 40; from++)
    {
        for (int to = from + 1; to < 40; to++)
        {
            network.addLink(from, to);
        }
    }

    NetworkPaths paths;
    network.findPaths(0, 39, 10, &paths);
    EXPECT_EQ(paths.ends.size(), 10U);
}

// Without skipping them, 40 nodes have far too many dead ends to finish.
TEST(NetworkTest, FindPathsSkipsDeadEnds)
{
    Network network;
    network.reset(100);
    for (int from = 0; from < 40; from++)
    {
        for (int to = from + 1; to < 40; to++)
        {
            network.addLink(from, to);
        }
    }

    EXPECT_EQ(FindPaths(&network, 0, 99), Paths{});
}

// The buses lead to the output only through the source, so every path into them is a dead end.
TEST(NetworkTest, FindPathsEndsWhenManyBusesFeedBack)
{
    Network network;
    network.reset(14);
    for (int bus = 1; bus <= 12; bus++)
    {
        network.addLink(0, bus);
        for (int otherBus = 1; otherBus <= 12; otherBus++)
        {
            if (otherBus != bus)
            {
                network.addLink(bus, otherBus);
            }
        }
        network.addLink(bus, 0);
    }
    network.addLink(0, 13);

    EXPECT_EQ(
        FindPaths(&network, 0, 13),
        (Paths{
            {0, 13}
    })
    );
}

static void AddAllPaths(const std::vector<std::vector<bool>>& isLinked, int toNode, std::vector<int> path, Paths* paths)
{
    if (path.back() == toNode)
    {
        paths->push_back(path);
        return;
    }
    for (int next = 0; next < (int)isLinked.size(); next++)
    {
        if (!isLinked[path.back()][next] || std::find(path.begin(), path.end(), next) != path.end())
        {
            continue;
        }
        std::vector<int> longerPath = path;
        longerPath.push_back(next);
        AddAllPaths(isLinked, toNode, longerPath, paths);
    }
}

// Checks every network of four nodes, with loops, against a search that tries everything.
TEST(NetworkTest, FindPathsFindsEveryPathWithLoops)
{
    for (unsigned int linkBits = 0; linkBits < 4096; linkBits++)
    {
        Network network;
        network.reset(4);
        std::vector<std::vector<bool>> isLinked(4, std::vector<bool>(4, false));
        unsigned int bit = 0;
        for (int from = 0; from < 4; from++)
        {
            for (int to = 0; to < 4; to++)
            {
                if (from == to)
                {
                    continue;
                }
                if ((linkBits >> bit) & 1U)
                {
                    network.addLink(from, to);
                    isLinked[from][to] = true;
                }
                bit++;
            }
        }

        Paths expected;
        AddAllPaths(isLinked, 3, {0}, &expected);
        EXPECT_EQ(FindPaths(&network, 0, 3), expected) << "links " << linkBits;
    }
}

TEST(NetworkTest, SortSkipsNodesThatLeadToNoOutput)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);
    network.addLink(1, 3);
    network.addLink(4, 2);

    EXPECT_EQ(SortBetween(&network, {1}, {2}), (std::vector<int>{1, 2}));
    EXPECT_EQ(SortBetween(&network, {3}, {2}), std::vector<int>{});
}

TEST(NetworkTest, SortContinuesAfterAnOutput)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);
    network.addLink(2, 3);

    EXPECT_EQ(SortBetween(&network, {1}, {2, 3}), (std::vector<int>{1, 2, 3}));
}

TEST(NetworkTest, SortIncludesEveryNodeOfALoop)
{
    Network network;
    network.reset(6);
    network.addLink(1, 2);
    network.addLink(2, 1);
    network.addLink(1, 3);
    network.addLink(4, 2);

    std::vector<int> sorted = SortBetween(&network, {1, 4}, {3});
    EXPECT_EQ(sorted.front(), 4);
    std::sort(sorted.begin(), sorted.end());
    EXPECT_EQ(sorted, (std::vector<int>{1, 2, 3, 4}));
}

// Checks every network of five nodes without loops against the list of all its paths.
TEST(NetworkTest, SortMatchesAllPathsWithoutLoops)
{
    for (unsigned int linkBits = 0; linkBits < 1024; linkBits++)
    {
        Network network;
        network.reset(5);
        std::vector<std::vector<int>> linkedPairs;
        unsigned int bit = 0;
        for (int from = 0; from < 5; from++)
        {
            for (int to = from + 1; to < 5; to++, bit++)
            {
                if ((linkBits >> bit) & 1U)
                {
                    network.addLink(from, to);
                    linkedPairs.push_back({from, to});
                }
            }
        }

        std::vector<int> expected;
        for (int input : {0, 1})
        {
            for (int output : {3, 4})
            {
                for (const std::vector<int>& path : FindPaths(&network, input, output))
                {
                    expected.insert(expected.end(), path.begin(), path.end());
                }
            }
        }
        std::sort(expected.begin(), expected.end());
        expected.erase(std::unique(expected.begin(), expected.end()), expected.end());

        std::vector<int> sorted = SortBetween(&network, {0, 1}, {3, 4});
        for (const std::vector<int>& pair : linkedPairs)
        {
            auto from = std::find(sorted.begin(), sorted.end(), pair[0]);
            auto to = std::find(sorted.begin(), sorted.end(), pair[1]);
            if (from != sorted.end() && to != sorted.end())
            {
                EXPECT_LT(from - sorted.begin(), to - sorted.begin()) << "links " << linkBits;
            }
        }
        std::sort(sorted.begin(), sorted.end());
        EXPECT_EQ(sorted, expected) << "links " << linkBits;
    }
}
