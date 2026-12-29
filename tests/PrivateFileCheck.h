#pragma once

#include <QFile>
#ifdef Q_OS_WIN
#include <windows.h>
#include <aclapi.h>
#endif

inline bool ownerOnly(const QString &path)
{
#ifdef Q_OS_WIN
    auto name = path.toStdWString();
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                              &owner, nullptr, &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return false;
    void *entry = nullptr;
    const bool single = acl && acl->AceCount == 1 && GetAce(acl, 0, &entry);
    auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(entry);
    const bool ok = single && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE
        && EqualSid(owner, &ace->SidStart) && (ace->Mask & FILE_WRITE_DATA)
        && (ace->Mask & FILE_READ_DATA);
    LocalFree(descriptor);
    return ok;
#else
    const auto perms = QFile::permissions(path);
    return perms.testFlag(QFileDevice::ReadOwner) && perms.testFlag(QFileDevice::WriteOwner)
        && !perms.testFlag(QFileDevice::ReadGroup) && !perms.testFlag(QFileDevice::ReadOther);
#endif
}
