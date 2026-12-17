#include "network.h"

#include <vector>

#include <gtest/gtest.h>

typedef std::vector<std::vector<int>> Paths;

static Paths FindPaths(Network<int>* network, int fromNode, int toNode)
{
    Paths paths;
    network->findPaths(fromNode, toNode, &paths);
    return paths;
}

TEST(NetworkTest, UnconnectedNodesHaveNoPath)
{
    Network<int> network;
    network.addLink(1, 2);

    EXPECT_EQ(FindPaths(&network, 1, 3), Paths{});
    EXPECT_EQ(FindPaths(&network, 2, 1), Paths{});
}

TEST(NetworkTest, NodeHasPathToItself)
{
    Network<int> network;

    EXPECT_EQ(FindPaths(&network, 1, 1), (Paths{{1}}));
}

TEST(NetworkTest, SplitAndMergeReturnsAllPaths)
{
    Network<int> network;
    network.addLink(1, 2);
    network.addLink(1, 3);
    network.addLink(2, 4);
    network.addLink(3, 2);
    network.addLink(4, 5);

    EXPECT_EQ(FindPaths(&network, 1, 5), (Paths{{1, 2, 4, 5}, {1, 3, 2, 4, 5}}));
}

TEST(NetworkTest, DuplicateLinksGiveOnePath)
{
    Network<int> network;
    network.addLink(1, 2);
    network.addLink(1, 2);

    EXPECT_EQ(FindPaths(&network, 1, 2), (Paths{{1, 2}}));
}

TEST(NetworkTest, LoopsEnd)
{
    Network<int> network;
    network.addLink(1, 1);
    network.addLink(1, 2);
    network.addLink(2, 1);
    network.addLink(2, 3);

    EXPECT_EQ(FindPaths(&network, 1, 3), (Paths{{1, 2, 3}}));
}
