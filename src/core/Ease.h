#pragma once
// Cubic-Bezier easing between two points of a move, in normalized space:
// x = elapsed fraction of the segment's time, y = fraction of the distance covered.
// (0,0) -> (x1,y1) -> (x2,y2) -> (1,1), like CSS cubic-bezier().
#include <QString>
#include <QVector>

namespace fh {

struct Ease {
    double x1 = 0.42, y1 = 0.0, x2 = 0.58, y2 = 1.0;

    double y(double x) const;      // progress at time fraction x (0..1)
    double slope(double x) const;  // dy/dx at x: speed relative to the average speed

    void clampHandles();           // keeps x1, x2 in [0,1] so time never runs backwards
    bool operator==(const Ease &o) const = default;
};

struct EasePreset {
    QString name;
    QString hint;
    Ease ease;
};

// Presets shown in the curve editor. The first one is the default for new moves.
const QVector<EasePreset> &easePresets();

} // namespace fh
