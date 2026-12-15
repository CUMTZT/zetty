#pragma once

#include <QKeySequence>
#include <QString>

namespace zerminal {

inline QString shortcutText(const QString &portableSequence)
{
    return QKeySequence(portableSequence).toString(QKeySequence::NativeText);
}

} // namespace zerminal
