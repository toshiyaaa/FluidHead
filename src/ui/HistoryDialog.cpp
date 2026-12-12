#include "ui/HistoryDialog.h"
#include "core/Lang.h"
#include "ui/Style.h"
#include "ui/Theme.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace fh {

HistoryDialog::HistoryDialog(const History *history, QWidget *parent)
    : QDialog(parent), m_history(history)
{
    setWindowTitle(L("History of changes", "変更の履歴"));
    auto *lay = new QVBoxLayout(this);
    m_list = new QTreeWidget(this);
    m_list->setHeaderLabels({L("Time", "時刻"), L("Change", "変更した項目"), L("Preset / camera", "プリセット・カメラ"), L("Before", "変更前"), L("After", "変更後")});
    m_list->setAllColumnsShowFocus(true);
    m_list->setUniformRowHeights(true);
    m_list->setAlternatingRowColors(true);
    m_list->header()->setStretchLastSection(true);
    const int widths[] = {150, 290, 190, 170};
    for (int i = 0; i < 4; ++i) m_list->setColumnWidth(i, widths[i]);
    lay->addWidget(m_list, 1);
    m_note = makeLabel(QString(), "note", this);
    m_note->setWordWrap(true);
    lay->addWidget(m_note);

    auto *row = new QHBoxLayout;
    const auto button = [&](const QString &text, const QString &tip) {
        auto *b = new QPushButton(text, this);
        b->setToolTip(tip);
        b->setAutoDefault(false);  // Enter must not change the project by accident
        row->addWidget(b);
        return b;
    };
    m_after = button(L("Use the changed value", "変更後の値を呼び出す"), L("Sets only this parameter to the value it was changed to. Everything else stays as it is now", "この項目だけを、変更後の値にします。ほかは今のままです"));
    m_before = button(L("Use the value before", "変更前の値を呼び出す"), L("Sets only this parameter to the value it had before the change. Everything else stays as it is now", "この項目だけを、変更する前の値にします。ほかは今のままです"));
    row->addStretch();
    m_state = button(L("Bring back the whole project of that time", "この時点の全体に戻す"),
                     L("All presets, points and curves as they were right after this change. A camera calibration made since is kept", "この変更をした直後の、すべてのプリセット・点・カーブに戻します。そのあとで測った校正の値は残します"));
    lay->addLayout(row);

    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] { updateButtons(); });
    connect(m_after, &QPushButton::clicked, this, [this] { if (entry() >= 0) emit recallChange(entry(), change(), false); });
    connect(m_before, &QPushButton::clicked, this, [this] { if (entry() >= 0) emit recallChange(entry(), change(), true); });
    connect(m_state, &QPushButton::clicked, this, [this] { if (entry() >= 0) emit recallState(entry()); });
    resize(1010, 480);
    refresh();
}

int HistoryDialog::entry() const
{
    const auto *item = m_list->currentItem();
    const int i = item ? item->data(0, Qt::UserRole).toInt() : -1;
    return i < m_history->entries().size() ? i : -1;
}

int HistoryDialog::change() const
{
    const auto *item = m_list->currentItem();
    return item ? item->data(0, Qt::UserRole + 1).toInt() : -1;
}

void HistoryDialog::refresh()
{
    m_list->clear();
    const auto &all = m_history->entries();
    for (int i = int(all.size()) - 1; i >= 0; --i) {  // newest first
        const HistoryEntry &e = all[i];
        const auto line = [&](const Change &c, int n) {
            auto *item = new QTreeWidgetItem({QString(), c.what, c.where, c.before, c.after});
            for (int col = 1; col < 5; ++col) item->setToolTip(col, item->text(col));
            item->setData(0, Qt::UserRole, i);
            item->setData(0, Qt::UserRole + 1, n);
            return item;
        };
        QTreeWidgetItem *top;
        if (e.changes.size() == 1) {
            top = line(e.changes.first(), 0);
        } else {
            top = line({}, -1);
            top->setText(1, e.changes.isEmpty() ? e.title() : L("%1 changes: %2", "%1 件の変更：%2").arg(e.changes.size()).arg(e.changes.first().what));
            if (!e.changes.isEmpty()) top->setText(2, e.changes.first().where);
            for (int n = 0; n < e.changes.size(); ++n) top->addChild(line(e.changes[n], n));
        }
        top->setText(0, e.when.toString(QStringLiteral("MM/dd HH:mm:ss")));
        if (e.recalled) {
            top->setText(1, L("Called up — %1", "呼び出し — %1").arg(top->text(1)));
            top->setForeground(1, colors::accent());
        }
        m_list->addTopLevelItem(top);
    }
    if (m_list->topLevelItemCount() > 0) m_list->setCurrentItem(m_list->topLevelItem(0));
    updateButtons();
}

void HistoryDialog::setAllowed(bool on)
{
    m_allowed = on;
    updateButtons();
}

void HistoryDialog::updateButtons()
{
    const int i = entry();
    const bool some = i >= 0 && m_allowed;
    const bool values = some && !m_history->entries()[i].changes.isEmpty();
    m_after->setEnabled(values);
    m_before->setEnabled(values);
    m_state->setEnabled(some);
    m_note->setText(!m_allowed ? L("Values can be called up once the cameras have stopped and run mode is off.", "カメラが止まっていて、プリセット実行モードでないときに呼び出せます。")
                               : L("Calling something up is a change of its own: it can be undone with Ctrl+Z. Undo does not remove anything from this list. The history is saved with the project.",
                                   "呼び出しも 1 つの変更なので、Ctrl+Z で取り消せます。元に戻す操作をしても、この一覧からは消えません。履歴はプロジェクトと一緒に保存されます。"));
}

} // namespace fh
