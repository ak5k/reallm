#include "network.h"

#include <algorithm>

// Only paths past dead ends in loops need more than two
#define RESERVED_FLAG_LISTS 16

namespace reallm
{

static void ResetLinks(int nodeCount, NetworkLinks* links)
{
    links->firstLinks.assign(nodeCount, -1);
    links->lastLinks.assign(nodeCount, -1);
    links->items.clear();
}

static void AppendLink(int owner, int target, NetworkLinks* links)
{
    int index = (int)links->items.size();
    links->items.push_back({target, -1});
    if (links->firstLinks[owner] < 0)
    {
        links->firstLinks[owner] = index;
    }
    else
    {
        links->items[links->lastLinks[owner]].next = index;
    }
    links->lastLinks[owner] = index;
}

// Appends the nodes that can be reached and have no flag yet, each after all nodes that it links to, and sets their
// flags.
static void Collect(int node, const NetworkLinks& links, char* flags, std::vector<int>* nodes)
{
    if (flags[node])
    {
        return;
    }
    flags[node] = 1;
    for (int i = links.firstLinks[node]; i >= 0; i = links.items[i].next)
    {
        Collect(links.items[i].node, links, flags, nodes);
    }
    if (nodes)
    {
        nodes->push_back(node);
    }
}

void Network::reserve(int maxNodeCount, int maxLinkCount)
{
    for (NetworkLinks* links : {&linksFrom, &linksTo})
    {
        links->firstLinks.reserve(maxNodeCount);
        links->lastLinks.reserve(maxNodeCount);
        links->items.reserve(maxLinkCount);
    }
    path.reserve(maxNodeCount);
    flags.reserve((size_t)maxNodeCount * RESERVED_FLAG_LISTS);
}

void Network::reset(int newNodeCount)
{
    nodeCount = newNodeCount;
    ResetLinks(nodeCount, &linksFrom);
    ResetLinks(nodeCount, &linksTo);
}

void Network::addLink(int fromNode, int toNode)
{
    for (int i = linksFrom.firstLinks[fromNode]; i >= 0; i = linksFrom.items[i].next)
    {
        if (linksFrom.items[i].node == toNode)
        {
            return;
        }
    }
    AppendLink(fromNode, toNode, &linksFrom);
    AppendLink(toNode, fromNode, &linksTo);
}

void Network::sortBetween(const std::vector<int>& inputs, const std::vector<int>& outputs, std::vector<int>* sorted)
{
    flags.assign((size_t)nodeCount * 2, 0);
    char* leadsToOutput = flags.data();
    char* isVisited = flags.data() + nodeCount;
    for (int output : outputs)
    {
        Collect(output, linksTo, leadsToOutput, nullptr);
    }
    sorted->clear();
    for (int input : inputs)
    {
        Collect(input, linksFrom, isVisited, sorted);
    }

    int count = 0;
    for (int node : *sorted)
    {
        if (leadsToOutput[node])
        {
            (*sorted)[count++] = node;
        }
    }
    sorted->resize(count);
    std::reverse(sorted->begin(), sorted->end());
}

void Network::findPaths(int fromNode, int toNode, int maxPathCount, NetworkPaths* paths)
{
    flags.assign(nodeCount, 0);
    Collect(toNode, linksTo, flags.data(), nullptr);

    path.clear();
    if (flags[fromNode] && (int)paths->ends.size() < maxPathCount)
    {
        visit(fromNode, toNode, 0, maxPathCount, paths);
    }
}

// From leadingStart on, flags tells which nodes lead to the last one.
void Network::visit(int node, int toNode, size_t leadingStart, int maxPathCount, NetworkPaths* paths)
{
    path.push_back(node);
    if (node == toNode)
    {
        paths->nodes.insert(paths->nodes.end(), path.begin(), path.end());
        paths->ends.push_back((int)paths->nodes.size());
        path.pop_back();
        return;
    }

    // Only a loop has dead ends: nodes that lead to the end only through a node in the path.
    // After the first one, skip the others, since their number grows with the factorial.
    size_t ownStart = flags.size();
    for (int i = linksFrom.firstLinks[node]; i >= 0 && (int)paths->ends.size() < maxPathCount;
         i = linksFrom.items[i].next)
    {
        int next = linksFrom.items[i].node;
        if (!flags[leadingStart + next] || std::find(path.begin(), path.end(), next) != path.end())
        {
            continue;
        }
        size_t pathCount = paths->ends.size();
        visit(next, toNode, leadingStart, maxPathCount, paths);
        if (paths->ends.size() == pathCount && leadingStart != ownStart)
        {
            leadingStart = ownStart;
            flags.resize(ownStart + nodeCount, 0);
            for (int passed : path)
            {
                flags[ownStart + passed] = 1;
            }
            Collect(toNode, linksTo, flags.data() + ownStart, nullptr);
        }
    }
    flags.resize(ownStart);
    path.pop_back();
}
} // namespace reallm
