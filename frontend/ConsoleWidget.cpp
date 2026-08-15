#include "ConsoleWidget.h"

ConsoleWidget::ConsoleWidget(QWidget *parent)
    : QWidget(parent)
    , m_consoleLineLimit(kDefaultLineLimit)
    , m_droppedSinceFlush(0)
    , m_flushTimer(new QTimer(this))
    , m_log(new QPlainTextEdit(this))
    , m_input(new QLineEdit(this))
    , m_submitBtn(new QPushButton(tr("Send"), this))
    , m_clearBtn(new QPushButton(tr("Clear"), this))
{
    // --- Log area ---
    m_log->setReadOnly(true);
    m_log->setWordWrapMode(QTextOption::NoWrap);

    // PRIMARY MEMORY LEAK FIX:
    // QTextDocument keeps a full undo/redo stack by default.  On a read-only
    // console log every appendPlainText / insertHtml call pushes an undo record
    // and they are NEVER freed by setMaximumBlockCount — only the visible
    // blocks are trimmed, while the undo history silently accumulates every
    // removed block in RAM.  At PUSH/POP debug logging rates this alone
    // accounts for most of the 25 → 90 MB growth seen at runtime.
    m_log->document()->setUndoRedoEnabled(false);

    // We manage block-count trimming ourselves inside flushPending() as a
    // single bulk pass per flush.  Telling Qt's own per-insert enforcer to
    // stand down (value 0 = no limit) avoids paying for it on every single
    // appendPlainText / insertHtml call inside the batch loop.
    m_log->setMaximumBlockCount(0);

    setupFont();

    // Dark terminal palette
    QPalette pal = m_log->palette();
    pal.setColor(QPalette::Base, QColor(0x1a, 0x1a, 0x1a));
    pal.setColor(QPalette::Text, QColor(0xcc, 0xcc, 0xcc));
    m_log->setPalette(pal);
    m_log->setStyleSheet("QPlainTextEdit { border: none; }");

    // --- Flush timer ---
    // appendLine() pushes to a fixed-size pending buffer instead of touching
    // the widget directly.  This timer drains the buffer at most 10x/sec so
    // repaints, layout reflows, and scroll updates are batched rather than
    // triggered per log line.  Without this, at emulation logging rates the
    // UI thread spends 100% of its time doing widget operations and hangs.
    connect(m_flushTimer, SIGNAL(timeout()), this, SLOT(flushPending()));
    m_flushTimer->start(kFlushIntervalMs);

    // --- Input row ---
    m_input->setPlaceholderText(tr("Enter command..."));
    m_input->setFont(m_log->font());

    connect(m_input,     SIGNAL(returnPressed()), this, SLOT(onCommandSubmit()));
    connect(m_submitBtn, SIGNAL(clicked()),        this, SLOT(onCommandSubmit()));
    connect(m_clearBtn,  SIGNAL(clicked()),        this, SLOT(clear()));

    // --- Layout ---
    QHBoxLayout *inputRow = new QHBoxLayout();
    inputRow->setSpacing(4);
    inputRow->setContentsMargins(0, 0, 0, 0);
    inputRow->addWidget(m_input);
    inputRow->addWidget(m_submitBtn);
    inputRow->addWidget(m_clearBtn);

    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setSpacing(2);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->addWidget(m_log);
    mainLayout->addLayout(inputRow);

    // --- Sanity checks (debug builds only) ---
    // Verify the two primary memory-management choices are actually in effect.
    Q_ASSERT_X(!m_log->document()->isUndoRedoEnabled(),
               "ConsoleWidget", "undo/redo must be disabled to prevent log memory leak");
    Q_ASSERT_X(m_log->maximumBlockCount() == 0,
               "ConsoleWidget", "Qt per-insert block cap must be off; we trim in flushPending()");
    Q_ASSERT_X(m_flushTimer->isActive(),
               "ConsoleWidget", "flush timer must be running");
    Q_ASSERT_X(m_flushTimer->interval() == kFlushIntervalMs,
               "ConsoleWidget", "flush timer interval mismatch");
    Q_ASSERT_X(m_consoleLineLimit == kDefaultLineLimit,
               "ConsoleWidget", "line limit not initialised to default");
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void ConsoleWidget::appendLine(const QString &text, const QString &colour)
{
    // Push to the pending buffer; flushPending() will write to the widget.
    // If the buffer is full, drop the line and count it for the overflow notice.
    if (m_pendingLines.size() >= kMaxPendingLines) {
        ++m_droppedSinceFlush;
        return;
    }
    PendingLine pl;
    pl.text   = text;
    pl.colour = colour;
    m_pendingLines.append(pl);
}

void ConsoleWidget::appendInfo   (const QString &t) { appendLine(t); }
void ConsoleWidget::appendWarning(const QString &t) { appendLine(t, "#e8c040"); }
void ConsoleWidget::appendError  (const QString &t) { appendLine(t, "#ff5555"); }

void ConsoleWidget::appendUartLine(const QString &line)
{
    appendLine(QString("[UART] ") + line, "#55dddd");
}

void ConsoleWidget::clear()
{
    // Discard both the widget content and anything still pending in the buffer.
    m_log->clear();
    m_pendingLines.clear();
    m_droppedSinceFlush = 0;
}

// ---------------------------------------------------------------------------
// Line-limit control
// ---------------------------------------------------------------------------

void ConsoleWidget::setLineLimit(uint16_t limit)
{
    m_consoleLineLimit = limit;
    // The new limit is picked up on the next flushPending() call.
    // We do not trim the widget document here — that avoids a potentially
    // expensive cursor walk in a non-flush context and keeps setLineLimit()
    // cheap to call from a settings dialog callback.
}

// ---------------------------------------------------------------------------
// Private slot: batch flush  (called by m_flushTimer and onCommandSubmit)
// ---------------------------------------------------------------------------

void ConsoleWidget::flushPending()
{
    // --- Fast path: nothing buffered ---
    if (m_pendingLines.isEmpty() && m_droppedSinceFlush == 0)
        return;

    // --- Report any overflow ---
    if (m_droppedSinceFlush > 0) {
        // Prepend the notice so it appears just before the surviving lines
        // in this batch, making it clear which gap it refers to.
        PendingLine notice;
        notice.text   = QString("[%1 line(s) dropped — console buffer overflow]")
                            .arg(m_droppedSinceFlush);
        notice.colour = "#ff8800";
        m_pendingLines.prepend(notice);
        m_droppedSinceFlush = 0;
    }

    // --- Trim old lines from the document if the limit would be exceeded ---
    //
    // QPlainTextEdit::blockCount() equals the number of visible lines after
    // the first append (the initial empty block is replaced in-place by the
    // first appendPlainText call, so blockCount stays at 1 for that first
    // line rather than jumping to 2).  This means our arithmetic is exact:
    //   needed after flush  = blockCount + incoming
    //   must remove from top = max(0, needed - limit)
    //
    // We do this ONCE per flush instead of once per line (Qt's own
    // setMaximumBlockCount mechanism), saving N-1 cursor walks per batch.
    if (m_consoleLineLimit > 0) {
        const int currentBlocks = m_log->document()->blockCount();
        const int incoming      = m_pendingLines.size();
        const int excess        = currentBlocks + incoming
                                  - static_cast<int>(m_consoleLineLimit);

        if (excess > 0) {
            // Guard: never try to remove the very last block; QTextDocument
            // always keeps at least one.  In practice this only triggers when
            // incoming alone exceeds the limit (pathological batch), and the
            // first appendPlainText below will fill the surviving empty block.
            const int safeRemove = qMin(excess, currentBlocks - 1);
            if (safeRemove > 0) {
                QTextCursor trim(m_log->document());
                trim.movePosition(QTextCursor::Start);
                trim.movePosition(QTextCursor::NextBlock,
                                  QTextCursor::KeepAnchor, safeRemove);
                trim.removeSelectedText();
            }
        }
        // If excess <= 0: document is below the limit — nothing to remove.
        // This is the common case during normal operation and costs only the
        // blockCount() call + the two comparisons above.
    }

    // --- Batch-append with repaints suppressed ---
    // setUpdatesEnabled(false) prevents a repaint + scroll recalculation on
    // every individual append.  One repaint fires when we re-enable updates.
    m_log->setUpdatesEnabled(false);

    for (int i = 0; i < m_pendingLines.size(); ++i) {
        const PendingLine &pl = m_pendingLines.at(i);
        if (pl.colour.isEmpty()) {
            m_log->appendPlainText(pl.text);
        } else {
            // Use a fresh cursor moved to End each iteration.  We intentionally
            // do NOT call m_log->setTextCursor() during the batch — that would
            // trigger internal scroll machinery on every coloured line.
            QTextCursor cur(m_log->document());
            cur.movePosition(QTextCursor::End);
            cur.insertHtml(QString("<span style=\"color:%1;\">%2</span><br>")
                           .arg(pl.colour)
                           .arg(pl.text.toHtmlEscaped()));
        }
    }

    m_log->setUpdatesEnabled(true);

    // Single scroll-to-bottom after the whole batch.
    m_log->moveCursor(QTextCursor::End);
    m_log->ensureCursorVisible();

    m_pendingLines.clear();
}

// ---------------------------------------------------------------------------
// Private slots
// ---------------------------------------------------------------------------

void ConsoleWidget::onCommandSubmit()
{
    const QString cmd = m_input->text().trimmed();
    if (cmd.isEmpty())
        return;

    appendLine("> " + cmd, "#88ccff");
    m_input->clear();

    // Flush immediately so the echoed command appears without waiting for the
    // next timer tick (otherwise the user sees a 0-100 ms delay before their
    // own input shows up).
    flushPending();

    emit commandEntered(cmd);
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

void ConsoleWidget::setupFont()
{
    QFont font;

#if defined(Q_OS_WIN)
    if (QSysInfo::WindowsVersion >= QSysInfo::WV_VISTA) {
        font.setFamily("Consolas");
        font.setPointSize(9);
    } else {
        font.setFamily("Courier New");
        font.setPointSize(8);
    }
#elif defined(Q_OS_LINUX)
    font.setFamily("DejaVu Sans Mono");
    font.setPointSize(9);
#else
    font.setFamily("Menlo");
    font.setPointSize(10);
#endif

    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    m_log->setFont(font);
}
