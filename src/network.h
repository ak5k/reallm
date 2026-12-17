#pragma once

#include <algorithm>
#include <unordered_map>
#include <vector>

// Directed graph. Links keep the order in which they were added.
template <typename Node>
// NOLINTNEXTLINE(bugprone-exception-escape)
class Network
{
public:
    void addLink(Node fromNode, Node toNode)
    {
        std::vector<Node>& nodeLinks = links[fromNode];
        if (std::find(nodeLinks.begin(), nodeLinks.end(), toNode) == nodeLinks.end())
            nodeLinks.push_back(toNode);
    }

    // Appends every path between two nodes that visits no node twice.
    void findPaths(Node fromNode, Node toNode, std::vector<std::vector<Node>>* paths)
    {
        std::vector<Node> path;
        visit(fromNode, toNode, &path, paths);
    }

private:
    void visit(Node node, Node toNode, std::vector<Node>* path,
               std::vector<std::vector<Node>>* paths)
    {
        path->push_back(node);
        if (node == toNode)
        {
            paths->push_back(*path);
        }
        else
        {
            for (Node next : links[node])
                if (std::find(path->begin(), path->end(), next) == path->end())
                    visit(next, toNode, path, paths);
        }
        path->pop_back();
    }

    std::unordered_map<Node, std::vector<Node>> links;
};
