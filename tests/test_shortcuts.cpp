#include "core/ConfigStore.h"
#include "core/ShortcutModel.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestShortcuts : public QObject {
    Q_OBJECT

private slots:
    void specsHaveDefaults();
    void defaultUsedWhenUnset();
    void overrideReplacesDefault();
    void invalidKeysFallBackToDefault();
    void conflictDetection();
    void configRoundTrip();
    void invalidEntriesDroppedByNormalize();
};

void TestShortcuts::specsHaveDefaults()
{
    const QVector<ShortcutSpec> specs = shortcutSpecs();
    QVERIFY(!specs.isEmpty());
    for (const ShortcutSpec &spec : specs) {
        QVERIFY(!spec.id.isEmpty());
        QVERIFY(!spec.title.isEmpty());
        QVERIFY2(!spec.defaultKeys.isEmpty(), qPrintable(spec.id));
        QVERIFY2(isValidShortcutKeys(spec.defaultKeys), qPrintable(spec.id));
    }
}

void TestShortcuts::defaultUsedWhenUnset()
{
    const QStringList keys = effectiveShortcutKeys(QStringLiteral("split-right"), ShortcutState());
    QVERIFY(keys.contains(QStringLiteral("Ctrl+Shift+E")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("find"), ShortcutState())
                .contains(QStringLiteral("Ctrl+Shift+F")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("toggle-maximize-pane"),
                                  ShortcutState())
                .contains(QStringLiteral("Ctrl+Shift+M")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("rename-tab"), ShortcutState())
                .contains(QStringLiteral("Ctrl+Shift+R")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("zoom-in"), ShortcutState())
                .contains(QStringLiteral("Ctrl+=")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("zoom-out"), ShortcutState())
                .contains(QStringLiteral("Ctrl+-")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("zoom-reset"), ShortcutState())
                .contains(QStringLiteral("Ctrl+0")));
    QVERIFY(effectiveShortcutKeys(QStringLiteral("no-such-action"), ShortcutState()).isEmpty());
}

void TestShortcuts::overrideReplacesDefault()
{
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("Ctrl+Alt+E")};
    const QStringList keys = effectiveShortcutKeys(QStringLiteral("split-right"), state);
    QCOMPARE(keys, QStringList{QStringLiteral("Ctrl+Alt+E")});
}

void TestShortcuts::invalidKeysFallBackToDefault()
{
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("not a key")};
    const QStringList keys = effectiveShortcutKeys(QStringLiteral("split-right"), state);
    QVERIFY(keys.contains(QStringLiteral("Ctrl+Shift+E")));
    QVERIFY(!isValidShortcutKeys(QStringList()));
    QVERIFY(!isValidShortcutKeys(QStringList{QStringLiteral("Ctrl+Shift+C"), QStringLiteral("bogus")}));
}

void TestShortcuts::conflictDetection()
{
    QVERIFY(shortcutKeysConflict(QStringList{QStringLiteral("Ctrl+Shift+E")},
                                 QStringList{QStringLiteral("Ctrl+Shift+E")}));
    QVERIFY(!shortcutKeysConflict(QStringList{QStringLiteral("Ctrl+Shift+E")},
                                  QStringList{QStringLiteral("Ctrl+Shift+O")}));
}

void TestShortcuts::configRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    ShortcutState state;
    state.keys = QStringList{QStringLiteral("Ctrl+Alt+T")};
    data.shortcuts.insert(QStringLiteral("new-local"), state);

    QString error;
    QVERIFY2(ConfigStore::save(dir.path(), data, &error), qPrintable(error));
    AppConfigData loaded;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, nullptr), qPrintable(error));
    QCOMPARE(loaded.shortcuts.value(QStringLiteral("new-local")).keys,
             QStringList{QStringLiteral("Ctrl+Alt+T")});
}

void TestShortcuts::invalidEntriesDroppedByNormalize()
{
    QJsonObject root;
    root.insert(QStringLiteral("shortcuts"),
                QJsonObject{{QStringLiteral("split-right"),
                             QJsonArray{QStringLiteral("definitely not a shortcut")}},
                            {QStringLiteral("bad-type"), QStringLiteral("Ctrl+X")},
                            {QString(), QJsonArray{QStringLiteral("Ctrl+Y")}},
                            {QStringLiteral("zoom-in"), QJsonArray{QStringLiteral("Ctrl+Alt+=")}}});
    const AppConfigData data = ConfigStore::fromJson(root);
    QVERIFY(!data.shortcuts.contains(QStringLiteral("split-right")));
    QVERIFY(!data.shortcuts.contains(QStringLiteral("bad-type")));
    QVERIFY(!data.shortcuts.contains(QString()));
    QCOMPARE(data.shortcuts.value(QStringLiteral("zoom-in")).keys,
             QStringList{QStringLiteral("Ctrl+Alt+=")});
}

QTEST_MAIN(TestShortcuts)
#include "test_shortcuts.moc"
