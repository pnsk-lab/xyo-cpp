use std::fmt;

use serde::{Deserialize, Serialize};
use serde_json::Value as JsonValue;

use crate::ir::host_ops::HostOp;
use crate::ir::types::{EffectMask, ListFacts, TypeMask, ValType, VarFacts};

pub type ValueId = u32;
pub type VarId = u32;
pub type ListId = u32;
pub type ProcId = u32;
pub type StringId = u32;

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Module {
    pub schema_version: u32,
    pub name: String,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub features: Vec<String>,
    #[serde(default)]
    pub strings: Vec<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub broadcasts: Vec<BroadcastDecl>,
    pub targets: Vec<Target>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub scratch_meta: Option<ScratchMetadata>,
}

impl Module {
    pub fn empty(name: impl Into<String>) -> Self {
        Self {
            schema_version: 2,
            name: name.into(),
            features: Vec::new(),
            strings: Vec::new(),
            broadcasts: Vec::new(),
            targets: Vec::new(),
            scratch_meta: None,
        }
    }

    pub fn intern_string(&mut self, s: impl Into<String>) -> StringId {
        let s = s.into();
        if let Some(pos) = self.strings.iter().position(|existing| existing == &s) {
            return pos as StringId;
        }
        let id = self.strings.len() as StringId;
        self.strings.push(s);
        id
    }

    pub fn string(&self, id: StringId) -> &str {
        self.strings
            .get(id as usize)
            .map(String::as_str)
            .unwrap_or("<invalid-str>")
    }

    pub fn add_feature(&mut self, feat: impl Into<String>) {
        let feat = feat.into();
        if !self.features.contains(&feat) {
            self.features.push(feat);
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize, Default)]
pub struct ScratchMetadata {
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub monitors: Vec<JsonValue>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub extensions: Vec<String>,
    #[serde(default, skip_serializing_if = "JsonValue::is_null")]
    pub meta: JsonValue,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SourceRef {
    pub target: String,
    pub block_id: String,
    pub opcode: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum VariableScope {
    Global,
    Sprite,
}

impl fmt::Display for VariableScope {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Global => f.write_str("global"),
            Self::Sprite => f.write_str("sprite"),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct BroadcastDecl {
    pub id: u32,
    pub name: StringId,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TargetKind {
    Stage,
    Sprite,
}

impl fmt::Display for TargetKind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Stage => f.write_str("stage"),
            Self::Sprite => f.write_str("sprite"),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Target {
    pub id: u32,
    pub kind: TargetKind,
    pub name: String,
    pub variables: Vec<VarDecl>,
    pub lists: Vec<ListDecl>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub procedures: Vec<Procedure>,
    pub scripts: Vec<Script>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct VarDecl {
    pub id: VarId,
    pub scratch_id: String,
    pub name: String,
    pub scope: VariableScope,
    #[serde(default)]
    pub initial_number: f64,
    #[serde(default)]
    pub facts: VarFacts,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ListDecl {
    pub id: ListId,
    pub scratch_id: String,
    pub name: String,
    pub scope: VariableScope,
    #[serde(default)]
    pub initial_numbers: Vec<f64>,
    #[serde(default)]
    pub facts: ListFacts,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", content = "value", rename_all = "snake_case")]
pub enum HatKind {
    GreenFlag,
    KeyPressed(String),
    SpriteClicked,
    StageClicked,
    BackdropSwitch(String),
    Broadcast(String),
    WhenGreaterThan(String),
    CloneStart,
    Unknown(String),
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Script {
    pub id: u32,
    pub hat: HatKind,
    #[serde(default)]
    pub restart_existing: bool,
    #[serde(default)]
    pub edge_activated: bool,
    #[serde(default)]
    pub single_spawn: bool,
    #[serde(default)]
    pub warp: bool,
    #[serde(default)]
    pub may_yield: bool,
    pub body: Region,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<SourceRef>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Procedure {
    pub id: ProcId,
    pub proccode: StringId,
    pub warp: bool,
    pub may_yield: bool,
    #[serde(default)]
    pub is_recursive: bool,
    pub params: Vec<BlockParam>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub return_type: Option<ValType>,
    #[serde(default)]
    pub effects: EffectMask,
    pub body: Region,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize, Default)]
pub struct Region {
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub params: Vec<BlockParam>,
    pub ops: Vec<OpNode>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct BlockParam {
    pub id: ValueId,
    pub ty: ValType,
    #[serde(default)]
    pub mask: TypeMask,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct OpResult {
    pub id: ValueId,
    pub ty: ValType,
    #[serde(default)]
    pub mask: TypeMask,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct OpNode {
    pub op: Op,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub results: Vec<OpResult>,
    #[serde(default)]
    pub effects: EffectMask,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<SourceRef>,
}

impl OpNode {
    pub fn new(op: Op, results: Vec<OpResult>) -> Self {
        let effects = op.default_effects();
        Self {
            op,
            results,
            effects,
            source: None,
        }
    }

    pub fn with_source(mut self, source: Option<SourceRef>) -> Self {
        self.source = source;
        self
    }

    pub fn single(op: Op, id: ValueId, ty: ValType, mask: TypeMask) -> Self {
        Self::new(op, vec![OpResult { id, ty, mask }])
    }

    pub fn void(op: Op) -> Self {
        Self::new(op, Vec::new())
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum YieldKind {
    Loop,
    WarpCheck,
    Tick,
    RecursiveCall,
    WaitPoll(PollOp),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PollOp {
    WaitSecs,
    Glide,
    BroadcastAndWait,
    AskAndWait,
    PlaySoundUntilDone,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum StopKind {
    ThisScript,
    OtherScriptsInSprite,
    All,
    DeleteClone,
}

/// Elementwise binary arithmetic operation for lifted list vector ops.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ListBinOp {
    Add,
    Sub,
    Mul,
    Div,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "op", content = "data", rename_all = "snake_case")]
pub enum Op {
    // Constants
    ConstF64(f64),
    ConstI64(i64),
    ConstBool(bool),
    ConstStr(StringId),

    // Casts / Boxing
    CastToNum(ValueId),
    CastToNumOrNan(ValueId),
    CastToBool(ValueId),
    CastToStr(ValueId),
    CastBox(ValueId),

    // Dynamic Scratch ops
    ScAdd(ValueId, ValueId),
    ScSub(ValueId, ValueId),
    ScMul(ValueId, ValueId),
    ScDiv(ValueId, ValueId),
    ScMod(ValueId, ValueId),
    ScEq(ValueId, ValueId),
    ScLt(ValueId, ValueId),
    ScGt(ValueId, ValueId),
    ScJoin(ValueId, ValueId),
    ScLetterOf(ValueId, ValueId),
    ScStrLen(ValueId),
    ScStrContains(ValueId, ValueId),
    ScRandom(ValueId, ValueId),

    // Specialized F64 ops
    F64Add(ValueId, ValueId),
    F64Sub(ValueId, ValueId),
    F64Mul(ValueId, ValueId),
    F64Div(ValueId, ValueId),
    F64Mod(ValueId, ValueId),
    F64Neg(ValueId),
    F64Abs(ValueId),
    F64Floor(ValueId),
    F64Ceil(ValueId),
    F64Round(ValueId),
    F64Sqrt(ValueId),
    F64Sin(ValueId),
    F64Cos(ValueId),
    F64Tan(ValueId),
    F64Asin(ValueId),
    F64Acos(ValueId),
    F64Atan(ValueId),
    F64Ln(ValueId),
    F64Log10(ValueId),
    F64Exp(ValueId),
    F64Pow10(ValueId),
    F64Eq(ValueId, ValueId),
    F64Lt(ValueId, ValueId),
    F64Gt(ValueId, ValueId),

    // Specialized I64 ops
    I64Add(ValueId, ValueId),
    I64Sub(ValueId, ValueId),
    I64Mul(ValueId, ValueId),
    I64Eq(ValueId, ValueId),
    I64Lt(ValueId, ValueId),
    I64Gt(ValueId, ValueId),
    I64ToF64(ValueId),
    F64ToI64(ValueId),

    // Specialized Bool ops
    BoolNot(ValueId),
    BoolAnd(ValueId, ValueId),
    BoolOr(ValueId, ValueId),

    // Variables
    VarGet(VarId),
    VarSet { var: VarId, value: ValueId },
    VarGetF64(VarId),
    VarSetF64 { var: VarId, value: ValueId },

    // Lists (1-indexed Scratch semantics)
    ListGet { list: ListId, index: ValueId },
    ListGetF64 { list: ListId, index: ValueId },
    ListReplace { list: ListId, index: ValueId, value: ValueId },
    ListReplaceF64 { list: ListId, index: ValueId, value: ValueId },
    ListPush { list: ListId, value: ValueId },
    ListInsert { list: ListId, index: ValueId, value: ValueId },
    ListDelete { list: ListId, index: ValueId },
    ListDeleteAll { list: ListId },
    ListLen(ListId),
    ListIndexOf { list: ListId, item: ValueId },
    ListContains { list: ListId, item: ValueId },
    ListContents(ListId),

    // High-level semantic list vector operations (lifted by `opt::list_vec`)
    /// `for i in 1..=len: dst[i] = lhs[i] <op> rhs[i]`
    ListZip {
        dst: ListId,
        lhs: ListId,
        rhs: ListId,
        op: ListBinOp,
        len: ValueId,
    },
    /// `for i in 1..=len: dst[i] = src[i] <op> scalar`
    ListMapScalar {
        dst: ListId,
        src: ListId,
        scalar: ValueId,
        op: ListBinOp,
        len: ValueId,
    },

    // Structured control flow
    CtrlIf {
        cond: ValueId,
        then_region: Region,
        else_region: Option<Region>,
    },
    CtrlRepeat {
        count: ValueId,
        init_args: Vec<ValueId>,
        body: Region,
    },
    CtrlForEach {
        var: VarId,
        count: ValueId,
        init_args: Vec<ValueId>,
        body: Region,
    },
    CtrlWhile {
        init_args: Vec<ValueId>,
        cond_region: Region,
        body_region: Region,
    },
    CtrlForever {
        init_args: Vec<ValueId>,
        body: Region,
    },
    CtrlYieldValues(Vec<ValueId>),
    CtrlContinue(Vec<ValueId>),
    CtrlCall {
        proc_id: ProcId,
        args: Vec<ValueId>,
    },
    CtrlReturn(Option<ValueId>),
    CtrlStop(StopKind),

    // Explicit scheduler yield point
    Yield(YieldKind),

    // Typed Scratch standard + Pen host op
    Host {
        op: HostOp,
        args: Vec<ValueId>,
    },

    // Pluggable extension block call (preserves args, fields, and custom EffectMask)
    ExtCall {
        opcode: StringId,
        args: Vec<ValueId>,
        #[serde(default, skip_serializing_if = "Vec::is_empty")]
        fields: Vec<(StringId, StringId)>,
    },

    // Legacy / fallback unknown call
    HostCall {
        name: StringId,
        args: Vec<ValueId>,
    },
}

impl Op {
    pub fn default_effects(&self) -> EffectMask {
        match self {
            Self::ConstF64(_)
            | Self::ConstI64(_)
            | Self::ConstBool(_)
            | Self::ConstStr(_)
            | Self::CastToNum(_)
            | Self::CastToNumOrNan(_)
            | Self::CastToBool(_)
            | Self::CastToStr(_)
            | Self::CastBox(_)
            | Self::ScAdd(_, _)
            | Self::ScSub(_, _)
            | Self::ScMul(_, _)
            | Self::ScDiv(_, _)
            | Self::ScMod(_, _)
            | Self::ScEq(_, _)
            | Self::ScLt(_, _)
            | Self::ScGt(_, _)
            | Self::ScJoin(_, _)
            | Self::ScLetterOf(_, _)
            | Self::ScStrLen(_)
            | Self::ScStrContains(_, _)
            | Self::F64Add(_, _)
            | Self::F64Sub(_, _)
            | Self::F64Mul(_, _)
            | Self::F64Div(_, _)
            | Self::F64Mod(_, _)
            | Self::F64Neg(_)
            | Self::F64Abs(_)
            | Self::F64Floor(_)
            | Self::F64Ceil(_)
            | Self::F64Round(_)
            | Self::F64Sqrt(_)
            | Self::F64Sin(_)
            | Self::F64Cos(_)
            | Self::F64Tan(_)
            | Self::F64Asin(_)
            | Self::F64Acos(_)
            | Self::F64Atan(_)
            | Self::F64Ln(_)
            | Self::F64Log10(_)
            | Self::F64Exp(_)
            | Self::F64Pow10(_)
            | Self::F64Eq(_, _)
            | Self::F64Lt(_, _)
            | Self::F64Gt(_, _)
            | Self::I64Add(_, _)
            | Self::I64Sub(_, _)
            | Self::I64Mul(_, _)
            | Self::I64Eq(_, _)
            | Self::I64Lt(_, _)
            | Self::I64Gt(_, _)
            | Self::I64ToF64(_)
            | Self::F64ToI64(_)
            | Self::BoolNot(_)
            | Self::BoolAnd(_, _)
            | Self::BoolOr(_, _)
            | Self::CtrlYieldValues(_)
            | Self::CtrlContinue(_)
            | Self::CtrlReturn(_) => EffectMask::PURE,

            Self::ScRandom(_, _) => EffectMask::READS_HOST,

            Self::VarGet(_) | Self::VarGetF64(_) => EffectMask::READS_VAR,
            Self::VarSet { .. } | Self::VarSetF64 { .. } => EffectMask::WRITES_VAR,

            Self::ListGet { .. }
            | Self::ListGetF64 { .. }
            | Self::ListLen(_)
            | Self::ListIndexOf { .. }
            | Self::ListContains { .. }
            | Self::ListContents(_) => EffectMask::READS_LIST,
            Self::ListReplace { .. }
            | Self::ListReplaceF64 { .. }
            | Self::ListPush { .. }
            | Self::ListInsert { .. }
            | Self::ListDelete { .. }
            | Self::ListDeleteAll { .. } => EffectMask::WRITES_LIST,
            Self::ListZip { .. } | Self::ListMapScalar { .. } => {
                EffectMask::READS_LIST | EffectMask::WRITES_LIST
            }

            Self::Yield(_) => EffectMask::MAY_YIELD,
            Self::CtrlStop(_) => EffectMask::SPAWNS_OR_STOPS,
            Self::Host { op, .. } => op.effects(),

            Self::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                let mut e = region_effects(then_region);
                if let Some(er) = else_region {
                    e |= region_effects(er);
                }
                e
            }
            Self::CtrlRepeat { body, .. } | Self::CtrlForever { body, .. } => region_effects(body),
            Self::CtrlForEach { body, .. } => EffectMask::WRITES_VAR | region_effects(body),
            Self::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => region_effects(cond_region) | region_effects(body_region),
            Self::CtrlCall { .. } | Self::ExtCall { .. } | Self::HostCall { .. } => EffectMask::ALL,
        }
    }
}

pub fn region_effects(region: &Region) -> EffectMask {
    let mut mask = EffectMask::PURE;
    for node in &region.ops {
        mask |= node.effects;
    }
    mask
}
