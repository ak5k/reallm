#pragma once

#include <vector>

namespace reallm
{

struct NetworkLink
{
    int node;
    int next; // the index of the next link of the same node, or -1
};

// The links of every node in one direction, in the order in which they were added.
class NetworkLinks
{
public:
    std::vector<int> firstLinks; // by node: the index in items, or -1
    std::vector<int> lastLinks;
    std::vector<NetworkLink> items;
};

// One path after another.
class NetworkPaths
{
public:
    std::vector<int> nodes;
    std::vector<int> ends; // behind the last node of each path
};

// Directed graph of the nodes 0, 1, 2 and so on. It keeps its memory when it is reset.
class Network
{
public:
    void reserve(int maxNodeCount, int maxLinkCount);
    void reset(int newNodeCount);
    void addLink(int fromNode, int toNode);

    // Returns the nodes that lead from an input to an output, each after all nodes that link to it.
    // A loop has no such order: there, the link that closes the loop is ignored.
    void sortBetween(const std::vector<int>& inputs, const std::vector<int>& outputs, std::vector<int>* sorted);

    // Appends paths between two nodes that visit no node twice, until there are maxPathCount. Their
    // number can double with every node, but the time only grows with the paths that are returned.
    void findPaths(int fromNode, int toNode, int maxPathCount, NetworkPaths* paths);

    NetworkLinks linksFrom;

private:
    void visit(int node, int toNode, size_t leadingStart, int maxPathCount, NetworkPaths* paths);

    NetworkLinks linksTo;
    int nodeCount{0};
    std::vector<int> path;
    std::vector<char> flags; // a flag for every node, for several purposes one after another
};
} // namespace reallm
