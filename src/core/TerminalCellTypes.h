#pragma once

#include <QString>
#include <QtGlobal>

#include <cstdint>

namespace zerminal {

struct TermColor {
    enum Kind {
        Default = 0,
        Indexed = 1,
        Rgb = 2,
    };

    Kind kind = Default;
    uint32_t value = 0;

    static TermColor defaultColor() { return TermColor(); }
    static TermColor indexed(int index)
    {
        TermColor c;
        c.kind = Indexed;
        c.value = static_cast<uint32_t>(index & 0xff);
        return c;
    }
    static TermColor rgb(int r, int g, int b)
    {
        TermColor c;
        c.kind = Rgb;
        c.value = (static_cast<uint32_t>(qBound(0, r, 255)) << 16)
            | (static_cast<uint32_t>(qBound(0, g, 255)) << 8)
            | static_cast<uint32_t>(qBound(0, b, 255));
        return c;
    }
    bool isDefault() const { return kind == Default; }
    bool operator==(const TermColor &o) const { return kind == o.kind && value == o.value; }
    bool operator!=(const TermColor &o) const { return !(*this == o); }
};

struct CellAttributes {
    bool bold = false;
    bool dim = false;
    bool italic = false;
    bool underline = false;
    bool blink = false;
    bool reverse = false;
    bool hidden = false;
    bool strikethrough = false;

    bool operator==(const CellAttributes &o) const
    {
        return bold == o.bold && dim == o.dim && italic == o.italic
            && underline == o.underline && blink == o.blink && reverse == o.reverse
            && hidden == o.hidden && strikethrough == o.strikethrough;
    }
    bool operator!=(const CellAttributes &o) const { return !(*this == o); }
};

struct Cell {
    QString glyph = QStringLiteral(" ");
    TermColor fg;
    TermColor bg;
    CellAttributes attrs;
    /// 1 = normal cell, 2 = leading cell of a double-width glyph,
    /// 0 = trailing placeholder of a double-width glyph.
    int width = 1;
};

} // namespace zerminal
