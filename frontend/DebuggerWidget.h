#ifndef DEBUGGERWIDGET_H
#define DEBUGGERWIDGET_H

#include <QWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include "BusDebugger.h"
#include "HexViewerWidget.h"

// ---------------------------------------------------------------------------
// DebuggerWidget
// A tabbed container that lives inside the Debugger QDockWidget.
// Each tab will eventually hold a real sub-widget; for now they hold
// placeholder QLabels that you swap out as each view is built.
//
// Tab order (index):
//   0 - Hex
//   1 - Disassembly
//   2 - Breakpoints
//   3 - Stack
// ---------------------------------------------------------------------------
class DebuggerWidget : public QWidget
{
    Q_OBJECT

public:
    explicit DebuggerWidget(BusDebugger *busDebugger, QWidget *parent = 0);

    // Access the live hex viewer tab.
    HexViewerWidget *hexViewer() const { return m_hexViewer; }

    // Access a tab's widget by index so callers can swap placeholders out.
    // Returns 0 if the index is out of range.
    QWidget *tabWidget(int index) const;

    // Replace the widget at the given tab index with a new one.
    // The old widget is deleted. The tab label is preserved.
    void setTabWidget(int index, QWidget *widget);

    // Programmatically switch to a tab.
    void showTab(int index);

    // Expose the underlying QTabWidget for advanced use (e.g. addTab).
    QTabWidget *tabBar() const { return m_tabs; }

private:
    void buildTabs();

    QTabWidget      *m_tabs;
    HexViewerWidget *m_hexViewer;
};

#endif // DEBUGGERWIDGET_H