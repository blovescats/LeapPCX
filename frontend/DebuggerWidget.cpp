#include "DebuggerWidget.h"
#include <QLabel>

DebuggerWidget::DebuggerWidget(BusDebugger *busDebugger, QWidget *parent)
    : QWidget(parent)
    , m_tabs(new QTabWidget(this))
    , m_hexViewer(new HexViewerWidget(busDebugger, this))
{
    buildTabs();

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_tabs);
}

void DebuggerWidget::buildTabs()
{
    // Tabs along the bottom, a la OllyDbg / x64dbg
    m_tabs->setTabPosition(QTabWidget::South);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);

    // Hex viewer is the live implementation; others remain placeholders.
    m_tabs->addTab(m_hexViewer,                                tr("Hex"));
    m_tabs->addTab(new QLabel(tr("Disassembly view"), m_tabs), tr("Disassembly"));
    m_tabs->addTab(new QLabel(tr("Breakpoints"),      m_tabs), tr("Breakpoints"));
    m_tabs->addTab(new QLabel(tr("Call stack"),        m_tabs), tr("Stack"));
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

QWidget *DebuggerWidget::tabWidget(int index) const
{
    if (index < 0 || index >= m_tabs->count())
        return 0;
    return m_tabs->widget(index);
}

void DebuggerWidget::setTabWidget(int index, QWidget *widget)
{
    if (index < 0 || index >= m_tabs->count() || !widget)
        return;

    const QString label = m_tabs->tabText(index);
    QWidget *old = m_tabs->widget(index);

    m_tabs->removeTab(index);
    m_tabs->insertTab(index, widget, label);

    delete old;

    m_tabs->setCurrentIndex(index);
}

void DebuggerWidget::showTab(int index)
{
    if (index >= 0 && index < m_tabs->count())
        m_tabs->setCurrentIndex(index);
}
