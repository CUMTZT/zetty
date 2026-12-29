#include "core/ShortcutModel.h"

#include <QKeySequence>
#include <QtGlobal>

namespace zerminal {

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
         QStringLiteral("新建本地终端"),
         QStringLiteral("新建本地终端标签页"),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+T"), QStringLiteral("Ctrl+Shift+T")},
#else
         {QStringLiteral("Ctrl+Shift+T")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("close-pane"),
         QStringLiteral("关闭当前窗格"),
         QStringLiteral("仅剩一个窗格时关闭标签页"),
         {QStringLiteral("Ctrl+Shift+W")},
         true);
    specs << ShortcutSpec(QStringLiteral("reopen-tab"),
         QStringLiteral("恢复关闭的标签页"),
         QStringLiteral("重新打开最近关闭的标签页"),
         {QStringLiteral("Ctrl+Shift+Z")},
         true);
    specs << ShortcutSpec(QStringLiteral("split-right"),
         QStringLiteral("向右分割窗格"),
         QStringLiteral("左右分屏"),
         {QStringLiteral("Ctrl+Shift+E")},
         true);
    specs << ShortcutSpec(QStringLiteral("split-down"),
         QStringLiteral("向下分割窗格"),
         QStringLiteral("上下分屏"),
         {QStringLiteral("Ctrl+Shift+O")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-left"),
         QStringLiteral("向左切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Left")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-right"),
         QStringLiteral("向右切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Right")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-up"),
         QStringLiteral("向上切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Up")},
         true);
    specs << ShortcutSpec(QStringLiteral("focus-down"),
         QStringLiteral("向下切换窗格"),
         QString(),
         {QStringLiteral("Ctrl+Shift+Down")},
         true);
    specs << ShortcutSpec(QStringLiteral("toggle-maximize-pane"),
         QStringLiteral("最大化/还原窗格"),
         QStringLiteral("在当前标签页内切换活动窗格的最大化状态"),
         {QStringLiteral("Ctrl+Shift+M")},
         true);
    specs << ShortcutSpec(QStringLiteral("next-tab"),
         QStringLiteral("下一个标签页"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Meta+Tab"), QStringLiteral("Ctrl+Shift+]")},
#else
         {QStringLiteral("Ctrl+Tab"), QStringLiteral("Ctrl+PgDown")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("previous-tab"),
         QStringLiteral("上一个标签页"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Meta+Shift+Tab"), QStringLiteral("Ctrl+Shift+[")},
#else
         {QStringLiteral("Ctrl+Shift+Tab"), QStringLiteral("Ctrl+PgUp")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("rename-tab"),
         QStringLiteral("重命名当前标签页"),
         QStringLiteral("编辑当前标签页的自定义标题"),
         {QStringLiteral("Ctrl+Shift+R")},
         true);
    specs << ShortcutSpec(QStringLiteral("settings"),
         QStringLiteral("打开设置"),
         QStringLiteral("打开外观设置页"),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+,")},
#else
         {QStringLiteral("Ctrl+,")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-in"),
         QStringLiteral("放大终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+="), QStringLiteral("Ctrl++")},
#else
         {QStringLiteral("Ctrl+Shift+="), QStringLiteral("Ctrl+="),
          QStringLiteral("Ctrl++")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-out"),
         QStringLiteral("缩小终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+-")},
#else
         {QStringLiteral("Ctrl+Shift+-"), QStringLiteral("Ctrl+-")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("zoom-reset"),
         QStringLiteral("重置终端字体"),
         QString(),
#ifdef Q_OS_MACOS
         {QStringLiteral("Ctrl+0")},
#else
         {QStringLiteral("Ctrl+Shift+0"), QStringLiteral("Ctrl+0")},
#endif
         true);
    specs << ShortcutSpec(QStringLiteral("copy"),
         QStringLiteral("复制选中文本"),
         QStringLiteral("终端内有选区时复制"),
         {QStringLiteral("Ctrl+Shift+C")},
         true);
    specs << ShortcutSpec(QStringLiteral("paste"),
         QStringLiteral("粘贴文本"),
         QStringLiteral("终端内粘贴系统剪贴板"),
         {QStringLiteral("Ctrl+Shift+V")},
         true);
    specs << ShortcutSpec(QStringLiteral("find"),
         QStringLiteral("终端查找"),
         QStringLiteral("在当前终端回滚缓冲中查找"),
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

} // namespace zerminal
