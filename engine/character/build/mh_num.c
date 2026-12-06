/* Deterministic decimal numbers: no strtod (whose rounding differs between
 * C libraries). A number is an integer mantissa below 2^53 and a decimal
 * exponent; its value is the mantissa times or over an exact power of ten,
 * one correctly rounded IEEE operation. */
#include "mh_build.h"

bool mh_parse_num(const char **pp, const char *end, MhNum *out) {
    const char *p = *pp;
    bool neg = false;
    if (p < end && (*p == '-' || *p == '+')) neg = *p++ == '-';
    int64_t m = 0;
    int32_t frac = 0;
    int digits = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        m = m * 10 + (*p++ - '0');
        if (m >= MH_MANT_LIMIT) return false;
        digits++;
    }
    if (p < end && *p == '.') {
        p++;
        while (p < end && *p >= '0' && *p <= '9') {
            m = m * 10 + (*p++ - '0');
            if (m >= MH_MANT_LIMIT) return false;
            frac++;
            digits++;
        }
    }
    if (!digits) return false;
    int32_t e = 0;
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        bool eneg = false;
        if (p < end && (*p == '-' || *p == '+')) eneg = *p++ == '-';
        int ed = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            e = e * 10 + (*p++ - '0');
            if (e > 9999) return false;
            ed++;
        }
        if (!ed) return false;
        if (eneg) e = -e;
    }
    out->mant = neg ? -m : m; /* "-0" is +0 */
    out->exp10 = e - frac;
    *pp = p;
    return true;
}

bool mh_num_scaled(MhNum n, int shift, double *out) {
    static const double pow10[23] = { 1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                      1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };
    int64_t e = (int64_t)n.exp10 - shift;
    if (n.mant == 0) {
        *out = 0.0;
        return true;
    }
    if (e >= 0) {
        /* an integer: exact while below 2^53 */
        int64_t m = n.mant;
        for (int64_t k = 0; k < e; ++k) {
            if (m >= MH_MANT_LIMIT / 10 || m <= -MH_MANT_LIMIT / 10) return false;
            m *= 10;
        }
        *out = (double)m;
        return true;
    }
    if (-e > 22) return false;
    *out = (double)n.mant / pow10[-e];
    return true;
}

float mh_num_metres(MhNum n) {
    double v = 0;
    if (!mh_num_scaled(n, 1, &v)) return 0.0f;
    return (float)v;
}
