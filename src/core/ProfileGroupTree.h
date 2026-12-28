#pragma once

#include "core/Models.h"

#include <QString>
#include <QVector>

#include <functional>
#include <map>
#include <memory>

namespace zerminal {

/// One folder in the hierarchical profile-group tree.  Keys are case-folded
/// slash-separated paths matching ConfigStore::profileGroupSegments().
struct ProfileGroupNode {
    QString name;
    QString key;
    QString path;
    std::map<QString, std::unique_ptr<ProfileGroupNode>> children;
    QVector<SshProfile> profiles;
    int totalCount = 0;

    int computeCounts();
};

/// Root of a profile-group tree plus profiles that have no group.
struct ProfileGroupTree {
    std::map<QString, std::unique_ptr<ProfileGroupNode>> children;
    QVector<SshProfile> ungrouped;
    int totalCount = 0;

    int computeCounts();
};

/// Builds the multi-level folder tree shared by the host sidebar and the
/// profile selector.  Parsing and normalization stay in ConfigStore.
ProfileGroupTree buildProfileGroupTree(
    const QVector<SshProfile> &profiles,
    const std::function<bool(const SshProfile &)> &matches = {});

} // namespace zerminal
