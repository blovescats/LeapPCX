#include "RegisterWidget.h"
#include <QFont>
#include <QColor>
#include <QBrush>
#include <QSysInfo>

// ---------------------------------------------------------------------------
// ARCTangent-A5 register set:
//   r0–r31  general purpose (r28=sp, r31=blink by ABI convention)
//   pc      program counter
//   status32 processor status word
//   lp_count loop counter
//   lp_start / lp_end  zero-overhead loop registers
// ---------------------------------------------------------------------------
const char * const RegisterWidget::k_regNames[] = {
    "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
    "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
    "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
    "r24", "r25", "r26", "r27",
    "sp",        // r28
    "ilink1",    // r29
    "ilink2",    // r30
    "blink",     // r31
    "pc",
    "status32",
    "lp_count",
    "lp_start",
    "lp_end"
};
const int RegisterWidget::k_regCount =
    sizeof(RegisterWidget::k_regNames) / sizeof(RegisterWidget::k_regNames[0]);

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

RegisterWidget::RegisterWidget(QWidget *parent)
    : QWidget(parent)
    , m_table(new QTableWidget(this))
{
    buildTable();

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_table);
}

void RegisterWidget::buildTable()
{
    m_table->setColumnCount(2);
    m_table->setRowCount(k_regCount);
    m_table->setHorizontalHeaderLabels(QStringList() << tr("Register") << tr("Value"));

    // Appearance
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setHighlightSections(false);
    m_table->setShowGrid(false);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);

    // Compact row height
    m_table->verticalHeader()->setDefaultSectionSize(18);

    // Monospace font — same OS-detection logic as ConsoleWidget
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
    m_table->setFont(font);

    // Populate rows
    for (int i = 0; i < k_regCount; ++i) {
        addRegisterRow(k_regNames[i], i);
    }

    // Size name column to fit the widest label
    m_table->resizeColumnToContents(0);
}

void RegisterWidget::addRegisterRow(const QString &name, int row)
{
    QTableWidgetItem *nameItem = new QTableWidgetItem(name);
    nameItem->setForeground(QBrush(QColor(0x88, 0xaa, 0xff))); // blue-ish label

    QTableWidgetItem *valItem = new QTableWidgetItem("0x00000000");
    valItem->setTextAlignment(Qt::AlignVCenter | Qt::AlignRight);

    m_table->setItem(row, 0, nameItem);
    m_table->setItem(row, 1, valItem);

    m_rowIndex[name]    = row;
    m_lastValues[name]  = 0;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void RegisterWidget::updateRegister(const QString &name, quint32 value)
{
    if (!m_rowIndex.contains(name))
        return;

    const bool changed = (m_lastValues.value(name, 0) != value);
    setRowValue(m_rowIndex[name], value, changed);
    m_lastValues[name] = value;
}

void RegisterWidget::updateAll(const QMap<QString, quint32> &regs)
{
    QMap<QString, quint32>::const_iterator it;
    for (it = regs.constBegin(); it != regs.constEnd(); ++it) {
        updateRegister(it.key(), it.value());
    }
}

void RegisterWidget::reset()
{
    for (int i = 0; i < k_regCount; ++i) {
        const QString name = k_regNames[i];
        setRowValue(i, 0, false);
        m_lastValues[name] = 0;
    }
}

// ---------------------------------------------------------------------------
// Slot
// ---------------------------------------------------------------------------

void RegisterWidget::onRegistersChanged(const QMap<QString, quint32> &regs)
{
    updateAll(regs);
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

void RegisterWidget::setRowValue(int row, quint32 value, bool highlight)
{
    QTableWidgetItem *item = m_table->item(row, 1);
    if (!item)
        return;

    item->setText(QString("0x%1").arg(value, 8, 16, QChar('0')).toUpper());

    // Flash changed registers in amber; leave unchanged rows with default text colour.
    if (highlight) {
        item->setForeground(QBrush(QColor(0xff, 0xcc, 0x44)));
    } else {
        item->setForeground(m_table->palette().brush(QPalette::Text));
    }
}