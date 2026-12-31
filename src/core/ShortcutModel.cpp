#include "core/ShortcutModel.h"

#include <QKeySequence>
#include <QtGlobal>
#include <QCoreApplication>

namespace zetty {

namespace {

QStringList cleanKeys(const QStringList &keys)
{
    QStringList result;
    for (const QString &key : keys) {
        const QString text = key.trimmed();
        if (!text.isEmpty() && !result.contains(text))
            result.append(text);
    }
    return result;
}

bool validKey(const QString &key)
{
    const QKeySequence sequence(key);
    if (sequence.isEmpty() || sequence.count() != 1)
        return false;
    // Qt still produces a one-key sequence for unparsable text (key 0x1ffffff),
    // which serializes to an empty portable string. Only accept real keys.
    return !sequence.toString(QKeySequence::PortableText).isEmpty();
}

} // namespace

bool validShortcutKeys(const QStringList &keys)
{
    return isValidShortcutKeys(keys);
}

QVector<ShortcutSpec> shortcutSpecs()
{
    QVector<ShortcutSpec> specs;
    specs << ShortcutSpec(QStringLiteral("new-local"),
         QCoreApplication::translate("zetty", "新建本地终端"),
         QCoreApplication::translate("zetty", "新建本地终端标签页"),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+T"), QStringLiteral("Ctrl+Shift+T")},
#else
         {QStringLiteral("Ctrl+Shift+T")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("close-pane"),
         QCoreApplication::translate("zetty", "关闭当前窗格"),
         QCoreApplication::translate("zetty", "仅剩一个窗格时关闭标签页"),
         {QStringLiteral("Ctrl+Shift+W")},
         true);
    specs << ShortcutSpec(QStringLiteral("reopen-tab"),
         QCoreApplication::translate("zetty", "恢复关闭的标签页"),
         QCoreApplication::translate("zetty", "重新打开最近关闭的标签页"),
         {QStringLiteral("Ctrl+Shift+Z")},
         true);
    specs << ShortcutSpec(QStringLiteral("split-right"),
         QCoreApplication::translate("zetty", "向右分割窗格"),
         QCoreApplication::translate("zetty", "左右分屏"),
         {QStringLiteral("Ctrl+Shift+E")},
         true);
    specs << ShortcutSpec(QStringLiteral("split-down"),
         QCoreApplication::translate("zetty", "向下分割窗格"),
         QCoreApplication::translate("zetty", "上下分屏"),
         {QStringLiteral("Ctrl+Shift+O")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-left"),
         QCoreApplication::translate("zetty", "向左切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Left")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-right"),
         QCoreApplication::translate("zetty", "向右切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Right")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-up"),
         QCoreApplication::translate("zetty", "向上切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Up")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-down"),
         QCoreApplication::translate("zetty", "向下切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Down")},
         true);
    specs << ShortcutSpec(QStringLiteral("toggle-maximize-pane"),
         QCoreApplication::translate("zetty", "最大化/还原窗格"),
         QCoreApplication::translate("zetty", "在当前标签页内切换活动窗格的最大化状态"),
         {QStringLiteral("Ctrl+Shift+M")},
         true);
    specs << ShortcutSpec(QStringLiteral("next-tab"),
         QCoreApplication::translate("zetty", "下一个标签页"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Meta+Tab"), QStringLiteral("Ctrl+Shift+]")},
#else
         {QStringLiteral("Ctrl+Tab"), QStringLiteral("Ctrl+PgDown")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("previous-tab"),
         QCoreApplication::translate("zetty", "上一个标签页"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Meta+Shift+Tab"), QStringLiteral("Ctrl+Shift+[")},
#else
         {QStringLiteral("Ctrl+Shift+Tab"), QStringLiteral("Ctrl+PgUp")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("rename-tab"),
         QCoreApplication::translate("zetty", "重命名当前标签页"),
         QCoreApplication::translate("zetty", "编辑当前标签页的自定义标题"),
         {QStringLiteral("Ctrl+Shift+R")},
         true);
    specs << ShortcutSpec(QStringLiteral("settings"),
         QCoreApplication::translate("zetty", "打开设置"),
         QCoreApplication::translate("zetty", "打开外观设置页"),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+,")},
#else
         {QStringLiteral("Ctrl+,")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-in"),
         QCoreApplication::translate("zetty", "放大终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+="), QStringLiteral("Ctrl++")},
#else
         {QStringLiteral("Ctrl+Shift+="), QStringLiteral("Ctrl+="),
          QStringLiteral("Ctrl++")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-out"),
         QCoreApplication::translate("zetty", "缩小终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+-")},
#else
         {QStringLiteral("Ctrl+Shift+-"), QStringLiteral("Ctrl+-")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-reset"),
         QCoreApplication::translate("zetty", "重置终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+0")},
#else
         {QStringLiteral("Ctrl+Shift+0"), QStringLiteral("Ctrl+0")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("copy"),
         QCoreApplication::translate("zetty", "复制选中文本"),
         QCoreApplication::translate("zetty", "终端内有选区时复制"),
         {QStringLiteral("Ctrl+Shift+C")},
         true);
    specs << ShortcutSpec(QStringLiteral("paste"),
         QCoreApplication::translate("zetty", "粘贴文本"),
         QCoreApplication::translate("zetty", "终端内粘贴系统剪贴板"),
         {QStringLiteral("Ctrl+Shift+V")},
         true);
    specs << ShortcutSpec(QStringLiteral("find"),
         QCoreApplication::translate("zetty", "终端查找"),
         QCoreApplication::translate("zetty", "在当前终端回滚缓冲中查找"),
         {QStringLiteral("Ctrl+Shift+F")},
         true);
    return specs;
}

QStringList effectiveShortcutKeys(const QString &actionId, const ShortcutState &state)
{
    if (!state.keys.isEmpty() && isValidShortcutKeys(state.keys))
        return cleanKeys(state.keys);
    for (const ShortcutSpec &spec : shortcutSpecs()) {
        if (spec.id == actionId)
            return cleanKeys(spec.defaultKeys);
    }
    return QStringList();
}

bool isValidShortcutKeys(const QStringList &keys)
{
    if (keys.isEmpty())
        return false;
    for (const QString &key : keys) {
        if (!validKey(key.trimmed()))
            return false;
    }
    return true;
}

bool shortcutKeysConflict(const QStringList &left, const QStringList &right)
{
    for (const QString &a : left) {
        for (const QString &b : right) {
            if (QKeySequence(a) == QKeySequence(b))
                return true;
        }
    }
    return false;
}

} // namespace zetty
