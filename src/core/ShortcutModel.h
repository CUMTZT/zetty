#pragma once

#include "core/Models.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

struct ShortcutSpec {
    QString id;
    QString title;
    QString description;
    QStringList defaultKeys;

    ShortcutSpec() = default;
    ShortcutSpec(const QString &actionId, const QString &name, const QString &desc,
                 const QStringList &keys, bool configurable = true)
        : id(actionId), title(name), description(desc), defaultKeys(keys),
          userConfigurable(configurable)
    {
    }

    bool userConfigurable = true;
};

/// Built-in application commands and their keyboard bindings. Values are stored
/// in Qt's portable key-sequence form (Ctrl/Shift/Alt/Meta).  Platform-specific
/// labels are produced by ShortcutUtils at display time.
QVector<ShortcutSpec> shortcutSpecs();

/// Effective key sequence for an action. Missing or malformed user values fall
/// back to the platform default.  For macOS, actions marked by defaultKey...
/// use the Command-oriented portable defaults from the spec.
QStringList effectiveShortcutKeys(const QString &actionId, const ShortcutState &state);

/// Returns true when the value is empty or a valid single key sequence.
bool isValidShortcutKeys(const QStringList &keys);
bool validShortcutKeys(const QStringList &keys);

/// Two actions conflict when they share any concrete key sequence.
bool shortcutKeysConflict(const QStringList &left, const QStringList &right);

} // namespace zerminal
