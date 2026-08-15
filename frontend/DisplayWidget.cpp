#include "DisplayWidget.h"

#include <QPainter>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QImage>

// ===========================================================================
// Construction
// ===========================================================================

DisplayWidget::DisplayWidget(QWidget *parent)
    : QWidget(parent)
    , m_timer(new QTimer(this))
    , m_dirty(false)
    , m_mouseDown(false)
{
    // Black background; no Qt-managed erase — paintEvent handles everything.
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAutoFillBackground(false);

    // Enable mouse tracking so mouseMoveEvent fires even without a button held.
    // We only emit touchStateChanged on move when m_mouseDown is true, but
    // tracking must be on for Qt to deliver the events at all.
    setMouseTracking(true);

    // 60 Hz tick schedules update() only when a new frame has arrived.
    m_timer->setInterval(16); // ~62.5 Hz — close enough for 60 fps display
    connect(m_timer, SIGNAL(timeout()), this, SLOT(onTimerTick()));
    m_timer->start();
}

// ===========================================================================
// Size hints
// ===========================================================================

QSize DisplayWidget::sizeHint() const
{
    return QSize(DISPLAY_W * DISPLAY_SCALE, DISPLAY_H * DISPLAY_SCALE);
}

QSize DisplayWidget::minimumSizeHint() const
{
    return QSize(DISPLAY_W, DISPLAY_H);
}

// ===========================================================================
// Slot — receive frame from emulator core
// ===========================================================================

void DisplayWidget::onFrameReady(const QByteArray &argb8888)
{
    // Validate: must be exactly one full frame of ARGB8888 data.
    if (argb8888.size() != DISPLAY_W * DISPLAY_H * 4)
        return;

    // QImage wraps the raw bytes without copying.  We immediately convert to
    // a QPixmap (which can be hardware-accelerated) and store it.
    // QImage::Format_ARGB32 matches the byte layout emitted by the PPU.
    const QImage img(
        reinterpret_cast<const uchar *>(argb8888.constData()),
        DISPLAY_W, DISPLAY_H,
        DISPLAY_W * 4,
        QImage::Format_ARGB32
    );

    m_pixmap = QPixmap::fromImage(img);
    m_dirty  = true;
    // Actual repaint is triggered by the 60 Hz timer, not here, so rapid
    // frame delivery doesn't flood the paint queue.
}

// ===========================================================================
// Timer tick — coalesces repaints to display rate
// ===========================================================================

void DisplayWidget::onTimerTick()
{
    if (m_dirty) {
        m_dirty = false;
        update();
    }
}

// ===========================================================================
// paintEvent
// ===========================================================================

void DisplayWidget::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);

    // Always fill with black first.
    painter.fillRect(rect(), Qt::black);

    if (m_pixmap.isNull()) {
        // --- Placeholder: no ROM loaded yet ---
        painter.setPen(QColor(0x88, 0x88, 0x88));
        painter.drawText(rect(), Qt::AlignCenter,
                         tr("Emulator display\n(no ROM loaded)"));
    } else {
        // --- Scale to fill widget, maintaining aspect ratio, nearest-neighbor ---
        int scale, offX, offY;
        displayGeometry(scale, offX, offY);
        const int dstW = DISPLAY_W * scale;
        const int dstH = DISPLAY_H * scale;
        painter.drawPixmap(QRect(offX, offY, dstW, dstH), m_pixmap);
    }
}

// ===========================================================================
// Mouse events — convert to Leapster touch coords and emit touchStateChanged
// ===========================================================================

void DisplayWidget::mousePressEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton) {
        m_mouseDown = true;
        int lx, ly;
        widgetToLeapster(ev->pos(), lx, ly);
        emit touchStateChanged(lx, ly, 1);
    }
    QWidget::mousePressEvent(ev);
}

void DisplayWidget::mouseMoveEvent(QMouseEvent *ev)
{
    if (m_mouseDown) {
        int lx, ly;
        widgetToLeapster(ev->pos(), lx, ly);
        emit touchStateChanged(lx, ly, 1);
    }
    QWidget::mouseMoveEvent(ev);
}

void DisplayWidget::mouseReleaseEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton && m_mouseDown) {
        m_mouseDown = false;
        int lx, ly;
        widgetToLeapster(ev->pos(), lx, ly);
        emit touchStateChanged(lx, ly, 0);
    }
    QWidget::mouseReleaseEvent(ev);
}

// ===========================================================================
// displayGeometry — integer scale + top-left offset of the rendered rect
//
// Must exactly match the paintEvent calculation so coordinate conversion is
// consistent with what the user sees on screen.
// ===========================================================================

void DisplayWidget::displayGeometry(int &scale, int &offX, int &offY) const
{
    scale = qMin(width() / DISPLAY_W, height() / DISPLAY_H);
    if (scale < 1) scale = 1;
    offX = (width()  - DISPLAY_W * scale) / 2;
    offY = (height() - DISPLAY_H * scale) / 2;
}

// ===========================================================================
// widgetToLeapster — map a widget-space point to Leapster pixel coords
//
// The display rectangle is centred in the widget at the current integer
// scale.  We subtract the letterbox offset, divide by the scale, then clamp.
// Returns true when the point is inside the active display rectangle.
// ===========================================================================

bool DisplayWidget::widgetToLeapster(const QPoint &pos, int &outX, int &outY) const
{
    int scale, offX, offY;
    displayGeometry(scale, offX, offY);

    // Translate widget coords to display-rect-local coords.
    int rx = pos.x() - offX;
    int ry = pos.y() - offY;

    // Convert to Leapster pixels by dividing out the integer scale.
    int lx = rx / scale;
    int ly = ry / scale;

    // Clamp to [0, 159].
    bool inside = (lx >= 0 && lx < DISPLAY_W && ly >= 0 && ly < DISPLAY_H);
    if (lx < 0)           lx = 0;
    if (lx >= DISPLAY_W)  lx = DISPLAY_W - 1;
    if (ly < 0)           ly = 0;
    if (ly >= DISPLAY_H)  ly = DISPLAY_H - 1;

    outX = lx;
    outY = ly;
    return inside;
}

