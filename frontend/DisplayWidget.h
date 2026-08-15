#ifndef DISPLAYWIDGET_H
#define DISPLAYWIDGET_H

#include <QWidget>
#include <QPixmap>
#include <QTimer>
#include <QByteArray>

// ---------------------------------------------------------------------------
// DisplayWidget
//
// A 160×160 canvas that shows the Leapster framebuffer.  The emulator core
// emits frameReady(QByteArray argb8888); connect that signal to onFrameReady()
// to feed pixels in.
//
// Mouse events on the widget are converted to Leapster pixel coordinates
// (0–159 each, factoring out the integer scale and the centred letterbox
// offset) and emitted as touchStateChanged(lx, ly, down).  Connect this
// to EmulatorCore::setTouchState() with a DirectConnection.
//
// Threading notes:
//   - onFrameReady() executes on the GUI thread (queued cross-thread signal).
//   - m_timer fires on the GUI thread at ~60 Hz to schedule repaints, so Qt
//     can coalesce consecutive frames that arrive faster than the vsync budget.
// ---------------------------------------------------------------------------
class DisplayWidget : public QWidget
{
    Q_OBJECT

public:
    explicit DisplayWidget(QWidget *parent = 0);

    // Preferred / minimum size hint — callers may allow scaling.
    QSize sizeHint()    const Q_DECL_OVERRIDE;
    QSize minimumSizeHint() const Q_DECL_OVERRIDE;

public slots:
    // Receive a raw ARGB8888 frame from the emulator.
    // data must be exactly 160 * 160 * 4 bytes; silently ignored otherwise.
    void onFrameReady(const QByteArray &argb8888);

signals:
    // Emitted on mouse press, move-while-pressed, and release over the canvas.
    // lx, ly are clamped Leapster pixel coordinates (0–159).
    // down is 1 while the button is held, 0 on release.
    void touchStateChanged(int lx, int ly, int down);

protected:
    void paintEvent(QPaintEvent *event)    Q_DECL_OVERRIDE;
    void mousePressEvent(QMouseEvent *ev)  Q_DECL_OVERRIDE;
    void mouseMoveEvent(QMouseEvent *ev)   Q_DECL_OVERRIDE;
    void mouseReleaseEvent(QMouseEvent *ev) Q_DECL_OVERRIDE;

private slots:
    void onTimerTick();

private:
    // Convert a widget-space point to Leapster pixel coords (0–159).
    // Returns false when the point is outside the scaled display rectangle
    // (letterbox area); outX/outY are still clamped to [0,159] in that case.
    bool widgetToLeapster(const QPoint &pos, int &outX, int &outY) const;

    // Compute the current integer scale and top-left offset of the rendered
    // display rectangle inside the widget, matching paintEvent's calculation.
    void displayGeometry(int &scale, int &offX, int &offY) const;

    static const int DISPLAY_W     = 160;
    static const int DISPLAY_H     = 160;
    static const int DISPLAY_SCALE = 3;   // default integer scale for sizeHint

    QPixmap  m_pixmap;      // Last rendered frame (null until first frame arrives)
    QTimer  *m_timer;       // 60 Hz repaint scheduler
    bool     m_dirty;       // New frame waiting to be painted
    bool     m_mouseDown;   // Track whether the left button is currently held
};

#endif // DISPLAYWIDGET_H
