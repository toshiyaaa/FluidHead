#pragma once
// Project data: cameras, and presets ("shots") made of per-camera keyframe tracks.
#include "core/Ease.h"
#include "core/Types.h"

#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <QVector>

namespace fh {

enum class Protocol : int {
    ViscaUdp = 0,   // Sony VISCA over IP (UDP 52381, 8-byte header)
    ViscaTcp = 1,   // raw VISCA over TCP ("IP VISCA", FoMaKo port 5678)
    Simulator = 2,  // virtual camera inside the app
    Panasonic = 3,  // Panasonic HTTP commands, cameras that cut out their picture (AW-UE4)
    PanasonicPtz = 4, // Panasonic HTTP commands, cameras that turn (AW-HE, AW-UE series)
};
QString protocolName(Protocol p);
int defaultPort(Protocol p);

// Measured speed of one channel for each protocol speed level.
struct ChannelCalibration {
    int minLevel = 1;          // protocol value of speeds[0]
    QVector<double> speeds;    // camera units per second, one per level, ascending
    bool inverted = false;     // a "positive" command decreases the reported value
    bool measured = false;     // false = estimate from the spec sheet
    // > 0: the speed commands are useless for a move (one fixed speed, e.g. the focus of the
    // FMK20SDI); the channel follows a stream of positions instead, at most this fast (units/s).
    // Such a lens does one thing at a time: a focus command stops the zoom and the other way round.
    // While zooming, the camera keeps the picture in focus by itself.
    double byPosition = 0.0;
    // Seconds from a command until the camera follows it; 0 = not measured. Cameras of different
    // makes answer differently fast: each gets its commands that much earlier.
    double delay = 0.0;
    // The slowest level (from 1) that goes `way` within `seconds`; the fastest if none does.
    int levelFor(double way, double seconds) const;
    double topSpeed() const { return byPosition > 0 ? byPosition : speeds.isEmpty() ? 0.0 : speeds.last(); }
};

// A position of one camera under a number, apart from all presets.
struct QuickPosition {
    int number = 0;            // from 1
    QString name;
    double pan = 0.0, tilt = 0.0, zoom = 0.0;
    double focus = 0.0;        // NaN = not known
};
constexpr int kQuickPositions = 40;

struct CameraConfig {
    QString id;
    QString name;
    Protocol protocol = Protocol::ViscaUdp;
    QString host;
    int port = 52381;
    int address = 1;           // VISCA camera address (1..7)
    std::array<ChannelCalibration, kChannelCount> cal;
    ChValues rangeMin{};       // reported value limits, used for display and safety clamps
    ChValues rangeMax{};
    // Manual pan / tilt / zoom controls act the other way round (e.g. for a camera hung upside
    // down or operated from the subject's side). Presets store positions and are not affected.
    bool reversePan = false;
    bool reverseTilt = false;
    bool reverseZoom = false;
    // Found by the calibration: the camera refuses these. They are left out everywhere.
    ChFlags unsupported{};
    // Who answered at this address, to notice when it is another device. The links inside the project
    // use the id, so address, name and device can change without losing the presets.
    QString mac;
    QString model;
    QString firmware;
    QVector<QuickPosition> quick;  // not part of the undo history
    bool panasonic() const { return protocol == Protocol::Panasonic || protocol == Protocol::PanasonicPtz; }
    // A camera that cuts its picture out of a larger one: pan and tilt move the frame within it.
    bool crops() const { return protocol == Protocol::Panasonic; }
    // It has only a few fixed speeds. A move keeps the same one from point to point: no curves.
    bool steady() const { return protocol == Protocol::Panasonic; }
    // The speed level (1-based) such a camera takes from one value to another in some seconds. Only the
    // slow zoom stops where it should, so the fast one is for the two ends.
    int steadyLevel(int ch, double from, double to, double seconds) const;
    // Takes the speeds, ranges and missing functions of another kind of camera.
    void changeProtocol(Protocol p);
    const QuickPosition *quickPosition(int number) const;
    void setQuickPosition(const QuickPosition &q);
    void clearQuickPosition(int number);

    QJsonObject toJson() const;
    static CameraConfig fromJson(const QJsonObject &o);
};

// Defaults for a camera of the given protocol (FMK20SDI class values for VISCA).
CameraConfig makeDefaultCamera(Protocol p);
// A first guess: speeds that grow evenly from the slowest to the fastest level, not measured.
ChannelCalibration estimateSpeeds(int minLevel, int count, double slowest, double fastest);

// VISCA pan / tilt units per degree (2448 units = 170 degrees on the FMK20SDI).
constexpr double kUnitsPerDegree = 14.4;
// Width of the whole picture of a camera that crops, in the degrees of kUnitsPerDegree.
constexpr double kCropWidth = 1600 / kUnitsPerDegree;
// Horizontal angle of view in degrees; zoom: 0 = wide end, 1 = tele end of the zoom values.
double angleOfView(double zoom);

enum class WhiteBalance {
    Unknown,
    Auto,
    OnePush,      // measured once on a white object, then kept
    Temperature,  // fixed color temperature (Channel::ColorTemp)
    Manual,       // R / B gain (Channel::RGain, BGain)
};

enum class Exposure { Unknown, Auto, ShutterPriority, IrisPriority, Manual, Other };

// Whether a camera follows the value of a channel in these modes. In the other modes it may still
// tell a value, but one that has nothing to do with the picture: the shutter register of a camera in
// automatic exposure can stand at its darkest step.
bool modeAllows(int ch, Exposure exposure, WhiteBalance wb);
inline bool isWhiteBalanceChannel(int ch) { return ch == ColorTemp || ch == RGain || ch == BGain; }
QString exposureName(Exposure mode);
QString whiteBalanceName(WhiteBalance mode);

struct Keyframe {
    double t = 0.0;            // seconds from the start of the shot
    ChValues v{};              // camera values at this point; NaN = not known (iris and look channels only)
    bool smooth = false;       // pass through without stopping (only for middle points)
};

struct Segment {
    std::array<Ease, kChannelCount> ease;
};

struct CameraTrack {
    QString cameraId;
    ChFlags enabled{true, true, true};  // the rest stays off until the user adds it to the move
    QVector<Keyframe> keys;    // sorted by time; first = start point, last = end point
    // Recorded automation per channel: (time, value), sorted by time. Only channels set by value
    // (iris, picture). A channel with a recording follows it instead of the points' values.
    std::array<QVector<QPointF>, kChannelCount> automation;
    QVector<Segment> segs;     // segs.size() == keys.size() - 1 (segs[i] goes keys[i] -> keys[i+1])

    // The modes the camera was in when a point was stored last. A run puts it back into them.
    Exposure exposure = Exposure::Unknown;
    WhiteBalance whiteBalance = WhiteBalance::Unknown;

    double startTime() const { return keys.isEmpty() ? 0.0 : keys.first().t; }
    double endTime() const { return keys.isEmpty() ? 0.0 : keys.last().t; }

    // Target position and velocity (units/s) of every channel at time t.
    void sample(double t, ChValues &pos, ChValues &vel) const;
    ChValues valuesAt(double t) const;

    bool hasAutomation(int ch) const { return !automation[ch].isEmpty(); }
    // Stores what the user did with a control during a run (`rec`, changes over time) from its
    // first change to `end`. Before that the channel keeps what it did already, or `before` if it
    // was not part of the move (NaN = not known). The recording is smoothed and thinned out.
    void writeAutomation(int ch, const QVector<QPointF> &rec, double end, double before);

    // Inserts a key keeping time order; returns its index. New segments get the default ease.
    int insertKey(const Keyframe &k);
    void removeKey(int index);
    // Sets the handles next to "smooth" keys so the speed is continuous through them.
    void applySmoothKeys();
    // Adds a channel to the move or takes it out. Color temperature and R/B gain need different
    // white balance modes, gain / shutter and the gain limit different exposure modes, so turning
    // one on turns the other off.
    void setChannelEnabled(int ch, bool on);
    // What a new track takes part in: everything, except that of two channels that exclude each
    // other (color temperature or R/B gain, gain limit or gain/shutter) only the latter.
    static ChFlags allChannels();
    // Whether the channel takes part with the stored modes and has a value to send.
    bool acts(int ch) const;
    // As a run uses it: only the channels that act, and no mode for which no channel is in the move.
    CameraTrack forRun(const ChFlags &unsupported) const;
    // Gives every point a value for the enabled iris and look channels it has none for: `current` (NaN =
    // unknown), else the value of the nearest point, else neutral. A gain nobody knows stays unknown,
    // as do values the stored modes do not use. True if something changed.
    bool fillUnknown(const ChValues &current);
    int segmentAt(double t) const;  // -1 outside the keys
    // Highest speed (units/s, absolute) the curve asks for on a segment.
    double peakSpeed(int seg, int ch) const;
    // Longest time (s) the segment can take: what the camera needs at its slowest speed. Slower
    // than that it can only stop and go. Infinite if nothing limits it; *channel = which one does.
    double longestTime(int seg, const CameraConfig &cam, int *channel = nullptr) const;
    // Whether the camera is too slow for a channel of this segment.
    bool tooFast(int seg, int ch, const CameraConfig &cam) const;

    // The same move backwards within a shot of `total` seconds: the same way with mirrored curves.
    // Iris, picture and recordings are mirrored with it, so each place keeps its look.
    CameraTrack reversed(double total) const;

    QJsonObject toJson() const;
    static CameraTrack fromJson(const QJsonObject &o);

private:
    void samplePoints(double t, ChValues &pos, ChValues &vel) const;
};

struct Project;

struct Shot {
    QString id;
    QString name;
    QVector<CameraTrack> tracks;
    bool finalSettle = true;   // after the move, correct the last small error with a slow absolute move
    // Only in the result of reversed(), never saved: runs from the end back to the start.
    bool backwards = false;
    double length = 0.0;       // keeps the duration although the mirrored tracks may end earlier

    double duration() const;
    Shot reversed() const;
    CameraTrack *trackFor(const QString &cameraId);
    const CameraTrack *trackFor(const QString &cameraId) const;
    // Gives the other cameras the timing of one: same times, same curves, same smooth points. With
    // another number of points only start and end match. If a camera cannot keep up, the segments
    // become longer for all.
    struct Alignment { int matched = 0, scaled = 0; bool stretched = false; };
    Alignment alignTo(int track, const Project &project);

    QJsonObject toJson() const;
    static Shot fromJson(const QJsonObject &o);
};

struct Project {
    QVector<CameraConfig> cameras;
    QVector<Shot> shots;

    const CameraConfig *camera(const QString &id) const;
    CameraConfig *camera(const QString &id);

    QJsonObject toJson() const;
    static Project fromJson(const QJsonObject &o);
    // history: see History::toJson(); kept in the file next to the project.
    bool save(const QString &path, QString *error, const QJsonValue &history = {}) const;
    static bool load(const QString &path, Project *out, QString *error, QJsonValue *history = nullptr);
};

QString newId();

} // namespace fh
