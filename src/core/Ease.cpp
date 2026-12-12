#include "core/Ease.h"
#include "core/Lang.h"

#include <algorithm>
#include <cmath>

namespace fh {
namespace {

double bez(double p1, double p2, double s)
{
    const double u = 1.0 - s;
    return 3.0 * u * u * s * p1 + 3.0 * u * s * s * p2 + s * s * s;
}

double bezDeriv(double p1, double p2, double s)
{
    const double u = 1.0 - s;
    return 3.0 * u * u * p1 + 6.0 * u * s * (p2 - p1) + 3.0 * s * s * (1.0 - p2);
}

// Parameter s for which x(s) == x. x(s) is monotonic because x1, x2 are in [0,1].
double solveS(const Ease &e, double x)
{
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    double s = x;
    for (int i = 0; i < 8; ++i) {
        const double err = bez(e.x1, e.x2, s) - x;
        if (std::abs(err) < 1e-9) return s;
        const double d = bezDeriv(e.x1, e.x2, s);
        if (std::abs(d) < 1e-6) break;
        s = std::clamp(s - err / d, 0.0, 1.0);
    }
    double lo = 0.0, hi = 1.0;
    s = x;
    for (int i = 0; i < 60; ++i) {
        const double v = bez(e.x1, e.x2, s);
        if (std::abs(v - x) < 1e-10) break;
        (v < x ? lo : hi) = s;
        s = 0.5 * (lo + hi);
    }
    return s;
}

} // namespace

double Ease::y(double x) const
{
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    return bez(y1, y2, solveS(*this, x));
}

double Ease::slope(double x) const
{
    const double s = solveS(*this, std::clamp(x, 0.0, 1.0));
    const double dx = bezDeriv(x1, x2, s);
    const double dy = bezDeriv(y1, y2, s);
    if (std::abs(dx) < 1e-9) {
        // Vertical tangent at an end point (handle on the time axis): use a nearby point.
        const double s2 = std::clamp(s < 0.5 ? s + 1e-4 : s - 1e-4, 0.0, 1.0);
        const double dx2 = bezDeriv(x1, x2, s2);
        return std::abs(dx2) < 1e-12 ? 0.0 : bezDeriv(y1, y2, s2) / dx2;
    }
    return dy / dx;
}

void Ease::clampHandles()
{
    x1 = std::clamp(x1, 0.0, 1.0);
    x2 = std::clamp(x2, 0.0, 1.0);
    y1 = std::clamp(y1, -1.0, 2.0);
    y2 = std::clamp(y2, -1.0, 2.0);
}

static QVector<EasePreset> makePresets()
{
    return {
        {L("Operator", "カメラマン"),
         L("Starts gently and slows down over a longer time, the way a person moves a fluid head", "そっと動き出し、長めに減速して止める。人が雲台を振るときの動き"),
         {0.40, 0.0, 0.20, 1.0}},
        {L("Soft start, soft stop", "ゆっくり出てゆっくり止める"),
         L("Speeds up and slows down over the same time", "加速と減速が同じ長さ"),
         {0.50, 0.0, 0.50, 1.0}},
        {L("Quick start, soft stop", "すっと出てゆっくり止める"),
         L("Gets going early and lands carefully", "動き出しは早め、止まり際をていねいに"),
         {0.15, 0.30, 0.25, 1.0}},
        {L("Soft start, quick stop", "ゆっくり出てすっと止める"),
         L("Creeps off and stops sooner at the end", "じわっと動き出し、最後は早めに止める"),
         {0.60, 0.0, 0.85, 0.70}},
        {L("Constant speed", "一定の速さ"),
         L("The same speed from start to end (a mechanical move)", "最初から最後まで同じ速さ（機械的な動き）"),
         {0.0, 0.0, 1.0, 1.0}},
    };
}

const QVector<EasePreset> &easePresets()
{
    static QVector<EasePreset> presets;
    static Language built = language();
    if (presets.isEmpty() || built != language()) {
        presets = makePresets();
        built = language();
    }
    return presets;
}

} // namespace fh
