#pragma once
// Measures how fast the camera really moves at each speed level (and the zoom/focus range),
// because the curves can only be followed accurately when these speeds are known. Before that it
// finds out which functions the camera does not take (CameraConfig::unsupported).
#include "core/Model.h"

#include <QObject>
#include <QPointer>
#include <QQueue>
#include <functional>
#include <memory>

class QTimer;

namespace fh {

class CameraDriver;

class Calibrator : public QObject {
    Q_OBJECT
public:
    explicit Calibrator(CameraDriver *driver, QObject *parent = nullptr);
    ~Calibrator() override;

    void start(const QVector<int> &channels);
    void cancel();
    bool isRunning() const { return m_running; }
    // The camera's settings with the measured values (valid after finished(true, ...)).
    const CameraConfig &result() const { return m_result; }

signals:
    void progress(const QString &text, double fraction);
    void finished(bool ok, const QString &summary);

private:
    using Done = std::function<void()>;
    using Step = std::function<void(Done)>;

    void add(Step s) { m_steps.enqueue(std::move(s)); }
    void next();
    void fail(const QString &why);
    void addProbe(int ch);
    void addChannel(int ch);
    void addStartDelay(int ch, int signedIndex, std::shared_ptr<QVector<double>> found);
    void addWait(int ms);
    void addRead(int ch, double *value, double *time);
    void addGoto(int ch, const double *target);
    void addSettle(int ch);
    void waitSettled(int ch, Done done);
    void drive(int ch, int signedIndex);

    QPointer<CameraDriver> m_drv;
    CameraConfig m_original;
    CameraConfig m_result;
    QQueue<Step> m_steps;
    int m_total = 0;
    bool m_running = false;
    QTimer *m_timeout = nullptr;
    QMetaObject::Connection m_waitConn;
    QStringList m_summary;
};

} // namespace fh
