#pragma once

#include <QObject>
#include <menu-plugin-iface.h>

namespace zerminal {

/// Peony (UKUI / Kylin) context menu extension that adds "通过 Zerminal 打开"
/// to folder icons, folder backgrounds, and the desktop background.
class ZerminalMenuPlugin : public QObject, public Peony::MenuPluginInterface {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID MenuPluginInterface_iid FILE "zerminal-menu-plugin.json")
    Q_INTERFACES(Peony::MenuPluginInterface)

public:
    explicit ZerminalMenuPlugin(QObject *parent = nullptr);

    PluginType pluginType() override { return PluginInterface::MenuPlugin; }
    const QString name() override { return QStringLiteral("Zerminal"); }
    const QString description() override;
    const QIcon icon() override;
    void setEnable(bool enable) override { enable_ = enable; }
    bool isEnable() override { return enable_; }

    QString testPlugin() override { return QStringLiteral("Zerminal menu plugin"); }
    QList<QAction *> menuActions(Types types, const QString &uri,
                                 const QStringList &selectionUris) override;

private:
    bool enable_ = true;
};

} // namespace zerminal
