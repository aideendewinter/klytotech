/* Deterministic transcendentals (see kly/math.h): fixed-order series in
 * double over IEEE basic operations, the same bits on every platform. */
#include "kly/math.h"

#define CM_PI 3.14159265358979323846
#define CM_TWO_PI 6.28318530717958647692
#define CM_HALF_PI 1.57079632679489661923
#define CM_LN2 0.69314718055994530942

/* sin of r in [-pi/2, pi/2]: Taylor series to r^17. */
static double sin_poly(double r) {
    double r2 = r * r, term = r, sum = r;
    for (int k = 1; k <= 8; ++k) {
        term *= -r2 / (double)((2 * k) * (2 * k + 1));
        sum += term;
    }
    return sum;
}

static double reduce_pi(double x) {
    double k = floor(x / CM_TWO_PI + 0.5);
    return x - k * CM_TWO_PI; /* [-pi, pi] */
}

double kly_dsin(double x) {
    double r = reduce_pi(x);
    if (r > CM_HALF_PI) r = CM_PI - r;
    else if (r < -CM_HALF_PI) r = -CM_PI - r;
    return sin_poly(r);
}

double kly_dcos(double x) { return kly_dsin(x + CM_HALF_PI); }
double kly_dtan(double x) { return kly_dsin(x) / kly_dcos(x); }

/* atan for |x| <= 1. */
static double atan_unit(double x) {
    bool shifted = false;
    const double t15 = 0.26794919243112270647; /* tan(pi/12) */
    const double sqrt3 = 1.73205080756887729353;
    if (x > t15) {
        x = (x * sqrt3 - 1.0) / (x + sqrt3);
        shifted = true;
    }
    double x2 = x * x, term = x, sum = x;
    for (int k = 1; k <= 9; ++k) {
        term *= -x2;
        sum += term / (double)(2 * k + 1);
    }
    return shifted ? sum + CM_PI / 6.0 : sum;
}

double kly_datan(double x) {
    double s = x < 0 ? -1.0 : 1.0, a = fabs(x);
    double r = a <= 1.0 ? atan_unit(a) : CM_HALF_PI - atan_unit(1.0 / a);
    return s * r;
}

double kly_datan2(double dy, double dx) {
    if (dx == 0.0) return dy > 0 ? CM_HALF_PI : dy < 0 ? -CM_HALF_PI : 0.0;
    double a = kly_datan(dy / dx);
    if (dx < 0) a += dy >= 0 ? CM_PI : -CM_PI;
    return a;
}

double kly_dacos(double x) {
    double c = x < -1.0 ? -1.0 : x > 1.0 ? 1.0 : x;
    return kly_datan2(sqrt(1.0 - c * c), c);
}

double kly_dasin(double x) {
    double c = x < -1.0 ? -1.0 : x > 1.0 ? 1.0 : x;
    return kly_datan2(c, sqrt(1.0 - c * c));
}

double kly_dexp(double x) {
    if (x != x) return x;
    if (x > 700) x = 700;
    if (x < -700) return 0.0;
    double n = floor(x / CM_LN2 + 0.5);
    double f = x - n * CM_LN2; /* |f| <= ln2/2 */
    double term = 1.0, sum = 1.0;
    for (int k = 1; k <= 14; ++k) {
        term *= f / (double)k;
        sum += term;
    }
    return ldexp(sum, (int)n);
}

double kly_dlog(double x) {
    if (!(x > 0)) return -1e30;
    int e;
    double m = frexp(x, &e); /* [0.5, 1) */
    if (m < 0.70710678118654752440) {
        m *= 2.0;
        e -= 1;
    }
    double s = (m - 1.0) / (m + 1.0), s2 = s * s, term = s, sum = s;
    for (int k = 1; k <= 8; ++k) {
        term *= s2;
        sum += term / (double)(2 * k + 1);
    }
    return 2.0 * sum + (double)e * CM_LN2;
}

double kly_dpow(double x, double y) {
    if (y == 0) return 1.0;
    if (x != x || y != y) return NAN;
    if (x > 0) return kly_dexp(y * kly_dlog(x));
    if (x == 0) return y > 0 ? 0.0 : HUGE_VAL;
    if (floor(y) != y) return NAN;
    double r = kly_dexp(y * kly_dlog(-x));
    return fmod(y, 2.0) != 0 ? -r : r;
}
