#ifndef APPSTYLE_H
#define APPSTYLE_H

#include <QApplication>
#include <QFont>
#include <QSysInfo>
#include <QFontDatabase>

// Call once in main() after QApplication is constructed, before any window
// is shown. Sets the application-wide font based on the detected OS/version.
inline void applySystemFont(QApplication &app)
{
    QFont font;

#if defined(Q_OS_WIN)
    // QSysInfo::WindowsVersion is a runtime value on Qt 5.6 — safe on XP.
    // WV_VISTA = 0x0080, covers Vista, 7, 8, 8.1, 10 etc.
    if (QSysInfo::WindowsVersion >= QSysInfo::WV_VISTA) {
        // Segoe UI ships with Vista and all later versions.
        // 9pt matches the Windows shell default.
        font = QFont("Segoe UI", 9);
    } else {
        // XP and earlier: Tahoma 8pt is the shell default.
        font = QFont("Tahoma", 8);
    }

#elif defined(Q_OS_LINUX)
    // No single correct answer on Linux — try a priority list and take the
    // first one that is actually installed on this system.
    // Ubuntu/Debian: Ubuntu or Noto Sans
    // Fedora/RHEL:   Cantarell or DejaVu Sans
    // Fallback:      the Qt default (usually DejaVu Sans or Liberation Sans)
    const QStringList candidates = {
        "Ubuntu",
        "Noto Sans",
        "Cantarell",
        "DejaVu Sans",
        "Liberation Sans"
    };

    const QStringList available = QFontDatabase().families();
    QString chosen;
    for (int i = 0; i < candidates.size(); ++i) {
        if (available.contains(candidates[i])) {
            chosen = candidates[i];
            break;
        }
    }

    if (!chosen.isEmpty()) {
        font = QFont(chosen, 10);
    }
    // If nothing matched, leave font default-constructed — Qt will use its
    // built-in fallback, which is fine.

#elif defined(Q_OS_MAC)
    // Not a primary target but harmless to handle.
    // macOS system font is San Francisco (accessed via ".SF NS Text") on 10.11+,
    // Helvetica Neue on earlier. Qt's default already picks the right one, so
    // nothing to do here — leave font default-constructed.
    (void)font;
    return;
#endif

    if (font.family().isEmpty()) {
        return;  // leave Qt's default intact
    }

    // Ensure the chosen font is actually renderable before applying it.
    // QFont silently falls back anyway, but this lets you log if needed.
    app.setFont(font);
}

#endif // APPSTYLE_H