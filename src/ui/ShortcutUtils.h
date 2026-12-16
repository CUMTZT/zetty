#pragma once

#include "core/Models.h"
#include "core/ShortcutModel.h"

#include <QKeySequence>
#include <QString>
#include <QStringList>

namespace zerminal {

inline QString shortcutText(const QString &portableSequence)
{
    return QKeySequence(portableSequence).toString(QKeySequence::NativeText);
}

inline QStringList shortcutTexts(const QString &actionId, const QMap<QString, ShortcutState> &shortcuts)
{
    const QStringList keys = effectiveShortcutKeys(actionId, shortcuts.value(actionId));
    QStringList result;
    for (const QString &key : keys)
        result.append(shortcutText(key));
    return result;
}

inline QString shortcutTextFor(const QString &actionId,
                               const QMap<QString, ShortcutState> &shortcuts)
{
    return shortcutTexts(actionId, shortcuts).join(QStringLiteral(" / "));
}

} // namespace zerminal
