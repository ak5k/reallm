#include "network.h"

#include <algorithm>

namespace reallm
{

static void ResetLinks(int nodeCount, NetworkLinks* links)
{
    links->firstLinks.assign(nodeCount, -1);
    links->lastLinks.assign(nodeCount, -1);
    links->links.clear();
}

static void AppendLink(int owner, int target, NetworkLinks* links)
{
    int index = (int)links->links.size();
    links->links.push_back({target, -1});
    if (links->firstLinks[owner] < 0)
    {
        links->firstLinks[owner] = index;
    }
    else
    {
        links->links[links->lastLinks[owner]].next = index;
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
    for (int i = links.firstLinks[node]; i >= 0; i = links.links[i].next)
    {
        Collect(links.links[i].node, links, flags, nodes);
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
        links->links.reserve(maxLinkCount);
    }
    path.reserve(maxNodeCount);
    masks.reserve((size_t)maxNodeCount * 16); // only paths past dead ends in loops need more than two
}

void Network::reset(int newNodeCount)
{
    nodeCount = newNodeCount;
    ResetLinks(nodeCount, &linksFrom);
    ResetLinks(nodeCount, &linksTo);
}

void Network::addLink(int fromNode, int toNode)
{
    for (int i = linksFrom.firstLinks[fromNode]; i >= 0; i = linksFrom.links[i].next)
    {
        if (linksFrom.links[i].node == toNode)
        {
            return;
        }
    }
    AppendLink(fromNode, toNode, &linksFrom);
    AppendLink(toNode, fromNode, &linksTo);
}

void Network::sortBetween(const std::vector<int>& inputs, const std::vector<int>& outputs, std::vector<int>* sorted)
{
    masks.assign((size_t)nodeCount * 2, 0);
    char* leadsToOutput = masks.data();
    char* isVisited = masks.data() + nodeCount;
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
    masks.assign(nodeCount, 0);
    Collect(toNode, linksTo, masks.data(), nullptr);

    path.clear();
    if (masks[fromNode] && (int)paths->ends.size() < maxPathCount)
    {
        visit(fromNode, toNode, 0, maxPathCount, paths);
    }
}

// The mask, of which this gets the position, has the nodes that lead to the end.
void Network::visit(int node, int toNode, size_t leadingMask, int maxPathCount, NetworkPaths* paths)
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
    size_t maskStart = masks.size();
    for (int i = linksFrom.firstLinks[node]; i >= 0 && (int)paths->ends.size() < maxPathCount;
         i = linksFrom.links[i].next)
    {
        int next = linksFrom.links[i].node;
        if (!masks[leadingMask + next] || std::find(path.begin(), path.end(), next) != path.end())
        {
            continue;
        }
        size_t pathCount = paths->ends.size();
        visit(next, toNode, leadingMask, maxPathCount, paths);
        if (paths->ends.size() == pathCount && leadingMask != maskStart)
        {
            leadingMask = maskStart;
            masks.resize(maskStart + nodeCount, 0);
            for (int passed : path)
            {
                masks[maskStart + passed] = 1;
            }
            Collect(toNode, linksTo, masks.data() + maskStart, nullptr);
        }
    }
    masks.resize(maskStart);
    path.pop_back();
}
} // namespace reallm
