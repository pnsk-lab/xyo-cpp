use std::cmp::Ordering;

/// Pure Scratch 3.0 value semantics for compile-time constant folding.
#[derive(Debug, Clone, PartialEq)]
pub enum ScratchVal {
    Number(f64),
    String(String),
    Boolean(bool),
}

pub fn parse_es_number(s: &str) -> f64 {
    let trimmed = s.trim();
    if trimmed.is_empty() {
        return 0.0;
    }
    if trimmed == "Infinity" || trimmed == "+Infinity" {
        return f64::INFINITY;
    }
    if trimmed == "-Infinity" {
        return f64::NEG_INFINITY;
    }
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        return u64::from_str_radix(hex, 16)
            .map(|v| v as f64)
            .unwrap_or(f64::NAN);
    }
    if let Some(bin) = trimmed
        .strip_prefix("0b")
        .or_else(|| trimmed.strip_prefix("0B"))
    {
        return u64::from_str_radix(bin, 2)
            .map(|v| v as f64)
            .unwrap_or(f64::NAN);
    }
    if let Some(oct) = trimmed
        .strip_prefix("0o")
        .or_else(|| trimmed.strip_prefix("0O"))
    {
        return u64::from_str_radix(oct, 8)
            .map(|v| v as f64)
            .unwrap_or(f64::NAN);
    }
    trimmed.parse::<f64>().unwrap_or(f64::NAN)
}

pub fn to_number_or_nan(val: &ScratchVal) -> f64 {
    match val {
        ScratchVal::Number(n) => *n,
        ScratchVal::Boolean(b) => {
            if *b {
                1.0
            } else {
                0.0
            }
        }
        ScratchVal::String(s) => parse_es_number(s),
    }
}

pub fn to_number(val: &ScratchVal) -> f64 {
    let n = to_number_or_nan(val);
    if n.is_nan() { 0.0 } else { n }
}

pub fn to_boolean(val: &ScratchVal) -> bool {
    match val {
        ScratchVal::Boolean(b) => *b,
        ScratchVal::Number(n) => *n != 0.0 && !n.is_nan(),
        ScratchVal::String(s) => !(s.is_empty() || s == "0" || s.eq_ignore_ascii_case("false")),
    }
}

pub fn to_string(val: &ScratchVal) -> String {
    match val {
        ScratchVal::String(s) => s.clone(),
        ScratchVal::Boolean(b) => {
            if *b {
                "true".to_string()
            } else {
                "false".to_string()
            }
        }
        ScratchVal::Number(n) => {
            if n.is_nan() {
                "NaN".to_string()
            } else if *n == 0.0 {
                "0".to_string()
            } else if n.is_infinite() {
                if n.is_sign_positive() {
                    "Infinity".to_string()
                } else {
                    "-Infinity".to_string()
                }
            } else {
                format!("{n}")
            }
        }
    }
}

pub fn is_whitespace_str(val: &ScratchVal) -> bool {
    matches!(val, ScratchVal::String(s) if s.trim().is_empty())
}

pub fn compare(v1: &ScratchVal, v2: &ScratchVal) -> Ordering {
    let mut n1 = to_number_or_nan(v1);
    let mut n2 = to_number_or_nan(v2);
    if n1 == 0.0 && is_whitespace_str(v1) {
        n1 = f64::NAN;
    } else if n2 == 0.0 && is_whitespace_str(v2) {
        n2 = f64::NAN;
    }
    if n1.is_nan() || n2.is_nan() {
        let s1 = to_string(v1).to_lowercase();
        let s2 = to_string(v2).to_lowercase();
        return s1.cmp(&s2);
    }
    if (n1 == f64::INFINITY && n2 == f64::INFINITY)
        || (n1 == f64::NEG_INFINITY && n2 == f64::NEG_INFINITY)
    {
        return Ordering::Equal;
    }
    n1.partial_cmp(&n2).unwrap_or(Ordering::Equal)
}

pub fn scratch_mod(a: f64, b: f64) -> f64 {
    let mut r = a % b;
    if r / b < 0.0 {
        r += b;
    }
    r
}

pub fn scratch_sin(deg: f64) -> f64 {
    let raw = (std::f64::consts::PI * deg / 180.0).sin();
    (raw * 1e10).round() / 1e10
}

pub fn scratch_cos(deg: f64) -> f64 {
    let raw = (std::f64::consts::PI * deg / 180.0).cos();
    (raw * 1e10).round() / 1e10
}

pub fn scratch_tan(deg: f64) -> f64 {
    let angle = deg % 360.0;
    if angle == -270.0 || angle == 90.0 {
        f64::INFINITY
    } else if angle == -90.0 || angle == 270.0 {
        f64::NEG_INFINITY
    } else {
        let raw = (std::f64::consts::PI * angle / 180.0).tan();
        (raw * 1e10).round() / 1e10
    }
}
