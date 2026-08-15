#ifndef CONSOLEWIDGET_H
#define CONSOLEWIDGET_H

#include <QWidget>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QFont>
#include <QSysInfo>
#include <QTimer>
#include <QList>
#include <stdint.h>

// ---------------------------------------------------------------------------
// ConsoleWidget
// A scrolling log pane with an optional command-input line at the bottom.
// Drop this directly into the Console QDockWidget via setWidget().
//
// Threading note
// --------------
// appendLine() and all public slots are meant to be called on the UI thread
// (via queued signal connections from the emulation core).  If the emulation
// thread emits signals faster than the UI thread can process them, Qt's own
// event queue fills up with QString copies before appendLine() is ever called.
// To keep that backlog cheap we do no widget work inside appendLine() itself —
// lines go into a fixed-size ring buffer and are batch-flushed to the
// QPlainTextEdit on a timer.  This caps repaint rate at kFlushIntervalMs
// regardless of how fast the core is logging.
// ---------------------------------------------------------------------------
class ConsoleWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ConsoleWidget(QWidget *parent = 0);

    // Append a line to the log.
    // colour is an optional HTML colour name/hex (e.g. "#ff4444" for errors).
    // Returns immediately — the line is queued and written to the widget on
    // the next timer flush (or immediately if called from onCommandSubmit).
    void appendLine(const QString &text, const QString &colour = QString());

    void clear();

    // --- Line-limit control ---
    // Maximum number of lines kept in the visible log widget.
    // 0 = no limit (use with care during long debug sessions).
    // The new limit takes effect on the next flush; it does NOT immediately
    // trim the document if you call it between flushes.
    // Expose via a settings dialog post-first-public-release.
    void     setLineLimit(uint16_t limit);
    uint16_t lineLimit() const { return m_consoleLineLimit; }

signals:
    void commandEntered(const QString &command);

public slots:
    void appendInfo   (const QString &text);
    void appendWarning(const QString &text);
    void appendError  (const QString &text);
    void appendUartLine(const QString &line);

private slots:
    void onCommandSubmit();
    void flushPending();   // called by m_flushTimer; also called directly
                           // from onCommandSubmit for zero-latency echo

private:
    void setupFont();

    // --- Line-limit bookkeeping ---
    // Default display-line cap.  0 = unlimited.
    // To change at runtime call setLineLimit(); to persist, expose it through
    // a settings dialog once GUI preferences are wired up.
    static const uint16_t kDefaultLineLimit = 2000;
    uint16_t              m_consoleLineLimit;

    // --- Pending-line ring buffer ---
    // appendLine() pushes here; flushPending() drains to the widget.
    // kMaxPendingLines caps memory between flushes: lines beyond the cap are
    // silently dropped and reported as "[N lines dropped]" on the next flush.
    // This is intentionally separate from kDefaultLineLimit so that a small
    // display limit doesn't also restrict the batch size.
    struct PendingLine { QString text; QString colour; };
    static const int kMaxPendingLines = 2000;  // pending buffer cap
    static const int kFlushIntervalMs = 100;   // flush at most 10x per second

    QList<PendingLine> m_pendingLines;
    int                m_droppedSinceFlush;    // overflow counter
    QTimer            *m_flushTimer;

    // --- Widgets ---
    QPlainTextEdit *m_log;
    QLineEdit      *m_input;
    QPushButton    *m_submitBtn;
    QPushButton    *m_clearBtn;
};

#endif // CONSOLEWIDGET_H
