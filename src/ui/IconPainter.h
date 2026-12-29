#pragma once

#include <QColor>
#include <QIcon>
#include <QRectF>

class QPainter;

namespace zerminal {

enum class IconType {
    Terminal,
    Server,
    Shield,
    Plus,
    Close,
    Settings,
    Connections,
    Search,
    More,
    SplitRight,
    SplitDown,
    Minimize,
    Maximize,
    Restore,
    WindowClose,
    Reconnect,
    History,
    Copy,
    Paste,
    Trash,
    Edit,
    Lock,
    Unlock,
    Key,
    Vault,
    Palette,
    Keyboard,
    Info,
    Check,
    ChevronUp,
    ChevronDown,
    ChevronLeft,
    ChevronRight,
    Upload,
    UploadFolder,
    Download,
    Folder,
    FolderOpen,
    Bookmark,
    File,
    Link,
    Refresh,
    Filter,
    ZoomIn,
    ZoomOut,
};

/// Paints a 24x24 vector icon into rect using the current painter transform.
void paintIcon(QPainter &painter, const QRectF &rect, IconType type, const QColor &color,
               qreal strokeWidth = 1.8);

QIcon makeIcon(IconType type, const QColor &color, int pixelSize = 18);

} // namespace zerminal
