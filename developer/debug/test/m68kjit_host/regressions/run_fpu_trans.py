#!/usr/bin/env python3
"""Generate exact exponential and logarithm FPU reference vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
from fractions import Fraction
import random

from run_fpu_arith import FORMATS, INF, INTEGER, NEG, QUIET, condition, kind, negative, rational
from run_fpu_muldiv import DZ
from run_fpu_round import INEXACT, OPERR, SNAN, binary_round, ext_bits, log2_floor, power


FLOGNP1, FETOXM1, FETOX, FTWOTOX, FTENTOX, FLOGN, FLOG10, FLOG2 = (
    0x06, 0x08, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16,
)
ALL_OPS = (FLOGNP1, FETOXM1, FETOX, FTWOTOX, FTENTOX, FLOGN, FLOG10, FLOG2)
EXP_OPS = (FETOXM1, FETOX, FTWOTOX, FTENTOX)
LOG_OPS = (FLOGN, FLOG10, FLOG2)
DEFAULT_NAN = (INF, 2**64 - 1)
SEED_QUOTIENT = 0x35
POWERS_OF_TEN = {Fraction(10**n): n for n in range(28)}
SPECIALS = (
    (0, 0), (NEG, 0), (INF, 0), (NEG | INF, 0), (INF, INTEGER), (NEG | INF, INTEGER),
    (INF, QUIET | 0x1234), (NEG | INF, INTEGER | QUIET | 0x4321),
    (INF, INTEGER | 0x2468), (NEG | INF, 0x9753),
    (0x3FFF, 0), (NEG | 0x3FFF, 0),
)

_LN2_CACHE = {}
_LN10_CACHE = {}


def ceil_div(num, den):
    return -((-num) // den)


def ceil_shr(val, shift):
    return -((-val) >> shift)


def iv_from_frac(val, prec):
    num = val.numerator << prec
    den = val.denominator
    return num // den, ceil_div(num, den)


def iv_add(a, b):
    return a[0] + b[0], a[1] + b[1]


def iv_sub(a, b):
    return a[0] - b[1], a[1] - b[0]


def iv_mul(a, b, prec):
    prods = (a[0] * b[0], a[0] * b[1], a[1] * b[0], a[1] * b[1])
    return min(prods) >> prec, ceil_shr(max(prods), prec)


def iv_div_pos(a, b, prec):
    lo = min((a[0] << prec) // b[0], (a[0] << prec) // b[1])
    hi = max(ceil_div(a[1] << prec, b[0]), ceil_div(a[1] << prec, b[1]))
    return lo, hi


def iv_scale_int(a, k):
    return (a[0] * k, a[1] * k) if k >= 0 else (a[1] * k, a[0] * k)


def atanh_iv(t, prec):
    """Rigorous dyadic interval for atanh(t) at scale 2^-prec, |t| <= 1/3."""
    t_iv = iv_from_frac(t, prec)
    t2 = iv_mul(t_iv, t_iv, prec)
    term = t_iv
    lo = hi = 0
    denom = 1
    while True:
        lo += term[0] // denom
        hi += ceil_div(term[1], denom)
        if max(abs(term[0]), abs(term[1])) <= 1:
            return lo - 2, hi + 2
        term = iv_mul(term, t2, prec)
        denom += 2


def ln2_iv(prec):
    if prec not in _LN2_CACHE:
        a = atanh_iv(Fraction(1, 5), prec + 4)
        b = atanh_iv(Fraction(1, 7), prec + 4)
        s = iv_add(a, b)
        _LN2_CACHE[prec] = (s[0] >> 3, ceil_shr(s[1], 3))
    return _LN2_CACHE[prec]


def ln10_iv(prec):
    if prec not in _LN10_CACHE:
        l2 = ln2_iv(prec + 4)
        a = atanh_iv(Fraction(1, 9), prec + 4)
        s = iv_add(iv_scale_int(l2, 3), iv_scale_int(a, 2))
        _LN10_CACHE[prec] = (s[0] >> 4, ceil_shr(s[1], 4))
    return _LN10_CACHE[prec]


def exp_series_point(u, prec, skip_zero):
    """Rigorous enclosure of exp(u / 2^prec) (or minus 1) for |u| <= 2^(prec-1)."""
    lo = hi = 0 if skip_zero else (1 << prec)
    term = (1 << prec, 1 << prec)
    n = 1
    while True:
        p0, p1 = term[0] * u, term[1] * u
        if p0 > p1:
            p0, p1 = p1, p0
        term = (p0 // (n << prec), ceil_div(p1, n << prec))
        lo += term[0]
        hi += term[1]
        if max(abs(term[0]), abs(term[1])) <= 1:
            return lo - 2, hi + 2
        n += 1


def ln_iv(x, prec):
    """Return (lo, hi, scale) enclosing ln(x) for positive x != 1."""
    if Fraction(3, 4) <= x <= Fraction(5, 4):
        d = x - 1
        gp = prec + max(0, -log2_floor(abs(d))) + 16
        a = atanh_iv(d / (2 + d), gp)
        return a[0] * 2, a[1] * 2, gp
    e = log2_floor(x)
    m = x / power(e)
    if m * 3 >= 4:
        m /= 2
        e += 1
    gp = prec + 24
    a = atanh_iv((m - 1) / (m + 1), gp)
    res = iv_add(iv_scale_int(a, 2), iv_scale_int(ln2_iv(gp), e))
    return res[0], res[1], gp


def ln_enclose(x, prec):
    lo, hi, gp = ln_iv(x, prec)
    return Fraction(lo, 1 << gp), Fraction(hi, 1 << gp)


def log1p_enclose(x, prec):
    if abs(x) <= power(-100):
        return x - x * x, x - x * x / 3
    if abs(x) <= Fraction(1, 4):
        gp = prec + max(0, -log2_floor(abs(x))) + 16
        a = atanh_iv(x / (2 + x), gp)
        return Fraction(a[0] * 2, 1 << gp), Fraction(a[1] * 2, 1 << gp)
    return ln_enclose(1 + x, prec)


def log2_enclose(x, prec):
    lo, hi, gp = ln_iv(x, prec + 8)
    q = iv_div_pos((lo, hi), ln2_iv(gp), gp)
    return Fraction(q[0], 1 << gp), Fraction(q[1], 1 << gp)


def log10_enclose(x, prec):
    lo, hi, gp = ln_iv(x, prec + 8)
    q = iv_div_pos((lo, hi), ln10_iv(gp), gp)
    return Fraction(q[0], 1 << gp), Fraction(q[1], 1 << gp)


def exp_from_iv(y_iv, gp):
    l2 = ln2_iv(gp)
    mid = (y_iv[0] + y_iv[1]) >> 1
    k = (2 * mid + l2[0]) // (2 * l2[0])
    r = iv_sub(y_iv, iv_scale_int(l2, k))
    lo = exp_series_point(r[0], gp, False)[0]
    hi = exp_series_point(r[1], gp, False)[1]
    scale = power(k)
    return Fraction(lo, 1 << gp) * scale, Fraction(hi, 1 << gp) * scale


def exp_enclose(x, prec):
    if abs(x) <= power(-100):
        return (1 + x, 1 + 2 * x) if x > 0 else (1 + x, 1 + x / 2)
    gp = prec + 24
    return exp_from_iv(iv_from_frac(x, gp), gp)


def expm1_enclose(x, prec):
    if abs(x) <= power(-100):
        return x + x * x / 3, x + x * x
    if x <= -200:
        return Fraction(-1) + power(-289), Fraction(-1) + power(-288)
    if abs(x) <= Fraction(1, 2):
        gp = prec + max(0, -log2_floor(abs(x))) + 16
        x_iv = iv_from_frac(x, gp)
        lo = exp_series_point(x_iv[0], gp, True)[0]
        hi = exp_series_point(x_iv[1], gp, True)[1]
        return Fraction(lo, 1 << gp), Fraction(hi, 1 << gp)
    lo, hi = exp_enclose(x, prec)
    return lo - 1, hi - 1


def exp2_enclose(x, prec):
    if abs(x) <= power(-100):
        return (1 + x / 2, 1 + x) if x > 0 else (1 + x, 1 + x / 2)
    k = round(x)
    f = x - k
    gp = prec + 16
    r = iv_mul(iv_from_frac(f, gp), ln2_iv(gp), gp)
    lo = exp_series_point(r[0], gp, False)[0]
    hi = exp_series_point(r[1], gp, False)[1]
    scale = power(k)
    return Fraction(lo, 1 << gp) * scale, Fraction(hi, 1 << gp) * scale


def exp10_enclose(x, prec):
    if abs(x) <= power(-100):
        return (1 + 2 * x, 1 + 4 * x) if x > 0 else (1 + 4 * x, 1 + 2 * x)
    gp = prec + 32
    y_iv = iv_mul(iv_from_frac(x, gp), ln10_iv(gp), gp)
    return exp_from_iv(y_iv, gp)


ENCLOSERS = {
    FLOGNP1: log1p_enclose,
    FETOXM1: expm1_enclose,
    FETOX: exp_enclose,
    FTWOTOX: exp2_enclose,
    FTENTOX: exp10_enclose,
    FLOGN: ln_enclose,
    FLOG10: log10_enclose,
    FLOG2: log2_enclose,
}


def forced_range(fmt, mode, overflow, neg):
    fraction, lower, upper = fmt
    mag = power(upper + 1) if overflow else power(lower - fraction - 2)
    rounded, status = binary_round(-mag if neg else mag, fmt, mode)
    return ext_bits(rounded, neg, fmt[1]), status


def round_enclosure(enclose, x, fmt, mode):
    """Refine the enclosure until both endpoints round identically with INEX2."""
    prec = 128
    while True:
        lo, hi = enclose(x, prec)
        if (lo > 0 and hi > 0) or (lo < 0 and hi < 0):
            r_lo, s_lo = binary_round(lo, fmt, mode)
            r_hi, s_hi = binary_round(hi, fmt, mode)
            if r_lo == r_hi and s_lo == s_hi and (s_lo & INEXACT):
                return ext_bits(r_lo, lo < 0, fmt[1]), s_lo
        prec *= 2


def special_result(op, src):
    """Handle NaN, infinity and signed zero inputs according to the spec table."""
    src_kind = kind(src)
    if src_kind == "nan":
        return (src[0], src[1] | QUIET), SNAN if not (src[1] & QUIET) else 0
    if src_kind == "inf":
        if not negative(src):
            return (INF, 0), 0
        if op == FETOXM1:
            return ext_bits(Fraction(-1)), 0
        if op in (FETOX, FTWOTOX, FTENTOX):
            return (0, 0), 0
        return DEFAULT_NAN, OPERR
    if not src[1]:
        if op in (FLOGNP1, FETOXM1):
            return (src[0] & NEG, 0), 0
        if op in (FETOX, FTWOTOX, FTENTOX):
            return ext_bits(Fraction(1)), 0
        return (NEG | INF, 0), DZ
    return None


def exact_log_result(op, x, src, fmt, mode):
    """Handle domain errors and exact integer results for logarithm operations."""
    if op in LOG_OPS and x < 0:
        return DEFAULT_NAN, OPERR
    if op == FLOGNP1 and x <= -1:
        return ((NEG | INF, 0), DZ) if x == -1 else (DEFAULT_NAN, OPERR)
    if op in LOG_OPS and x == 1:
        return (0, 0), 0
    if op == FLOG2 and (src[1] & (src[1] - 1)) == 0:
        exp = log2_floor(x)
        rounded, status = binary_round(Fraction(exp), fmt, mode)
        return ext_bits(rounded, exp < 0, fmt[1]), status
    if op == FLOG10 and x in POWERS_OF_TEN:
        return ext_bits(Fraction(POWERS_OF_TEN[x])), 0
    return None


def exact_pow_result(op, x, fmt, mode):
    """Handle exact integer powers and range cutoffs for FTWOTOX and FTENTOX."""
    hi_cut, lo_cut = (16384, -16448) if op == FTWOTOX else (4934, -4954)
    if x >= hi_cut or x <= lo_cut:
        return forced_range(fmt, mode, x > 0, False)
    if x.denominator != 1:
        return None
    n = x.numerator
    val = power(n) if op == FTWOTOX else (Fraction(10**n) if n >= 0 else Fraction(1, 10**(-n)))
    rounded, status = binary_round(val, fmt, mode)
    return ext_bits(rounded, False, fmt[1]), status


def exact_exp_result(op, x, fmt, mode):
    """Handle guaranteed range cutoffs and exact integer powers for exponentials."""
    if op in (FETOX, FETOXM1) and x >= 11358:
        return forced_range(fmt, mode, True, False)
    if op == FETOX and x <= -11402:
        return forced_range(fmt, mode, False, False)
    if op in (FTWOTOX, FTENTOX):
        return exact_pow_result(op, x, fmt, mode)
    return None


def expected_trans(op, fmt, mode, src):
    """Exact result and exception status for all eight exponential/log ops."""
    special = special_result(op, src)
    if special is not None:
        return special
    x = rational(src)
    shortcut = exact_log_result(op, x, src, fmt, mode)
    if shortcut is None:
        shortcut = exact_exp_result(op, x, fmt, mode)
    if shortcut is not None:
        return shortcut
    return round_enclosure(ENCLOSERS[op], x, fmt, mode)


def vector(name, op, precision, mode, dst, src, alias=False):
    eff_src = dst if alias else src
    result, status = expected_trans(op, FORMATS[precision], mode, eff_src)
    fpcr = (precision << 6) | (mode << 4)
    extension = 0x80 | op | (0x0400 if alias else 0)
    fpsr = (SEED_QUOTIENT << 16) | condition(result) | status
    return name, fpcr, extension, *dst, *src, *result, fpsr


def step_ulp(bits, delta):
    """Move a normal extended operand by delta ULPs without changing sign."""
    se, sig = bits
    sign, exp = se & NEG, se & INF
    new_sig = sig + delta
    if new_sig >= (1 << 64):
        return sign | (exp + 1), new_sig >> 1
    if new_sig < INTEGER:
        return sign | (exp - 1), (new_sig << 1) | 1
    return se, new_sig


# Hard-to-round inputs whose exact results lie within 2^-72 to 2^-161 of a
# midpoint or representable value in single (1), double (2) or extended (0).
HARD_CASES = {
    FLOGNP1: (
        (1, (0x3FFF, 0xDBFCD8225C1997DA)), (1, (0x3FFF, 0xDBFEBEC7469EA552)),
        (1, (0x3FFF, 0xDBFC74E7509DB766)), (1, (0x3FFF, 0xDC0029BAB4DE4D11)),
        (2, (0x3FFF, 0xA2AEC6393A8DF74A)), (2, (0x3FFE, 0x93629AE016839F10)),
        (2, (0xBFFD, 0xF882F6C20A8FDB03)), (2, (0x3FCA, 0x8000000000000200)),
        (0, (0x3FFD, 0xF76614E280105720)), (0, (0x3FFF, 0xCA7B4FB4674B603A)),
        (0, (0x4000, 0xF7DAC07FFC4EADA4)), (0, (0x4000, 0xF7DAC07FFCCDB151)),
    ),
    FETOXM1: (
        (1, (0x3FFE, 0xB1773D6A93BDC8E3)), (1, (0x3FFE, 0xB176186FCFE4B6C2)),
        (1, (0x3FFE, 0xB1776DE995901D3C)), (1, (0x3FFE, 0xB1781DE5AE06513B)),
        (2, (0xC000, 0xAB7A1B65C3CE2B25)), (2, (0xBFFE, 0xC1FEF482E9C92478)),
        (2, (0xC001, 0xE3F0E29A97A31304)), (2, (0x3FC9, 0xFFFFFFFFFFFFFC00)),
        (0, (0x3FFE, 0xF443492A8A73E375)), (0, (0xC001, 0xC0B847003CFCA332)),
        (0, (0xBFFD, 0x92BA9CBC14BEB85C)), (0, (0x4000, 0xAC10B2AE05459678)),
    ),
    FETOX: (
        (1, (0x3FE8, 0xBFFFFEE000024000)), (1, (0x3FE6, 0xFFFFFF8000005555)),
        (2, (0x3FD4, 0x801FFFFFFFF7FC00)), (2, (0x3FC9, 0xFFFFFFFFFFFFFC00)),
        (2, (0xBFFF, 0xAD47C3B6C47662C6)), (2, (0xBFFE, 0xC1FEF482E9C92478)),
        (0, (0x3FFD, 0xBFFFFFFFFFC94F82)), (0, (0x3FFE, 0xB00000000036854A)),
        (0, (0x3FFF, 0xC7FFFFFFFFF6A811)), (0, (0x3FFD, 0xE000000000120F44)),
        (0, (0xBFFD, 0xB317D401155FA828)), (0, (0x4000, 0xAC10B2AE05459678)),
    ),
    FTWOTOX: (
        (1, (0x3FE7, 0xB8AA3ACD06FA999C)), (1, (0x3FE9, 0x8A7FAB8F45910584)),
        (2, (0x3FCF, 0xB2E4E9501136DA8F)), (2, (0x3FCA, 0xB8AA3B295C17EDD9)),
        (2, (0x3FFD, 0x87F2ABF1C8F7A60F)), (2, (0xC000, 0xAB7A1B65C31C6EC2)),
        (0, (0x3FFE, 0x90000000000072DE)), (0, (0x3FFF, 0x90000000002161D2)),
        (0, (0x3FFF, 0x900000000021627C)), (0, (0x3FFF, 0x9000000000216128)),
        (0, (0x3FFD, 0xD8E399B7BDBD7754)), (0, (0xBFFF, 0xF7B08975BD5F650C)),
    ),
    FTENTOX: (
        (1, (0x3FEE, 0x88CD2DA1F11EDEA2)), (1, (0x3FE8, 0xC2905AEB1708470A)),
        (2, (0x3FC8, 0xDE5BD8A937286E1C)), (2, (0x3FCF, 0x9A9BDCA5A85947F9)),
        (2, (0xC001, 0x97B5F7F8D5A1718B)), (2, (0xC001, 0xAB95311D11ED94D3)),
        (0, (0x3FFF, 0x87FFFFFFFFF8A076)), (0, (0x3FFF, 0x87FFFFFFFFF97942)),
        (0, (0x3FFF, 0xA00000000007261A)), (0, (0x3FFE, 0xBFFFFFFFFFFCCFD4)),
        (0, (0x3FFE, 0xF443492A88CBBED7)), (0, (0xC001, 0xAB95311D123C48F0)),
    ),
    FLOGN: (
        (1, (0x4000, 0xADFE6C112E0CCBED)), (1, (0x4000, 0xADFF5F63A34F52A9)),
        (1, (0x4000, 0xADFE3A73A84EDBB3)), (1, (0x4000, 0xAE0060FD74370286)),
        (2, (0x3FFF, 0x8000000000000400)), (2, (0x3FFD, 0xE6224ED64663CF5A)),
        (2, (0x3FFE, 0x8591584204DEF3C3)), (2, (0x3FFF, 0xE47DE5B9AEA4E0EE)),
        (0, (0x4000, 0xE637D04D8AEDEEB8)), (0, (0x3FFD, 0xE646760C29388163)),
        (0, (0x4000, 0x8E0776581F1255EE)), (0, (0x4000, 0xE637D04D89F59A8A)),
    ),
    FLOG10: (
        (1, (0x4002, 0xA00FEAED96E65488)), (1, (0x4002, 0xA00F3E2B23AA01F1)),
        (1, (0x4002, 0xA010A786F66381F6)), (1, (0x4002, 0xA00CA0C0864FA056)),
        (2, (0x4001, 0xCF28D60F6EA7EFEE)), (2, (0x4001, 0x815E0A87D74382AD)),
        (2, (0x3FFD, 0xCD0F81237E98611C)), (2, (0x4001, 0xCF28D60F6EA7F762)),
        (0, (0x3FFD, 0xB78F8AB553550480)), (0, (0x3FFD, 0xAFCAF627EA3FD8AA)),
        (0, (0x4000, 0xF18F7D84177FC83F)), (0, (0x3FFD, 0xAFCAF627EAF691A5)),
    ),
    FLOG2: (
        (1, (0x4000, 0x8002BA5FF6682C73)), (1, (0x4000, 0x8004BD71200F50F6)),
        (1, (0x4000, 0x8003627A8D95BCCF)), (1, (0x4000, 0x80032C6867B66CEF)),
        (2, (0x4000, 0x8000000000090591)), (2, (0x4000, 0x8000000000003FC5)),
        (2, (0x4000, 0xE637D04D8A566630)), (2, (0x3FFD, 0xE646760C2959B16A)),
        (0, (0x3FFF, 0xCFFFFFFFFFDCFD9E)), (0, (0x4000, 0x800000000006611F)),
        (0, (0x3FFF, 0xFFFFFFFFFFF33DC2)), (0, (0x3FFF, 0xFFFFFFFFFFFC0194)),
        (0, (0x4001, 0xB7DC99A099267DEB)), (0, (0x4001, 0xCF28D60F6EA17C6E)),
    ),
}

# Exact extended thresholds bracketing OVFL, min-normal UNFL and half-least
# underflow-to-zero for each precision (single, double, extended).
RANGE_ANCHORS = {
    FETOX: (
        (1, (0x4005, 0xB17217F6D1CF796C)), (1, (0xC005, 0xAEAC4F97F2883BC5)),
        (1, (0xC005, 0xCFF1B41669DF2295)),
        (2, (0x4008, 0xB17217F7D1CF79AB)), (2, (0xC008, 0xB1195EEBD5E691EF)),
        (2, (0xC008, 0xBA4886A969828EFB)),
        (0, (0x400C, 0xB17217F7D1CF79AC)), (0, (0xC00C, 0xB16F522F71F0326E)),
        (0, (0xC00C, 0xB220C44769C201E8)),
    ),
    FETOXM1: (
        (1, (0x4005, 0xB17217F6D1CF796C)), (1, (0x3F81, INTEGER)), (1, (0x3F69, INTEGER)),
        (2, (0x4008, 0xB17217F7D1CF79AB)), (2, (0x3C01, INTEGER)), (2, (0x3BCC, INTEGER)),
        (0, (0x400C, 0xB17217F7D1CF79AC)), (0, (0x0000, INTEGER)),
    ),
    FTWOTOX: (
        (1, (0x4005, 0xFFFFFFFE8EAB8951)), (1, (0xC005, 0xFC00000000000000)),
        (1, (0xC006, 0x9600000000000000)),
        (2, (0x4008, 0xFFFFFFFFFFFFFFFF)), (2, (0xC008, 0xFF80000000000000)),
        (2, (0xC009, 0x8660000000000000)),
        (0, (0x400D, INTEGER)), (0, (0xC00C, 0xFFFC000000000000)),
        (0, (0xC00D, 0x807E000000000000)),
    ),
    FTENTOX: (
        (1, (0x4004, 0x9A209A841D741EB8)), (1, (0xC004, 0x97B8181AE7E0B7BA)),
        (1, (0xC004, 0xB49E3513D717B627)),
        (2, (0x4007, 0x9A209A84FBCFF798)), (2, (0xC007, 0x99D38A37B9520F9D)),
        (2, (0xC007, 0xA1CDBA371B5A932D)),
        (0, (0x400B, 0x9A209A84FBCFF799)), (0, (0xC00B, 0x9A1E320291BC0859)),
        (0, (0xC00B, 0x9AB8529D16B7D850)),
    ),
}


def special_cases():
    unnormals = (
        (0x4000, INTEGER // 2), (NEG | 0x4000, INTEGER // 2),
        (0x0001, 1), (NEG | 0x0001, 1),
    )
    denorms = (
        (0, 1), (NEG, 1), (0, 3), (NEG, 3), (0, (1 << 63) - 1), (NEG, (1 << 63) - 1),
    )
    extra = (
        ext_bits(Fraction(1)), ext_bits(Fraction(-1)),
        ext_bits(Fraction(-1) - power(-63)), ext_bits(Fraction(-1) + power(-64)),
        ext_bits(Fraction(2)), ext_bits(Fraction(-2)),
        ext_bits(Fraction(10)), ext_bits(Fraction(-128)), ext_bits(Fraction(127)),
        ext_bits(Fraction(-32768)), ext_bits(Fraction(32767)),
        ext_bits(Fraction(-(1 << 31))), ext_bits(Fraction((1 << 31) - 1)),
        ext_bits(power(127) * (2 - power(-23))),
        ext_bits(power(1023) * (2 - power(-52))),
    )
    sources = SPECIALS + unnormals + denorms + extra
    for op in ALL_OPS:
        for i, src in enumerate(sources):
            for precision in range(3):
                for mode in range(4):
                    if i < len(SPECIALS) or precision == (i % 3) or mode in (0, 2, 3):
                        yield vector(f"spec-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


def tiny_cases():
    tiny_mags = (
        power(-16446), power(-16383), power(-1074), power(-1022), power(-250),
        power(-149), power(-126), power(-100), power(-70), power(-65),
        power(-64), power(-63), power(-53), power(-24),
    )
    tiny_srcs = tuple(ext_bits(s * m) for m in tiny_mags for s in (-1, 1))
    for op in (FLOGNP1, FETOXM1, FETOX, FTWOTOX, FTENTOX):
        for i, src in enumerate(tiny_srcs):
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"tiny-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, SPECIALS[8], src)


def cancel_cases():
    near_one = (
        1 - power(-64), 1 - power(-63), 1 - power(-53), 1 - power(-24),
        1 + power(-63), 1 + power(-62), 1 + power(-53), 1 + power(-24),
        1 + power(-10), 1 - power(-10), Fraction(3, 4), Fraction(5, 4),
    )
    for op in LOG_OPS:
        for i, val in enumerate(near_one):
            src = ext_bits(val)
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"near1-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, SPECIALS[8], src)

    near_m1 = (
        -1 + power(-64), -1 + power(-63), -1 + power(-53), -1 + power(-24),
        -1 + power(-10), Fraction(-3, 4), Fraction(-1, 2), Fraction(-1, 4),
    )
    for i, val in enumerate(near_m1):
        src = ext_bits(val)
        for precision in range(3):
            for mode in range(4):
                yield vector(f"nearm1-06-{precision}-{mode}-{i}",
                             FLOGNP1, precision, mode, SPECIALS[8], src)


def range_cases():
    for op, anchors in RANGE_ANCHORS.items():
        for i, (precision, anchor) in enumerate(anchors):
            for delta in (-1, 0, 1):
                src = step_ulp(anchor, delta)
                for mode in range(4):
                    yield vector(f"rng-{op:02x}-{precision}-{mode}-{i}-{delta + 1}",
                                 op, precision, mode, SPECIALS[8], src)

    large_exp = (
        (0x400D, INTEGER), (NEG | 0x400D, INTEGER), (0x400E, INTEGER),
        (NEG | 0x400E, INTEGER), (0x7FFE, INTEGER), (NEG | 0x7FFE, INTEGER),
        ext_bits(Fraction(-200)), ext_bits(Fraction(-199)),
        ext_bits(Fraction(-1000)), ext_bits(Fraction(5000)),
        ext_bits(Fraction(-5000)), ext_bits(Fraction(16383)),
        ext_bits(Fraction(-16383)), ext_bits(Fraction(-16446)),
    )
    for op in EXP_OPS:
        for i, src in enumerate(large_exp):
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"large-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, SPECIALS[8], src)


def exact_power_cases():
    for n in (0, 1, 2, 10, 11, 22, 23, 27, 28, 38, 39, 308, 309, 4932, 4933):
        for s in (1, -1):
            src = ext_bits(Fraction(s * n))
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"pow10-{precision}-{mode}-{n}-{int(s < 0)}",
                                 FTENTOX, precision, mode, SPECIALS[8], src)
    for n in (0, 1, 2, 5, 10, 11, 22, 23, 27):
        src = ext_bits(Fraction(10**n))
        for precision in range(3):
            for mode in range(4):
                yield vector(f"log10ex-{precision}-{mode}-{n}",
                             FLOG10, precision, mode, SPECIALS[8], src)
    for e in (-16446, -16384, -16383, -1074, -1022, -149, -126, -1, 0, 1, 127, 1023, 16383):
        src_pow = ext_bits(power(e))
        src_exp = ext_bits(Fraction(e))
        for precision in range(3):
            for mode in range(4):
                yield vector(f"log2ex-{precision}-{mode}-{e + 16446}",
                             FLOG2, precision, mode, SPECIALS[8], src_pow)
                yield vector(f"pow2ex-{precision}-{mode}-{e + 16446}",
                             FTWOTOX, precision, mode, SPECIALS[8], src_exp)


def hard_and_alias_cases():
    for op, entries in HARD_CASES.items():
        for i, (precision, src) in enumerate(entries):
            for mode in range(4):
                yield vector(f"hard-{op:02x}-{precision}-{mode}-{i}",
                             op, precision, mode, SPECIALS[8], src)

    alias_operands = (
        ext_bits(Fraction(3, 2)), ext_bits(Fraction(1, 2)), ext_bits(Fraction(-1, 2)),
        (0, 1), (0, 0), (NEG, 0), (INF, 0), (NEG | INF, 0), SPECIALS[6], SPECIALS[9],
    )
    for op in ALL_OPS:
        for i, operand in enumerate(alias_operands):
            yield vector(f"alias-{op:02x}-{i}", op, i % 3, i % 4, operand, SPECIALS[8], True)


def random_log_src(rng, i):
    if i % 8 == 0:
        return 0, rng.randrange(1, INTEGER)
    if i % 8 == 1:
        exp = rng.choice((-1, 0))
        sig = INTEGER | (rng.getrandbits(16) if exp == 0 else ((1 << 63) - 1) ^ rng.getrandbits(16))
        return exp + 16383, sig
    exp = rng.randrange(-16383, 16384)
    return exp + 16383, INTEGER | rng.getrandbits(63)


def random_exp_src(rng, op, i):
    if i % 8 == 0:
        return rng.choice((0, NEG)), rng.randrange(1, INTEGER)
    if i % 8 == 1:
        exp = rng.randrange(-80, -4)
    else:
        hi_exp = 13 if op == FTWOTOX else 11 if op == FTENTOX else 12
        exp = rng.randrange(-4, hi_exp + 1)
    return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)


def random_log1p_src(rng, i):
    if i % 8 == 0:
        return rng.choice((0, NEG)), rng.randrange(1, INTEGER)
    if i % 8 == 1:
        exp = rng.randrange(-80, -2)
        return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
    if i % 4 == 2:
        exp = rng.randrange(-10, 0)
        return (exp + 16383) | NEG, INTEGER | rng.getrandbits(63)
    exp = rng.randrange(-10, 16384)
    return exp + 16383, INTEGER | rng.getrandbits(63)


def random_cases():
    rng = random.Random(680420)  # nosec B311 - fixed seed for reproducible test vectors
    for i in range(96):
        for op in LOG_OPS:
            src = random_log_src(rng, i)
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[8], src)
        for op in EXP_OPS:
            src = random_exp_src(rng, op, i)
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[8], src)
        src = random_log1p_src(rng, i)
        yield vector(f"sample-06-{i}", FLOGNP1, rng.randrange(3), rng.randrange(4),
                     SPECIALS[8], src)


def path_boundary_cases():
    """Probe small/reduced/far path transitions, integer-y crossings and exact recognisers."""
    neg_66ln2 = (0xC004, 0xB6FDA8B7905DF579)
    neg_ln2 = (0xBFFE, 0xB17217F7D1CF79AC)
    neg_16447ln2 = (0xC00C, 0xB220C44769C201E8)
    neg_log10_2 = (0xBFFD, 0x9A209A84FBCFF799)
    ten27 = ext_bits(Fraction(10**27))
    probes = (
        (FLOGNP1, (
            ext_bits(power(-128) - power(-192)), ext_bits(-power(-128) + power(-192)),
            ext_bits(power(-128)), ext_bits(-power(-128)),
            ext_bits(Fraction(1, 4) - power(-66)), ext_bits(-Fraction(1, 4) + power(-66)),
            ext_bits(Fraction(1, 4)), ext_bits(-Fraction(1, 4)),
            ext_bits(Fraction((1 << 64) - 1)), ext_bits(power(256) * (2 - power(-63))),
            ext_bits(power(257)), (0x7FFE, (1 << 64) - 1),
        )),
        (FETOXM1, (
            ext_bits(power(-128) - power(-192)), ext_bits(-power(-128) + power(-192)),
            ext_bits(power(-128)), ext_bits(-power(-128)),
            ext_bits(Fraction(1, 4) - power(-66)), ext_bits(-Fraction(1, 4) + power(-66)),
            ext_bits(Fraction(1, 4)), ext_bits(-Fraction(1, 4)),
            ext_bits(power(14) - power(-50)), ext_bits(-power(14) + power(-50)),
            ext_bits(power(14)), ext_bits(-power(14)),
            step_ulp(neg_66ln2, -1), neg_66ln2, step_ulp(neg_66ln2, 1),
            (0x4005, 0xB17217F7D1CF79AC), (0x4008, 0xB17217F7D1CF79AC),
            (0x400C, 0xB17217F7D1CF79AC),
        )),
        (FETOX, (
            ext_bits(power(-68) - power(-132)), ext_bits(-power(-68) + power(-132)),
            ext_bits(power(-68)), ext_bits(-power(-68)),
            ext_bits(power(14) - power(-50)), ext_bits(-power(14) + power(-50)),
            ext_bits(power(14)), ext_bits(-power(14)),
            step_ulp(neg_ln2, -1), neg_ln2, step_ulp(neg_ln2, 1),
            step_ulp(neg_16447ln2, -1), neg_16447ln2, step_ulp(neg_16447ln2, 1),
        )),
        (FTWOTOX, (
            ext_bits(power(-65) - power(-129)), ext_bits(-power(-65) + power(-129)),
            ext_bits(power(-65)), ext_bits(-power(-65)),
            ext_bits(power(15) - power(-49)), ext_bits(-power(15) + power(-49)),
            ext_bits(power(15)), ext_bits(-power(15)),
        )),
        (FTENTOX, (
            ext_bits(power(-68) - power(-132)), ext_bits(-power(-68) + power(-132)),
            ext_bits(power(-68)), ext_bits(-power(-68)),
            ext_bits(power(14) - power(-50)), ext_bits(-power(14) + power(-50)),
            ext_bits(power(14)), ext_bits(-power(14)),
            step_ulp(neg_log10_2, -1), neg_log10_2, step_ulp(neg_log10_2, 1),
            (0x4000, INTEGER // 2), (0x4004, 0x5000000000000000),
        )),
        (FLOGN, (
            ext_bits(Fraction(1, 2)), ext_bits(Fraction(1, 2) - power(-65)),
            (0x7FFE, (1 << 64) - 1),
        )),
        (FLOG10, (
            ext_bits(Fraction(1, 2)), ext_bits(Fraction(1, 2) - power(-65)),
            step_ulp(ten27, -1), step_ulp(ten27, 1),
            (0x4003, 0x5000000000000000), (0x7FFE, (1 << 64) - 1),
        )),
        (FLOG2, (
            ext_bits(Fraction(1, 2)), ext_bits(Fraction(1, 2) - power(-65)),
            (0x7FFE, (1 << 64) - 1),
        )),
    )
    for op, sources in probes:
        for i, src in enumerate(sources):
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"path-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, SPECIALS[8], src)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (special_cases, tiny_cases, cancel_cases, range_cases,
                      exact_power_cases, hard_and_alias_cases,
                      path_boundary_cases, random_cases):
            for name, *fields in cases():
                print(name, *(f"{value:x}" for value in fields), file=output)


if __name__ == "__main__":
    main()
