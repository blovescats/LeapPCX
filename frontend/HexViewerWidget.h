#ifndef HEXVIEWERWIDGET_H
#define HEXVIEWERWIDGET_H

#include <QWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QScrollBar>
#include <cstdint>

#include "BusDebugger.h"

// ---------------------------------------------------------------------------
// HexViewerWidget
//
// A virtual hex viewer over the full 32-bit Leapster bus address space.
// Only the rows currently visible are read from the bus on each paint.
//
// Layout (top-to-bottom):
//   [Toolbar]  address bar + jump button + preset buttons + scroll controls
//   [Viewport] hex grid — address | 16 hex bytes (2 groups of 8) | ASCII
//
// Navigation:
//   - Type a hex address in the address bar and press Jump (or Enter).
//   - Click a preset button (RAM, ROM, VRAM …) to jump to a known region.
//   - Enter a line count in the scroll-by field and press Up/Down to scroll
//     by that many rows.  Mouse wheel also scrolls (1 row per notch).
//   - PgUp / PgDn / Home / End keyboard shortcuts work when the viewer
//     has focus.
//
// Editing:
//   - Editing is only enabled while the emulator is paused.
//   - Click a hex nibble or ASCII character to move the cursor there.
//   - Type 0–9 / a–f to overwrite nibbles in the hex columns.
//   - Type printable ASCII to overwrite bytes in the ASCII column.
//   - Writes go through BusDebugger::write8; ROM/unmapped writes are
//     silently discarded by the bus.
//
// Thread safety:
//   All reads happen on the UI thread while the emulator is paused
//   (pause-to-inspect model).  Never call this widget's paint or edit methods
//   while the emulator thread is running.
// ---------------------------------------------------------------------------

class HexViewerWidget : public QWidget
{
    Q_OBJECT

public:
    explicit HexViewerWidget(BusDebugger *debugger, QWidget *parent = 0);

    // Jump to a bus address (aligned to nearest 16-byte row boundary).
    void jumpToAddr(uint32_t addr);

public slots:
    // Called by MainWindow when the emulator pauses/resumes so the viewer
    // can enable/disable the edit cursor and refresh the display.
    void onEmulatorPaused();
    void onEmulatorResumed();

    // Called on each emulated frame (connected to EmulatorCore::frameReady)
    // so the hex viewer stays live while the emulator is running.
    void onFrameReady() { m_viewport->update(); }

protected:
    void paintEvent(QPaintEvent *event)    Q_DECL_OVERRIDE;
    void resizeEvent(QResizeEvent *event)  Q_DECL_OVERRIDE;
    void wheelEvent(QWheelEvent *event)    Q_DECL_OVERRIDE;
    void keyPressEvent(QKeyEvent *event)   Q_DECL_OVERRIDE;
    void mousePressEvent(QMouseEvent *event) Q_DECL_OVERRIDE;
    void focusInEvent(QFocusEvent *event)  Q_DECL_OVERRIDE;
    void focusOutEvent(QFocusEvent *event) Q_DECL_OVERRIDE;
    bool eventFilter(QObject *obj, QEvent *event) Q_DECL_OVERRIDE;

private slots:
    void onJumpPressed();
    void onScrollUp();
    void onScrollDown();
    void onAddrBarReturnPressed();

private:
    void drawViewport();
    // -----------------------------------------------------------------------
    // Layout helpers
    // -----------------------------------------------------------------------
    void buildUi();
    void buildToolbar(QWidget *toolbar);

    // Recalculate column pixel positions from current font metrics.
    void recalcLayout();

    // Number of full rows visible in the viewport area.
    int visibleRowCount() const;

    // -----------------------------------------------------------------------
    // Address <-> row conversion
    // -----------------------------------------------------------------------
    // Row 0 = address 0x00000000, row 1 = 0x00000010, etc.
    static uint32_t rowToAddr(quint64 row)  { return static_cast<uint32_t>(row * 16u); }
    static quint64  addrToRow(uint32_t addr){ return addr / 16u; }

    // Clamp m_topRow so the last page doesn't scroll past the end of the
    // address space.
    void clampTopRow();

    // -----------------------------------------------------------------------
    // Hit testing
    // -----------------------------------------------------------------------
    // Which byte offset within the row (0–15) does pixel x hit in the hex
    // columns?  Returns -1 if x is outside the hex area.
    int hexColHitTest(int x) const;

    // Which byte offset does pixel x hit in the ASCII column?  -1 if miss.
    int asciiColHitTest(int x) const;

    // -----------------------------------------------------------------------
    // Editing
    // -----------------------------------------------------------------------
    // Move the cursor to a specific bus address and nibble (0=high, 1=low).
    void setCursor(uint32_t addr, int nibble = 0, bool inAscii = false);

    // Commit a nibble keystroke (hex char c) to the cursor position.
    void typeHexNibble(char c);

    // Commit an ASCII keystroke.
    void typeAsciiChar(char c);

    // Advance cursor by one nibble / one ASCII byte.
    void advanceCursor();

    // -----------------------------------------------------------------------
    // Data
    // -----------------------------------------------------------------------
    BusDebugger *m_debugger;

    // Address of the first visible row (always a multiple of 16).
    // We track it as a quint64 internally to handle arithmetic near
    // 0xFFFFFFFF without unsigned overflow surprises.
    quint64 m_topRow;   // row index (addr = m_topRow * 16)

    // Cursor state
    uint32_t m_cursorAddr;   // byte address under cursor
    int      m_cursorNibble; // 0 = high nibble, 1 = low nibble
    bool     m_cursorInAscii;
    bool     m_hasFocus;
    bool     m_editable;     // true only while emulator is paused

    // -----------------------------------------------------------------------
    // Viewport geometry (recalculated in recalcLayout)
    // -----------------------------------------------------------------------
    QFont     m_font;
    int       m_charW;     // width of one monospace character
    int       m_rowH;      // height of one row (line height + padding)
    int       m_baseline;  // pixel offset from row top to text baseline

    // Column X positions (pixels from left of viewport)
    int       m_colAddr;   // address label starts here
    int       m_colHex;    // first hex byte starts here
    int       m_colAscii;  // ASCII area starts here
    int       m_totalW;    // minimum width needed

    // -----------------------------------------------------------------------
    // UI widgets (toolbar row)
    // -----------------------------------------------------------------------
    QWidget     *m_toolbar;
    QWidget     *m_viewport;

    QLineEdit   *m_addrEdit;
    QPushButton *m_jumpBtn;

    // Preset jump buttons
    QPushButton *m_btnBios;
    QPushButton *m_btnRam;
    QPushButton *m_btnVram;
    QPushButton *m_btnCart;
    QPushButton *m_btnAudio;
    QPushButton *m_btnMmio;

    // Scroll controls
    QLineEdit   *m_scrollByEdit;
    QPushButton *m_scrollUpBtn;
    QPushButton *m_scrollDownBtn;

    QLabel      *m_regionLabel;

    // -----------------------------------------------------------------------
    // Constants
    // -----------------------------------------------------------------------
    static const int  BYTES_PER_ROW = 16;
    // Total row count for full 32-bit space: 0x100000000 / 16 = 0x10000000
    static const quint64 TOTAL_ROWS = Q_UINT64_C(0x10000000);
};

#endif // HEXVIEWERWIDGET_H
