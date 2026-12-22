#include "core/SplitTreeModel.h"

namespace zerminal {

namespace SplitTreeModel {

void collectLeafRequests(const SessionNodeState &node, QVector<SessionRequest> *out)
{
    if (!out)
        return;
    if (!node.isSplit) {
        out->append(node.request);
        return;
    }
    for (const SessionNodeState &child : node.children)
        collectLeafRequests(child, out);
}

int leafCount(const SessionNodeState &node)
{
    if (!node.isSplit)
        return 1;
    int total = 0;
    for (const SessionNodeState &child : node.children)
        total += leafCount(child);
    return total;
}

SessionNodeState leafNode(const SessionRequest &request)
{
    SessionNodeState node;
    node.isSplit = false;
    node.request = request;
    return node;
}

} // namespace SplitTreeModel

} // namespace zerminal
