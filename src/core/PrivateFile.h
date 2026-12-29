#pragma once

#include <QFileDevice>

namespace zerminal {

// Apply to a newly opened file before writing any data, including the
// temporary file used by QSaveFile. Windows QFile permissions only govern
// the read-only flag, not who can open the file.
bool makePrivate(QFileDevice &file, QString *error = nullptr);

} // namespace zerminal
