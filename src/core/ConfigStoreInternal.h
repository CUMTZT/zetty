#pragma once

#include "core/Models.h"

#include <QSet>

namespace zerminal {

namespace ConfigStoreInternal {

inline constexpr int kMaxLayoutDepth = 16;
inline constexpr int kMaxLayoutPanes = 64;
inline constexpr int kMaxLayoutTabs = 32;

// Sanity limits protect the UI against cyclic/huge crafted layouts.
struct CleanNodeResult {
    SessionNodeState node;
    bool ok = false;
};

CleanNodeResult sanitizeSessionNode(const SessionNodeState &input, int depth,
                                    int *paneCount, const QSet<QString> &profileIds);

} // namespace ConfigStoreInternal

} // namespace zerminal
