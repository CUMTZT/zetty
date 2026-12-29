#pragma once

#include "core/Models.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace zerminal {

/// Loads and persists zerminal's JSON configuration.
///
/// The file lives at <config-dir>/config.json. The config directory resolves in
/// this order:
///   1. $ZERMINAL_CONFIG_DIR
///   2. $XDG_CONFIG_HOME/zerminal
///   3. Platform default (Windows LocalAppData, macOS Application Support, Linux ~/.config)
namespace ConfigStore {

QString defaultConfigDir();
QString configFilePath(const QString &configDir);

/// Loads configuration. Returns true when defaults were used because this is
/// the first run (firstRun is set) or when an existing file was parsed.
/// Returns false with an error message if the file exists but cannot be parsed.
bool load(const QString &configDir, AppConfigData *out, QString *error,
          bool *firstRun, QStringList *warnings = nullptr,
          int *omittedWarnings = nullptr);

/// Atomically writes config.json.
bool save(const QString &configDir, const AppConfigData &data, QString *error);

/// Clamps values, generates missing identifiers and drops invalid entries.
void normalize(AppConfigData *data);

/// Moves a valid SSH profile to the front of the recent-connections list.
void rememberRecentProfile(AppConfigData *data, const QString &profileId);

QJsonObject toJson(const AppConfigData &data);
AppConfigData fromJson(const QJsonObject &object, QStringList *warnings = nullptr,
                       int *omittedWarnings = nullptr);

QString newId();
QString normalizedProfileGroup(const QString &value);
QStringList profileGroupSegments(const QString &value);
QStringList profileGroupNames(const QVector<SshProfile> &profiles);
QString expandHome(const QString &path);
QString sshDirectory();
QString cursorStyleToString(CursorStyle style);
CursorStyle cursorStyleFromString(const QString &value);
QString normalizedSshBackend(const QString &value);
QString normalizedAuthMethod(const QString &value);

} // namespace ConfigStore
} // namespace zerminal
