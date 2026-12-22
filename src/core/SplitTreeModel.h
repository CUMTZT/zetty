#pragma once

#include "core/Models.h"

#include <QVector>

namespace zerminal {

/// Pure value algorithms over SessionNodeState split trees, decoupled from
/// QSplitter widgets so layout logic can be reused and unit tested headlessly.
namespace SplitTreeModel {

void collectLeafRequests(const SessionNodeState &node, QVector<SessionRequest> *out);
int leafCount(const SessionNodeState &node);
SessionNodeState leafNode(const SessionRequest &request);

} // namespace SplitTreeModel

} // namespace zerminal
