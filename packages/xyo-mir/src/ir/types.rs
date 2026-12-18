use std::fmt;
use std::ops::{BitAnd, BitOr, BitOrAssign};

use serde::{Deserialize, Serialize};

/// Concrete SSA value type.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ValType {
    Any,
    F64,
    I64,
    Bool,
    Str,
    Color,
}

impl fmt::Display for ValType {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Any => f.write_str("any"),
            Self::F64 => f.write_str("f64"),
            Self::I64 => f.write_str("i64"),
            Self::Bool => f.write_str("bool"),
            Self::Str => f.write_str("str"),
            Self::Color => f.write_str("color"),
        }
    }
}

/// 14-bit Scratch/TurboWarp `InputType` lattice bitmask.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(transparent)]
pub struct TypeMask(pub u16);

impl TypeMask {
    pub const NONE: Self = Self(0x0000);
    pub const NUMBER_POS_INF: Self = Self(0x0001);
    pub const NUMBER_POS_INT: Self = Self(0x0002);
    pub const NUMBER_POS_FRACT: Self = Self(0x0004);
    pub const NUMBER_POS_REAL: Self = Self(0x0006);
    pub const NUMBER_ZERO: Self = Self(0x0008);
    pub const NUMBER_NEG_ZERO: Self = Self(0x0010);
    pub const NUMBER_NEG_INT: Self = Self(0x0020);
    pub const NUMBER_NEG_FRACT: Self = Self(0x0040);
    pub const NUMBER_NEG_REAL: Self = Self(0x0060);
    pub const NUMBER_NEG_INF: Self = Self(0x0080);
    pub const NUMBER_NAN: Self = Self(0x0100);
    pub const NUMBER_ANY_ZERO: Self = Self(0x0018);
    pub const NUMBER_INF: Self = Self(0x0081);
    pub const NUMBER_WHOLE: Self = Self(0x000A);
    pub const NUMBER_INT: Self = Self(0x003A);
    pub const NUMBER_REAL: Self = Self(0x007E);
    pub const NUMBER: Self = Self(0x00FF);
    pub const NUMBER_OR_NAN: Self = Self(0x01FF);

    pub const STRING_NUM: Self = Self(0x0200);
    pub const STRING_NAN: Self = Self(0x0400);
    pub const STRING_BOOLEAN: Self = Self(0x0800);
    pub const STRING: Self = Self(0x0E00);

    pub const BOOLEAN: Self = Self(0x1000);
    pub const COLOR: Self = Self(0x2000);
    pub const ANY: Self = Self(0x1FFF);

    pub const fn always(self, want: Self) -> bool {
        (self.0 & want.0) == self.0 && self.0 != 0
    }

    pub const fn sometimes(self, want: Self) -> bool {
        (self.0 & want.0) != 0
    }

    pub fn from_f64(n: f64) -> Self {
        if n.is_nan() {
            Self::NUMBER_NAN
        } else if n.is_infinite() {
            if n.is_sign_positive() {
                Self::NUMBER_POS_INF
            } else {
                Self::NUMBER_NEG_INF
            }
        } else if n == 0.0 {
            if n.is_sign_negative() {
                Self::NUMBER_NEG_ZERO
            } else {
                Self::NUMBER_ZERO
            }
        } else if n > 0.0 {
            if n.fract() == 0.0 {
                Self::NUMBER_POS_INT
            } else {
                Self::NUMBER_POS_FRACT
            }
        } else if n.fract() == 0.0 {
            Self::NUMBER_NEG_INT
        } else {
            Self::NUMBER_NEG_FRACT
        }
    }

    pub fn from_val_type(ty: ValType) -> Self {
        match ty {
            ValType::Any => Self::ANY,
            ValType::F64 => Self::NUMBER_OR_NAN,
            ValType::I64 => Self::NUMBER_INT,
            ValType::Bool => Self::BOOLEAN,
            ValType::Str => Self::STRING,
            ValType::Color => Self::COLOR,
        }
    }
}

impl BitOr for TypeMask {
    type Output = Self;
    fn bitor(self, rhs: Self) -> Self::Output {
        Self(self.0 | rhs.0)
    }
}

impl BitOrAssign for TypeMask {
    fn bitor_assign(&mut self, rhs: Self) {
        self.0 |= rhs.0;
    }
}

impl BitAnd for TypeMask {
    type Output = Self;
    fn bitand(self, rhs: Self) -> Self::Output {
        Self(self.0 & rhs.0)
    }
}

/// Static side-effect classification bitmask for IR ops and procedures.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(transparent)]
pub struct EffectMask(pub u16);

impl EffectMask {
    pub const PURE: Self = Self(0x0000);
    pub const READS_VAR: Self = Self(0x0001);
    pub const WRITES_VAR: Self = Self(0x0002);
    pub const READS_LIST: Self = Self(0x0004);
    pub const WRITES_LIST: Self = Self(0x0008);
    pub const READS_HOST: Self = Self(0x0010);
    pub const WRITES_HOST: Self = Self(0x0020);
    pub const MAY_YIELD: Self = Self(0x0040);
    pub const SPAWNS_OR_STOPS: Self = Self(0x0080);

    pub const ALL: Self = Self(0x00FF);

    pub const fn is_pure(self) -> bool {
        self.0 == 0
    }

    pub const fn contains(self, other: Self) -> bool {
        (self.0 & other.0) == other.0
    }

    pub const fn intersects(self, other: Self) -> bool {
        (self.0 & other.0) != 0
    }
}

impl BitOr for EffectMask {
    type Output = Self;
    fn bitor(self, rhs: Self) -> Self::Output {
        Self(self.0 | rhs.0)
    }
}

impl BitOrAssign for EffectMask {
    fn bitor_assign(&mut self, rhs: Self) {
        self.0 |= rhs.0;
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub struct VarFacts {
    pub type_mask: TypeMask,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub int_range: Option<(i64, i64)>,
    #[serde(default)]
    pub is_cloud: bool,
    #[serde(default)]
    pub is_monitored_slider: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub struct ListFacts {
    pub elem_mask: TypeMask,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub elem_int_range: Option<(i64, i64)>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub fixed_length: Option<u32>,
    #[serde(default)]
    pub dense_numeric: bool,
}
