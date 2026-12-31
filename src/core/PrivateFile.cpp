#include "core/PrivateFile.h"
#include <QCoreApplication>

#ifdef Q_OS_WIN
#include <windows.h>
#include <aclapi.h>
#include <io.h>
#include <system_error>
#endif

namespace zetty {

bool makePrivate(QFileDevice &file, QString *error)
{
#ifdef Q_OS_WIN
    const auto fail = [error](DWORD code) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法限制文件访问权限：%1")
                         .arg(QString::fromLocal8Bit(std::system_category().message(code).c_str()));
        return false;
    };
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return fail(GetLastError());
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenUser, user, sizeof(user), &size);
    const DWORD tokenError = GetLastError();
    CloseHandle(token);
    if (!ok)
        return fail(tokenError);

    alignas(ACL) BYTE storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
    auto *acl = reinterpret_cast<PACL>(storage);
    if (!InitializeAcl(acl, sizeof(storage), ACL_REVISION)
        || !AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS,
                                reinterpret_cast<TOKEN_USER *>(user)->User.Sid))
        return fail(GetLastError());

    // Reopen the same object with WRITE_DAC, without resolving its path again.
    const int fd = file.handle();
    if (fd < 0)
        return fail(ERROR_INVALID_HANDLE);
    HANDLE handle = ReOpenFile(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), WRITE_DAC | READ_CONTROL,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (handle == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    const DWORD result = SetSecurityInfo(handle, SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, acl, nullptr);
    CloseHandle(handle);
    return result == ERROR_SUCCESS || fail(result);
#else
    if (file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return true;
    if (error)
        *error = QCoreApplication::translate("zetty", "无法限制文件访问权限：%1").arg(file.errorString());
    return false;
#endif
}

} // namespace zetty
