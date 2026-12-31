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
    bool matchesPrincipal = single && ace && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE
        && EqualSid(owner, &ace->SidStart);
    if (single && ace && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && !matchesPrincipal) {
        // Elevated accounts (e.g. Administrators on CI runners) can own files
        // under the group SID while makePrivate() grants access to TokenUser.
        HANDLE token = nullptr;
        alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD size = 0;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            if (GetTokenInformation(token, TokenUser, user, sizeof(user), &size))
                matchesPrincipal = EqualSid(reinterpret_cast<TOKEN_USER *>(user)->User.Sid,
                                            &ace->SidStart);
            CloseHandle(token);
        }
    }
    const bool ok = matchesPrincipal && (ace->Mask & FILE_WRITE_DATA)
        && (ace->Mask & FILE_READ_DATA);
    LocalFree(descriptor);
    return ok;
#else
    const auto perms = QFile::permissions(path);
    return perms.testFlag(QFileDevice::ReadOwner) && perms.testFlag(QFileDevice::WriteOwner)
        && !perms.testFlag(QFileDevice::ReadGroup) && !perms.testFlag(QFileDevice::ReadOther);
#endif
}
