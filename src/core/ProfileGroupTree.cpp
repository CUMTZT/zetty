#include "core/ProfileGroupTree.h"

#include "core/ConfigStore.h"

namespace zerminal {

int ProfileGroupNode::computeCounts()
{
    totalCount = profiles.size();
    for (auto it = children.begin(); it != children.end(); ++it)
        totalCount += it->second->computeCounts();
    return totalCount;
}

int ProfileGroupTree::computeCounts()
{
    totalCount = ungrouped.size();
    for (auto it = children.begin(); it != children.end(); ++it)
        totalCount += it->second->computeCounts();
    return totalCount;
}

ProfileGroupTree buildProfileGroupTree(
    const QVector<SshProfile> &profiles,
    const std::function<bool(const SshProfile &)> &matches)
{
    ProfileGroupTree root;
    for (const SshProfile &profile : profiles) {
        if (matches && !matches(profile))
            continue;
        const QStringList segments = ConfigStore::profileGroupSegments(profile.group);
        if (segments.isEmpty()) {
            root.ungrouped.append(profile);
            continue;
        }
        ProfileGroupNode *node = nullptr;
        auto *level = &root.children;
        QString keyPrefix;
        QString pathPrefix;
        for (const QString &segment : segments) {
            const QString lower = segment.toCaseFolded();
            keyPrefix = keyPrefix.isEmpty()
                ? lower
                : keyPrefix + QLatin1Char('/') + lower;
            pathPrefix = pathPrefix.isEmpty()
                ? segment
                : pathPrefix + QLatin1Char('/') + segment;
            auto &child = (*level)[lower];
            if (!child) {
                child = std::make_unique<ProfileGroupNode>();
                child->name = segment;
                child->key = keyPrefix;
                child->path = pathPrefix;
            }
            node = child.get();
            level = &node->children;
        }
        if (node)
            node->profiles.append(profile);
    }
    root.computeCounts();
    return root;
}

} // namespace zerminal
