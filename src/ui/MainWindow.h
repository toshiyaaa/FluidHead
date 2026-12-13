#pragma once
#include "core/Executor.h"
#include "core/History.h"
#include "core/Lang.h"
#include "core/Model.h"
#include "deck/DeckRender.h"

#include <QElapsedTimer>
#include <QHash>
#include <QMainWindow>
#include <QSet>

class QAction;
class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTimer;

namespace fh {

class CameraDriver;
class CurveEditor;
class HistoryDialog;
class LivePanel;
class TimelineWidget;
class FramingView;
class FramingWindow;
class QuickPanel;
namespace deck { class Controller; }

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    bool openFile(const QString &path) { return loadFrom(path); }
    QString filePath() const { return m_path; }

    // Exit code of the event loop that asks main() to build the window again in the new language.
    static constexpr int kRebuildForLanguage = 1000;

protected:
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    void buildUi();
    void buildActions();
    void log(const QString &text);
    void setDirty(bool d = true);
    void updateTitle();
    bool confirmDiscard();

    // Project / files
    void newProject();
    void openProject();
    bool saveProject();
    bool saveProjectAs();
    bool loadFrom(const QString &path);
    void applyProject();

    // Undo, and the history of changes (see core/History.h)
    void commitChange();               // everything changed since the last call becomes one step
    bool canEdit() const;              // cameras still, not in run mode
    void undo();
    void redo();
    void showHistory();
    void recallChange(int entry, int change, bool before);
    void recallState(int entry);
    void replaceProject(const Project &p, const QVector<Change> &changes);
    void updateUndo();

    // Cameras
    void rebuildCameraList();
    void addCamera();
    void editCamera();
    void removeCamera();
    void toggleConnection();
    void calibrateCamera();
    void createDriver(const CameraConfig &cfg);
    void destroyDriver(const QString &id);
    // Reads the hardware address after connecting: remembered the first time, compared later on.
    void identifyCamera(const QString &id);
    void warnAboutDoubles();
    QString selectedCameraId() const;
    // The camera to work on: the same one in the list, on the right, and on the timeline.
    void showCamera(const QString &id);

    // Shots
    void rebuildShotList();
    void selectShot(int index);
    void addShot();
    void duplicateShot();
    void removeShot();
    Shot *currentShot();

    // Timeline / points
    void onSelectionChanged();
    void updateTarget();
    void updateClock();
    void feedFraming(FramingView *view, const QString &cameraId);
    FramingWindow *makeFramingWindow(bool all);
    CameraTrack newTrack(const QString &cameraId);
    void addTrack();
    void removeTrack(int track);
    void alignCameras();               // the others take times and curves from the selected one
    void addKey(int track, double t);
    void addKeyFromLive();
    void updateKey(int track, int key);
    void gotoKey(int track, int key);
    void deleteKey(int track, int key);
    bool readCamera(const QString &cameraId, ChValues *out);
    void fillUnknownLook(int track);
    // Stores the modes of the camera with the track and puts what the user has changed into the move.
    void adoptCamera(CameraTrack *track);
    void finishRecording();

    // Running
    void cue();
    void take();                       // in run mode: go()
    void runShot();
    // Brings the cameras back the way they came. In run mode this is the preset just run, and
    // with `next` the next preset is chosen afterwards, as after a normal run.
    void reverse() { runReverse(false); }
    void reverseNext() { runReverse(true); }
    void runReverse(bool next);
    int reverseIndex() const;          // the preset that can be run backwards now, -1 = none
    void onFinished();
    void stopAll();
    // Touch mode: pressing or dragging on the timeline moves the cameras to that moment.
    void setTouchMode(bool on);
    void jumpToKey(int dir);
    // Preset run mode, step by step: Enter brings the cameras to the start of the chosen preset, Enter
    // again runs it. Then they stay at the end until the next Enter; only the choice moves on.
    void setShowMode(bool on);
    void go();
    void standby();                    // a preset was chosen; no camera moves yet
    void presetDone();
    int nextShot(int from) const;      // first preset with points from this index on, -1 = none
    bool advance();                    // chooses the next preset; false at the end
    void goShot(int index);
    void updateModes();
    void updateShowInfo();
    void updateRunButtons();
    void toggleRecordArm() { setRecordArm(!m_recArmed); }
    void setRecordArm(bool on);
    void onExecutorState(Executor::State s);
    void togglePreview();

    // View
    void toggleFullScreen();

    // Quick positions of the camera on the right (MainWindowDeck.cpp)
    void setUpQuick();
    void refreshQuick();
    bool quickAllowed() const;         // that camera can be moved by hand now
    void goQuick(int number);
    void storeQuick(int number);
    void renameQuick(int number);
    void clearQuick(int number);

    // Stream Deck (MainWindowDeck.cpp): what its keys and dials do and show
    void setUpDeck();
    void showDeckSettings();
    void deckKey(const QString &id, bool down);
    void deckTurn(const QString &id, int steps);
    void deckDrive(const QString &id, double amount = 0.0);
    void deckChoosePreset(int row);
    void deckChooseCamera(int row);
    int cameraIndex() const;           // of the camera on the right, -1 = none
    deck::KeyLook deckLook(const QString &id) const;
    deck::DialLook deckDial(const QString &id) const;
    void changeLanguage(Language l);
    void updateConnectButton();

    Project m_project;
    QString m_path;
    bool m_dirty = false;
    History m_history;
    QTimer *m_commitTimer = nullptr;
    HistoryDialog *m_historyDialog = nullptr;
    QAction *m_actSave = nullptr;
    QAction *m_actUndo = nullptr;
    QAction *m_actRedo = nullptr;
    QPushButton *m_btnHistory = nullptr;
    QPushButton *m_btnUndo = nullptr;
    QPushButton *m_btnRedo = nullptr;
    int m_shotIndex = -1;
    QHash<QString, CameraDriver *> m_drivers;
    Executor *m_exec = nullptr;

    QListWidget *m_cameraList = nullptr;
    QListWidget *m_shotList = nullptr;
    TimelineWidget *m_timeline = nullptr;
    CurveEditor *m_curve = nullptr;
    LivePanel *m_live = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_cameraCount = nullptr;
    QLabel *m_shotCount = nullptr;
    QLabel *m_runTag = nullptr;
    QLabel *m_shotTitle = nullptr;
    QLabel *m_elapsed = nullptr;
    QLabel *m_remain = nullptr;
    QLabel *m_total = nullptr;
    QProgressBar *m_position = nullptr;
    QPushButton *m_btnCue = nullptr;
    QPushButton *m_btnTake = nullptr;
    QPushButton *m_btnStop = nullptr;
    QPushButton *m_btnReverse = nullptr;
    QPushButton *m_btnReverseNext = nullptr;
    QPushButton *m_btnRec = nullptr;
    // Changes the user made during a recording run: camera -> channel -> (time, value).
    QHash<QString, std::array<QVector<QPointF>, kChannelCount>> m_rec;
    QHash<QString, ChValues> m_recBefore;   // values when the run started (NaN = not known)
    bool m_recording = false;
    QPushButton *m_btnPreview = nullptr;
    QAction *m_actCue = nullptr;
    QAction *m_actTake = nullptr;
    QAction *m_actReverse = nullptr;
    QAction *m_actReverseNext = nullptr;
    QAction *m_actStop = nullptr;
    QAction *m_actPreview = nullptr;
    QAction *m_actFullScreen = nullptr;
    QAction *m_actQuick = nullptr;
    QuickPanel *m_quickWindow = nullptr;
    deck::Controller *m_deck = nullptr;
    QTimer *m_deckStop = nullptr;       // ends a move made with a dial
    QString m_deckDriving;              // action moving the camera now, empty = none
    QStringList m_deckNames;
    double m_deckValue = 0.0, m_deckTurned = 0.0;
    int m_deckChannel = -1;
    const void *m_deckCamera = nullptr;
    QHash<QString, ChFlags> m_touched;  // by camera: changed by the user since a point was stored last
    QTimer *m_valuePoll = nullptr;      // keeps the values of the cameras not chosen up to date
    int m_valuePollCh = ColorTemp;
    QElapsedTimer m_framingPoll;        // the windows with framing views ask for positions, too
    QPushButton *m_btnConnect = nullptr;
    bool m_touchMode = false;
    bool m_showMode = false;
    bool m_showEnd = false;            // run mode: the chosen preset has been run, no other chosen yet
    bool m_nextStep = false;           // run mode: a preset has been run before this one
    bool m_thenNext = false;           // the run backwards was started with "Reverse next"
    QString m_atEnd;                   // preset at whose end the cameras stand, empty = none
    bool m_listHadFocus = false;
    QPushButton *m_btnTouch = nullptr;
    QPushButton *m_btnShow = nullptr;
    QCheckBox *m_autoNext = nullptr;
    QWidget *m_showBar = nullptr;
    QLabel *m_showNow = nullptr;
    QLabel *m_showNext = nullptr;
    QAction *m_actTouch = nullptr;
    QAction *m_actShow = nullptr;
    QAction *m_actGo = nullptr;
    QList<QWidget *> m_editButtons;    // not available in run mode
    bool m_calibrating = false;
    QSet<QString> m_strangers;         // cameras at whose address another device answers
    bool m_recArmed = false;
    QTimer *m_previewTimer = nullptr;
    double m_previewStart = 0.0;
};

} // namespace fh
