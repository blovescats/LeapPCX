#ifndef REGISTERWIDGET_H
#define REGISTERWIDGET_H

#include <QWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QMap>
#include <QString>

// ---------------------------------------------------------------------------
// RegisterWidget
// Displays the ARCTangent-A5 register file in a compact two-column table
// (Name | Value).  Call updateRegister() or updateAll() from the emulator
// core (via a queued signal) each time a step or breakpoint fires.
// ---------------------------------------------------------------------------
class RegisterWidget : public QWidget
{
    Q_OBJECT

public:
    explicit RegisterWidget(QWidget *parent = 0);

    // Update a single register by name, e.g. "r0", "pc", "status32".
    // The cell flashes briefly if the value changed since the last update.
    void updateRegister(const QString &name, quint32 value);

    // Bulk update — pass a name→value map covering the full register file.
    void updateAll(const QMap<QString, quint32> &regs);

    // Reset all displayed values to 0x00000000.
    void reset();

public slots:
    // Convenience slot so you can connect EmulatorCore signals directly.
    void onRegistersChanged(const QMap<QString, quint32> &regs);

private:
    void buildTable();
    void addRegisterRow(const QString &name, int row);
    void setRowValue(int row, quint32 value, bool highlight);

    QTableWidget              *m_table;
    QMap<QString, int>         m_rowIndex;   // register name → table row
    QMap<QString, quint32>     m_lastValues; // for change-detection

    // ARCTangent-A5 register names in display order
    static const char * const k_regNames[];
    static const int          k_regCount;
};

#endif // REGISTERWIDGET_H