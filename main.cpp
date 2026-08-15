#include <QApplication>
#include <QIcon>
#include "frontend/MainWindow.h"
#include "frontend/AppStyle.h"
#include "core/EmulatorCore.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName("LeapPCX");
    app.setApplicationVersion("0.1.0");
    app.setOrganizationName("LeapPCX");

    // ---------------------------------------------------------------------------
    // Window / taskbar icon
    //
    // Windows: the .exe file icon (Explorer + taskbar button) is set by the
    //          IDI_ICON1 entry in app.rc — Windows does that automatically with
    //          zero code here. We additionally call setWindowIcon so Qt's own
    //          title bar chrome renders the same image. We embed the PNG via
    //          the same icons.qrc used on Linux so the code path is identical.
    //
    // Linux:   no icon can be packed into the ELF binary by the OS toolchain,
    //          so we compile the PNG into the binary via Qt's resource system
    //          (icons.qrc → qt5_add_resources in CMakeLists.txt). Most desktop
    //          environments (KDE, GNOME, XFCE) will pick up setWindowIcon for
    //          the taskbar as long as the window is shown before the icon is set.
    //          For a proper launcher icon you'd also install a .desktop file +
    //          PNG into /usr/share, but that's a packaging concern, not a build
    //          concern.
    // ---------------------------------------------------------------------------
    app.setWindowIcon(QIcon(":/icons/leappcx.png"));
	applySystemFont(app);

    // Register EmulatorCore::State so it can cross the thread boundary as a
    // queued signal argument (stateChanged connects UI slots across threads).
    qRegisterMetaType<EmulatorCore::State>("EmulatorCore::State");

    // Register QMap<QString,quint32> for the registersChanged() signal which
    // also crosses the emulation→UI thread boundary as a queued connection.
    qRegisterMetaType< QMap<QString,quint32> >("QMap<QString,quint32>");

    MainWindow window;
    window.show();

    return app.exec();
}