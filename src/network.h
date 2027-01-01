#pragma once

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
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
        {
            nodeLinks.push_back(toNode);
            reverseLinks[toNode].push_back(fromNode);
        }
    }

    std::vector<Node>& getLinks(Node node)
    {
        return links[node];
    }

    // Returns the nodes that lead from an input to an output, each after all nodes that link to it.
    // A loop has no such order: there, the link that closes the loop is ignored.
    std::vector<Node> sortBetween(const std::vector<Node>& inputs, const std::vector<Node>& outputs)
    {
        std::unordered_set<Node> leadsToOutput;
        std::vector<Node> unused;
        for (Node output : outputs)
        {
            collect(output, &reverseLinks, &leadsToOutput, &unused);
        }

        std::unordered_set<Node> visited;
        std::vector<Node> lastFirst;
        for (Node input : inputs)
        {
            collect(input, &links, &visited, &lastFirst);
        }

        std::vector<Node> sorted;
        for (int i = (int)lastFirst.size() - 1; i >= 0; i--)
        {
            if (leadsToOutput.count(lastFirst[i]) > 0)
            {
                sorted.push_back(lastFirst[i]);
            }
        }
        return sorted;
    }

    // Appends paths between two nodes that visit no node twice, until there are maxPaths. Their
    // number can double with every node, but the time only grows with the paths that are returned.
    void findPaths(Node fromNode, Node toNode, size_t maxPaths, std::vector<std::vector<Node>>* paths)
    {
        std::unordered_set<Node> leadsToNode;
        std::vector<Node> unused;
        collect(toNode, &reverseLinks, &leadsToNode, &unused);

        std::vector<Node> path;
        if (leadsToNode.count(fromNode) > 0 && paths->size() < maxPaths)
        {
            visit(fromNode, toNode, leadsToNode, maxPaths, &path, paths);
        }
    }

private:
    // Appends the nodes that can be reached, each after all nodes that it links to.
    void collect(
        Node node,
        std::unordered_map<Node, std::vector<Node>>* nodeLinks,
        std::unordered_set<Node>* visited,
        std::vector<Node>* nodes
    )
    {
        if (!visited->insert(node).second)
        {
            return;
        }
        for (Node next : (*nodeLinks)[node])
        {
            collect(next, nodeLinks, visited, nodes);
        }
        nodes->push_back(node);
    }

    void visit(
        Node node,
        Node toNode,
        const std::unordered_set<Node>& leadsToNode,
        size_t maxPaths,
        std::vector<Node>* path,
        std::vector<std::vector<Node>>* paths
    )
    {
        path->push_back(node);
        if (node == toNode)
        {
            paths->push_back(*path);
        }

        // Only a loop has dead ends: nodes that lead to the end only through a node in the path.
        // After the first one, skip the others, since their number grows with the factorial.
        std::unordered_set<Node> leadsPastPath;
        const std::unordered_set<Node>* leading = &leadsToNode;
        for (Node next : links[node])
        {
            if (node == toNode || paths->size() >= maxPaths)
            {
                break;
            }
            if (leading->count(next) == 0 || std::find(path->begin(), path->end(), next) != path->end())
            {
                continue;
            }
            size_t pathCount = paths->size();
            visit(next, toNode, *leading, maxPaths, path, paths);
            if (paths->size() == pathCount && leading == &leadsToNode)
            {
                std::vector<Node> unused;
                leadsPastPath.insert(path->begin(), path->end());
                collect(toNode, &reverseLinks, &leadsPastPath, &unused);
                leading = &leadsPastPath;
            }
        }
        path->pop_back();
    }

    std::unordered_map<Node, std::vector<Node>> links;
    std::unordered_map<Node, std::vector<Node>> reverseLinks;
};
