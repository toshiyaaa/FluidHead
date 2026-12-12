#pragma once
// Edits the easing curve of one segment (between two points of a camera's track):
// the shape of the move on top, and the resulting speed (as % of the camera's top speed) below.
#include "core/Model.h"

#include <QWidget>

class QLabel;
class QPushButton;

namespace fh {

class CurveCanvas;

class CurveEditor : public QWidget {
    Q_OBJECT
public:
    explicit CurveEditor(QWidget *parent = nullptr);

    // The project must outlive the editor. Indices may be -1 (nothing selected).
    void setProject(Project *project) { m_project = project; }
    void setSegment(int shot, int track, int seg);
    void refresh();
    // The channel whose curve is edited; -1 = all channels together.
    void selectChannel(int ch);
    int selectedChannel() const { return m_selected; }

signals:
    void edited();

private:
    friend class CurveCanvas;
    void applyPreset(const Ease &e);
    void setEase(const Ease &e);       // to the edited channel(s)
    Ease shownEase() const;
    int shownChannel() const;          // channel whose curve is drawn
    QVector<int> editedChannels() const;
    void updateInfo();
    bool curvesDiffer() const;         // apart from the handles that smooth points set themselves

    // Looked up every time: a pointer kept here would be left behind when the lists of the
    // project grow, or are copied for a run. Null if there is none (any more).
    const CameraTrack *track() const;
    CameraTrack *editTrack();
    const CameraConfig *cam() const;   // gives the speed limits

    Project *m_project = nullptr;
    int m_shot = -1, m_trackIndex = -1;
    int m_seg = -1;
    int m_selected = -1;
    QPushButton *m_all = nullptr;
    std::array<QPushButton *, kChannelCount> m_tabs{};
    QLabel *m_info = nullptr;
    QLabel *m_title = nullptr;
    CurveCanvas *m_canvas = nullptr;
    QWidget *m_presetBar = nullptr;
};

} // namespace fh
