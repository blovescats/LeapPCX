#include "HexViewerWidget.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFontDatabase>
#include <QSizePolicy>
#include <QIntValidator>
#include <QFrame>
#include <cstring>

// ---------------------------------------------------------------------------
// Colour palette — dark theme matching a typical debugger aesthetic
// ---------------------------------------------------------------------------
static const QColor COL_BG          (0x1E, 0x1E, 0x1E);
static const QColor COL_BG_ALT      (0x25, 0x25, 0x25); // alternating row tint
static const QColor COL_ADDR        (0x85, 0x85, 0xCC); // blue-grey for addresses
static const QColor COL_HEX_SAFE    (0xD4, 0xD4, 0xD4); // normal byte
static const QColor COL_HEX_UNSAFE  (0x55, 0x55, 0x55); // "??" for MMIO/unmapped
static const QColor COL_ASCII       (0xA8, 0xD8, 0x80); // green for ASCII
static const QColor COL_ASCII_DOT   (0x55, 0x66, 0x44); // dim dot for non-printable
static const QColor COL_CURSOR_BG   (0x26, 0x4F, 0x78); // VS-Code selection blue
static const QColor COL_CURSOR_BORD (0x52, 0x9B, 0xD8);
static const QColor COL_SEP         (0x3A, 0x3A, 0x3A); // column separator
static const QColor COL_REGION_RAM  (0x50, 0xD0, 0x80); // green
static const QColor COL_REGION_ROM  (0x70, 0xB0, 0xFF); // blue
static const QColor COL_REGION_VRAM (0xFF, 0xC0, 0x55); // amber
static const QColor COL_REGION_MMIO (0xFF, 0x77, 0x77); // red
static const QColor COL_REGION_CART (0xCC, 0x88, 0xFF); // purple
static const QColor COL_TOOLBAR_BG  (0x2D, 0x2D, 0x2D);
static const QColor COL_STATUS_TXT  (0x99, 0x99, 0x99);

// Region color by address
static QColor regionColor(uint32_t addr)
{
    if (addr <= 0x003FFFFFu)                                 return COL_REGION_ROM;
    if (addr >= 0x01800000u && addr <= 0x0180FFFFu)          return COL_REGION_MMIO;
    if (addr >= 0x03000000u && addr <= 0x0302FFFFu)          return COL_REGION_VRAM;
    if (addr >= 0x3C000000u && addr <= 0x3FFFFFFFu)          return COL_REGION_RAM;
    if (addr >= 0x40000000u && addr <= 0x403FFFFFu)          return COL_REGION_ROM;
    if (addr >= 0x80000000u && addr <= 0x80FFFFFFu)          return COL_REGION_CART;
    return COL_HEX_UNSAFE;
}

// Maps Windows-1252 bytes 0x80 - 0x9F to their Unicode codepoints.
// The 5 undefined positions (0x81, 0x8D, 0x8F, 0x90, 0x9D) are 0
// and will be rendered as dots.
static const uint16_t w1252_high[32] = {
    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, // 80-87
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x0000, 0x017D, 0x0000, // 88-8F
    0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, // 90-97
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178, // 98-9F
};

// ---------------------------------------------------------------------------
// HexViewerWidget
// ---------------------------------------------------------------------------

HexViewerWidget::HexViewerWidget(BusDebugger *debugger, QWidget *parent)
    : QWidget(parent)
    , m_debugger(debugger)
    , m_topRow(0)
    , m_cursorAddr(0)
    , m_cursorNibble(0)
    , m_cursorInAscii(false)
    , m_hasFocus(false)
    , m_editable(false)
    , m_charW(8)
    , m_rowH(16)
    , m_baseline(12)
    , m_colAddr(4)
    , m_colHex(0)
    , m_colAscii(0)
    , m_totalW(0)
{
    // Prefer Courier New (ships with Windows XP), fall back to any monospace.
    QFont f("Courier New", 9);
    f.setStyleHint(QFont::TypeWriter);
    f.setFixedPitch(true);
    m_font = f;

    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(200, 100);

    buildUi();
    recalcLayout();
}

// ---------------------------------------------------------------------------
// buildUi — create toolbar + viewport, wire signals
// ---------------------------------------------------------------------------

void HexViewerWidget::buildUi()
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // -----------------------------------------------------------------------
    // Toolbar
    // -----------------------------------------------------------------------
    m_toolbar = new QWidget(this);
    m_toolbar->setAutoFillBackground(true);
    {
        QPalette pal = m_toolbar->palette();
        pal.setColor(QPalette::Window, COL_TOOLBAR_BG);
        m_toolbar->setPalette(pal);
    }
    m_toolbar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    QVBoxLayout *tbvl = new QVBoxLayout(m_toolbar);
    tbvl->setContentsMargins(4, 3, 4, 3);
    tbvl->setSpacing(3);

    // Row 1: address bar + jump + preset buttons
    QHBoxLayout *row1 = new QHBoxLayout();
    row1->setSpacing(4);

    QLabel *addrLbl = new QLabel(tr("Address:"), m_toolbar);
    addrLbl->setStyleSheet("color: #ccc; font-size: 8pt;");

    m_addrEdit = new QLineEdit(m_toolbar);
    m_addrEdit->setPlaceholderText("00000000");
    m_addrEdit->setMaxLength(8);
    m_addrEdit->setFixedWidth(70);
    m_addrEdit->setStyleSheet(
        "QLineEdit { background:#111; color:#ddd; border:1px solid #444;"
        " font-family:'Courier New',monospace; font-size:8pt; padding:1px 3px; }");

    m_jumpBtn = new QPushButton(tr("Jump"), m_toolbar);
    m_jumpBtn->setFixedWidth(40);
    m_jumpBtn->setStyleSheet(
        "QPushButton { background:#3a3a3a; color:#ccc; border:1px solid #555;"
        " padding:2px 4px; font-size:8pt; }"
        "QPushButton:hover { background:#4a4a4a; }"
        "QPushButton:pressed { background:#222; }");

    // Separator
    QFrame *sep1 = new QFrame(m_toolbar);
    sep1->setFrameShape(QFrame::VLine);
    sep1->setStyleSheet("color:#444;");

    m_btnBios  = new QPushButton("BIOS",  m_toolbar);
    m_btnRam   = new QPushButton("RAM",   m_toolbar);
    m_btnVram  = new QPushButton("VRAM",  m_toolbar);
    m_btnCart  = new QPushButton("Cart",  m_toolbar);
    m_btnAudio = new QPushButton("Audio", m_toolbar);
    m_btnMmio  = new QPushButton("MMIO",  m_toolbar);

    QString presetStyle =
        "QPushButton { background:#2a2a3a; color:#aac; border:1px solid #445;"
        " padding:2px 5px; font-size:8pt; }"
        "QPushButton:hover { background:#3a3a5a; color:#ccf; }"
        "QPushButton:pressed { background:#111; }";
    m_btnBios ->setStyleSheet(presetStyle);
    m_btnRam  ->setStyleSheet(presetStyle);
    m_btnVram ->setStyleSheet(presetStyle);
    m_btnCart ->setStyleSheet(presetStyle);
    m_btnAudio->setStyleSheet(presetStyle);
    m_btnMmio ->setStyleSheet(presetStyle);

    row1->addWidget(addrLbl);
    row1->addWidget(m_addrEdit);
    row1->addWidget(m_jumpBtn);
    row1->addWidget(sep1);
    row1->addWidget(m_btnBios);
    row1->addWidget(m_btnRam);
    row1->addWidget(m_btnVram);
    row1->addWidget(m_btnCart);
    row1->addWidget(m_btnAudio);
    row1->addWidget(m_btnMmio);
    row1->addStretch(1);

    // Row 2: scroll controls + region label
    QHBoxLayout *row2 = new QHBoxLayout();
    row2->setSpacing(4);

    QLabel *scrollLbl = new QLabel(tr("Scroll by:"), m_toolbar);
    scrollLbl->setStyleSheet("color:#ccc; font-size:8pt;");

    m_scrollByEdit = new QLineEdit(m_toolbar);
    m_scrollByEdit->setText("16");
    m_scrollByEdit->setFixedWidth(50);
    m_scrollByEdit->setValidator(new QIntValidator(1, 999999, m_scrollByEdit));
    m_scrollByEdit->setStyleSheet(
        "QLineEdit { background:#111; color:#ddd; border:1px solid #444;"
        " font-family:'Courier New',monospace; font-size:8pt; padding:1px 3px; }");

    QLabel *linesLbl = new QLabel(tr("lines"), m_toolbar);
    linesLbl->setStyleSheet("color:#ccc; font-size:8pt;");

    m_scrollUpBtn = new QPushButton(tr("\342\226\262 Up"), m_toolbar);
    m_scrollDownBtn = new QPushButton(tr("\342\226\274 Down"), m_toolbar);

    QString scrollBtnStyle =
        "QPushButton { background:#2a3a2a; color:#8c8; border:1px solid #454;"
        " padding:2px 6px; font-size:8pt; }"
        "QPushButton:hover { background:#3a4a3a; }"
        "QPushButton:pressed { background:#111; }";
    m_scrollUpBtn  ->setStyleSheet(scrollBtnStyle);
    m_scrollDownBtn->setStyleSheet(scrollBtnStyle);

    // Separator
    QFrame *sep2 = new QFrame(m_toolbar);
    sep2->setFrameShape(QFrame::VLine);
    sep2->setStyleSheet("color:#444;");

    m_regionLabel = new QLabel(tr("Unmapped"), m_toolbar);
    m_regionLabel->setStyleSheet("color:#666; font-size:8pt; font-style:italic;");

    row2->addWidget(scrollLbl);
    row2->addWidget(m_scrollByEdit);
    row2->addWidget(linesLbl);
    row2->addWidget(m_scrollUpBtn);
    row2->addWidget(m_scrollDownBtn);
    row2->addWidget(sep2);
    row2->addWidget(m_regionLabel);
    row2->addStretch(1);

    tbvl->addLayout(row1);
    tbvl->addLayout(row2);

    // -----------------------------------------------------------------------
    // Viewport — a plain QWidget we paint into
    // -----------------------------------------------------------------------
    m_viewport = new QWidget(this);
    m_viewport->setAutoFillBackground(true);
    {
        QPalette pal = m_viewport->palette();
        pal.setColor(QPalette::Window, COL_BG);
        m_viewport->setPalette(pal);
    }
    m_viewport->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_viewport->setFocusProxy(this);
    m_viewport->installEventFilter(this);

    mainLayout->addWidget(m_toolbar);
    mainLayout->addWidget(m_viewport, 1);

    // -----------------------------------------------------------------------
    // Signal wiring
    // -----------------------------------------------------------------------
    connect(m_jumpBtn,       SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_addrEdit,      SIGNAL(returnPressed()), this, SLOT(onAddrBarReturnPressed()));
    connect(m_scrollUpBtn,   SIGNAL(clicked()), this, SLOT(onScrollUp()));
    connect(m_scrollDownBtn, SIGNAL(clicked()), this, SLOT(onScrollDown()));

    connect(m_btnBios,  SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_btnRam,   SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_btnVram,  SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_btnCart,  SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_btnAudio, SIGNAL(clicked()), this, SLOT(onJumpPressed()));
    connect(m_btnMmio,  SIGNAL(clicked()), this, SLOT(onJumpPressed()));

    // Use lambda-free style for Qt 4/5 compatibility (GCC 4.9)
    // We'll override the clicked() to check sender() in onJumpPressed
}

// ---------------------------------------------------------------------------
// recalcLayout
// ---------------------------------------------------------------------------
void HexViewerWidget::recalcLayout()
{
    QFontMetrics fm(m_font);
    m_charW    = fm.width(QChar('F'));
    m_rowH     = fm.height() + 3;  // 3px padding between rows
    m_baseline = fm.ascent() + 1;

    // Column positions (relative to viewport left edge):
    // [4px pad] [8-char address] [2-char gap] [3-char * 8 bytes] [1-char gap]
    //           [3-char * 8 bytes] [2-char gap] [16-char ASCII] [4px pad]
    m_colAddr  = 4;
    int afterAddr = m_colAddr + 8 * m_charW + m_charW; // 8 hex digits + 1 gap
    m_colHex   = afterAddr;
    // Each byte: 2 hex chars + 1 space = 3 chars; group of 8 = 24 chars; then gap
    int hexGroupW = 8 * 3 * m_charW;
    int groupGap  = m_charW;
    m_colAscii = m_colHex + hexGroupW * 2 + groupGap + m_charW * 2;
    m_totalW   = m_colAscii + BYTES_PER_ROW * m_charW + 4;
}

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------
int HexViewerWidget::visibleRowCount() const
{
    int h = m_viewport->height();
    if (h <= 0) return 1;
    return (h + m_rowH - 1) / m_rowH;
}

void HexViewerWidget::clampTopRow()
{
    quint64 maxRow = TOTAL_ROWS - static_cast<quint64>(visibleRowCount());
    if (m_topRow > maxRow)
        m_topRow = maxRow;
}

// ---------------------------------------------------------------------------
// jumpToAddr
// ---------------------------------------------------------------------------
void HexViewerWidget::jumpToAddr(uint32_t addr)
{
    m_topRow = addrToRow(addr & ~0xFu);
    clampTopRow();
    // Update address bar to reflect actual (aligned) address
    m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
    // Update region label
    m_regionLabel->setText(m_debugger->regionName(rowToAddr(m_topRow)));
    m_viewport->update();
}

// ---------------------------------------------------------------------------
// Slots
// ---------------------------------------------------------------------------
void HexViewerWidget::onJumpPressed()
{
    // Check if a preset button was the sender
    QObject *s = sender();
    if      (s == m_btnBios)  { jumpToAddr(0x00000000u); return; }
    else if (s == m_btnRam)   { jumpToAddr(0x3C000000u); return; }
    else if (s == m_btnVram)  { jumpToAddr(0x03000000u); return; }
    else if (s == m_btnCart)  { jumpToAddr(0x80000000u); return; }
    else if (s == m_btnAudio) { jumpToAddr(0x01804000u); return; }
    else if (s == m_btnMmio)  { jumpToAddr(0x01800000u); return; }

    // Otherwise parse the address bar
    onAddrBarReturnPressed();
}

void HexViewerWidget::onAddrBarReturnPressed()
{
    bool ok = false;
    QString text = m_addrEdit->text().trimmed();
    // Accept with or without 0x prefix
    if (text.startsWith("0x") || text.startsWith("0X"))
        text = text.mid(2);
    uint32_t addr = text.toULong(&ok, 16);
    if (ok)
        jumpToAddr(addr);
}

void HexViewerWidget::onScrollUp()
{
    bool ok = false;
    quint64 lines = static_cast<quint64>(m_scrollByEdit->text().toULong(&ok));
    if (!ok || lines == 0) lines = 1;
    if (m_topRow >= lines)
        m_topRow -= lines;
    else
        m_topRow = 0;
    m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
    m_regionLabel->setText(m_debugger->regionName(rowToAddr(m_topRow)));
    m_viewport->update();
}

void HexViewerWidget::onScrollDown()
{
    bool ok = false;
    quint64 lines = static_cast<quint64>(m_scrollByEdit->text().toULong(&ok));
    if (!ok || lines == 0) lines = 1;
    m_topRow += lines;
    clampTopRow();
    m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
    m_regionLabel->setText(m_debugger->regionName(rowToAddr(m_topRow)));
    m_viewport->update();
}

void HexViewerWidget::onEmulatorPaused()
{
    m_editable = true;
    m_viewport->update();
}

void HexViewerWidget::onEmulatorResumed()
{
    m_editable = false;
    m_viewport->update();
}

// ---------------------------------------------------------------------------
// paintEvent — the core of the viewer
// ---------------------------------------------------------------------------
void HexViewerWidget::paintEvent(QPaintEvent * /*event*/)
{
    // Drawing is handled by drawViewport(), called from eventFilter when
    // m_viewport receives its QEvent::Paint.  This override is a no-op so
    // Qt's widget machinery doesn't complain about a missing paintEvent.
}

void HexViewerWidget::drawViewport()
{
    QPainter p(m_viewport);
    p.setFont(m_font);

    const int vw = m_viewport->width();
    const int vh = m_viewport->height();
    p.fillRect(0, 0, vw, vh, COL_BG);

    // Draw vertical separator lines between columns
    p.setPen(COL_SEP);
    int sepHex   = m_colHex - m_charW / 2;
    int sepAscii = m_colAscii - m_charW / 2;
    p.drawLine(sepHex,   0, sepHex,   vh);
    p.drawLine(sepAscii, 0, sepAscii, vh);

    // Draw a mid-group separator inside the hex area (between bytes 7 and 8)
    int midHex = m_colHex + 8 * 3 * m_charW + m_charW / 2;
    QPen midPen(COL_SEP);
    midPen.setStyle(Qt::DotLine);
    p.setPen(midPen);
    p.drawLine(midHex, 0, midHex, vh);

    const int visRows = visibleRowCount();

    for (int r = 0; r < visRows; ++r) {
        quint64 row     = m_topRow + static_cast<quint64>(r);
        if (row >= TOTAL_ROWS) break;

        uint32_t rowAddr = rowToAddr(row);
        int      y0      = r * m_rowH;              // top of this row
        int      yText   = y0 + m_baseline;         // baseline for text

        // Alternating row background
        if (r & 1)
            p.fillRect(0, y0, vw, m_rowH, COL_BG_ALT);

        // --- Address column ---
        p.setPen(COL_ADDR);
        p.drawText(m_colAddr, yText,
                   QString("%1").arg(rowAddr, 8, 16, QChar('0')).toUpper());

        // --- Hex + ASCII columns ---
        for (int b = 0; b < BYTES_PER_ROW; ++b) {
            uint32_t byteAddr = rowAddr + static_cast<uint32_t>(b);

            // Pixel X for this hex byte (with group gap after byte 7)
            int hexX = m_colHex + b * 3 * m_charW;
            if (b >= 8) hexX += m_charW; // gap between groups

            // Pixel X for this ASCII character
            int ascX = m_colAscii + b * m_charW;

            bool safe    = m_debugger->safeToRead(byteAddr);
            bool isMmio  = !safe && m_debugger->isMmioRead(byteAddr);
            bool readable = safe || isMmio;
            uint8_t val = readable ? m_debugger->read8(byteAddr) : 0xFF;

            bool isCursor = m_hasFocus && m_editable && (byteAddr == m_cursorAddr);

            // Draw cursor highlight
            if (isCursor) {
                if (!m_cursorInAscii) {
                    p.fillRect(hexX - 1, y0 + 1, m_charW * 2 + 1, m_rowH - 2,
                               COL_CURSOR_BG);
                    p.setPen(COL_CURSOR_BORD);
                    p.drawRect(hexX - 1, y0 + 1, m_charW * 2 + 1, m_rowH - 2);
                } else {
                    p.fillRect(ascX - 1, y0 + 1, m_charW + 1, m_rowH - 2,
                               COL_CURSOR_BG);
                    p.setPen(COL_CURSOR_BORD);
                    p.drawRect(ascX - 1, y0 + 1, m_charW + 1, m_rowH - 2);
                }
            }

            if (!readable) {
                // Unmapped — show dimmed "??"
                p.setPen(COL_HEX_UNSAFE);
                p.drawText(hexX, yText, "??");
            } else {
                // Hex bytes — colour-coded by region
                QColor hcol = isCursor ? QColor(0xFF, 0xFF, 0xFF) : regionColor(byteAddr);
                p.setPen(hcol);

                char hexBuf[3];
                hexBuf[0] = "0123456789ABCDEF"[(val >> 4) & 0xF];
                hexBuf[1] = "0123456789ABCDEF"[ val       & 0xF];
                hexBuf[2] = 0;
                p.drawText(hexX, yText, QString::fromLatin1(hexBuf));

                // ASCII column
                uint16_t codepoint;
				if (val >= 0x80 && val <= 0x9F)
					codepoint = w1252_high[val - 0x80];
				else
					codepoint = static_cast<uint16_t>(val); // 0x00-0x7F and 0xA0-0xFF map directly

				bool isPrint = (codepoint != 0) && (val >= 0x20);
				QChar glyph  = isPrint ? QChar(codepoint) : QChar('.');
				QColor acol = isCursor && m_cursorInAscii
                              ? QColor(0xFF, 0xFF, 0xFF)
                              : (isPrint ? COL_ASCII : COL_ASCII_DOT);
                p.setPen(acol);
				p.drawText(ascX, yText, glyph);
            }
        }
    }

    // "Not paused" overlay — semi-transparent message when live reads disabled
    if (!m_editable) {
        // Draw a subtle status bar at the bottom
        p.fillRect(0, vh - 18, vw, 18, QColor(0x1A, 0x1A, 0x2A, 200));
        p.setPen(QColor(0xC0, 0xC0, 0xC0));
        p.setFont(QFont("Tahoma", 8));
        p.drawText(6, vh - 5, tr("Pause emulation to enable editing"));
    }
}

// ---------------------------------------------------------------------------
// resizeEvent
// ---------------------------------------------------------------------------
void HexViewerWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    m_viewport->setGeometry(0, m_toolbar->height(), width(), height() - m_toolbar->height());
    clampTopRow();
    m_viewport->update();
}

// ---------------------------------------------------------------------------
// wheelEvent
// ---------------------------------------------------------------------------
void HexViewerWidget::wheelEvent(QWheelEvent *event)
{
    int delta = event->delta();
    int lines = (delta > 0) ? -3 : 3; // negative delta = scroll down
    if (lines < 0) {
        quint64 up = static_cast<quint64>(-lines);
        if (m_topRow >= up) m_topRow -= up; else m_topRow = 0;
    } else {
        m_topRow += static_cast<quint64>(lines);
        clampTopRow();
    }
    m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
    m_regionLabel->setText(m_debugger->regionName(rowToAddr(m_topRow)));
    m_viewport->update();
    event->accept();
}

// ---------------------------------------------------------------------------
// keyPressEvent
// ---------------------------------------------------------------------------
void HexViewerWidget::keyPressEvent(QKeyEvent *event)
{
    int key = event->key();

    // Navigation keys always work
    switch (key) {
    case Qt::Key_PageUp: {
        quint64 pg = static_cast<quint64>(visibleRowCount());
        if (m_topRow >= pg) m_topRow -= pg; else m_topRow = 0;
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
        m_viewport->update(); return;
    }
    case Qt::Key_PageDown: {
        m_topRow += static_cast<quint64>(visibleRowCount());
        clampTopRow();
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
        m_viewport->update(); return;
    }
    case Qt::Key_Home:
        m_topRow = 0;
        m_addrEdit->setText("00000000");
        m_viewport->update(); return;
    case Qt::Key_End:
        m_topRow = TOTAL_ROWS - static_cast<quint64>(visibleRowCount());
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
        m_viewport->update(); return;
    case Qt::Key_Up:
        if (m_topRow > 0) { --m_topRow; m_viewport->update(); }
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
        return;
    case Qt::Key_Down:
        ++m_topRow; clampTopRow();
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
        m_viewport->update(); return;
    default:
        break;
    }

    // Editing keys — only when paused and a cursor is set
    if (!m_editable) { QWidget::keyPressEvent(event); return; }

    if (!m_cursorInAscii) {
        // Hex nibble input
        QString text = event->text().toLower();
        if (!text.isEmpty()) {
            char c = text.at(0).toLatin1();
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
                typeHexNibble(c);
                m_viewport->update();
                return;
            }
        }
    } else {
        // ASCII input
        QString text = event->text();
        if (!text.isEmpty()) {
            char c = text.at(0).toLatin1();
            if (c >= 0x20 && c < 0x7F) {
                typeAsciiChar(c);
                m_viewport->update();
                return;
            }
        }
    }

    QWidget::keyPressEvent(event);
}

// ---------------------------------------------------------------------------
// mousePressEvent — set cursor
// ---------------------------------------------------------------------------
void HexViewerWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus();

    // Translate from widget coords to viewport coords
    int vy = event->y() - m_toolbar->height();
    int vx = event->x();

    if (vy < 0) { QWidget::mousePressEvent(event); return; }

    int row = vy / m_rowH;
    quint64 absRow = m_topRow + static_cast<quint64>(row);
    if (absRow >= TOTAL_ROWS) return;

    uint32_t rowAddr = rowToAddr(absRow);

    // Try hex columns first
    int hexByte = hexColHitTest(vx);
    if (hexByte >= 0) {
        // Determine which nibble (high or low) based on pixel within the byte
        uint32_t byteAddr = rowAddr + static_cast<uint32_t>(hexByte);
        int hexX  = m_colHex + hexByte * 3 * m_charW;
        if (hexByte >= 8) hexX += m_charW;
        int nibble = (vx - hexX >= m_charW) ? 1 : 0;
        setCursor(byteAddr, nibble, false);
        // Update region label
        m_regionLabel->setText(m_debugger->regionName(byteAddr));
        m_viewport->update();
        return;
    }

    // Try ASCII column
    int asciiByte = asciiColHitTest(vx);
    if (asciiByte >= 0) {
        uint32_t byteAddr = rowAddr + static_cast<uint32_t>(asciiByte);
        setCursor(byteAddr, 0, true);
        m_regionLabel->setText(m_debugger->regionName(byteAddr));
        m_viewport->update();
        return;
    }

    QWidget::mousePressEvent(event);
}

// ---------------------------------------------------------------------------
// Hit testing
// ---------------------------------------------------------------------------
int HexViewerWidget::hexColHitTest(int x) const
{
    for (int b = 0; b < BYTES_PER_ROW; ++b) {
        int hexX = m_colHex + b * 3 * m_charW;
        if (b >= 8) hexX += m_charW;
        if (x >= hexX && x < hexX + m_charW * 2)
            return b;
    }
    return -1;
}

int HexViewerWidget::asciiColHitTest(int x) const
{
    if (x < m_colAscii || x >= m_colAscii + BYTES_PER_ROW * m_charW)
        return -1;
    return (x - m_colAscii) / m_charW;
}

// ---------------------------------------------------------------------------
// Cursor management
// ---------------------------------------------------------------------------
void HexViewerWidget::setCursor(uint32_t addr, int nibble, bool inAscii)
{
    m_cursorAddr    = addr;
    m_cursorNibble  = nibble;
    m_cursorInAscii = inAscii;
}

void HexViewerWidget::typeHexNibble(char c)
{
    uint8_t nibbleVal = (c >= 'a') ? (c - 'a' + 10) : (c - '0');
    uint8_t cur = m_debugger->read8(m_cursorAddr);
    uint8_t newVal;
    if (m_cursorNibble == 0)
        newVal = (cur & 0x0F) | (nibbleVal << 4);
    else
        newVal = (cur & 0xF0) | nibbleVal;

    m_debugger->write8(m_cursorAddr, newVal);
    advanceCursor();
}

void HexViewerWidget::typeAsciiChar(char c)
{
    m_debugger->write8(m_cursorAddr, static_cast<uint8_t>(c));
    // Advance to next byte
    if (m_cursorAddr < 0xFFFFFFFFu)
        m_cursorAddr++;
    m_cursorNibble = 0;
}

void HexViewerWidget::advanceCursor()
{
    if (m_cursorNibble == 0) {
        // Move to low nibble of same byte
        m_cursorNibble = 1;
    } else {
        // Move to high nibble of next byte
        m_cursorNibble = 0;
        if (m_cursorAddr < 0xFFFFFFFFu)
            m_cursorAddr++;
    }

    // Scroll viewport if cursor has moved off-screen
    quint64 curRow  = addrToRow(m_cursorAddr);
    quint64 lastRow = m_topRow + static_cast<quint64>(visibleRowCount()) - 1;
    if (curRow > lastRow) {
        m_topRow = curRow - static_cast<quint64>(visibleRowCount()) + 1;
        clampTopRow();
        m_addrEdit->setText(QString("%1").arg(rowToAddr(m_topRow), 8, 16, QChar('0')).toUpper());
    }
}

// ---------------------------------------------------------------------------
// Focus
// ---------------------------------------------------------------------------
void HexViewerWidget::focusInEvent(QFocusEvent *event)
{
    m_hasFocus = true;
    m_viewport->update();
    QWidget::focusInEvent(event);
}

void HexViewerWidget::focusOutEvent(QFocusEvent *event)
{
    m_hasFocus = false;
    m_viewport->update();
    QWidget::focusOutEvent(event);
}

// ---------------------------------------------------------------------------
// eventFilter — intercepts paint events from m_viewport so we can draw
// into it directly (QPainter(m_viewport) in paintEvent would be invalid
// because paint events aren't dispatched to the parent).
// ---------------------------------------------------------------------------
bool HexViewerWidget::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_viewport && event->type() == QEvent::Paint) {
        drawViewport();
        return true; // event handled — suppress Qt default fill
    }
    return QWidget::eventFilter(obj, event);
}
