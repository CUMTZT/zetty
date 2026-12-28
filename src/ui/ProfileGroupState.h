#pragma once

#include <QSet>
#include <QString>

namespace zerminal {

/// Session-scoped collapsed folder keys shared by the host sidebar and the
/// profile selector so the folder tree remembers its state across both views.
inline QSet<QString> &sessionCollapsedProfileGroups()
{
    static QSet<QString> collapsed;
    return collapsed;
}

} // namespace zerminal
