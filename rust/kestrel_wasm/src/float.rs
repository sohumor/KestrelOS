//! Pure Rust IEEE-754 floating-point helpers.

pub fn trunc32(x: f32) -> f32 {
    trunc64(x as f64) as f32
}
pub fn trunc64(x: f64) -> f64 {
    if x.is_nan() || x.is_infinite() || x == 0.0 {
        return x;
    }
    let bits = x.to_bits();
    let exp = ((bits >> 52) & 0x7ff) as i32 - 1023;
    if exp < 0 {
        return if bits >> 63 != 0 { -0.0 } else { 0.0 };
    }
    if exp >= 52 {
        return x;
    }
    f64::from_bits(bits & (!0u64 << (52 - exp)))
}
pub fn floor32(x: f32) -> f32 {
    floor64(x as f64) as f32
}
pub fn floor64(x: f64) -> f64 {
    let t = trunc64(x);
    if x < 0.0 && t != x {
        t - 1.0
    } else {
        t
    }
}
pub fn ceil32(x: f32) -> f32 {
    ceil64(x as f64) as f32
}
pub fn ceil64(x: f64) -> f64 {
    let t = trunc64(x);
    if x > 0.0 && t != x {
        t + 1.0
    } else {
        t
    }
}
pub fn nearest32(x: f32) -> f32 {
    nearest64(x as f64) as f32
}
pub fn nearest64(x: f64) -> f64 {
    if x.is_nan() || x.is_infinite() || x == 0.0 {
        return x;
    }
    let floor = floor64(x);
    let diff = x - floor;
    if diff < 0.5 {
        floor
    } else if diff > 0.5 {
        floor + 1.0
    } else if trunc64(floor / 2.0) * 2.0 == floor {
        floor
    } else {
        floor + 1.0
    }
}
pub fn sqrt32(x: f32) -> f32 {
    sqrt64(x as f64) as f32
}
pub fn sqrt64(x: f64) -> f64 {
    if x.is_nan() || x < 0.0 {
        return f64::NAN;
    }
    if x == 0.0 || x.is_infinite() {
        return x;
    }
    let bits = x.to_bits();
    let exp = ((bits >> 52) & 0x7ff) as i32 - 1023;
    let half = exp.div_euclid(2) + 1023;
    let mut z = if half > 0 && half < 2047 {
        f64::from_bits((half as u64) << 52)
    } else {
        x
    };
    for _ in 0..16 {
        let next = 0.5 * (z + x / z);
        if next == z {
            break;
        }
        z = next;
    }
    z
}
pub fn min32(a: f32, b: f32) -> f32 {
    if a.is_nan() || b.is_nan() {
        f32::NAN
    } else if a < b || (a == 0.0 && b == 0.0 && a.is_sign_negative()) {
        a
    } else {
        b
    }
}
pub fn max32(a: f32, b: f32) -> f32 {
    if a.is_nan() || b.is_nan() {
        f32::NAN
    } else if a > b || (a == 0.0 && b == 0.0 && a.is_sign_positive()) {
        a
    } else {
        b
    }
}
pub fn min64(a: f64, b: f64) -> f64 {
    if a.is_nan() || b.is_nan() {
        f64::NAN
    } else if a < b || (a == 0.0 && b == 0.0 && a.is_sign_negative()) {
        a
    } else {
        b
    }
}
pub fn max64(a: f64, b: f64) -> f64 {
    if a.is_nan() || b.is_nan() {
        f64::NAN
    } else if a > b || (a == 0.0 && b == 0.0 && a.is_sign_positive()) {
        a
    } else {
        b
    }
}
pub fn copysign32(a: f32, b: f32) -> f32 {
    f32::from_bits((a.to_bits() & 0x7fff_ffff) | (b.to_bits() & 0x8000_0000))
}
pub fn copysign64(a: f64, b: f64) -> f64 {
    f64::from_bits((a.to_bits() & 0x7fff_ffff_ffff_ffff) | (b.to_bits() & 0x8000_0000_0000_0000))
}
