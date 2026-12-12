#pragma once
// The history of changes: what was changed, when, and from what to what. A change, or the whole
// project as it was, can be called up again. (Undo is separate and works without this window.)
#include "core/History.h"

#include <QDialog>

class QLabel;
class QPushButton;
class QTreeWidget;

namespace fh {

class HistoryDialog : public QDialog {
    Q_OBJECT
public:
    // The history must outlive the dialog.
    explicit HistoryDialog(const History *history, QWidget *parent = nullptr);
    void refresh();                    // after a new entry
    void setAllowed(bool on);          // off while cameras move and in run mode

signals:
    // change: one line of the entry, -1 = all of them. before: the value it had before the change.
    void recallChange(int entry, int change, bool before);
    void recallState(int entry);

private:
    void updateButtons();
    int entry() const;                 // index in History::entries(), -1 = none chosen
    int change() const;

    const History *m_history;
    QTreeWidget *m_list = nullptr;
    QLabel *m_note = nullptr;
    QPushButton *m_after = nullptr;
    QPushButton *m_before = nullptr;
    QPushButton *m_state = nullptr;
    bool m_allowed = true;
};

} // namespace fh
