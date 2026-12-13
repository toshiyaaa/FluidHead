#pragma once
// Undo steps and the history of changes of a project. They are separate: undo goes back and forth
// one step at a time; the history keeps every change made (undone or not) and is saved with the
// project, so a changed value or a whole earlier state can be called up again.
#include "core/Model.h"

#include <QDateTime>

namespace fh {

// One changed parameter. It only says where; the values are in the two states it was found in.
struct Change {
    enum class Kind { Camera, CameraSettings, Calibration, Shot, ShotName, Track, Enabled, KeyTime, KeyValue, KeySmooth, Curve, Automation, Modes };
    Kind kind = Kind::Shot;
    QString shot, camera;      // ids, empty if it does not apply
    int index = -1;            // point, or segment for a curve
    int ch = -1;               // -1 with Curve: all channels
    QString where, what, before, after;   // texts in the current language
};

// Everything that differs from a to b, described for the user. Curve handles that smooth points
// set by themselves are left out.
QVector<Change> findChanges(const Project &a, const Project &b);

// Gives the parameter the value it has in `from`. Everything else in `to` stays as it is.
// False if its place (preset, camera, point) does not exist any more.
bool applyChange(const Change &c, const Project &from, Project *to);

struct HistoryEntry {
    QDateTime when;
    Project before, after;
    QVector<Change> changes;
    bool recalled = false;     // made by calling up an earlier entry
    QString title() const;     // the first change and how many more there are
};

class History {
public:
    static constexpr int kMaxEntries = 300;

    void reset(const Project &now);
    // Compares with the state after the last call; true if there was a change (one new entry and
    // one new undo step).
    bool commit(const Project &now, bool recalled = false);

    bool canUndo() const { return m_pos > 0; }
    bool canRedo() const { return m_pos < m_steps.size(); }
    QString undoText() const { return canUndo() ? m_steps[m_pos - 1].title() : QString(); }
    QString redoText() const { return canRedo() ? m_steps[m_pos].title() : QString(); }
    // The step taken back or done again; its `before` or `after` is the project to show.
    HistoryEntry undo();
    HistoryEntry redo();

    const QVector<HistoryEntry> &entries() const { return m_entries; }   // oldest first
    void clearEntries() { m_entries.clear(); }

    QJsonValue toJson() const;           // the entries, packed
    void entriesFromJson(const QJsonValue &v);

private:
    Project m_now;
    QVector<HistoryEntry> m_steps;       // undo steps; m_pos = number of steps done
    int m_pos = 0;
    QVector<HistoryEntry> m_entries;
};

} // namespace fh
