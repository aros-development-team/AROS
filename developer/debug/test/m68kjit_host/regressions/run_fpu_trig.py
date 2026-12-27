#!/usr/bin/env python3
"""Generate exact trigonometric, inverse and hyperbolic FPU reference vectors."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
from fractions import Fraction
import random

from run_fpu_arith import FORMATS, INF, INTEGER, NEG, QUIET, condition, kind, negative, rational
from run_fpu_muldiv import DZ
from run_fpu_round import OPERR, SNAN, binary_round, ext_bits, log2_floor, power
from run_fpu_trans import (
    DEFAULT_NAN, SEED_QUOTIENT, SPECIALS, atanh_iv, ceil_div, ceil_shr,
    exp_enclose, expm1_enclose, forced_range, iv_add, iv_div_pos, iv_from_frac,
    iv_mul, iv_scale_int, iv_sub, ln_enclose, round_enclosure, step_ulp,
)


FSINH, FTANH, FATAN, FASIN, FATANH, FSIN, FTAN, FCOSH, FACOS, FCOS = (
    0x02, 0x09, 0x0A, 0x0C, 0x0D, 0x0E, 0x0F, 0x19, 0x1C, 0x1D,
)
FSINCOS = 0x30
ALL_OPS = (FSINH, FTANH, FATAN, FASIN, FATANH, FSIN, FTAN, FCOSH, FACOS, FCOS)
TRIG_OPS = (FSIN, FCOS, FTAN)
UNIT_OPS = (FASIN, FACOS, FATANH)
BELOW_X_OPS = (FSIN, FATAN, FTANH)
ABOVE_X_OPS = (FTAN, FASIN, FATANH, FSINH)

_PI_CACHE = {}
_ATAN_HALF_CACHE = {}


def iv_neg(a):
    return -a[1], -a[0]


def int_sqrt(n):
    if n <= 0:
        return 0
    x = 1 << ((n.bit_length() + 1) >> 1)
    while True:
        y = (x + n // x) >> 1
        if y >= x:
            return x
        x = y


def iv_sqrt(a, prec):
    s_lo = int_sqrt(a[0] << prec)
    s_hi = int_sqrt(a[1] << prec)
    if s_hi * s_hi < (a[1] << prec):
        s_hi += 1
    return s_lo, s_hi


def atan_inv_int(m, prec):
    """Rigorous dyadic interval for atan(1/m) at scale 2^-prec for integer m >= 2."""
    m2 = m * m
    u_lo = (1 << prec) // m
    u_hi = ceil_div(1 << prec, m)
    lo = hi = 0
    denom = 1
    neg = False
    while True:
        q_lo = u_lo // denom
        q_hi = ceil_div(u_hi, denom)
        if neg:
            lo -= q_hi
            hi -= q_lo
        else:
            lo += q_lo
            hi += q_hi
        if u_hi <= 1:
            return lo - 2, hi + 2
        u_lo //= m2
        u_hi = ceil_div(u_hi, m2)
        denom += 2
        neg = not neg


def pi_iv(prec):
    """Rigorous dyadic interval for pi via 48*atan(1/18)+32*atan(1/57)-20*atan(1/239)."""
    if prec in _PI_CACHE:
        return _PI_CACHE[prec]
    for cached_p in sorted(_PI_CACHE):
        if cached_p > prec:
            lo, hi = _PI_CACHE[cached_p]
            shift = cached_p - prec
            res = (lo >> shift, ceil_shr(hi, shift))
            _PI_CACHE[prec] = res
            return res
    compute_p = max(prec, 17200) if prec > 1024 else prec
    gp = compute_p + 12
    a = iv_scale_int(atan_inv_int(18, gp), 48)
    b = iv_scale_int(atan_inv_int(57, gp), 32)
    c = iv_scale_int(atan_inv_int(239, gp), 20)
    s = iv_sub(iv_add(a, b), c)
    full = (s[0] >> 12, ceil_shr(s[1], 12))
    _PI_CACHE[compute_p] = full
    if compute_p == prec:
        return full
    shift = compute_p - prec
    res = (full[0] >> shift, ceil_shr(full[1], shift))
    _PI_CACHE[prec] = res
    return res


def pi_half_iv(prec):
    p = pi_iv(prec + 1)
    return p[0] >> 2, ceil_shr(p[1], 2)


def pi_enclose(_unused, prec):
    gp = prec + 16
    p = pi_iv(gp)
    return Fraction(p[0], 1 << gp), Fraction(p[1], 1 << gp)


def pi_half_enclose(_unused, prec):
    gp = prec + 16
    p2 = pi_half_iv(gp)
    return Fraction(p2[0], 1 << gp), Fraction(p2[1], 1 << gp)


def neg_pi_half_enclose(_unused, prec):
    lo, hi = pi_half_enclose(None, prec)
    return -hi, -lo


def atan_half_iv(prec):
    """Rigorous dyadic interval for atan(1/2) = atan(1/3) + atan(1/7)."""
    if prec not in _ATAN_HALF_CACHE:
        gp = prec + 4
        s = iv_add(atan_inv_int(3, gp), atan_inv_int(7, gp))
        _ATAN_HALF_CACHE[prec] = (s[0] >> 4, ceil_shr(s[1], 4))
    return _ATAN_HALF_CACHE[prec]


def atan_rat_iv(t, prec):
    """Rigorous dyadic interval for atan(t) at scale 2^-prec for |t| <= 1/3."""
    t_iv = iv_from_frac(t, prec)
    t2 = iv_mul(t_iv, t_iv, prec)
    term = t_iv
    lo = hi = 0
    denom = 1
    neg = False
    while True:
        q_lo = term[0] // denom
        q_hi = ceil_div(term[1], denom)
        if neg:
            lo -= q_hi
            hi -= q_lo
        else:
            lo += q_lo
            hi += q_hi
        if max(abs(term[0]), abs(term[1])) <= 1:
            return lo - 2, hi + 2
        term = iv_mul(term, t2, prec)
        denom += 2
        neg = not neg


def trig_series_point(u, prec, is_cos):
    """Rigorous enclosure of sin(u/2^prec) or cos(u/2^prec) for |u| <= 2^prec."""
    u2 = ((u * u) >> prec, ceil_shr(u * u, prec))
    term = (1 << prec, 1 << prec) if is_cos else (u, u)
    lo, hi = term
    k = 1
    while True:
        denom = (2 * k - 1) * (2 * k) if is_cos else (2 * k) * (2 * k + 1)
        prod = iv_mul(term, u2, prec)
        term = (-ceil_div(prod[1], denom), -(prod[0] // denom))
        lo += term[0]
        hi += term[1]
        if max(abs(term[0]), abs(term[1])) <= 1:
            return lo - 2, hi + 2
        k += 1


def reduce_pi_half(x, prec):
    """Exact reduction x = q*(pi/2) + r with |r| <= pi/4."""
    e = max(0, log2_floor(x))
    pi_p = e + prec + 32
    pi2 = pi_half_iv(pi_p)
    x_iv = iv_from_frac(x, pi_p)
    x_mid = (x_iv[0] + x_iv[1]) >> 1
    p_mid = (pi2[0] + pi2[1]) >> 1
    q = (2 * x_mid + p_mid) // (2 * p_mid)
    r_big = iv_sub(x_iv, iv_scale_int(pi2, q))
    gp = prec + 24
    max_r = max(abs(r_big[0]), abs(r_big[1]))
    shift = max(0, min(pi_p - gp, max_r.bit_length() - gp))
    if shift > 0:
        return q, r_big[0] >> shift, ceil_shr(r_big[1], shift), pi_p - shift
    return q, r_big[0], r_big[1], pi_p


def sincos_pos_iv(x, prec):
    """Return (sin_iv, cos_iv, scale) for positive x > 2^-100."""
    q, r_lo, r_hi, gp = reduce_pi_half(x, prec)
    if max(abs(r_lo), abs(r_hi)) >= (1 << gp):
        return (-(1 << gp), 1 << gp), (-(1 << gp), 1 << gp), gp
    s_iv = (trig_series_point(r_lo, gp, False)[0], trig_series_point(r_hi, gp, False)[1])
    if r_lo >= 0:
        c_iv = (trig_series_point(r_hi, gp, True)[0], trig_series_point(r_lo, gp, True)[1])
    elif r_hi <= 0:
        c_iv = (trig_series_point(r_lo, gp, True)[0], trig_series_point(r_hi, gp, True)[1])
    else:
        c_iv = (trig_series_point(max(-r_lo, r_hi), gp, True)[0], 1 << gp)
    quad = q & 3
    if quad == 0:
        return s_iv, c_iv, gp
    if quad == 1:
        return c_iv, iv_neg(s_iv), gp
    if quad == 2:
        return iv_neg(s_iv), iv_neg(c_iv), gp
    return iv_neg(c_iv), s_iv, gp


def sin_enclose(x, prec):
    s_iv, _, gp = sincos_pos_iv(abs(x), prec)
    if x < 0:
        s_iv = iv_neg(s_iv)
    return Fraction(s_iv[0], 1 << gp), Fraction(s_iv[1], 1 << gp)


def cos_enclose(x, prec):
    _, c_iv, gp = sincos_pos_iv(abs(x), prec)
    return Fraction(c_iv[0], 1 << gp), Fraction(c_iv[1], 1 << gp)


def tan_enclose(x, prec):
    s_iv, c_iv, gp = sincos_pos_iv(abs(x), prec)
    if c_iv[0] <= 0 <= c_iv[1]:
        return Fraction(-1), Fraction(1)
    t_iv = iv_div_pos(s_iv, c_iv, gp) if c_iv[0] > 0 else iv_div_pos(iv_neg(s_iv), iv_neg(c_iv), gp)
    if x < 0:
        t_iv = iv_neg(t_iv)
    return Fraction(t_iv[0], 1 << gp), Fraction(t_iv[1], 1 << gp)


def atan_unit_iv(u, prec):
    """Rigorous dyadic interval for atan(u) with 0 < u <= 1."""
    gp = prec + max(0, -log2_floor(u)) + 16
    if u <= Fraction(1, 4):
        return (*atan_rat_iv(u, gp), gp)
    if u <= Fraction(3, 4):
        t = (u - Fraction(1, 2)) / (1 + u / 2)
        res = iv_add(atan_half_iv(gp), atan_rat_iv(t, gp))
        return res[0], res[1], gp
    t = (u - 1) / (1 + u)
    p4 = pi_iv(gp + 2)
    res = iv_add((p4[0] >> 4, ceil_shr(p4[1], 4)), atan_rat_iv(t, gp))
    return res[0], res[1], gp


def atan_enclose(x, prec):
    u = abs(x)
    if u >= power(prec + 4):
        gp = prec + 16
        p2 = pi_half_iv(gp)
        iv = (p2[0] - (1 << 12), p2[1])
    elif u <= 1:
        lo_i, hi_i, gp = atan_unit_iv(u, prec)
        iv = (lo_i, hi_i)
    else:
        lo_i, hi_i, gp = atan_unit_iv(1 / u, prec)
        iv = iv_sub(pi_half_iv(gp), (lo_i, hi_i))
    if x < 0:
        iv = iv_neg(iv)
    return Fraction(iv[0], 1 << gp), Fraction(iv[1], 1 << gp)


def acos_pos_enclose(u, prec):
    """Rigorous Fraction enclosure for acos(u) with 0 < u < 1."""
    if u >= Fraction(1, 2):
        y = (1 - u) * (1 + u)
        gp = prec + max(0, -log2_floor(y)) + 24
        sq = iv_sqrt(iv_from_frac(y, gp), gp)
        ratio = iv_div_pos(sq, iv_from_frac(u, gp), gp)
        lo = atan_enclose(Fraction(ratio[0], 1 << gp), prec)[0]
        hi = atan_enclose(Fraction(ratio[1], 1 << gp), prec)[1]
        return lo, hi
    lo_a, hi_a = asin_pos_enclose(u, prec)
    p2_lo, p2_hi = pi_half_enclose(None, prec)
    return p2_lo - hi_a, p2_hi - lo_a


def asin_pos_enclose(u, prec):
    """Rigorous Fraction enclosure for asin(u) with 0 < u < 1."""
    if u <= Fraction(1, 2):
        y = (1 - u) * (1 + u)
        gp = prec + max(0, -log2_floor(u)) + 24
        sq = iv_sqrt(iv_from_frac(y, gp), gp)
        ratio = iv_div_pos(iv_from_frac(u, gp), sq, gp)
        lo = atan_enclose(Fraction(ratio[0], 1 << gp), prec)[0]
        hi = atan_enclose(Fraction(ratio[1], 1 << gp), prec)[1]
        return lo, hi
    lo_c, hi_c = acos_pos_enclose(u, prec)
    p2_lo, p2_hi = pi_half_enclose(None, prec)
    return p2_lo - hi_c, p2_hi - lo_c


def asin_enclose(x, prec):
    lo, hi = asin_pos_enclose(abs(x), prec)
    return (-hi, -lo) if x < 0 else (lo, hi)


def acos_enclose(x, prec):
    if x > 0:
        return acos_pos_enclose(x, prec)
    lo_c, hi_c = acos_pos_enclose(-x, prec)
    p_lo, p_hi = pi_enclose(None, prec)
    return p_lo - hi_c, p_hi - lo_c


def atanh_enclose(x, prec):
    u = abs(x)
    if u <= Fraction(1, 4):
        gp = prec + max(0, -log2_floor(u)) + 16
        iv = atanh_iv(u, gp)
        lo, hi = Fraction(iv[0], 1 << gp), Fraction(iv[1], 1 << gp)
    else:
        lo_l, hi_l = ln_enclose((1 + u) / (1 - u), prec)
        lo, hi = lo_l / 2, hi_l / 2
    return (-hi, -lo) if x < 0 else (lo, hi)


def sinh_enclose(x, prec):
    u = abs(x)
    if u <= Fraction(1, 2):
        p_lo, p_hi = expm1_enclose(u, prec)
        m_lo, m_hi = expm1_enclose(-u, prec)
        lo, hi = (p_lo - m_hi) / 2, (p_hi - m_lo) / 2
    else:
        e_lo, e_hi = exp_enclose(u, prec)
        lo, hi = (e_lo - 1 / e_lo) / 2, (e_hi - 1 / e_hi) / 2
    return (-hi, -lo) if x < 0 else (lo, hi)


def cosh_enclose(x, prec):
    u = abs(x)
    if u <= Fraction(1, 2):
        m_lo, m_hi = expm1_enclose(u, prec)
        lo = 1 + (m_lo * m_lo) / (2 * (1 + m_lo))
        hi = 1 + (m_hi * m_hi) / (2 * (1 + m_hi))
        return lo, hi
    e_lo, e_hi = exp_enclose(u, prec)
    return (e_lo + 1 / e_lo) / 2, (e_hi + 1 / e_hi) / 2


def tanh_enclose(x, prec):
    u = abs(x)
    if u <= Fraction(1, 2):
        m_lo, m_hi = expm1_enclose(2 * u, prec)
        lo, hi = m_lo / (m_lo + 2), m_hi / (m_hi + 2)
    else:
        e_lo, e_hi = exp_enclose(2 * u, prec)
        lo, hi = (e_lo - 1) / (e_lo + 1), (e_hi - 1) / (e_hi + 1)
    return (-hi, -lo) if x < 0 else (lo, hi)


ENCLOSERS = {
    FSINH: sinh_enclose,
    FTANH: tanh_enclose,
    FATAN: atan_enclose,
    FASIN: asin_enclose,
    FATANH: atanh_enclose,
    FSIN: sin_enclose,
    FTAN: tan_enclose,
    FCOSH: cosh_enclose,
    FACOS: acos_enclose,
    FCOS: cos_enclose,
}


def inf_result(op, neg, fmt, mode):
    """Handle +/-Inf inputs according to the operation table."""
    if op == FATAN:
        fn = neg_pi_half_enclose if neg else pi_half_enclose
        return round_enclosure(fn, None, fmt, mode)
    if op == FSINH:
        return (NEG | INF if neg else INF, 0), 0
    if op == FCOSH:
        return (INF, 0), 0
    if op == FTANH:
        return ext_bits(Fraction(-1 if neg else 1)), 0
    return DEFAULT_NAN, OPERR


def zero_result(op, neg, fmt, mode):
    """Handle +/-0 (and pseudo-zero) inputs according to the operation table."""
    if op in (FCOS, FCOSH):
        return ext_bits(Fraction(1)), 0
    if op == FACOS:
        return round_enclosure(pi_half_enclose, None, fmt, mode)
    return (NEG if neg else 0, 0), 0


def special_result(op, src, fmt, mode):
    """Handle NaN, infinity and zero inputs."""
    src_kind = kind(src)
    if src_kind == "nan":
        return (src[0], src[1] | QUIET), SNAN if not (src[1] & QUIET) else 0
    if src_kind == "inf":
        return inf_result(op, negative(src), fmt, mode)
    if not src[1]:
        return zero_result(op, negative(src), fmt, mode)
    return None


def unit_domain_result(op, x, fmt, mode):
    """Handle |x| >= 1 domain boundaries for FASIN, FACOS and FATANH."""
    if op not in UNIT_OPS or abs(x) < 1:
        return None
    if abs(x) > 1:
        return DEFAULT_NAN, OPERR
    neg = x < 0
    if op == FASIN:
        fn = neg_pi_half_enclose if neg else pi_half_enclose
        return round_enclosure(fn, None, fmt, mode)
    if op == FACOS:
        return round_enclosure(pi_enclose, None, fmt, mode) if neg else ((0, 0), 0)
    return (NEG | INF if neg else INF, 0), DZ


def tiny_result(op, x, fmt, mode):
    """Exact analytic shortcut for 0 < |x| <= 2^-100."""
    if abs(x) > power(-100):
        return None
    if op == FACOS:
        return round_enclosure(pi_half_enclose, None, fmt, mode)
    if op in (FCOS, FCOSH):
        proxy = 1 - power(-100) if op == FCOS else 1 + power(-100)
    else:
        proxy = x * (1 - power(-100) if op in BELOW_X_OPS else 1 + power(-100))
    rounded, status = binary_round(proxy, fmt, mode)
    return ext_bits(rounded, proxy < 0, fmt[1]), status


def cutoff_result(op, x, fmt, mode):
    """Exact analytic shortcuts for guaranteed overflow and saturation."""
    u = abs(x)
    if op in (FSINH, FCOSH) and u >= 11359:
        return forced_range(fmt, mode, True, x < 0 and op == FSINH)
    if op == FTANH and u >= 100:
        proxy = (1 - power(-287)) * (-1 if x < 0 else 1)
        rounded, status = binary_round(proxy, fmt, mode)
        return ext_bits(rounded, x < 0, fmt[1]), status
    if op == FATAN and u >= power(100):
        fn = neg_pi_half_enclose if x < 0 else pi_half_enclose
        return round_enclosure(fn, None, fmt, mode)
    return None


def expected_trig(op, fmt, mode, src):
    """Exact result and exception status for all ten single-result operations."""
    special = special_result(op, src, fmt, mode)
    if special is not None:
        return special
    x = rational(src)
    for shortcut_fn in (unit_domain_result, tiny_result, cutoff_result):
        shortcut = shortcut_fn(op, x, fmt, mode)
        if shortcut is not None:
            return shortcut
    return round_enclosure(ENCLOSERS[op], x, fmt, mode)


def vector(name, op, precision, mode, dst, src, alias=False):
    eff_src = dst if alias else src
    result, status = expected_trig(op, FORMATS[precision], mode, eff_src)
    fpcr = (precision << 6) | (mode << 4)
    extension = 0x80 | op | (0x0400 if alias else 0)
    fpsr = (SEED_QUOTIENT << 16) | condition(result) | status
    return name, fpcr, extension, *dst, *src, *result, fpsr


def vector_sincos(name, fpc, precision, mode, dst, src, alias=False):
    """Emit a 12-field FSINCOS vector: standard 10 fields (sin) plus cos_se cos."""
    eff_src = dst if alias else src
    fmt = FORMATS[precision]
    sin_res, sin_status = expected_trig(FSIN, fmt, mode, eff_src)
    cos_res, cos_status = expected_trig(FCOS, fmt, mode, eff_src)
    fpcr = (precision << 6) | (mode << 4)
    extension = 0x80 | FSINCOS | fpc | (0x0400 if alias else 0)
    fpsr = (SEED_QUOTIENT << 16) | condition(sin_res) | sin_status | cos_status
    return name, fpcr, extension, *dst, *src, *sin_res, fpsr, *cos_res


# Extended values close to multiples of pi/2 across small, medium, large and
# max-exponent scales (losing 61 to 72 bits on exact argument reduction).
PI_HALF_NEAR = (
    (0x3FFF, 0xC90FDAA22168C235), (0x4000, 0xC90FDAA22168C235),
    (0x4001, 0x96CBE3F9990E91A8), (0x4001, 0xC90FDAA22168C235),
    (0x4001, 0xFB53D14AA9C2F2C2), (0x4002, 0xAFEDDF4DDD3BA9EE),
    (0x4005, 0xB3121EB865C14CF7), (0x4008, 0x8CFA9DCCAE6CF42C),
    (0x4009, 0x8CFA9DCCAE6CF42C), (0x4010, 0xB0171B0E337B83EA),
    (0x4011, 0xB0171B0E337B83EA), (0x402F, 0xFB3AB09A4BA1D149),
    (0x4030, 0xFB3AB09A4BA1D149), (0x403B, 0x92EBC57F85963E64),
    (0x403C, 0x92EBC57F85963E64), (0x40A0, 0xC9A2E9435FBF833A),
    (0x40A1, 0xC9A2E9435FBF833A), (0x4124, 0x963601A5DC52CED8),
    (0x4151, 0xD979F74B73B00193), (0x7FB1, 0xBE43871D3D44830C),
    (0x7FB2, 0xBE43871D3D44830C), (0x7FBE, 0xE3D91CF79A974692),
    (0x7FBF, 0xE3D91CF79A974692), (0x7FFE, 0x827CF492C47E3D97),
    (0x7FFE, INTEGER), (0x7FFE, (1 << 64) - 1),
)

# Exact 1-ULP threshold anchors for overflow (FSINH/FCOSH) and saturation
# (FTANH at 1 - ulp and 1 - ulp/2, FATAN at the two boundaries below pi/2).
THRESHOLD_ANCHORS = {
    FSINH: (
        (1, (0x4005, 0xB2D4FC26C173185F)),
        (2, (0x4008, 0xB19E747DCFC3ED89)),
        (0, (0x400C, 0xB174DDC031AEC0E9)),
    ),
    FCOSH: (
        (1, (0x4005, 0xB2D4FC26C173185F)),
        (2, (0x4008, 0xB19E747DCFC3ED89)),
        (0, (0x400C, 0xB174DDC031AEC0E9)),
    ),
    FTANH: (
        (1, (0x4002, 0x8AA122B59BEA160E)), (1, (0x4002, 0x902CB3775A78929B)),
        (2, (0x4003, 0x95B8443919070E98)), (2, (0x4003, 0x987E0C98F84E4C87)),
        (0, (0x4003, 0xB437E057B116B792)), (0, (0x4003, 0xB6FDA8B7905DF579)),
    ),
    FATAN: (
        (1, (0x4018, 0xF0051786244752A6)), (1, (0x4016, 0xCA1BD99B5B58623C)),
        (2, (0x4034, 0xE814B3E18E6DA706)), (2, (0x4033, 0xA4FF8B5CE0F1F0AC)),
        (0, (0x403F, 0xEE39EF044A96EE30)), (0, (0x403E, 0xA686780675D73F74)),
    ),
}

# Hard-to-round inputs whose exact results lie within 2^-70 to 2^-82 of a
# midpoint or representable value in single (1), double (2) or extended (0).
HARD_CASES = {
    FSINH: (
        (1, (0x3FFF, 0xD95BBAEFA883E9D0)), (1, (0x3FFE, 0xB6EF9E7464FCB482)),
        (1, (0x3FFF, 0xE0C87329DD588F7E)), (1, (0x3FFD, 0xD49F39EB6E53B252)),
        (2, (0x4000, 0x8558F90FC985C1E4)), (2, (0x4000, 0xA967EE33F99FEE94)),
        (2, (0x4000, 0xB7C2137CC01B86D7)), (2, (0x4000, 0x9DC5EFACAD2C51B3)),
        (0, (0x4000, 0x8B4CF843A0998374)), (0, (0x3FFF, 0xD3B6886B4FEB7276)),
        (0, (0x3FFE, 0xC446562AFE8A32D1)), (0, (0x3FFE, 0xCB576698CCB98B7D)),
    ),
    FTANH: (
        (1, (0x3FFC, 0xFF4E2ECD1E2468DA)), (1, (0x3FFF, 0xB58178F5B9D58F37)),
        (1, (0x3FFF, 0x883C98E05AE8BCB4)), (1, (0x3FFC, 0xB841B4AB723527E7)),
        (2, (0x3FFE, 0xBC220E239FE4B6B4)), (2, (0x4000, 0x8ACD229227FF3C97)),
        (2, (0x3FFF, 0x931B6E40A0363AEB)), (2, (0x3FFF, 0xEDD1B16D52DF0597)),
        (0, (0x3FFD, 0xDDF74CDF90C0EF7F)), (0, (0x3FFD, 0xF9907A17CFEBD728)),
        (0, (0x3FFE, 0xCD4C63C1E3DAC231)), (0, (0x3FFE, 0xB585B3FCD9FF5C71)),
    ),
    FATAN: (
        (1, (0x4001, 0xB8FACECB5B0F0586)), (1, (0x4001, 0x970661FDAD1812AE)),
        (1, (0x3FFD, 0x983B475B4FF3A06B)), (1, (0x4001, 0xE79675B46AD20058)),
        (2, (0x3FFF, 0xF5E862C11081CE29)), (2, (0x4001, 0xB91879B25E714AAA)),
        (2, (0x4000, 0xD9A1E9EA534CAE64)), (2, (0x3FFD, 0xB2C50AA680CBD0E3)),
        (0, (0x4000, 0xFFC66F9561504E7F)), (0, (0x4001, 0x8449503583B30BD5)),
        (0, (0x4002, 0xBFA1E1363F69759D)), (0, (0x4002, 0xA56411B3B966C162)),
    ),
    FASIN: (
        (1, (0x3FFD, 0xCF229033A6FFFF3A)), (1, (0x3FFE, 0xF58D823142740310)),
        (1, (0x3FFC, 0xF5B7E8FE24505BA5)), (1, (0x3FFD, 0xFD591A0553A11631)),
        (2, (0x3FFE, 0xDD5E512700C59D7B)), (2, (0x3FFB, 0xFCF3F8177084FB49)),
        (2, (0x3FFE, 0xBC3624F17C2E87E5)), (2, (0x3FFD, 0xA6167AF311CBBAC9)),
        (0, (0x3FFE, 0xCCCE68ECA58BD19E)), (0, (0x3FFE, 0xB61972D414C6D7E2)),
        (0, (0x3FFD, 0xAE20D5631659F2E0)), (0, (0x3FFD, 0xCFFE1363891FA338)),
    ),
    FATANH: (
        (1, (0x3FFE, 0xC3ADBA1A327C9B8D)), (1, (0x3FFE, 0x906DAC60D56AEDBF)),
        (1, (0x3FFE, 0xAF5F9DE75A9D7F80)), (1, (0x3FFD, 0xF4FFC66FE97D8C85)),
        (2, (0x3FFE, 0xD3EB7EA295EE7733)), (2, (0x3FFE, 0xC535DE9674AF894F)),
        (2, (0x3FFE, 0xA38650A4D11184C6)), (2, (0x3FFE, 0xF50061F0CB49A643)),
        (0, (0x3FFE, 0x9CD2104D501A3813)), (0, (0x3FFD, 0x923A1B873B90D1CB)),
        (0, (0x3FFE, 0x95FBF3314C375D40)), (0, (0x3FFD, 0xE07CF21F1CC1E48D)),
    ),
    FSIN: (
        (1, (0x3FFF, 0x96F88516E8BD9CEC)), (1, (0x3FFE, 0xA99CD4BB37DB989D)),
        (1, (0x3FFD, 0xD149CC7271B75E26)), (1, (0x3FFF, 0xA44B639B11F83B91)),
        (2, (0x3FFE, 0xF6A6ECE88AB66A9A)), (2, (0x3FFC, 0xC49200CB47C125B7)),
        (2, (0x3FFF, 0x8A4F23F4D31D6C1F)), (2, (0x3FFE, 0x98EA762BB3A30AAB)),
        (0, (0x3FFC, 0xC991BA7AE82CDB1E)), (0, (0x3FFD, 0xE2659BE519B61782)),
        (0, (0x3FFE, 0xEF89103D459C7D03)), (0, (0x3FFE, 0x8BC723C850A4ED98)),
    ),
    FTAN: (
        (1, (0x3FFF, 0xB5B278186CCC941E)), (1, (0x3FFF, 0xBBEDF1050372552D)),
        (1, (0x3FFF, 0x9C79F3D278A1464D)), (1, (0x3FFF, 0x89E205BF02FE2312)),
        (2, (0x3FFF, 0xA7A0673BD4983CA1)), (2, (0x3FFE, 0xDB3A73A23F0822EB)),
        (2, (0x3FFE, 0xF2D4E3130DAFBB3B)), (2, (0x3FFF, 0x9AA778DA58F7F007)),
        (0, (0x3FFF, 0x9E1EE548C2C06E5C)), (0, (0x3FFF, 0xB4C6E520C363F453)),
        (0, (0x3FFF, 0x918739E90AFFF5ED)), (0, (0x3FFD, 0xFE37C4D60B3D6FFC)),
    ),
    FCOSH: (
        (1, (0x4000, 0xB14268B78EFA43C8)), (1, (0x3FFE, 0xE4E640CB52F72C81)),
        (1, (0x3FFF, 0xBBCCB0E77C7F130E)), (1, (0x3FFE, 0xA31FC3135558CE2F)),
        (2, (0x3FFD, 0xC28308E844B03832)), (2, (0x4000, 0xB724EA0176CC9E72)),
        (2, (0x4000, 0xB172F2631EF7407F)), (2, (0x3FFE, 0xA7DD16AEE0B2211D)),
        (0, (0x3FFE, 0xA7DA56872488E347)), (0, (0x3FFD, 0xDBBB684890B0EFB6)),
        (0, (0x3FFF, 0xC4C9EAD0C8AA32D5)), (0, (0x3FFE, 0xA7AF62C710F8B271)),
    ),
    FACOS: (
        (1, (0xBFFD, 0x814DB5410E5E521E)), (1, (0x3FFA, 0x9F4A3B26D47A6860)),
        (1, (0x3FF2, 0x9304442503860420)), (1, (0x3FF8, 0xD49B0A00C1FA56F9)),
        (2, (0x3FFC, 0x8E63F34A59027FFD)), (2, (0x3FF0, 0xA4C7DFF2EB0BB13A)),
        (2, (0xBFF0, 0xD3122148A0459A80)), (2, (0x3FF3, 0xA7ED81E2740F06A8)),
        (0, (0x3FF7, 0xB42F451D902B6C73)), (0, (0xBFF3, 0x8AE563E89291EF23)),
        (0, (0x3FFD, 0xA0CAC8A4F9E77957)), (0, (0xBFF5, 0x9EDE151A9C3C8FA3)),
    ),
    FCOS: (
        (1, (0x3FFC, 0xEAF095E4D49B0E33)), (1, (0x3FFD, 0xDA059729B1607E1F)),
        (1, (0x3FFE, 0xE8A1A2E7E385A9CB)), (1, (0x3FFC, 0xA27B59120938F4B3)),
        (2, (0x3FFE, 0xC03B3E19AC5E2B35)), (2, (0x3FFE, 0xABE361052A6A24D7)),
        (2, (0x3FFE, 0xEC926AF5AFD12147)), (2, (0x3FFE, 0x99CF66939A11A910)),
        (0, (0x3FFE, 0xA62649F41CB1E5DE)), (0, (0x3FFE, 0x8CDD3DEA2F1ED5F4)),
        (0, (0x3FFE, 0x802A7DDAC3AFE8CE)), (0, (0x3FFE, 0xDDCEED0B77D7E182)),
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
    widened = (
        ext_bits(Fraction(1)), ext_bits(Fraction(-1)),
        ext_bits(Fraction(1, 2)), ext_bits(Fraction(-1, 2)),
        ext_bits(Fraction(2)), ext_bits(Fraction(-2)),
        ext_bits(Fraction(127)), ext_bits(Fraction(-128)),
        ext_bits(Fraction(32767)), ext_bits(Fraction(-32768)),
        ext_bits(Fraction((1 << 31) - 1)), ext_bits(Fraction(-(1 << 31))),
        ext_bits(power(127) * (2 - power(-23))),
        ext_bits(power(1023) * (2 - power(-52))),
    )
    sources = SPECIALS + unnormals + denorms + widened
    for op in ALL_OPS:
        for i, src in enumerate(sources):
            for precision in range(3):
                for mode in range(4):
                    if i < len(SPECIALS) or precision == (i % 3) or mode in (0, 2, 3):
                        yield vector(f"spec-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


TINY_MAGS = (
    power(-16446), power(-16383), power(-16382), power(-1075), power(-1074),
    power(-1022), power(-250), power(-150), power(-149), power(-126),
    power(-100), power(-65), power(-64), power(-53), power(-32),
    power(-31), power(-26), power(-24), power(-12),
)


def tiny_odd_cases():
    tiny_srcs = tuple(ext_bits(s * m) for m in TINY_MAGS for s in (-1, 1))
    for op in BELOW_X_OPS + ABOVE_X_OPS:
        for i, src in enumerate(tiny_srcs):
            for precision in range(3):
                for mode in range(4):
                    if i < 20 or precision == (i % 3) or mode in (0, 2, 3):
                        yield vector(f"tiny-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


def tiny_even_cases():
    tiny_srcs = tuple(ext_bits(s * m) for m in TINY_MAGS for s in (-1, 1))
    for op in (FCOS, FCOSH, FACOS):
        for i, src in enumerate(tiny_srcs):
            for precision in range(3):
                for mode in range(4):
                    if i % 2 == 0 or mode in (0, 2, 3):
                        yield vector(f"tiny-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


def reduction_cases():
    stepped = (
        step_ulp(PI_HALF_NEAR[0], -1), step_ulp(PI_HALF_NEAR[0], 1),
        step_ulp(PI_HALF_NEAR[1], -1), step_ulp(PI_HALF_NEAR[1], 1),
    )
    neg_near = tuple((se | NEG, sig) for se, sig in PI_HALF_NEAR[::3])
    sources = PI_HALF_NEAR + stepped + neg_near
    for op in TRIG_OPS:
        for i, src in enumerate(sources):
            for precision in range(3):
                for mode in range(4):
                    if i < len(PI_HALF_NEAR) or precision == (i % 3):
                        yield vector(f"red-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


def domain_edge_cases():
    edges = (
        1 - power(-64), 1 - power(-63), 1 - power(-53), 1 - power(-52),
        1 - power(-24), 1 - power(-10), Fraction(3, 4), Fraction(1, 2),
        1 + power(-63), 1 + power(-52), 1 + power(-23), Fraction(2),
        power(100), power(16383),
    )
    srcs = tuple(ext_bits(s * val) for val in edges for s in (1, -1))
    for op in UNIT_OPS:
        for i, src in enumerate(srcs):
            for precision in range(3):
                for mode in range(4):
                    if i < 16 or precision == (i % 3):
                        yield vector(f"dom-{op:02x}-{precision}-{mode}-{i}",
                                     op, precision, mode, SPECIALS[8], src)


def threshold_cases():
    for op, anchors in THRESHOLD_ANCHORS.items():
        for i, (precision, anchor) in enumerate(anchors):
            for sign in (0, NEG):
                base = (anchor[0] | sign, anchor[1])
                for delta in (-1, 0, 1):
                    src = step_ulp(base, delta)
                    for mode in range(4):
                        yield vector(f"thr-{op:02x}-{precision}-{mode}-{i}-{int(sign != 0)}-{delta + 1}",
                                     op, precision, mode, SPECIALS[8], src)
    extremes = (
        (FSINH, (100, 1000, 11358, 11359, 16384)),
        (FCOSH, (100, 1000, 11358, 11359, 16384)),
        (FTANH, (50, 100, 1000, 16384)),
        (FATAN, (power(64), power(99), power(100), power(1000), power(16383))),
    )
    for op, mags in extremes:
        for i, mag in enumerate(mags):
            for sign in (1, -1):
                src = ext_bits(Fraction(sign * mag))
                for precision in range(3):
                    for mode in range(4):
                        yield vector(f"ext-{op:02x}-{precision}-{mode}-{i}-{int(sign < 0)}",
                                     op, precision, mode, SPECIALS[8], src)


def hard_and_alias_cases():
    for op, entries in HARD_CASES.items():
        for i, (precision, src) in enumerate(entries):
            for mode in range(4):
                yield vector(f"hard-{op:02x}-{precision}-{mode}-{i}",
                             op, precision, mode, SPECIALS[8], src)
            if i < 4:
                neg_src = (src[0] ^ NEG, src[1])
                yield vector(f"hardn-{op:02x}-{precision}-{i}",
                             op, precision, i % 4, SPECIALS[8], neg_src)

    alias_operands = (
        ext_bits(Fraction(1, 2)), ext_bits(Fraction(-1, 2)),
        ext_bits(Fraction(3, 2)), (0, 1), (0, 0), (NEG, 0),
        (INF, 0), (NEG | INF, 0), SPECIALS[6], SPECIALS[9],
    )
    for op in ALL_OPS:
        for i, operand in enumerate(alias_operands):
            yield vector(f"alias-{op:02x}-{i}", op, i % 3, i % 4, operand, SPECIALS[8], True)


SINCOS_QUADRANTS = (
    ext_bits(Fraction(1, 2)), ext_bits(Fraction(2)),
    ext_bits(Fraction(4)), ext_bits(Fraction(11, 2)),
    ext_bits(Fraction(-1, 2)), ext_bits(Fraction(-2)),
)


def sincos_special_cases():
    tiny_and_special = SPECIALS + (
        (0, 1), (NEG, 1), ext_bits(power(-126)), ext_bits(-power(-126)),
        ext_bits(power(-150)), ext_bits(power(-1022)),
        ext_bits(power(-16383)), (0x4000, INTEGER // 2),
    )
    for i, src in enumerate(tiny_and_special + SINCOS_QUADRANTS):
        fpc = (i % 7) + 1 if i % 8 == 1 else (i % 8)
        for precision in range(3):
            for mode in range(4):
                if i < len(SPECIALS) or precision == (i % 3) or mode in (0, 2, 3):
                    yield vector_sincos(f"sc-spec-{fpc}-{precision}-{mode}-{i}",
                                        fpc, precision, mode, SPECIALS[8], src)

    for i, src in enumerate(PI_HALF_NEAR[:16] + PI_HALF_NEAR[19:]):
        fpc = (i + 2) % 8
        for precision in range(3):
            for mode in range(4):
                if i < 6 or mode in (0, 2, 3):
                    yield vector_sincos(f"sc-red-{fpc}-{precision}-{mode}-{i}",
                                        fpc, precision, mode, SPECIALS[8], src)


def sincos_reg_hard_cases():
    reg_srcs = SINCOS_QUADRANTS[:4] + (SPECIALS[0], SPECIALS[1], SPECIALS[2], SPECIALS[9])
    for fpc in range(8):
        for i, src in enumerate(reg_srcs):
            yield vector_sincos(f"sc-reg-{fpc}-{i}", fpc, i % 3, i % 4, SPECIALS[8], src, False)
            yield vector_sincos(f"sc-al-{fpc}-{i}", fpc, (i + 1) % 3, (i + 2) % 4, src, SPECIALS[8], True)

    for i, (precision, src) in enumerate(HARD_CASES[FSIN][:6] + HARD_CASES[FCOS][:6]):
        for mode in range(4):
            yield vector_sincos(f"sc-hard-{precision}-{mode}-{i}",
                                (i + 3) % 8, precision, mode, SPECIALS[8], src)


def random_trig_src(rng, i):
    if i % 8 == 0:
        return rng.choice((0, NEG)), rng.randrange(1, INTEGER)
    if i % 8 == 1:
        exp = rng.randrange(-80, -4)
    elif i % 8 == 2:
        exp = rng.randrange(100, 16384)
    elif i % 8 == 3:
        exp = rng.randrange(10, 100)
    else:
        exp = rng.randrange(-4, 10)
    return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)


def random_unit_src(rng, i):
    if i % 8 == 0:
        return rng.choice((0, NEG)), rng.randrange(1, INTEGER)
    if i % 8 == 1:
        val = 1 - power(-rng.randrange(4, 65))
        return ext_bits(-val if rng.randrange(2) else val)
    if i % 8 == 2:
        exp = rng.randrange(0, 20)
        return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)
    exp = rng.randrange(-64, 0)
    return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)


def random_hyp_src(rng, op, i):
    if i % 8 == 0:
        return rng.choice((0, NEG)), rng.randrange(1, INTEGER)
    if i % 8 == 1:
        exp = rng.randrange(-80, -4)
    elif op == FTANH:
        exp = rng.randrange(-4, 8)
    elif op == FATAN:
        exp = rng.randrange(-4, 70)
    else:
        exp = rng.randrange(-4, 14)
    return (exp + 16383) | rng.choice((0, NEG)), INTEGER | rng.getrandbits(63)


def random_cases():
    rng = random.Random(680430)  # nosec B311 - fixed seed for reproducible test vectors
    for i in range(64):
        for op in TRIG_OPS:
            src = random_trig_src(rng, i)
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[8], src)
        for op in UNIT_OPS:
            src = random_unit_src(rng, i)
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[8], src)
        for op in (FSINH, FCOSH, FTANH, FATAN):
            src = random_hyp_src(rng, op, i)
            yield vector(f"sample-{op:02x}-{i}", op, rng.randrange(3), rng.randrange(4),
                         SPECIALS[8], src)
        src = random_trig_src(rng, i)
        yield vector_sincos(f"sample-30-{i}", rng.randrange(8), rng.randrange(3),
                            rng.randrange(4), SPECIALS[8], src)


def path_boundary_cases():
    """Probe internal tiny/small/reduced/saturation/overflow thresholds and worst cancellation."""
    tiny36 = (
        ext_bits(power(-36) - power(-100)), ext_bits(-power(-36) + power(-100)),
        ext_bits(power(-36)), ext_bits(-power(-36)),
    )
    half_sw = (
        ext_bits(Fraction(1, 2) - power(-65)), ext_bits(-Fraction(1, 2) + power(-65)),
        ext_bits(Fraction(1, 2)), ext_bits(-Fraction(1, 2)),
    )
    half_up = (
        ext_bits(Fraction(1, 2) + power(-64)), ext_bits(-Fraction(1, 2) - power(-64)),
    )
    worst_cancel = (
        (0x6961, 0xF28AB66522546EE1), (NEG | 0x6961, 0xF28AB66522546EE1),
        (0x6962, 0xF28AB66522546EE1), (NEG | 0x6962, 0xF28AB66522546EE1),
    )
    ln2_pos = (0x3FFE, 0xB17217F7D1CF79AC)
    ln2_neg = (NEG | 0x3FFE, 0xB17217F7D1CF79AC)
    ln2_nbrs = (
        step_ulp(ln2_pos, -1), ln2_pos, step_ulp(ln2_pos, 1),
        step_ulp(ln2_neg, -1), ln2_neg, step_ulp(ln2_neg, 1),
    )
    exp14_sw = (
        ext_bits(power(14) - power(-50)), ext_bits(-power(14) + power(-50)),
        ext_bits(power(14)), ext_bits(-power(14)),
    )
    probes = (
        (FSIN, tiny36 + half_sw + worst_cancel),
        (FCOS, tiny36 + half_sw + worst_cancel),
        (FTAN, tiny36 + half_sw + worst_cancel),
        (FATAN, tiny36 + half_sw + half_up + (
            ext_bits(1 - power(-64)), ext_bits(-1 + power(-64)),
            ext_bits(Fraction(1)), ext_bits(Fraction(-1)),
            ext_bits(1 + power(-63)), ext_bits(-1 - power(-63)),
            ext_bits(power(128) - power(64)), ext_bits(-power(128) + power(64)),
            ext_bits(power(128)), ext_bits(-power(128)),
        )),
        (FASIN, tiny36 + half_up + ((0x4000, INTEGER // 2), (NEG | 0x4000, INTEGER // 2))),
        (FACOS, half_up + (
            ext_bits(power(-128) - power(-192)), ext_bits(-power(-128) + power(-192)),
            ext_bits(power(-128)), ext_bits(-power(-128)),
            (0x4000, INTEGER // 2), (NEG | 0x4000, INTEGER // 2),
        )),
        (FATANH, tiny36 + (
            ext_bits(Fraction(1, 4) - power(-66)), ext_bits(-Fraction(1, 4) + power(-66)),
            ext_bits(Fraction(1, 4)), ext_bits(-Fraction(1, 4)),
            (0x4000, INTEGER // 2), (NEG | 0x4000, INTEGER // 2),
        )),
        (FSINH, tiny36 + half_sw + exp14_sw + ln2_nbrs),
        (FCOSH, tiny36 + half_sw + exp14_sw + ln2_nbrs),
        (FTANH, tiny36 + half_sw + ln2_nbrs + (
            ext_bits(32 - power(-58)), ext_bits(-32 + power(-58)),
            ext_bits(Fraction(32)), ext_bits(Fraction(-32)),
        )),
    )
    for op, sources in probes:
        for i, src in enumerate(sources):
            for precision in range(3):
                for mode in range(4):
                    yield vector(f"path-{op:02x}-{precision}-{mode}-{i}",
                                 op, precision, mode, SPECIALS[8], src)


def sincos_path_boundary_cases():
    sources = (
        ext_bits(power(-36) - power(-100)), ext_bits(-power(-36) + power(-100)),
        ext_bits(power(-36)), ext_bits(-power(-36)),
        ext_bits(Fraction(1, 2) - power(-65)), ext_bits(-Fraction(1, 2) + power(-65)),
        ext_bits(Fraction(1, 2)), ext_bits(-Fraction(1, 2)),
        (0x6961, 0xF28AB66522546EE1), (NEG | 0x6961, 0xF28AB66522546EE1),
        (0x6962, 0xF28AB66522546EE1), (NEG | 0x6962, 0xF28AB66522546EE1),
    )
    for i, src in enumerate(sources):
        fpc = (i + 1) % 8
        for precision in range(3):
            for mode in range(4):
                yield vector_sincos(f"sc-path-{fpc}-{precision}-{mode}-{i}",
                                    fpc, precision, mode, SPECIALS[8], src)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-vectors", required=True, type=argparse.FileType("w"))
    args = parser.parse_args()
    with args.write_vectors as output:
        for cases in (special_cases, tiny_odd_cases, tiny_even_cases,
                      reduction_cases, domain_edge_cases, threshold_cases,
                      hard_and_alias_cases, sincos_special_cases,
                      sincos_reg_hard_cases, path_boundary_cases,
                      sincos_path_boundary_cases, random_cases):
            for name, *fields in cases():
                print(name, *(f"{value:x}" for value in fields), file=output)


if __name__ == "__main__":
    main()
