#include "core/CredentialVault.h"
#include "core/PrivateFile.h"

#include "core/BoundedIo.h"
#include "core/SecureMemory.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLockFile>
#include <QSaveFile>
#include <QUuid>

#include <openssl/crypto.h>

#include <utility>
#include <QCoreApplication>

namespace zetty {

namespace {

using namespace vault_crypto;

constexpr qint64 kMaxVaultSize = 16 * 1024 * 1024;
constexpr int kEntryIdBytes = 16;

QString utcNowIso()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString newEntryId()
{
    const QByteArray bytes = randomBytes(kEntryIdBytes);
    if (bytes.isEmpty())
        return QString();
    return QString::fromLatin1(bytes.toHex());
}

QString newVaultId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool parseScryptParamsJson(const QJsonObject &obj, ScryptParams *params,
                           QString *error)
{
    if (!params)
        return false;
    const auto readPositive = [&](const char *key, quint64 *out) {
        const QJsonValue v = obj.value(QLatin1String(key));
        if (!v.isDouble())
            return false;
        const double d = v.toDouble(-1.0);
        if (d < 1.0 || static_cast<double>(static_cast<quint64>(d)) != d)
            return false;
        *out = static_cast<quint64>(d);
        return true;
    };
    ScryptParams parsed;
    quint64 dkLen = 0;
    if (!readPositive("n", &parsed.n)
        || !readPositive("r", &parsed.r)
        || !readPositive("p", &parsed.p)
        || !readPositive("dkLen", &dkLen)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库的 KDF 参数无效");
        return false;
    }
    parsed.dkLen = static_cast<int>(dkLen);
    if (!validateScryptParams(parsed, error))
        return false;
    *params = parsed;
    return true;
}

QJsonObject scryptParamsToJson(const ScryptParams &params)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("n"), static_cast<double>(params.n));
    obj.insert(QStringLiteral("r"), static_cast<double>(params.r));
    obj.insert(QStringLiteral("p"), static_cast<double>(params.p));
    obj.insert(QStringLiteral("dkLen"), params.dkLen);
    return obj;
}

} // namespace

CredentialVault::CredentialVault(const QString &filePath)
    : filePath_(filePath)
{
}

CredentialVault::~CredentialVault()
{
    lock();
}

QString CredentialVault::vaultFilePath(const QString &configDir)
{
    return QDir(configDir).filePath(QStringLiteral("vault.json"));
}

bool CredentialVault::exists() const
{
    return QFileInfo::exists(filePath_) && QFileInfo(filePath_).isFile();
}

bool CredentialVault::encryptEntryRecord(const SecretBuffer &dek,
                                         const QString &vaultId,
                                         const QString &entryId,
                                         const QString &key,
                                         const QString &secretValue,
                                         quint64 rev, EncryptedEntry *out,
                                         QString *error) const
{
    if (!out || entryId.isEmpty())
        return false;
    QJsonObject payloadObj;
    payloadObj.insert(QStringLiteral("key"), key);
    payloadObj.insert(QStringLiteral("value"), secretValue);
    QByteArray plain = QJsonDocument(payloadObj).toJson(QJsonDocument::Compact);
    ByteArrayCleanser plainCleanser(&plain);
    const QByteArray iv = randomBytes(kIvLen);
    if (iv.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    const QByteArray aad = entryV3Aad(
        vaultId, entryId, QStringLiteral("aes-256-gcm"), rev, false, iv);
    QByteArray cipherText;
    QByteArray tag;
    if (!aeadEncryptAes256Gcm(dek, iv, aad, plain, &cipherText, &tag, error))
        return false;
    EncryptedEntry entry;
    entry.entryId = entryId;
    entry.iv = iv;
    entry.tag = tag;
    entry.cipherText = cipherText;
    entry.rev = rev;
    entry.updatedAt = utcNowIso();
    entry.deleted = false;
    *out = entry;
    return true;
}

bool CredentialVault::decryptEntryRecord(const SecretBuffer &dek,
                                         const QString &vaultId,
                                         const EncryptedEntry &entry,
                                         QString *keyOut,
                                         SecretBuffer *secretOut,
                                         QString *error) const
{
    const QByteArray aad = entryV3Aad(
        vaultId, entry.entryId, QStringLiteral("aes-256-gcm"),
        entry.rev, entry.deleted, entry.iv);
    QByteArray plain;
    ByteArrayCleanser plainCleanser(&plain);
    if (!aeadDecryptAes256Gcm(dek, entry.iv, aad, entry.tag, entry.cipherText,
                              &plain, error)) {
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(plain, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库条目格式无效");
        return false;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue keyVal = obj.value(QStringLiteral("key"));
    const QJsonValue valVal = obj.value(QStringLiteral("value"));
    if (!keyVal.isString() || !valVal.isString()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库条目格式无效");
        return false;
    }
    if (keyOut)
        *keyOut = keyVal.toString();
    if (secretOut) {
        QByteArray utf8 = valVal.toString().toUtf8();
        ByteArrayCleanser utf8Cleanser(&utf8);
        secretOut->assign(utf8.constData(), utf8.size());
    }
    return true;
}

bool CredentialVault::wrapDek(const SecretBuffer &kek, const SecretBuffer &dek,
                              const QString &vaultId, const QString &slotId,
                              const ScryptParams &params,
                              const QByteArray &salt, UnlockSlot *out,
                              QString *error) const
{
    if (!out || dek.size() != kKeyLen)
        return false;
    const QByteArray iv = randomBytes(kIvLen);
    if (iv.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    const QString slotType = QStringLiteral("password");
    const QString kdf = QStringLiteral("scrypt");
    const QString cipher = QStringLiteral("aes-256-gcm");
    const QByteArray aad = slotV3Aad(
        vaultId, slotId, slotType, kdf, canonicalScryptParams(params),
        cipher, salt, iv);
    QByteArray plain(dek.constData(), dek.size());
    ByteArrayCleanser plainCleanser(&plain);
    QByteArray wrapped;
    QByteArray tag;
    if (!aeadEncryptAes256Gcm(kek, iv, aad, plain, &wrapped, &tag, error))
        return false;
    UnlockSlot slot;
    slot.id = slotId;
    slot.type = slotType;
    slot.kdf = kdf;
    slot.scryptParams = params;
    slot.salt = salt;
    slot.iv = iv;
    slot.tag = tag;
    slot.wrappedDek = wrapped;
    *out = slot;
    return true;
}

bool CredentialVault::unwrapDek(const SecretBuffer &kek, const QString &vaultId,
                                const UnlockSlot &slot, SecretBuffer *dekOut,
                                QString *error) const
{
    if (!dekOut)
        return false;
    const QString cipher = QStringLiteral("aes-256-gcm");
    const QByteArray aad = slotV3Aad(
        vaultId, slot.id, slot.type, slot.kdf,
        canonicalScryptParams(slot.scryptParams), cipher, slot.salt, slot.iv);
    QByteArray plain;
    ByteArrayCleanser plainCleanser(&plain);
    if (!aeadDecryptAes256Gcm(kek, slot.iv, aad, slot.tag, slot.wrappedDek,
                              &plain, error)) {
        return false;
    }
    if (plain.size() != kKeyLen) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库密钥长度无效");
        return false;
    }
    dekOut->assign(plain.constData(), plain.size());
    return true;
}

bool CredentialVault::verifyCurrentPassword(const QString &currentPassword,
                                            SecretBuffer *verifiedKek,
                                            QString *error) const
{
    if (!unlocked_) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请先解锁密码保险库");
        return false;
    }
    if (currentPassword.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请输入当前主密码");
        return false;
    }
    if (formatVersion_ >= 3) {
        SecretBuffer kek;
        if (!deriveKeyScrypt(currentPassword, slot_.salt, slot_.scryptParams,
                             &kek, error)) {
            return false;
        }
        SecretBuffer unwrapped;
        if (!unwrapDek(kek, vaultId_, slot_, &unwrapped, nullptr)
            || unwrapped.size() != dek_.size()
            || !constantTimeEqual(unwrapped.constData(), dek_.constData(),
                                  dek_.size())) {
            if (error)
                *error = QCoreApplication::translate("zetty", "当前主密码错误");
            return false;
        }
        if (verifiedKek)
            *verifiedKek = std::move(kek);
        return true;
    }

    SecretBuffer candidate;
    if (!deriveKeyPbkdf2(currentPassword, legacySalt_, legacyIterations_,
                         &candidate, error)) {
        return false;
    }
    if (candidate.size() != legacyKey_.size()
        || !constantTimeEqual(candidate.constData(), legacyKey_.constData(),
                              legacyKey_.size())) {
        if (error)
            *error = QCoreApplication::translate("zetty", "当前主密码错误");
        return false;
    }
    if (verifiedKek)
        *verifiedKek = std::move(candidate);
    return true;
}

bool CredentialVault::writeAtomic(const QByteArray &bytes, QString *error)
{
    if (bytes.size() > kMaxVaultSize) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库文件过大");
        return false;
    }
    const QString dir = QFileInfo(filePath_).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建保险库目录 %1").arg(dir);
        return false;
    }
    QLockFile vaultLock(filePath_ + QStringLiteral(".lock"));
    vaultLock.setStaleLockTime(30000);
    if (!vaultLock.tryLock(2000)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法锁定密码保险库（可能正被其他进程写入）");
        return false;
    }
    QSaveFile file(filePath_);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法写入密码保险库：%1").arg(file.errorString());
        return false;
    }
    if (!makePrivate(file)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法设置密码保险库权限：%1").arg(file.errorString());
        file.cancelWriting();
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法保存密码保险库：%1").arg(file.errorString());
        return false;
    }
    ++writeRevision_;
    return true;
}

QByteArray CredentialVault::serializeV3(
    const QString &vaultId, quint64 revision, const UnlockSlot &slot,
    const QMap<QString, EncryptedEntry> &entries,
    const QString &formatTag) const
{
    QJsonObject slotObj;
    slotObj.insert(QStringLiteral("id"), slot.id);
    slotObj.insert(QStringLiteral("type"), slot.type);
    slotObj.insert(QStringLiteral("kdf"), slot.kdf);
    slotObj.insert(QStringLiteral("params"), scryptParamsToJson(slot.scryptParams));
    slotObj.insert(QStringLiteral("salt"), QString::fromLatin1(slot.salt.toBase64()));
    slotObj.insert(QStringLiteral("iv"), QString::fromLatin1(slot.iv.toBase64()));
    slotObj.insert(QStringLiteral("tag"), QString::fromLatin1(slot.tag.toBase64()));
    slotObj.insert(QStringLiteral("wrappedDek"),
                   QString::fromLatin1(slot.wrappedDek.toBase64()));
    QJsonArray slotArray;
    slotArray.append(slotObj);

    QJsonObject entriesObj;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        const EncryptedEntry &entry = it.value();
        QJsonObject e;
        e.insert(QStringLiteral("iv"), QString::fromLatin1(entry.iv.toBase64()));
        e.insert(QStringLiteral("tag"), QString::fromLatin1(entry.tag.toBase64()));
        e.insert(QStringLiteral("ciphertext"),
                 QString::fromLatin1(entry.cipherText.toBase64()));
        e.insert(QStringLiteral("rev"), static_cast<double>(entry.rev));
        e.insert(QStringLiteral("updatedAt"), entry.updatedAt);
        e.insert(QStringLiteral("deleted"), entry.deleted);
        entriesObj.insert(entry.entryId, e);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 3);
    if (!formatTag.isEmpty())
        root.insert(QStringLiteral("format"), formatTag);
    root.insert(QStringLiteral("vaultId"), vaultId);
    root.insert(QStringLiteral("cipher"), QStringLiteral("aes-256-gcm"));
    root.insert(QStringLiteral("revision"), static_cast<double>(revision));
    root.insert(QStringLiteral("updatedAt"), utcNowIso());
    root.insert(QStringLiteral("unlockSlots"), slotArray);
    root.insert(QStringLiteral("entries"), entriesObj);

    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool CredentialVault::writeV3(const QString &vaultId, quint64 revision,
                              const UnlockSlot &slot,
                              const QMap<QString, EncryptedEntry> &entries,
                              QString *error)
{
    return writeAtomic(serializeV3(vaultId, revision, slot, entries), error);
}

bool CredentialVault::writeLegacyV2(
    const QMap<QString, EncryptedEntry> &entries, const SecretBuffer &dek,
    const SecretBuffer &legacyKey, const QByteArray &salt, int iterations,
    QString *error)
{
    QJsonObject obj;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        if (it.value().deleted)
            continue;
        QString key;
        SecretBuffer valueBuf;
        if (!decryptEntryRecord(dek, vaultId_, it.value(), &key, &valueBuf, error))
            return false;
        obj.insert(key, QString::fromUtf8(valueBuf.constData(), valueBuf.size()));
    }
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    ByteArrayCleanser payloadCleanser(&payload);
    if (payload.size() > kMaxVaultSize) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库内容过大");
        return false;
    }
    const QByteArray iv = randomBytes(kIvLen);
    if (iv.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    constexpr int kVaultVersion = 2;
    const QByteArray aad = legacyVaultAad(kVaultVersion, iterations, salt, iv);
    QByteArray cipherText;
    QByteArray tag;
    if (!aeadEncryptAes256Gcm(legacyKey, iv, aad, payload, &cipherText, &tag, error))
        return false;

    QJsonObject root;
    root.insert(QStringLiteral("version"), kVaultVersion);
    root.insert(QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256"));
    root.insert(QStringLiteral("iterations"), iterations);
    root.insert(QStringLiteral("cipher"), QStringLiteral("aes-256-gcm"));
    root.insert(QStringLiteral("salt"), QString::fromLatin1(salt.toBase64()));
    root.insert(QStringLiteral("iv"), QString::fromLatin1(iv.toBase64()));
    root.insert(QStringLiteral("tag"), QString::fromLatin1(tag.toBase64()));
    root.insert(QStringLiteral("ciphertext"),
                QString::fromLatin1(cipherText.toBase64()));

    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return writeAtomic(bytes, error);
}

bool CredentialVault::writeBackupFile(const QString &backupPath,
                                      QString *error) const
{
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(filePath_, kMaxVaultSize, &raw, &readError)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法读取原保险库文件进行备份：%1").arg(readError);
        return false;
    }
    QSaveFile backup(backupPath);
    if (!backup.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建保险库备份：%1").arg(backup.errorString());
        return false;
    }
    if (!makePrivate(backup)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法设置备份文件权限：%1").arg(backup.errorString());
        backup.cancelWriting();
        return false;
    }
    if (backup.write(raw) != raw.size() || !backup.commit()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法保存保险库备份：%1").arg(backup.errorString());
        return false;
    }
    return true;
}

bool CredentialVault::writeRollingBackup(QString *error) const
{
    if (!QFileInfo::exists(filePath_))
        return true;
    const QString bak0 = filePath_ + QStringLiteral(".bak");
    const QString bak1 = filePath_ + QStringLiteral(".bak.1");
    if (QFileInfo::exists(bak0) && !QFileInfo(bak0).isSymLink()) {
        QByteArray previous;
        QString readError;
        if (readRegularFileBounded(bak0, kMaxVaultSize, &previous, &readError)) {
            QSaveFile prevFile(bak1);
            if (prevFile.open(QIODevice::WriteOnly)) {
                if (makePrivate(prevFile)
                    && prevFile.write(previous) == previous.size()) {
                    prevFile.commit();
                } else {
                    prevFile.cancelWriting();
                }
            }
        }
    }
    return writeBackupFile(bak0, error);
}

bool CredentialVault::create(const QString &masterPassword, QString *error)
{
    if (exists()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库已存在");
        return false;
    }
    if (masterPassword.size() < minimumMasterPasswordLength()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "主密码至少需要 %1 个字符")
                         .arg(minimumMasterPasswordLength());
        }
        return false;
    }
    const QByteArray salt = randomBytes(kV3SaltLen);
    const QByteArray dekBytes = randomBytes(kKeyLen);
    if (salt.isEmpty() || dekBytes.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    QByteArray mutableDek = dekBytes;
    ByteArrayCleanser dekCleanser(&mutableDek);
    SecretBuffer dek(mutableDek);

    ScryptParams params;
    SecretBuffer kek;
    if (!deriveKeyScrypt(masterPassword, salt, params, &kek, error))
        return false;

    const QString vaultId = newVaultId();
    UnlockSlot slot;
    if (!wrapDek(kek, dek, vaultId, QStringLiteral("master-default"), params,
                 salt, &slot, error)) {
        return false;
    }
    QMap<QString, EncryptedEntry> empty;
    if (!writeV3(vaultId, 1, slot, empty, error))
        return false;

    unlocked_ = true;
    formatVersion_ = 3;
    kdfName_ = QStringLiteral("scrypt");
    vaultId_ = vaultId;
    revision_ = 1;
    dek_ = std::move(dek);
    slot_ = slot;
    legacyKey_.clear();
    cleanseByteArray(&legacySalt_);
    legacyIterations_ = 0;
    entries_.clear();
    keyToEntryId_.clear();
    return true;
}

bool CredentialVault::decryptV3Object(
    const QJsonObject &root, const QString &password, QString *vaultIdOut,
    quint64 *revisionOut, SecretBuffer *dekOut, UnlockSlot *slotOut,
    QMap<QString, EncryptedEntry> *entriesOut,
    QHash<QString, QString> *keyIndexOut, QString *error) const
{
    const QString cipher = root.value(QStringLiteral("cipher")).toString();
    const QString vaultId = root.value(QStringLiteral("vaultId")).toString().trimmed();
    if (cipher != QLatin1String("aes-256-gcm") || vaultId.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库格式无效");
        return false;
    }
    const QJsonArray slotArray = root.value(QStringLiteral("unlockSlots")).toArray();
    if (slotArray.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库缺少解锁槽位");
        return false;
    }
    bool foundPasswordSlot = false;
    UnlockSlot selectedSlot;
    SecretBuffer dek;
    QString lastSlotError;
    for (const QJsonValue &slotVal : slotArray) {
        if (!slotVal.isObject())
            continue;
        const QJsonObject s = slotVal.toObject();
        if (s.value(QStringLiteral("type")).toString() != QLatin1String("password"))
            continue;
        const QString kdf = s.value(QStringLiteral("kdf")).toString();
        if (kdf != QLatin1String("scrypt")) {
            lastSlotError = QCoreApplication::translate("zetty", "密码保险库使用了不支持的 KDF：%1").arg(kdf);
            continue;
        }
        ScryptParams params;
        if (!parseScryptParamsJson(s.value(QStringLiteral("params")).toObject(),
                                   &params, &lastSlotError)) {
            if (error)
                *error = lastSlotError;
            return false;
        }
        UnlockSlot candidate;
        candidate.id = s.value(QStringLiteral("id")).toString();
        candidate.type = QStringLiteral("password");
        candidate.kdf = kdf;
        candidate.scryptParams = params;
        candidate.salt = decodeBase64Strict(s.value(QStringLiteral("salt")).toString());
        candidate.iv = decodeBase64Strict(s.value(QStringLiteral("iv")).toString());
        candidate.tag = decodeBase64Strict(s.value(QStringLiteral("tag")).toString());
        candidate.wrappedDek =
            decodeBase64Strict(s.value(QStringLiteral("wrappedDek")).toString());
        if (candidate.id.isEmpty() || candidate.salt.size() < kLegacySaltLen
            || candidate.iv.size() != kIvLen || candidate.tag.size() != kTagLen
            || candidate.wrappedDek.size() != kKeyLen) {
            if (error)
                *error = QCoreApplication::translate("zetty", "密码保险库文件已损坏");
            return false;
        }
        foundPasswordSlot = true;
        SecretBuffer kek;
        if (!deriveKeyScrypt(password, candidate.salt, candidate.scryptParams,
                             &kek, error)) {
            return false;
        }
        if (unwrapDek(kek, vaultId, candidate, &dek, &lastSlotError)) {
            selectedSlot = candidate;
            break;
        }
    }
    if (!foundPasswordSlot || dek.size() != kKeyLen) {
        if (error) {
            *error = lastSlotError.isEmpty()
                ? QCoreApplication::translate("zetty", "主密码错误或保险库已损坏")
                : lastSlotError;
        }
        return false;
    }

    const QJsonValue entriesVal = root.value(QStringLiteral("entries"));
    if (!entriesVal.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库条目格式无效");
        return false;
    }
    const QJsonObject entriesObj = entriesVal.toObject();
    QMap<QString, EncryptedEntry> parsedEntries;
    QHash<QString, QString> keyIndex;
    for (auto it = entriesObj.constBegin(); it != entriesObj.constEnd(); ++it) {
        if (!it.value().isObject()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "密码保险库条目格式无效");
            return false;
        }
        const QJsonObject e = it.value().toObject();
        EncryptedEntry entry;
        entry.entryId = it.key();
        entry.iv = decodeBase64Strict(e.value(QStringLiteral("iv")).toString());
        entry.tag = decodeBase64Strict(e.value(QStringLiteral("tag")).toString());
        entry.cipherText =
            decodeBase64Strict(e.value(QStringLiteral("ciphertext")).toString());
        entry.rev = static_cast<quint64>(qMax(0.0, e.value(QStringLiteral("rev")).toDouble(1.0)));
        entry.updatedAt = e.value(QStringLiteral("updatedAt")).toString();
        entry.deleted = e.value(QStringLiteral("deleted")).toBool(false);
        if (entry.entryId.isEmpty() || entry.iv.size() != kIvLen
            || entry.tag.size() != kTagLen || entry.cipherText.isEmpty()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "密码保险库文件已损坏");
            return false;
        }
        if (!entry.deleted) {
            QString logicalKey;
            SecretBuffer discard;
            if (!decryptEntryRecord(dek, vaultId, entry, &logicalKey, &discard,
                                    error)) {
                return false;
            }
            if (logicalKey.isEmpty()) {
                if (error)
                    *error = QCoreApplication::translate("zetty", "密码保险库条目名称无效");
                return false;
            }
            keyIndex.insert(logicalKey, entry.entryId);
        }
        parsedEntries.insert(entry.entryId, entry);
    }

    if (vaultIdOut)
        *vaultIdOut = vaultId;
    if (revisionOut) {
        *revisionOut = static_cast<quint64>(
            qMax(1.0, root.value(QStringLiteral("revision")).toDouble(1.0)));
    }
    if (dekOut)
        *dekOut = std::move(dek);
    if (slotOut)
        *slotOut = selectedSlot;
    if (entriesOut)
        *entriesOut = parsedEntries;
    if (keyIndexOut)
        *keyIndexOut = keyIndex;
    return true;
}

bool CredentialVault::decryptLegacyObject(
    const QJsonObject &root, int version, const QString &password,
    QString *ephemeralVaultIdOut, SecretBuffer *ephemeralDekOut,
    SecretBuffer *legacyKeyOut, QByteArray *legacySaltOut,
    int *legacyIterationsOut, QMap<QString, EncryptedEntry> *entriesOut,
    QHash<QString, QString> *keyIndexOut, QString *error) const
{
    if (root.value(QStringLiteral("kdf")).toString() != QLatin1String("pbkdf2-sha256")
        || root.value(QStringLiteral("cipher")).toString() != QLatin1String("aes-256-gcm")) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库使用了不支持的格式版本");
        return false;
    }
    const int iterations = root.value(QStringLiteral("iterations")).toInt();
    if (iterations < 10000 || iterations > 5000000) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库的 KDF 参数无效");
        return false;
    }
    const QByteArray salt = decodeBase64Strict(root.value(QStringLiteral("salt")).toString());
    const QByteArray iv = decodeBase64Strict(root.value(QStringLiteral("iv")).toString());
    const QByteArray tag = decodeBase64Strict(root.value(QStringLiteral("tag")).toString());
    const QByteArray cipherText =
        decodeBase64Strict(root.value(QStringLiteral("ciphertext")).toString());
    if (salt.size() != kLegacySaltLen || iv.size() != kIvLen
        || tag.size() != kTagLen || cipherText.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库文件已损坏");
        return false;
    }
    SecretBuffer derived;
    if (!deriveKeyPbkdf2(password, salt, iterations, &derived, error))
        return false;
    const QByteArray aad =
        version >= 2 ? legacyVaultAad(version, iterations, salt, iv) : QByteArray();
    QByteArray plain;
    ByteArrayCleanser plainCleanser(&plain);
    if (!aeadDecryptAes256Gcm(derived, iv, aad, tag, cipherText, &plain, error))
        return false;

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(plain, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库内容格式无效");
        return false;
    }

    QByteArray rawDek = randomBytes(kKeyLen);
    if (rawDek.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    ByteArrayCleanser dekCleanser(&rawDek);
    SecretBuffer ephemeralDek(rawDek);
    const QString ephemeralVaultId = newVaultId();
    QMap<QString, EncryptedEntry> parsedEntries;
    QHash<QString, QString> keyIndex;
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isString()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "保险库内容格式无效");
            return false;
        }
        const QString entryId = newEntryId();
        EncryptedEntry entry;
        if (!encryptEntryRecord(ephemeralDek, ephemeralVaultId, entryId,
                                it.key(), it.value().toString(), 1, &entry,
                                error)) {
            return false;
        }
        parsedEntries.insert(entryId, entry);
        keyIndex.insert(it.key(), entryId);
    }

    if (ephemeralVaultIdOut)
        *ephemeralVaultIdOut = ephemeralVaultId;
    if (ephemeralDekOut)
        *ephemeralDekOut = std::move(ephemeralDek);
    if (legacyKeyOut)
        *legacyKeyOut = std::move(derived);
    if (legacySaltOut)
        *legacySaltOut = salt;
    if (legacyIterationsOut)
        *legacyIterationsOut = iterations;
    if (entriesOut)
        *entriesOut = parsedEntries;
    if (keyIndexOut)
        *keyIndexOut = keyIndex;
    return true;
}

bool CredentialVault::unlockV3(const QJsonObject &root,
                               const QString &masterPassword, QString *error)
{
    QString vaultId;
    quint64 revision = 1;
    SecretBuffer dek;
    UnlockSlot selectedSlot;
    QMap<QString, EncryptedEntry> parsedEntries;
    QHash<QString, QString> keyIndex;
    if (!decryptV3Object(root, masterPassword, &vaultId, &revision, &dek,
                         &selectedSlot, &parsedEntries, &keyIndex, error)) {
        return false;
    }

    unlocked_ = true;
    formatVersion_ = 3;
    kdfName_ = QStringLiteral("scrypt");
    vaultId_ = vaultId;
    revision_ = revision;
    dek_ = std::move(dek);
    slot_ = selectedSlot;
    legacyKey_.clear();
    cleanseByteArray(&legacySalt_);
    legacyIterations_ = 0;
    entries_ = parsedEntries;
    keyToEntryId_ = keyIndex;
    resetUnlockBackoff();
    return true;
}

bool CredentialVault::unlockLegacy(const QJsonObject &root, int version,
                                   const QString &masterPassword,
                                   QString *error)
{
    QString ephemeralVaultId;
    SecretBuffer ephemeralDek;
    SecretBuffer derived;
    QByteArray salt;
    int iterations = 0;
    QMap<QString, EncryptedEntry> parsedEntries;
    QHash<QString, QString> keyIndex;
    if (!decryptLegacyObject(root, version, masterPassword, &ephemeralVaultId,
                             &ephemeralDek, &derived, &salt, &iterations,
                             &parsedEntries, &keyIndex, error)) {
        return false;
    }

    unlocked_ = true;
    formatVersion_ = version;
    kdfName_ = QStringLiteral("pbkdf2-sha256");
    vaultId_ = ephemeralVaultId;
    revision_ = 1;
    dek_ = std::move(ephemeralDek);
    slot_ = UnlockSlot();
    legacyKey_ = std::move(derived);
    legacySalt_ = salt;
    legacyIterations_ = iterations;
    entries_ = parsedEntries;
    keyToEntryId_ = keyIndex;
    return true;
}

bool CredentialVault::unlock(const QString &masterPassword, QString *error)
{
    if (unlocked_) {
        if (error)
            error->clear();
        return true;
    }
    const int cooldown = unlockCooldownSecondsRemaining();
    if (cooldown > 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "连续解锁失败次数过多，请在 %1 秒后再试")
                         .arg(cooldown);
        }
        return false;
    }
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(filePath_, kMaxVaultSize, &raw, &readError)) {
        if (error) {
            *error = raw.isEmpty() && !QFileInfo::exists(filePath_)
                    && !QFileInfo(filePath_).isSymLink()
                ? QCoreApplication::translate("zetty", "密码保险库尚未创建")
                : QCoreApplication::translate("zetty", "无法读取密码保险库：%1").arg(readError);
        }
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "密码保险库文件格式无效");
        return false;
    }
    const QJsonObject root = doc.object();
    const int version = root.value(QStringLiteral("version")).toInt();
    QString localError;
    QString *effectiveError = error ? error : &localError;
    bool ok = false;
    if (version == 3) {
        ok = unlockV3(root, masterPassword, effectiveError);
    } else if (version == 1 || version == 2) {
        ok = unlockLegacy(root, version, masterPassword, effectiveError);
    } else {
        *effectiveError = QCoreApplication::translate("zetty", "密码保险库使用了不支持的格式版本");
        return false;
    }
    if (ok) {
        resetUnlockBackoff();
        return true;
    }
    if (effectiveError->contains(QCoreApplication::translate("zetty", "主密码错误"))) {
        ++failedUnlockAttempts_;
        int delaySeconds = 0;
        if (failedUnlockAttempts_ >= 8)
            delaySeconds = 15;
        else if (failedUnlockAttempts_ >= 5)
            delaySeconds = 5;
        else if (failedUnlockAttempts_ >= 3)
            delaySeconds = 2;
        if (delaySeconds > 0) {
            unlockCooldownUntilMs_ =
                QDateTime::currentMSecsSinceEpoch() + delaySeconds * 1000LL;
        }
    }
    return false;
}

int CredentialVault::unlockCooldownSecondsRemaining() const
{
    if (unlockCooldownUntilMs_ <= 0)
        return 0;
    const qint64 remainingMs =
        unlockCooldownUntilMs_ - QDateTime::currentMSecsSinceEpoch();
    if (remainingMs <= 0)
        return 0;
    return static_cast<int>((remainingMs + 999) / 1000);
}

void CredentialVault::resetUnlockBackoff()
{
    failedUnlockAttempts_ = 0;
    unlockCooldownUntilMs_ = 0;
}

void CredentialVault::lock()
{
    dek_.clear();
    legacyKey_.clear();
    cleanseByteArray(&legacySalt_);
    legacyIterations_ = 0;
    slot_ = UnlockSlot();
    vaultId_.clear();
    kdfName_.clear();
    formatVersion_ = 0;
    revision_ = 0;
    entries_.clear();
    keyToEntryId_.clear();
    unlocked_ = false;
}

bool CredentialVault::changeMasterPassword(const QString &currentPassword,
                                           const QString &newMasterPassword,
                                           QString *error)
{
    if (!verifyCurrentPassword(currentPassword, nullptr, error))
        return false;
    if (newMasterPassword.size() < minimumMasterPasswordLength()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "主密码至少需要 %1 个字符")
                         .arg(minimumMasterPasswordLength());
        }
        return false;
    }

    if (formatVersion_ >= 3) {
        const QByteArray newSalt = randomBytes(kV3SaltLen);
        if (newSalt.isEmpty()) {
            if (error)
                *error = opensslGenericError();
            return false;
        }
        ScryptParams params;
        SecretBuffer newKek;
        if (!deriveKeyScrypt(newMasterPassword, newSalt, params, &newKek, error))
            return false;
        UnlockSlot newSlot;
        if (!wrapDek(newKek, dek_, vaultId_, slot_.id, params, newSalt,
                     &newSlot, error)) {
            return false;
        }
        if (!writeRollingBackup(error))
            return false;
        const quint64 nextRev = revision_ + 1;
        if (!writeV3(vaultId_, nextRev, newSlot, entries_, error))
            return false;
        slot_ = newSlot;
        revision_ = nextRev;
        return true;
    }

    const QByteArray newSalt = randomBytes(kLegacySaltLen);
    if (newSalt.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    SecretBuffer newKey;
    if (!deriveKeyPbkdf2(newMasterPassword, newSalt, kdfIterations(),
                         &newKey, error)) {
        return false;
    }
    if (!writeRollingBackup(error))
        return false;
    if (!writeLegacyV2(entries_, dek_, newKey, newSalt, kdfIterations(), error))
        return false;
    legacyKey_ = std::move(newKey);
    legacySalt_ = newSalt;
    legacyIterations_ = kdfIterations();
    formatVersion_ = 2;
    return true;
}

bool CredentialVault::rotateDataKey(const QString &currentPassword,
                                    QString *error)
{
    SecretBuffer kek;
    if (!verifyCurrentPassword(currentPassword, &kek, error))
        return false;
    if (formatVersion_ < 3)
        return upgradeToV3(currentPassword, error);

    QByteArray rawNewDek = randomBytes(kKeyLen);
    if (rawNewDek.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    ByteArrayCleanser dekCleanser(&rawNewDek);
    SecretBuffer newDek(rawNewDek);

    const quint64 nextRev = revision_ + 1;
    QMap<QString, EncryptedEntry> reencrypted;
    QHash<QString, QString> newKeyIndex;
    for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
        if (it.value().deleted)
            continue;
        QString key;
        SecretBuffer secretBuf;
        if (!decryptEntryRecord(dek_, vaultId_, it.value(), &key, &secretBuf,
                                error)) {
            return false;
        }
        const QString newId = newEntryId();
        EncryptedEntry entry;
        if (!encryptEntryRecord(
                newDek, vaultId_, newId, key,
                QString::fromUtf8(secretBuf.constData(), secretBuf.size()),
                nextRev, &entry, error)) {
            return false;
        }
        reencrypted.insert(newId, entry);
        newKeyIndex.insert(key, newId);
    }

    const QByteArray newSalt = randomBytes(kV3SaltLen);
    if (newSalt.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    ScryptParams params;
    SecretBuffer newKek;
    if (!deriveKeyScrypt(currentPassword, newSalt, params, &newKek, error))
        return false;
    UnlockSlot newSlot;
    if (!wrapDek(newKek, newDek, vaultId_, slot_.id, params, newSalt,
                 &newSlot, error)) {
        return false;
    }
    if (!writeRollingBackup(error))
        return false;
    if (!writeV3(vaultId_, nextRev, newSlot, reencrypted, error))
        return false;
    dek_ = std::move(newDek);
    slot_ = newSlot;
    revision_ = nextRev;
    entries_ = reencrypted;
    keyToEntryId_ = newKeyIndex;
    return true;
}

bool CredentialVault::upgradeToV3(const QString &currentPassword,
                                  QString *error)
{
    if (!verifyCurrentPassword(currentPassword, nullptr, error))
        return false;
    if (formatVersion_ >= 3) {
        if (error)
            error->clear();
        return true;
    }
    const QString backupPath = filePath_ + QStringLiteral(".v2.bak");
    if (!writeBackupFile(backupPath, error))
        return false;

    const QString newId = newVaultId();
    QByteArray rawDek = randomBytes(kKeyLen);
    const QByteArray newSalt = randomBytes(kV3SaltLen);
    if (rawDek.isEmpty() || newSalt.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    ByteArrayCleanser dekCleanser(&rawDek);
    SecretBuffer newDek(rawDek);

    QMap<QString, EncryptedEntry> upgradedEntries;
    QHash<QString, QString> upgradedIndex;
    for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
        if (it.value().deleted)
            continue;
        QString key;
        SecretBuffer secretBuf;
        if (!decryptEntryRecord(dek_, vaultId_, it.value(), &key, &secretBuf,
                                error)) {
            return false;
        }
        const QString entryId = newEntryId();
        EncryptedEntry entry;
        if (!encryptEntryRecord(
                newDek, newId, entryId, key,
                QString::fromUtf8(secretBuf.constData(), secretBuf.size()),
                1, &entry, error)) {
            return false;
        }
        upgradedEntries.insert(entryId, entry);
        upgradedIndex.insert(key, entryId);
    }

    ScryptParams params;
    SecretBuffer kek;
    if (!deriveKeyScrypt(currentPassword, newSalt, params, &kek, error))
        return false;
    UnlockSlot slot;
    if (!wrapDek(kek, newDek, newId, QStringLiteral("master-default"), params,
                 newSalt, &slot, error)) {
        return false;
    }
    if (!writeV3(newId, 1, slot, upgradedEntries, error))
        return false;

    formatVersion_ = 3;
    kdfName_ = QStringLiteral("scrypt");
    vaultId_ = newId;
    revision_ = 1;
    dek_ = std::move(newDek);
    slot_ = slot;
    legacyKey_.clear();
    cleanseByteArray(&legacySalt_);
    legacyIterations_ = 0;
    entries_ = upgradedEntries;
    keyToEntryId_ = upgradedIndex;
    return true;
}

bool CredentialVault::exportEncrypted(const QString &currentPassword,
                                      const QString &exportPassword,
                                      const QString &exportFilePath,
                                      int *exportedCount,
                                      QString *error) const
{
    if (exportedCount)
        *exportedCount = 0;
    if (!verifyCurrentPassword(currentPassword, nullptr, error))
        return false;
    if (exportPassword.size() < minimumMasterPasswordLength()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "备份密码至少需要 %1 个字符")
                         .arg(minimumMasterPasswordLength());
        }
        return false;
    }
    if (exportFilePath.trimmed().isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "导出路径不能为空");
        return false;
    }
    const QFileInfo targetInfo(exportFilePath);
    if (targetInfo.isSymLink()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "拒绝覆盖符号链接目标");
        return false;
    }
    const QString targetDir = targetInfo.absolutePath();
    if (!QDir().mkpath(targetDir)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建导出目录 %1").arg(targetDir);
        return false;
    }

    const QString backupVaultId = newVaultId();
    QByteArray rawDek = randomBytes(kKeyLen);
    const QByteArray salt = randomBytes(kV3SaltLen);
    if (rawDek.isEmpty() || salt.isEmpty()) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    ByteArrayCleanser dekCleanser(&rawDek);
    SecretBuffer backupDek(rawDek);

    QMap<QString, EncryptedEntry> backupEntries;
    int count = 0;
    for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
        if (it.value().deleted)
            continue;
        QString key;
        SecretBuffer secretBuf;
        if (!decryptEntryRecord(dek_, vaultId_, it.value(), &key, &secretBuf,
                                error)) {
            return false;
        }
        QString secretText =
            QString::fromUtf8(secretBuf.constData(), secretBuf.size());
        StringCleanser textCleanser(&secretText);
        const QString newId = newEntryId();
        EncryptedEntry entry;
        if (!encryptEntryRecord(backupDek, backupVaultId, newId, key,
                                secretText, 1, &entry, error)) {
            return false;
        }
        backupEntries.insert(newId, entry);
        ++count;
    }

    ScryptParams params;
    SecretBuffer kek;
    if (!deriveKeyScrypt(exportPassword, salt, params, &kek, error))
        return false;
    UnlockSlot slot;
    if (!wrapDek(kek, backupDek, backupVaultId, QStringLiteral("backup-default"),
                 params, salt, &slot, error)) {
        return false;
    }

    const QByteArray bytes = serializeV3(
        backupVaultId, 1, slot, backupEntries,
        QStringLiteral("zetty-vault-backup"));
    if (bytes.size() > kMaxVaultSize) {
        if (error)
            *error = QCoreApplication::translate("zetty", "导出的备份文件过大");
        return false;
    }
    QSaveFile file(exportFilePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法写入备份文件：%1").arg(file.errorString());
        return false;
    }
    if (!makePrivate(file)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法设置备份文件权限：%1").arg(file.errorString());
        file.cancelWriting();
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法保存备份文件：%1").arg(file.errorString());
        return false;
    }
    if (exportedCount)
        *exportedCount = count;
    return true;
}

bool CredentialVault::importEncrypted(const QString &importFilePath,
                                      const QString &importPassword,
                                      ImportMergePolicy policy,
                                      ImportResult *result,
                                      QString *error)
{
    if (result)
        *result = ImportResult();
    if (!unlocked_) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请先解锁密码保险库");
        return false;
    }
    if (importPassword.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请输入备份密码");
        return false;
    }
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(importFilePath, kMaxVaultSize, &raw, &readError)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法读取备份文件：%1").arg(readError);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "备份文件格式无效");
        return false;
    }
    const QJsonObject root = doc.object();
    const int version = root.value(QStringLiteral("version")).toInt();

    QString srcVaultId;
    SecretBuffer srcDek;
    QMap<QString, EncryptedEntry> srcEntries;
    QHash<QString, QString> srcIndex;
    bool decrypted = false;
    if (version == 3) {
        decrypted = decryptV3Object(root, importPassword, &srcVaultId, nullptr,
                                    &srcDek, nullptr, &srcEntries, &srcIndex,
                                    error);
    } else if (version == 1 || version == 2) {
        decrypted = decryptLegacyObject(root, version, importPassword,
                                        &srcVaultId, &srcDek, nullptr, nullptr,
                                        nullptr, &srcEntries, &srcIndex, error);
    } else {
        if (error)
            *error = QCoreApplication::translate("zetty", "备份文件使用了不支持的格式版本");
        return false;
    }
    if (!decrypted)
        return false;

    QMap<QString, EncryptedEntry> updatedEntries = entries_;
    QHash<QString, QString> updatedIndex = keyToEntryId_;
    const quint64 nextRev = revision_ + 1;
    ImportResult stats;

    for (auto it = srcIndex.constBegin(); it != srcIndex.constEnd(); ++it) {
        const QString &logicalKey = it.key();
        const QString &srcEntryId = it.value();
        if (!srcEntries.contains(srcEntryId))
            continue;
        const EncryptedEntry &srcEntry = srcEntries.value(srcEntryId);
        if (srcEntry.deleted)
            continue;

        const QString existingId = updatedIndex.value(logicalKey);
        if (!existingId.isEmpty() && policy == ImportMergePolicy::SkipExisting) {
            ++stats.skipped;
            continue;
        }

        SecretBuffer secretBuf;
        if (!decryptEntryRecord(srcDek, srcVaultId, srcEntry, nullptr,
                                &secretBuf, error)) {
            return false;
        }
        QString secretText =
            QString::fromUtf8(secretBuf.constData(), secretBuf.size());
        StringCleanser textCleanser(&secretText);
        if (secretText.trimmed().isEmpty()) {
            ++stats.skipped;
            continue;
        }

        const QString targetId = existingId.isEmpty() ? newEntryId() : existingId;
        EncryptedEntry reencrypted;
        if (!encryptEntryRecord(dek_, vaultId_, targetId, logicalKey,
                                secretText, nextRev, &reencrypted, error)) {
            return false;
        }
        updatedEntries.insert(targetId, reencrypted);
        updatedIndex.insert(logicalKey, targetId);
        if (existingId.isEmpty())
            ++stats.added;
        else
            ++stats.overwritten;
    }

    if (stats.added > 0 || stats.overwritten > 0) {
        if (!writeRollingBackup(error))
            return false;
        if (formatVersion_ >= 3) {
            if (!writeV3(vaultId_, nextRev, slot_, updatedEntries, error))
                return false;
            revision_ = nextRev;
        } else {
            if (!writeLegacyV2(updatedEntries, dek_, legacyKey_, legacySalt_,
                               legacyIterations_, error)) {
                return false;
            }
            formatVersion_ = 2;
        }
        entries_ = updatedEntries;
        keyToEntryId_ = updatedIndex;
    }
    if (result)
        *result = stats;
    return true;
}

QStringList CredentialVault::keys() const
{
    if (!unlocked_)
        return QStringList();
    return keyToEntryId_.keys();
}

bool CredentialVault::contains(const QString &key) const
{
    return unlocked_ && keyToEntryId_.contains(key);
}

bool CredentialVault::readSecret(const QString &key, SecretBuffer *out,
                                 QString *error) const
{
    if (!unlocked_) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请先解锁密码保险库");
        return false;
    }
    const QString entryId = keyToEntryId_.value(key);
    if (entryId.isEmpty() || !entries_.contains(entryId)) {
        if (out)
            out->clear();
        return false;
    }
    return decryptEntryRecord(dek_, vaultId_, entries_.value(entryId),
                              nullptr, out, error);
}

QString CredentialVault::secret(const QString &key) const
{
    SecretBuffer buf;
    if (!readSecret(key, &buf, nullptr))
        return QString();
    return QString::fromUtf8(buf.constData(), buf.size());
}

bool CredentialVault::setSecret(const QString &key, const QString &secretValue,
                                QString *error)
{
    if (!unlocked_) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请先解锁密码保险库");
        return false;
    }
    if (key.trimmed().isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库条目名称不能为空");
        return false;
    }
    if (secretValue.trimmed().isEmpty())
        return removeSecret(key, error);

    QMap<QString, EncryptedEntry> updatedEntries = entries_;
    QHash<QString, QString> updatedIndex = keyToEntryId_;
    const QString existingId = updatedIndex.value(key);
    const QString entryId = existingId.isEmpty() ? newEntryId() : existingId;
    const quint64 nextRev = revision_ + 1;
    EncryptedEntry encrypted;
    if (!encryptEntryRecord(dek_, vaultId_, entryId, key, secretValue, nextRev,
                            &encrypted, error)) {
        return false;
    }
    updatedEntries.insert(entryId, encrypted);
    updatedIndex.insert(key, entryId);

    if (formatVersion_ >= 3) {
        if (!writeV3(vaultId_, nextRev, slot_, updatedEntries, error))
            return false;
        revision_ = nextRev;
    } else {
        if (!writeLegacyV2(updatedEntries, dek_, legacyKey_, legacySalt_,
                           legacyIterations_, error)) {
            return false;
        }
        formatVersion_ = 2;
    }
    entries_ = updatedEntries;
    keyToEntryId_ = updatedIndex;
    return true;
}

bool CredentialVault::removeSecret(const QString &key, QString *error)
{
    if (!unlocked_) {
        if (error)
            *error = QCoreApplication::translate("zetty", "请先解锁密码保险库");
        return false;
    }
    const QString entryId = keyToEntryId_.value(key);
    if (entryId.isEmpty() || !entries_.contains(entryId)) {
        if (error)
            error->clear();
        return true;
    }
    QMap<QString, EncryptedEntry> updatedEntries = entries_;
    QHash<QString, QString> updatedIndex = keyToEntryId_;
    updatedEntries.remove(entryId);
    updatedIndex.remove(key);

    if (formatVersion_ >= 3) {
        const quint64 nextRev = revision_ + 1;
        if (!writeV3(vaultId_, nextRev, slot_, updatedEntries, error))
            return false;
        revision_ = nextRev;
    } else {
        if (!writeLegacyV2(updatedEntries, dek_, legacyKey_, legacySalt_,
                           legacyIterations_, error)) {
            return false;
        }
        formatVersion_ = 2;
    }
    entries_ = updatedEntries;
    keyToEntryId_ = updatedIndex;
    return true;
}

} // namespace zetty
