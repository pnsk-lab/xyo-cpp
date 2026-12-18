use std::collections::{BTreeMap, HashMap, HashSet};

use anyhow::Result;
use serde_json::Value as JsonValue;

use crate::ir::cast::parse_es_number;
use crate::ir::{
    region_effects, BlockParam, BroadcastDecl, EffectMask, ExtensionRegistry, HatKind, HostOp,
    ListDecl, Module, Op, OpNode, PollOp, Procedure, Region, ScratchMetadata, Script, SourceRef,
    StopKind, Target, TargetKind, TypeMask, ValType, VarDecl, VariableScope, YieldKind,
};
use crate::parser::{Sb3Block, Sb3Project};

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

fn json_to_f64(v: &JsonValue) -> f64 {
    match v {
        JsonValue::Number(n) => n.as_f64().unwrap_or(0.0),
        JsonValue::String(s) => parse_es_number(s),
        JsonValue::Bool(b) => {
            if *b {
                1.0
            } else {
                0.0
            }
        }
        _ => 0.0,
    }
}

fn field_str(block: &Sb3Block, key: &str, idx: usize) -> Option<String> {
    block
        .fields
        .get(key)
        .and_then(|arr| arr.get(idx))
        .and_then(|v| {
            if let Some(s) = v.as_str() {
                Some(s.to_string())
            } else if v.is_number() {
                Some(v.to_string())
            } else {
                None
            }
        })
}

fn field_id(block: &Sb3Block, key: &str) -> Option<String> {
    let arr = block.fields.get(key)?;
    // Fields are usually [name, id] — id is index 1. Fall back to index 0.
    if arr.len() >= 2 {
        if let Some(s) = arr[1].as_str() {
            return Some(s.to_string());
        }
    }
    arr.first().and_then(|v| v.as_str().map(str::to_string))
}

fn input_array<'a>(block: &'a Sb3Block, key: &str) -> Option<&'a Vec<JsonValue>> {
    block.inputs.get(key).and_then(|v| v.as_array())
}

fn substack_id(block: &Sb3Block, key: &str) -> Option<String> {
    let arr = input_array(block, key)?;
    let primary = arr.get(1)?;
    if let Some(s) = primary.as_str() {
        if s.is_empty() {
            None
        } else {
            Some(s.to_string())
        }
    } else {
        None
    }
}

fn is_hat_opcode(op: &str) -> bool {
    matches!(
        op,
        "event_whenflagclicked"
            | "event_whenkeypressed"
            | "event_whenthisspriteclicked"
            | "event_whenstageclicked"
            | "event_whenbackdropswitchesto"
            | "event_whenbroadcastreceived"
            | "event_whengreaterthan"
            | "control_start_as_clone"
    )
}

fn is_menu_opcode(op: &str) -> bool {
    let lower = op.to_lowercase();
    lower.ends_with("_menu")
        || lower.ends_with("menu")
        || matches!(
            op,
            "motion_goto_menu"
                | "motion_glideto_menu"
                | "motion_pointtowards_menu"
                | "looks_costume"
                | "looks_backdrops"
                | "sound_sounds_menu"
                | "sensing_touchingobjectmenu"
                | "sensing_distancetomenu"
                | "sensing_keyoptions"
                | "sensing_of_object_menu"
                | "control_create_clone_of_menu"
                | "pen_menu_colorParam"
                | "pen_menu_colorparam"
        )
}

fn menu_value(block: &Sb3Block) -> Option<String> {
    // Return first field value (index 0), falling back to index 1 / id.
    for (_k, arr) in &block.fields {
        if let Some(s) = arr.first() {
            if let Some(st) = s.as_str() {
                return Some(st.to_string());
            } else if s.is_number() {
                return Some(s.to_string());
            }
        }
        if let Some(s) = arr.get(1) {
            if let Some(st) = s.as_str() {
                return Some(st.to_string());
            }
        }
    }
    None
}

fn hat_kind(
    _module: &mut Module,
    block: &Sb3Block,
    broadcasts: &mut Vec<(String, String)>,
) -> HatKind {
    match block.opcode.as_str() {
        "event_whenflagclicked" => HatKind::GreenFlag,
        "event_whenkeypressed" => {
            let key = field_str(block, "KEY_OPTION", 0).unwrap_or_else(|| "space".to_string());
            HatKind::KeyPressed(key)
        }
        "event_whenthisspriteclicked" => HatKind::SpriteClicked,
        "event_whenstageclicked" => HatKind::StageClicked,
        "event_whenbackdropswitchesto" => {
            let name = field_str(block, "BACKDROP", 0).unwrap_or_else(|| "backdrop1".to_string());
            HatKind::BackdropSwitch(name)
        }
        "event_whenbroadcastreceived" => {
            let name = field_str(block, "BROADCAST_OPTION", 0)
                .or_else(|| field_id(block, "BROADCAST_OPTION"))
                .unwrap_or_else(|| "message1".to_string());
            let bid = field_id(block, "BROADCAST_OPTION").unwrap_or_else(|| name.clone());
            if !broadcasts.iter().any(|(id, _)| id == &bid) {
                broadcasts.push((bid, name.clone()));
            }
            HatKind::Broadcast(name)
        }
        "event_whengreaterthan" => {
            let menu = field_str(block, "WHENGREATERTHANMENU", 0)
                .unwrap_or_else(|| "LOUDNESS".to_string());
            HatKind::WhenGreaterThan(menu)
        }
        "control_start_as_clone" => HatKind::CloneStart,
        other => HatKind::Unknown(other.to_string()),
    }
}

struct ProcInfo {
    proc_id: u32,
    #[allow(dead_code)]
    proccode: String,
    proccode_sid: u32,
    warp: bool,
    arg_ids: Vec<String>,
    arg_names: Vec<String>,
    def_block_id: String,
    body_start: Option<String>,
}

struct TargetCtx {
    name: String,
    var_map: HashMap<String, u32>,
    list_map: HashMap<String, u32>,
    procs: Vec<ProcInfo>,
    proc_by_code: HashMap<String, u32>,
}

impl TargetCtx {
    fn var_by_field(&self, block: &Sb3Block, key: &str) -> Option<u32> {
        // Prefer scratch id, fall back to name match via fields[0].
        if let Some(sid) = field_id(block, key) {
            if let Some(v) = self.var_map.get(&sid) {
                return Some(*v);
            }
            // sid might actually be the name if only one element.
            // Fall through to name search below.
            let _ = sid;
        }
        None
    }
    fn list_by_field(&self, block: &Sb3Block, key: &str) -> Option<u32> {
        if let Some(sid) = field_id(block, key) {
            if let Some(v) = self.list_map.get(&sid) {
                return Some(*v);
            }
        }
        None
    }
}

struct ProcEmitCtx {
    /// param ValueIds in order
    params: Vec<u32>,
    /// argument scratch id -> param ValueId
    #[allow(dead_code)]
    by_arg_id: HashMap<String, u32>,
    /// argument name -> param ValueId
    by_arg_name: HashMap<String, u32>,
}

// ---------------------------------------------------------------------------
// const emission
// ---------------------------------------------------------------------------

fn emit_const_f64(ops: &mut Vec<OpNode>, next_id: &mut u32, n: f64) -> u32 {
    let id = *next_id;
    *next_id += 1;
    ops.push(OpNode::single(
        Op::ConstF64(n),
        id,
        ValType::F64,
        TypeMask::from_f64(n),
    ));
    id
}

fn emit_const_bool(ops: &mut Vec<OpNode>, next_id: &mut u32, b: bool) -> u32 {
    let id = *next_id;
    *next_id += 1;
    ops.push(OpNode::single(
        Op::ConstBool(b),
        id,
        ValType::Bool,
        TypeMask::BOOLEAN,
    ));
    id
}

fn emit_const_str(ops: &mut Vec<OpNode>, module: &mut Module, next_id: &mut u32, s: &str) -> u32 {
    let sid = module.intern_string(s);
    let id = *next_id;
    *next_id += 1;
    ops.push(OpNode::single(
        Op::ConstStr(sid),
        id,
        ValType::Str,
        TypeMask::STRING,
    ));
    id
}

fn emit_cast_bool(ops: &mut Vec<OpNode>, next_id: &mut u32, v: u32) -> u32 {
    let id = *next_id;
    *next_id += 1;
    ops.push(OpNode::single(
        Op::CastToBool(v),
        id,
        ValType::Bool,
        TypeMask::BOOLEAN,
    ));
    id
}

fn emit_cast_num(ops: &mut Vec<OpNode>, next_id: &mut u32, v: u32) -> u32 {
    let id = *next_id;
    *next_id += 1;
    ops.push(OpNode::single(
        Op::CastToNum(v),
        id,
        ValType::F64,
        TypeMask::NUMBER_OR_NAN,
    ));
    id
}

fn emit_host_reporter(
    ops: &mut Vec<OpNode>,
    next_id: &mut u32,
    op: HostOp,
    args: Vec<u32>,
) -> u32 {
    let id = *next_id;
    *next_id += 1;
    let (ty, mask) = op
        .result_type()
        .unwrap_or((ValType::Any, TypeMask::ANY));
    ops.push(OpNode::single(Op::Host { op, args }, id, ty, mask));
    id
}

fn emit_host_stmt(
    ops: &mut Vec<OpNode>,
    next_id: &mut u32,
    op: HostOp,
    args: Vec<u32>,
    src: Option<SourceRef>,
) {
    let mut node = OpNode::void(Op::Host { op, args });
    node.source = src;
    // Ensure effects reflect HostOp (OpNode::void already does via default_effects).
    ops.push(node);
    let _ = next_id;
}

fn collect_unknown_fields(module: &mut Module, block: &Sb3Block) -> Vec<(u32, u32)> {
    let mut keys: Vec<&String> = block.fields.keys().collect();
    keys.sort();
    let mut out = Vec::new();
    for k in keys {
        let v = field_str(block, k, 0)
            .or_else(|| field_id(block, k))
            .unwrap_or_default();
        let ks = module.intern_string(k);
        let vs = module.intern_string(&v);
        out.push((ks, vs));
    }
    out
}

/// Emit a JSON literal as a typed const. Numeric strings become F64 so
/// downstream numeric paths work; anything else becomes Str.
fn emit_json_literal(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    next_id: &mut u32,
    v: &JsonValue,
) -> u32 {
    match v {
        JsonValue::Number(_) => emit_const_f64(ops, next_id, json_to_f64(v)),
        JsonValue::Bool(b) => emit_const_bool(ops, next_id, *b),
        JsonValue::String(s) => {
            if s.is_empty() {
                emit_const_str(ops, module, next_id, s)
            } else {
                let n = parse_es_number(s);
                if n.is_nan() {
                    emit_const_str(ops, module, next_id, s)
                } else {
                    emit_const_f64(ops, next_id, n)
                }
            }
        }
        _ => emit_const_f64(ops, next_id, 0.0),
    }
}

// ---------------------------------------------------------------------------
// reporter lowering (returns ValueId, emits ops)
// ---------------------------------------------------------------------------

#[allow(clippy::too_many_arguments)]
fn lower_reporter_block(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block_id: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    depth: usize,
    registry: &ExtensionRegistry,
) -> Option<u32> {
    if depth > 128 {
        return None;
    }
    let block = blocks.get(block_id)?;
    lower_reporter_for_block(ops, module, ctx, blocks, block, next_id, proc_ctx, depth, registry)
}

#[allow(clippy::too_many_arguments)]
fn lower_reporter_for_block(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    depth: usize,
    registry: &ExtensionRegistry,
) -> Option<u32> {
    // Shadow menus lower to their field string const.
    if is_menu_opcode(block.opcode.as_str()) {
        let v = menu_value(block).unwrap_or_default();
        return Some(emit_const_str(ops, module, next_id, &v));
    }
    // Registered extensions take precedence over builtins.
    if let Some(spec) = registry.get(block.opcode.as_str()) {
        return lower_ext_reporter(
            ops, module, ctx, blocks, block, next_id, proc_ctx, depth, registry, spec,
        );
    }
    match block.opcode.as_str() {
        "operator_add" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "NUM2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScAdd(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_subtract" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "NUM2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScSub(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_multiply" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "NUM2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScMul(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_divide" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "NUM2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScDiv(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_mod" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "NUM2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScMod(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_round" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM", next_id, proc_ctx, depth, registry,
            )?;
            let f = emit_cast_num(ops, next_id, a);
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::F64Round(f),
                id,
                ValType::F64,
                TypeMask::NUMBER_OR_NAN,
            ));
            Some(id)
        }
        "operator_mathop" => {
            let op_name = field_str(block, "OPERATOR", 0).unwrap_or_else(|| "abs".to_string());
            let a = resolve_value(
                ops, module, ctx, blocks, block, "NUM", next_id, proc_ctx, depth, registry,
            )?;
            let f = emit_cast_num(ops, next_id, a);
            let lower = op_name.to_lowercase();
            let mk = |ops: &mut Vec<OpNode>, next_id: &mut u32, op: Op| -> u32 {
                let id = *next_id;
                *next_id += 1;
                ops.push(OpNode::single(
                    op,
                    id,
                    ValType::F64,
                    TypeMask::NUMBER_OR_NAN,
                ));
                id
            };
            match lower.as_str() {
                "abs" => Some(mk(ops, next_id, Op::F64Abs(f))),
                "floor" => Some(mk(ops, next_id, Op::F64Floor(f))),
                "ceiling" | "ceil" => Some(mk(ops, next_id, Op::F64Ceil(f))),
                "sqrt" => Some(mk(ops, next_id, Op::F64Sqrt(f))),
                "sin" => Some(mk(ops, next_id, Op::F64Sin(f))),
                "cos" => Some(mk(ops, next_id, Op::F64Cos(f))),
                "tan" => Some(mk(ops, next_id, Op::F64Tan(f))),
                "asin" => Some(mk(ops, next_id, Op::F64Asin(f))),
                "acos" => Some(mk(ops, next_id, Op::F64Acos(f))),
                "atan" => Some(mk(ops, next_id, Op::F64Atan(f))),
                "ln" => Some(mk(ops, next_id, Op::F64Ln(f))),
                "log" => Some(mk(ops, next_id, Op::F64Log10(f))),
                "e ^" => Some(mk(ops, next_id, Op::F64Exp(f))),
                "10 ^" => Some(mk(ops, next_id, Op::F64Pow10(f))),
                _ => {
                    let name_sid = module.intern_string(format!("operator_mathop:{op_name}"));
                    let op_sid = emit_const_str(ops, module, next_id, &op_name);
                    let id = *next_id;
                    *next_id += 1;
                    let mut node = OpNode::single(
                        Op::ExtCall {
                            opcode: name_sid,
                            args: vec![op_sid, a],
                            fields: Vec::new(),
                        },
                        id,
                        ValType::Any,
                        TypeMask::ANY,
                    );
                    node.effects = EffectMask::ALL;
                    ops.push(node);
                    Some(id)
                }
            }
        }
        "operator_equals" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScEq(a, b),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_lt" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScLt(a, b),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_gt" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScGt(a, b),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_and" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND2", next_id, proc_ctx, depth, registry,
            )?;
            let ab = emit_cast_bool(ops, next_id, a);
            let bb = emit_cast_bool(ops, next_id, b);
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::BoolAnd(ab, bb),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_or" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND2", next_id, proc_ctx, depth, registry,
            )?;
            let ab = emit_cast_bool(ops, next_id, a);
            let bb = emit_cast_bool(ops, next_id, b);
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::BoolOr(ab, bb),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_not" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "OPERAND", next_id, proc_ctx, depth, registry,
            )?;
            let ab = emit_cast_bool(ops, next_id, a);
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::BoolNot(ab),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "operator_join" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "STRING1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "STRING2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScJoin(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_random" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "FROM", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "TO", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScRandom(a, b),
                id,
                ValType::F64,
                TypeMask::NUMBER_OR_NAN,
            ));
            Some(id)
        }
        "operator_letter_of" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "LETTER", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "STRING", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScLetterOf(a, b),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "operator_length" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "STRING", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScStrLen(a),
                id,
                ValType::F64,
                TypeMask::NUMBER_OR_NAN,
            ));
            Some(id)
        }
        "operator_contains" => {
            let a = resolve_value(
                ops, module, ctx, blocks, block, "STRING1", next_id, proc_ctx, depth, registry,
            )?;
            let b = resolve_value(
                ops, module, ctx, blocks, block, "STRING2", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScStrContains(a, b),
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "data_itemoflist" => {
            let list = ctx.list_by_field(block, "LIST")?;
            let idx = resolve_value(
                ops, module, ctx, blocks, block, "INDEX", next_id, proc_ctx, depth, registry,
            )?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ListGet { list, index: idx },
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "data_lengthoflist" => {
            let list = ctx.list_by_field(block, "LIST")?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ListLen(list),
                id,
                ValType::I64,
                TypeMask::NUMBER_INT,
            ));
            Some(id)
        }
        "data_variable" => {
            let var = ctx.var_by_field(block, "VARIABLE")?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::VarGet(var),
                id,
                ValType::Any,
                TypeMask::ANY,
            ));
            Some(id)
        }
        "data_itemnumoflist" => {
            let list = ctx.list_by_field(block, "LIST")?;
            let item = resolve_value(
                ops, module, ctx, blocks, block, "ITEM", next_id, proc_ctx, depth, registry,
            )
            .or_else(|| {
                // Some exports use different key casings; try common alternatives.
                ["ITEM", "item"].iter().find_map(|_| None)
            })?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ListIndexOf { list, item },
                id,
                ValType::F64,
                TypeMask::NUMBER_OR_NAN,
            ));
            Some(id)
        }
        "data_listcontainsitem" => {
            let list = ctx.list_by_field(block, "LIST")?;
            // ITEM is standard; fall back to any single input if missing.
            let mut item_opt = resolve_value(
                ops, module, ctx, blocks, block, "ITEM", next_id, proc_ctx, depth, registry,
            );
            if item_opt.is_none() {
                let mut keys: Vec<&String> = block.inputs.keys().collect();
                keys.sort();
                for k in keys {
                    if k == "LIST" || k == "SUBSTACK" || k == "SUBSTACK2" {
                        continue;
                    }
                    if let Some(v) = resolve_value(
                        ops, module, ctx, blocks, block, k, next_id, proc_ctx, depth, registry,
                    ) {
                        item_opt = Some(v);
                        break;
                    }
                }
            }
            let item = item_opt?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ListContains { list, item },
                id,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            Some(id)
        }
        "data_listcontents" => {
            let list = ctx.list_by_field(block, "LIST")?;
            let id = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ListContents(list),
                id,
                ValType::Str,
                TypeMask::STRING,
            ));
            Some(id)
        }
        "motion_xposition" => Some(emit_host_reporter(ops, next_id, HostOp::MotionXPosition, vec![])),
        "motion_yposition" => Some(emit_host_reporter(ops, next_id, HostOp::MotionYPosition, vec![])),
        "motion_direction" => Some(emit_host_reporter(ops, next_id, HostOp::MotionDirection, vec![])),
        "looks_costumenumbername" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "NUMBER_NAME", "NUMBER_NAME", next_id, proc_ctx, registry, "costume",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::LooksCostumeNumberName, vec![a]))
        }
        "looks_backdropnumbername" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "NUMBER_NAME", "NUMBER_NAME", next_id, proc_ctx, registry, "backdrop",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::LooksBackdropNumberName, vec![a]))
        }
        "looks_size" => Some(emit_host_reporter(ops, next_id, HostOp::LooksSize, vec![])),
        "sound_volume" => Some(emit_host_reporter(ops, next_id, HostOp::SoundVolume, vec![])),
        "control_get_counter" => Some(emit_host_reporter(ops, next_id, HostOp::ControlGetCounter, vec![])),
        "sensing_touchingobject" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "TOUCHINGOBJECTMENU", "TOUCHINGOBJECTMENU", next_id, proc_ctx, registry, "_mouse_",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::SensingTouchingObject, vec![a]))
        }
        "sensing_touchingcolor" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "COLOR", next_id, proc_ctx, registry, 0.0);
            Some(emit_host_reporter(ops, next_id, HostOp::SensingTouchingColor, vec![a]))
        }
        "sensing_coloristouchingcolor" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "COLOR", next_id, proc_ctx, registry, 0.0);
            let b = resolve_or_default_f64(ops, module, ctx, blocks, block, "COLOR2", next_id, proc_ctx, registry, 0.0);
            Some(emit_host_reporter(ops, next_id, HostOp::SensingColorIsTouchingColor, vec![a, b]))
        }
        "sensing_distanceto" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "DISTANCETOMENU", "DISTANCETOMENU", next_id, proc_ctx, registry, "_mouse_",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::SensingDistanceTo, vec![a]))
        }
        "sensing_answer" => Some(emit_host_reporter(ops, next_id, HostOp::SensingAnswer, vec![])),
        "sensing_keypressed" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "KEY_OPTION", "KEY_OPTION", next_id, proc_ctx, registry, "space",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::SensingKeyPressed, vec![a]))
        }
        "sensing_mousedown" => Some(emit_host_reporter(ops, next_id, HostOp::SensingMouseDown, vec![])),
        "sensing_mousex" => Some(emit_host_reporter(ops, next_id, HostOp::SensingMouseX, vec![])),
        "sensing_mousey" => Some(emit_host_reporter(ops, next_id, HostOp::SensingMouseY, vec![])),
        "sensing_loudness" => Some(emit_host_reporter(ops, next_id, HostOp::SensingLoudness, vec![])),
        "sensing_loud" => Some(emit_host_reporter(ops, next_id, HostOp::SensingLoud, vec![])),
        "sensing_timer" => Some(emit_host_reporter(ops, next_id, HostOp::SensingTimer, vec![])),
        "sensing_of" => {
            let prop = resolve_field_const(ops, module, next_id, block, "PROPERTY", "backdrop #");
            let obj = resolve_value(
                ops, module, ctx, blocks, block, "OBJECT", next_id, proc_ctx, depth, registry,
            )
            .unwrap_or_else(|| emit_const_str(ops, module, next_id, "_stage_"));
            Some(emit_host_reporter(ops, next_id, HostOp::SensingOf, vec![prop, obj]))
        }
        "sensing_current" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "CURRENTMENU", "CURRENTMENU", next_id, proc_ctx, registry, "YEAR",
            );
            Some(emit_host_reporter(ops, next_id, HostOp::SensingCurrent, vec![a]))
        }
        "sensing_dayssince2000" => Some(emit_host_reporter(ops, next_id, HostOp::SensingDaysSince2000, vec![])),
        "sensing_username" => Some(emit_host_reporter(ops, next_id, HostOp::SensingUsername, vec![])),
        "argument_reporter_string_number" | "argument_reporter_boolean" => {
            if let Some(pc) = proc_ctx {
                let name = field_str(block, "VALUE", 0).unwrap_or_default();
                if let Some(v) = pc.by_arg_name.get(&name) {
                    return Some(*v);
                }
            }
            // Outside a procedure (or unknown arg): default const.
            if block.opcode == "argument_reporter_boolean" {
                Some(emit_const_bool(ops, next_id, false))
            } else {
                Some(emit_const_str(ops, module, next_id, ""))
            }
        }
        _ => {
            // Unknown reporter -> ExtCall preserving inputs & fields with ALL.
            let mut keys: Vec<&String> = block.inputs.keys().collect();
            keys.sort();
            let mut args = Vec::new();
            for k in keys {
                if k == "SUBSTACK" || k == "SUBSTACK2" || k == "custom_block" {
                    continue;
                }
                if let Some(v) = resolve_value(
                    ops,
                    module,
                    ctx,
                    blocks,
                    block,
                    k,
                    next_id,
                    proc_ctx, depth + 1, registry,
                ) {
                    args.push(v);
                }
            }
            let fields = collect_unknown_fields(module, block);
            let opcode_sid = module.intern_string(block.opcode.clone());
            let id = *next_id;
            *next_id += 1;
            let mut node = OpNode::single(
                Op::ExtCall {
                    opcode: opcode_sid,
                    args,
                    fields,
                },
                id,
                ValType::Any,
                TypeMask::ANY,
            );
            node.effects = EffectMask::ALL;
            ops.push(node);
            Some(id)
        }
    }
}

/// Resolve a value input to an SSA ValueId, emitting const/reporter ops.
#[allow(clippy::too_many_arguments)]
fn resolve_value(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    key: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    depth: usize,
    registry: &ExtensionRegistry,
) -> Option<u32> {
    let arr = input_array(block, key)?;
    // candidates: primary [1], then shadow [2]
    let mut candidates: Vec<&JsonValue> = Vec::new();
    if let Some(p) = arr.get(1) {
        candidates.push(p);
    }
    if let Some(s) = arr.get(2) {
        candidates.push(s);
    }
    for cand in candidates {
        if cand.is_null() {
            continue;
        }
        if let Some(s) = cand.as_str() {
            if s.is_empty() {
                continue;
            }
            // Block reference?
            if blocks.contains_key(s) {
                if let Some(v) =
                    lower_reporter_block(ops, module, ctx, blocks, s, next_id, proc_ctx, depth + 1, registry)
                {
                    return Some(v);
                }
                continue;
            }
            // Plain string literal (occurs for e.g. STOP_OPTION-like inputs, "all", "last").
            return Some(emit_json_literal(ops, module, next_id, cand));
        } else if let Some(inner) = cand.as_array() {
            if inner.is_empty() {
                continue;
            }
            let code = inner.first().and_then(|v| v.as_u64()).unwrap_or(0);
            match code {
                12 => {
                    // Variable inline [12, name, id]
                    let sid = inner.get(2).and_then(|v| v.as_str()).map(str::to_string);
                    let name = inner.get(1).and_then(|v| v.as_str()).unwrap_or("");
                    if let Some(id_str) = sid {
                        if let Some(var) = ctx.var_map.get(&id_str) {
                            let vid = *var;
                            let id = *next_id;
                            *next_id += 1;
                            ops.push(OpNode::single(
                                Op::VarGet(vid),
                                id,
                                ValType::Any,
                                TypeMask::ANY,
                            ));
                            return Some(id);
                        }
                    }
                    // Fall back: search by name among target vars is not available here
                    // (no names map), so emit the name as string const.
                    return Some(emit_const_str(ops, module, next_id, name));
                }
                13 => {
                    // List inline [13, name, id] — no scalar meaning; keep name const.
                    let name = inner.get(1).and_then(|v| v.as_str()).unwrap_or("");
                    return Some(emit_const_str(ops, module, next_id, name));
                }
                11 => {
                    // Broadcast inline [11, name, id]
                    let name = inner.get(1).and_then(|v| v.as_str()).unwrap_or("");
                    return Some(emit_const_str(ops, module, next_id, name));
                }
                _ => {
                    if inner.len() >= 2 {
                        return Some(emit_json_literal(ops, module, next_id, &inner[1]));
                    }
                }
            }
        } else if cand.is_number() || cand.is_boolean() {
            return Some(emit_json_literal(ops, module, next_id, cand));
        }
    }
    None
}

fn resolve_or_false(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    key: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
) -> u32 {
    match resolve_value(ops, module, ctx, blocks, block, key, next_id, proc_ctx, 0, registry) {
        Some(v) => emit_cast_bool(ops, next_id, v),
        None => emit_const_bool(ops, next_id, false),
    }
}

#[allow(clippy::too_many_arguments)]
fn resolve_or_default_f64(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    key: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
    default: f64,
) -> u32 {
    match resolve_value(ops, module, ctx, blocks, block, key, next_id, proc_ctx, 0, registry) {
        Some(v) => v,
        None => emit_const_f64(ops, next_id, default),
    }
}

fn resolve_field_const(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    next_id: &mut u32,
    block: &Sb3Block,
    field: &str,
    default: &str,
) -> u32 {
    let v = field_str(block, field, 0).unwrap_or_else(|| default.to_string());
    emit_const_str(ops, module, next_id, &v)
}

#[allow(clippy::too_many_arguments)]
fn resolve_input_or_field_str(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    input_key: &str,
    field_key: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
    default: &str,
) -> u32 {
    if let Some(v) = resolve_value(ops, module, ctx, blocks, block, input_key, next_id, proc_ctx, 0, registry) {
        return v;
    }
    resolve_field_const(ops, module, next_id, block, field_key, default)
}

#[allow(clippy::too_many_arguments)]
fn resolve_or_default_broadcast(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    key: &str,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
) -> u32 {
    if let Some(v) = resolve_value(ops, module, ctx, blocks, block, key, next_id, proc_ctx, 0, registry) {
        return v;
    }
    emit_const_str(ops, module, next_id, "message1")
}

fn resolve_variable_name_const(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    next_id: &mut u32,
    block: &Sb3Block,
    field_key: &str,
) -> u32 {
    let v = field_str(block, field_key, 0)
        .or_else(|| field_id(block, field_key))
        .unwrap_or_else(|| "variable".to_string());
    emit_const_str(ops, module, next_id, &v)
}

#[allow(clippy::too_many_arguments)]
fn try_emit_pen_stmt(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
    src: Option<SourceRef>,
) -> bool {
    let lower = block.opcode.to_lowercase();
    // Normalize: pen_* with any casing.
    let op_opt: Option<HostOp> = match lower.as_str() {
        "pen_clear" => Some(HostOp::PenClear),
        "pen_stamp" => Some(HostOp::PenStamp),
        "pen_pendown" => Some(HostOp::PenDown),
        "pen_penup" => Some(HostOp::PenUp),
        "pen_setpencolortocolor" => Some(HostOp::PenSetColorToColor),
        "pen_changepencolorparamby" => Some(HostOp::PenChangeColorParamBy),
        "pen_setpencolorparamto" => Some(HostOp::PenSetColorParamTo),
        "pen_changepensizeby" => Some(HostOp::PenChangeSizeBy),
        "pen_setpensizeto" => Some(HostOp::PenSetSizeTo),
        "pen_setpenhuetonumber" => Some(HostOp::PenSetHueLegacy),
        "pen_changepenhueby" => Some(HostOp::PenChangeHueLegacy),
        "pen_setpenshadetonumber" => Some(HostOp::PenSetShadeLegacy),
        "pen_changepenshadeby" => Some(HostOp::PenChangeShadeLegacy),
        _ => None,
    };
    let Some(op) = op_opt else {
        return false;
    };
    match op {
        HostOp::PenClear | HostOp::PenStamp | HostOp::PenDown | HostOp::PenUp => {
            emit_host_stmt(ops, next_id, op, vec![], src);
        }
        HostOp::PenSetColorToColor => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "COLOR", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, op, vec![a], src);
        }
        HostOp::PenChangeColorParamBy | HostOp::PenSetColorParamTo => {
            let p = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "COLOR_PARAM", "COLOR_PARAM", next_id, proc_ctx, registry, "color",
            );
            // Some exports use lowercase colorParam key.
            let v_key = if block.inputs.contains_key("VALUE") { "VALUE" } else if block.inputs.contains_key("value") { "value" } else { "VALUE" };
            let v = resolve_or_default_f64(ops, module, ctx, blocks, block, v_key, next_id, proc_ctx, registry, 10.0);
            // If COLOR_PARAM not found, try colorParam variants.
            let p = if block.inputs.contains_key("COLOR_PARAM") || block.fields.contains_key("COLOR_PARAM") {
                p
            } else {
                resolve_input_or_field_str(
                    ops, module, ctx, blocks, block, "colorParam", "colorParam", next_id, proc_ctx, registry, "color",
                )
            };
            emit_host_stmt(ops, next_id, op, vec![p, v], src);
        }
        HostOp::PenChangeSizeBy | HostOp::PenSetSizeTo => {
            let s_key = if block.inputs.contains_key("SIZE") { "SIZE" } else if block.inputs.contains_key("size") { "size" } else { "SIZE" };
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, s_key, next_id, proc_ctx, registry, 1.0);
            emit_host_stmt(ops, next_id, op, vec![a], src);
        }
        _ => {
            // Legacy hue/shade take a single numeric value.
            let v_key = if block.inputs.contains_key("VALUE") { "VALUE" }
            else if block.inputs.contains_key("HUE") { "HUE" }
            else if block.inputs.contains_key("SHADE") { "SHADE" }
            else { "VALUE" };
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, v_key, next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, op, vec![a], src);
        }
    }
    true
}

#[allow(clippy::too_many_arguments)]
fn lower_ext_reporter(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    depth: usize,
    registry: &ExtensionRegistry,
    spec: &crate::ir::ExtBlockSpec,
) -> Option<u32> {
    let mut args = Vec::with_capacity(spec.input_names.len());
    for name in &spec.input_names {
        if let Some(v) = resolve_value(ops, module, ctx, blocks, block, name, next_id, proc_ctx, depth + 1, registry) {
            args.push(v);
        } else {
            args.push(emit_const_str(ops, module, next_id, ""));
        }
    }
    let mut fields = Vec::with_capacity(spec.field_names.len());
    for name in &spec.field_names {
        let v = field_str(block, name, 0).unwrap_or_default();
        let ks = module.intern_string(name);
        let vs = module.intern_string(&v);
        fields.push((ks, vs));
    }
    let opcode_sid = module.intern_string(spec.opcode.clone());
    let id = *next_id;
    *next_id += 1;
    let (ty, mask) = spec.result_type.unwrap_or((ValType::Any, TypeMask::ANY));
    let mut node = OpNode::single(
        Op::ExtCall { opcode: opcode_sid, args, fields },
        id, ty, mask,
    );
    node.effects = spec.effects;
    ops.push(node);
    Some(id)
}

#[allow(clippy::too_many_arguments)]
fn lower_ext_stmt(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
    spec: &crate::ir::ExtBlockSpec,
    src: Option<SourceRef>,
) {
    let mut args = Vec::with_capacity(spec.input_names.len());
    for name in &spec.input_names {
        if let Some(v) = resolve_value(ops, module, ctx, blocks, block, name, next_id, proc_ctx, 0, registry) {
            args.push(v);
        } else {
            args.push(emit_const_str(ops, module, next_id, ""));
        }
    }
    let mut fields = Vec::with_capacity(spec.field_names.len());
    for name in &spec.field_names {
        let v = field_str(block, name, 0).unwrap_or_default();
        let ks = module.intern_string(name);
        let vs = module.intern_string(&v);
        fields.push((ks, vs));
    }
    let opcode_sid = module.intern_string(spec.opcode.clone());
    // Statement with result_type still emits void; reporter results are handled via lower_ext_reporter.
    // If spec declares a result but used as statement, keep void to satisfy statement position.
    let mut node = if spec.result_type.is_some() {
        // Emit with a dropped result to preserve typing? Use void to keep statement clean.
        OpNode::void(Op::ExtCall { opcode: opcode_sid, args, fields })
    } else {
        OpNode::void(Op::ExtCall { opcode: opcode_sid, args, fields })
    };
    node.effects = spec.effects;
    node.source = src;
    ops.push(node);
}

fn emit_unknown_ext_stmt(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
    src: Option<SourceRef>,
) {
    let mut keys: Vec<&String> = block.inputs.keys().collect();
    keys.sort();
    let mut args = Vec::new();
    for k in keys {
        if k == "SUBSTACK" || k == "SUBSTACK2" || k == "custom_block" {
            continue;
        }
        if let Some(v) = resolve_value(ops, module, ctx, blocks, block, k, next_id, proc_ctx, 0, registry) {
            args.push(v);
        }
    }
    let fields = collect_unknown_fields(module, block);
    let opcode_sid = module.intern_string(block.opcode.clone());
    let mut node = OpNode::void(Op::ExtCall { opcode: opcode_sid, args, fields });
    node.effects = EffectMask::ALL;
    node.source = src;
    ops.push(node);
}

// ---------------------------------------------------------------------------
// statement chains
// ---------------------------------------------------------------------------

#[allow(clippy::too_many_arguments)]
fn emit_chain(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    start: Option<String>,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
) {
    let mut cur = start;
    let mut visited = HashSet::new();
    while let Some(bid) = cur {
        if !visited.insert(bid.clone()) {
            break;
        }
        let Some(block) = blocks.get(&bid) else {
            break;
        };
        emit_single(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
        cur = block.next.clone();
    }
}

fn source_ref(target: &str, block: &Sb3Block) -> Option<SourceRef> {
    Some(SourceRef {
        target: target.to_string(),
        block_id: block.id.clone(),
        opcode: block.opcode.clone(),
    })
}

#[allow(clippy::too_many_arguments)]
fn emit_single(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
) {
    let src = source_ref(&ctx.name, block);
    // Registered extensions first.
    if let Some(spec) = registry.get(block.opcode.as_str()).cloned() {
        lower_ext_stmt(ops, module, ctx, blocks, block, next_id, proc_ctx, registry, &spec, src.clone());
        for key in ["SUBSTACK", "SUBSTACK2"] {
            if let Some(sub) = substack_id(block, key) {
                emit_chain(ops, module, ctx, blocks, Some(sub), next_id, proc_ctx, registry);
            }
        }
        return;
    }
    // Pen (case-insensitive, includes legacy hue/shade).
    if block.opcode.to_lowercase().starts_with("pen_") {
        if try_emit_pen_stmt(ops, module, ctx, blocks, block, next_id, proc_ctx, registry, src.clone()) {
            return;
        }
        // pen_menu_* falls through to menu handling via reporter path below.
    }
    match block.opcode.as_str() {
        "data_setvariableto" => {
            let Some(var) = ctx.var_by_field(block, "VARIABLE") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let Some(v) = resolve_value(
                ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, 0, registry,
            ) else {
                return;
            };
            let mut node = OpNode::void(Op::VarSet { var, value: v });
            node.source = src;
            ops.push(node);
        }
        "data_changevariableby" => {
            let Some(var) = ctx.var_by_field(block, "VARIABLE") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let delta = resolve_value(
                ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let cur_id = *next_id;
            *next_id += 1;
            ops.push(
                OpNode::single(Op::VarGet(var), cur_id, ValType::Any, TypeMask::ANY)
                    .with_source(src.clone()),
            );
            let sum = *next_id;
            *next_id += 1;
            ops.push(OpNode::single(
                Op::ScAdd(cur_id, delta),
                sum,
                ValType::Any,
                TypeMask::ANY,
            ));
            let mut node = OpNode::void(Op::VarSet { var, value: sum });
            node.source = src;
            ops.push(node);
        }
        "data_replaceitemoflist" => {
            let Some(list) = ctx.list_by_field(block, "LIST") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let index = resolve_value(
                ops, module, ctx, blocks, block, "INDEX", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 1.0));
            let value = resolve_value(
                ops, module, ctx, blocks, block, "ITEM", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let mut node = OpNode::void(Op::ListReplace { list, index, value });
            node.source = src;
            ops.push(node);
        }
        "data_addtolist" => {
            let Some(list) = ctx.list_by_field(block, "LIST") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let value = resolve_value(
                ops, module, ctx, blocks, block, "ITEM", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let mut node = OpNode::void(Op::ListPush { list, value });
            node.source = src;
            ops.push(node);
        }
        "data_deleteoflist" => {
            let Some(list) = ctx.list_by_field(block, "LIST") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            // Static "all" -> ListDeleteAll.
            if let Some(arr) = input_array(block, "INDEX") {
                if let Some(primary) = arr.get(1) {
                    let mut lit: Option<String> = None;
                    if let Some(s) = primary.as_str() {
                        // Block id or literal? If it's a block id, not static.
                        if !blocks.contains_key(s) && s.eq_ignore_ascii_case("all") {
                            lit = Some(s.to_string());
                        }
                    } else if let Some(inner) = primary.as_array() {
                        if inner.len() >= 2 {
                            if let Some(s) = inner[1].as_str() {
                                if s.eq_ignore_ascii_case("all") {
                                    lit = Some(s.to_string());
                                }
                            }
                        }
                    }
                    if lit.is_some() {
                        let mut node = OpNode::void(Op::ListDeleteAll { list });
                        node.source = src;
                        ops.push(node);
                        return;
                    }
                }
            }
            let index = resolve_value(
                ops, module, ctx, blocks, block, "INDEX", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 1.0));
            let mut node = OpNode::void(Op::ListDelete { list, index });
            node.source = src;
            ops.push(node);
        }
        "data_deletealloflist" => {
            let Some(list) = ctx.list_by_field(block, "LIST") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let mut node = OpNode::void(Op::ListDeleteAll { list });
            node.source = src;
            ops.push(node);
        }
        "control_if" => {
            let cond = resolve_or_false(
                ops,
                module,
                ctx,
                blocks,
                block,
                "CONDITION",
                next_id,
                proc_ctx, registry
            );
            let mut then_ops = Vec::new();
            emit_chain(
                &mut then_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlIf {
                cond,
                then_region: Region {
                    params: Vec::new(),
                    ops: then_ops,
                },
                else_region: None,
            });
            node.source = src;
            ops.push(node);
        }
        "control_if_else" => {
            let cond = resolve_or_false(
                ops,
                module,
                ctx,
                blocks,
                block,
                "CONDITION",
                next_id,
                proc_ctx, registry
            );
            let mut then_ops = Vec::new();
            emit_chain(
                &mut then_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut else_ops = Vec::new();
            emit_chain(
                &mut else_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK2"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlIf {
                cond,
                then_region: Region {
                    params: Vec::new(),
                    ops: then_ops,
                },
                else_region: Some(Region {
                    params: Vec::new(),
                    ops: else_ops,
                }),
            });
            node.source = src;
            ops.push(node);
        }
        "control_repeat" => {
            let count = resolve_value(
                ops, module, ctx, blocks, block, "TIMES", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlRepeat {
                count,
                init_args: Vec::new(),
                body: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_for_each" => {
            let Some(var) = ctx.var_by_field(block, "VARIABLE") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let count = resolve_value(
                ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlForEach {
                var,
                count,
                init_args: Vec::new(),
                body: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_repeat_until" => {
            // repeat until cond  ==  while (!cond) { body }
            let mut cond_ops = Vec::new();
            let c = resolve_or_false(
                &mut cond_ops,
                module,
                ctx,
                blocks,
                block,
                "CONDITION",
                next_id,
                proc_ctx, registry
            );
            let n = *next_id;
            *next_id += 1;
            cond_ops.push(OpNode::single(
                Op::BoolNot(c),
                n,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            cond_ops.push(OpNode::void(Op::CtrlYieldValues(vec![n])));
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlWhile {
                init_args: Vec::new(),
                cond_region: Region {
                    params: Vec::new(),
                    ops: cond_ops,
                },
                body_region: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_while" => {
            let mut cond_ops = Vec::new();
            let c = resolve_or_false(
                &mut cond_ops,
                module,
                ctx,
                blocks,
                block,
                "CONDITION",
                next_id,
                proc_ctx, registry
            );
            cond_ops.push(OpNode::void(Op::CtrlYieldValues(vec![c])));
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlWhile {
                init_args: Vec::new(),
                cond_region: Region {
                    params: Vec::new(),
                    ops: cond_ops,
                },
                body_region: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_forever" => {
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            body_ops.push(OpNode::void(Op::Yield(YieldKind::Loop)));
            let mut node = OpNode::void(Op::CtrlForever {
                init_args: Vec::new(),
                body: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_wait" => {
            // Resolve duration for effects/uses, then yield.
            let _ = resolve_value(
                ops, module, ctx, blocks, block, "DURATION", next_id, proc_ctx, 0, registry,
            );
            let mut node = OpNode::void(Op::Yield(YieldKind::WaitPoll(PollOp::WaitSecs)));
            node.source = src;
            ops.push(node);
        }
        "control_stop" => {
            let opt =
                field_str(block, "STOP_OPTION", 0).unwrap_or_else(|| "this script".to_string());
            let lower = opt.to_lowercase();
            let kind = if lower.contains("other") {
                StopKind::OtherScriptsInSprite
            } else if lower.contains("all") {
                StopKind::All
            } else {
                StopKind::ThisScript
            };
            let mut node = OpNode::void(Op::CtrlStop(kind));
            node.source = src;
            ops.push(node);
        }
        "control_wait_until" => {
            let mut cond_ops = Vec::new();
            let c = resolve_or_false(
                &mut cond_ops,
                module,
                ctx,
                blocks,
                block,
                "CONDITION",
                next_id,
                proc_ctx, registry
            );
            let n = *next_id;
            *next_id += 1;
            cond_ops.push(OpNode::single(
                Op::BoolNot(c),
                n,
                ValType::Bool,
                TypeMask::BOOLEAN,
            ));
            cond_ops.push(OpNode::void(Op::CtrlYieldValues(vec![n])));
            let mut body_ops = Vec::new();
            body_ops.push(OpNode::void(Op::Yield(YieldKind::Loop)));
            let mut node = OpNode::void(Op::CtrlWhile {
                init_args: Vec::new(),
                cond_region: Region {
                    params: Vec::new(),
                    ops: cond_ops,
                },
                body_region: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "control_create_clone_of" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "CLONE_OPTION", "CLONE_OPTION", next_id, proc_ctx, registry, "_myself_",
            );
            emit_host_stmt(ops, next_id, HostOp::ControlCreateCloneOf, vec![a], src);
        }
        "control_delete_this_clone" => {
            let mut node = OpNode::void(Op::CtrlStop(StopKind::DeleteClone));
            node.source = src;
            ops.push(node);
        }
        "control_incr_counter" => {
            emit_host_stmt(ops, next_id, HostOp::ControlIncrCounter, vec![], src);
        }
        "control_clear_counter" => {
            emit_host_stmt(ops, next_id, HostOp::ControlClearCounter, vec![], src);
        }
        "control_for" => {
            let Some(var) = ctx.var_by_field(block, "VARIABLE") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let count = resolve_value(
                ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 0.0));
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                module,
                ctx,
                blocks,
                substack_id(block, "SUBSTACK"),
                next_id,
                proc_ctx, registry
            );
            let mut node = OpNode::void(Op::CtrlForEach {
                var,
                count,
                init_args: Vec::new(),
                body: Region {
                    params: Vec::new(),
                    ops: body_ops,
                },
            });
            node.source = src;
            ops.push(node);
        }
        "event_broadcast" => {
            let a = resolve_or_default_broadcast(ops, module, ctx, blocks, block, "BROADCAST_INPUT", next_id, proc_ctx, registry);
            emit_host_stmt(ops, next_id, HostOp::EventBroadcast, vec![a], src);
        }
        "event_broadcastandwait" => {
            let a = resolve_or_default_broadcast(ops, module, ctx, blocks, block, "BROADCAST_INPUT", next_id, proc_ctx, registry);
            emit_host_stmt(ops, next_id, HostOp::EventBroadcastAndWait, vec![a], src);
        }
        "data_insertatlist" => {
            let Some(list) = ctx.list_by_field(block, "LIST") else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
                return;
            };
            let index = resolve_value(
                ops, module, ctx, blocks, block, "INDEX", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_f64(ops, next_id, 1.0));
            let value = resolve_value(
                ops, module, ctx, blocks, block, "ITEM", next_id, proc_ctx, 0, registry,
            )
            .unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            let mut node = OpNode::void(Op::ListInsert { list, index, value });
            node.source = src;
            ops.push(node);
        }
        "data_showvariable" => {
            let a = resolve_variable_name_const(ops, module, next_id, block, "VARIABLE");
            emit_host_stmt(ops, next_id, HostOp::DataShowVariable, vec![a], src);
        }
        "data_hidevariable" => {
            let a = resolve_variable_name_const(ops, module, next_id, block, "VARIABLE");
            emit_host_stmt(ops, next_id, HostOp::DataHideVariable, vec![a], src);
        }
        "data_showlist" => {
            let a = resolve_variable_name_const(ops, module, next_id, block, "LIST");
            emit_host_stmt(ops, next_id, HostOp::DataShowList, vec![a], src);
        }
        "data_hidelist" => {
            let a = resolve_variable_name_const(ops, module, next_id, block, "LIST");
            emit_host_stmt(ops, next_id, HostOp::DataHideList, vec![a], src);
        }
        // Motion
        "motion_movesteps" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "STEPS", next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, HostOp::MotionMoveSteps, vec![a], src);
        }
        "motion_turnright" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "DEGREES", next_id, proc_ctx, registry, 15.0);
            emit_host_stmt(ops, next_id, HostOp::MotionTurnRight, vec![a], src);
        }
        "motion_turnleft" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "DEGREES", next_id, proc_ctx, registry, 15.0);
            emit_host_stmt(ops, next_id, HostOp::MotionTurnLeft, vec![a], src);
        }
        "motion_goto" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "TO", "TO", next_id, proc_ctx, registry, "_mouse_",
            );
            emit_host_stmt(ops, next_id, HostOp::MotionGoto, vec![a], src);
        }
        "motion_gotoxy" => {
            let x = resolve_or_default_f64(ops, module, ctx, blocks, block, "X", next_id, proc_ctx, registry, 0.0);
            let y = resolve_or_default_f64(ops, module, ctx, blocks, block, "Y", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, HostOp::MotionGotoXY, vec![x, y], src);
        }
        "motion_glideto" => {
            let s = resolve_or_default_f64(ops, module, ctx, blocks, block, "SECS", next_id, proc_ctx, registry, 1.0);
            let to = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "TO", "TO", next_id, proc_ctx, registry, "_mouse_",
            );
            emit_host_stmt(ops, next_id, HostOp::MotionGlideTo, vec![s, to], src);
        }
        "motion_glidesecstoxy" => {
            let s = resolve_or_default_f64(ops, module, ctx, blocks, block, "SECS", next_id, proc_ctx, registry, 1.0);
            let x = resolve_or_default_f64(ops, module, ctx, blocks, block, "X", next_id, proc_ctx, registry, 0.0);
            let y = resolve_or_default_f64(ops, module, ctx, blocks, block, "Y", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, HostOp::MotionGlideSecsToXY, vec![s, x, y], src);
        }
        "motion_pointindirection" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "DIRECTION", next_id, proc_ctx, registry, 90.0);
            emit_host_stmt(ops, next_id, HostOp::MotionPointInDirection, vec![a], src);
        }
        "motion_pointtowards" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "TOWARDS", "TOWARDS", next_id, proc_ctx, registry, "_mouse_",
            );
            emit_host_stmt(ops, next_id, HostOp::MotionPointTowards, vec![a], src);
        }
        "motion_changexby" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "DX", next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, HostOp::MotionChangeXBy, vec![a], src);
        }
        "motion_setx" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "X", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, HostOp::MotionSetX, vec![a], src);
        }
        "motion_changeyby" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "DY", next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, HostOp::MotionChangeYBy, vec![a], src);
        }
        "motion_sety" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "Y", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, HostOp::MotionSetY, vec![a], src);
        }
        "motion_ifonedgebounce" => {
            emit_host_stmt(ops, next_id, HostOp::MotionIfOnEdgeBounce, vec![], src);
        }
        "motion_setrotationstyle" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "STYLE", "STYLE", next_id, proc_ctx, registry, "left-right",
            );
            emit_host_stmt(ops, next_id, HostOp::MotionSetRotationStyle, vec![a], src);
        }
        // Looks
        "looks_sayforsecs" => {
            let m = resolve_value(
                ops, module, ctx, blocks, block, "MESSAGE", next_id, proc_ctx, 0, registry,
            ).unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            let s = resolve_or_default_f64(ops, module, ctx, blocks, block, "SECS", next_id, proc_ctx, registry, 2.0);
            emit_host_stmt(ops, next_id, HostOp::LooksSayForSecs, vec![m, s], src);
        }
        "looks_say" => {
            let m = resolve_value(
                ops, module, ctx, blocks, block, "MESSAGE", next_id, proc_ctx, 0, registry,
            ).unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            emit_host_stmt(ops, next_id, HostOp::LooksSay, vec![m], src);
        }
        "looks_thinkforsecs" => {
            let m = resolve_value(
                ops, module, ctx, blocks, block, "MESSAGE", next_id, proc_ctx, 0, registry,
            ).unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            let s = resolve_or_default_f64(ops, module, ctx, blocks, block, "SECS", next_id, proc_ctx, registry, 2.0);
            emit_host_stmt(ops, next_id, HostOp::LooksThinkForSecs, vec![m, s], src);
        }
        "looks_think" => {
            let m = resolve_value(
                ops, module, ctx, blocks, block, "MESSAGE", next_id, proc_ctx, 0, registry,
            ).unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            emit_host_stmt(ops, next_id, HostOp::LooksThink, vec![m], src);
        }
        "looks_switchcostumeto" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "COSTUME", "COSTUME", next_id, proc_ctx, registry, "costume1",
            );
            emit_host_stmt(ops, next_id, HostOp::LooksSwitchCostumeTo, vec![a], src);
        }
        "looks_nextcostume" => {
            emit_host_stmt(ops, next_id, HostOp::LooksNextCostume, vec![], src);
        }
        "looks_switchbackdropto" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "BACKDROP", "BACKDROP", next_id, proc_ctx, registry, "backdrop1",
            );
            emit_host_stmt(ops, next_id, HostOp::LooksSwitchBackdropTo, vec![a], src);
        }
        "looks_nextbackdrop" => {
            emit_host_stmt(ops, next_id, HostOp::LooksNextBackdrop, vec![], src);
        }
        "looks_switchbackdroptoandwait" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "BACKDROP", "BACKDROP", next_id, proc_ctx, registry, "backdrop1",
            );
            emit_host_stmt(ops, next_id, HostOp::LooksSwitchBackdropToAndWait, vec![a], src);
        }
        "looks_changesizeby" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "CHANGE", next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, HostOp::LooksChangeSizeBy, vec![a], src);
        }
        "looks_setsizeto" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "SIZE", next_id, proc_ctx, registry, 100.0);
            emit_host_stmt(ops, next_id, HostOp::LooksSetSizeTo, vec![a], src);
        }
        "looks_changeeffectby" => {
            let e = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "EFFECT", "EFFECT", next_id, proc_ctx, registry, "color",
            );
            let c = resolve_or_default_f64(ops, module, ctx, blocks, block, "CHANGE", next_id, proc_ctx, registry, 25.0);
            emit_host_stmt(ops, next_id, HostOp::LooksChangeEffectBy, vec![e, c], src);
        }
        "looks_seteffectto" => {
            let e = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "EFFECT", "EFFECT", next_id, proc_ctx, registry, "color",
            );
            let v = resolve_or_default_f64(ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, registry, 0.0);
            emit_host_stmt(ops, next_id, HostOp::LooksSetEffectTo, vec![e, v], src);
        }
        "looks_cleargraphiceffects" => {
            emit_host_stmt(ops, next_id, HostOp::LooksClearGraphicEffects, vec![], src);
        }
        "looks_show" => {
            emit_host_stmt(ops, next_id, HostOp::LooksShow, vec![], src);
        }
        "looks_hide" => {
            emit_host_stmt(ops, next_id, HostOp::LooksHide, vec![], src);
        }
        "looks_gotofrontback" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "FRONT_BACK", "FRONT_BACK", next_id, proc_ctx, registry, "front",
            );
            emit_host_stmt(ops, next_id, HostOp::LooksGotoFrontBack, vec![a], src);
        }
        "looks_goforwardbackwardlayers" => {
            let fb = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "FORWARD_BACKWARD", "FORWARD_BACKWARD", next_id, proc_ctx, registry, "forward",
            );
            let n = resolve_or_default_f64(ops, module, ctx, blocks, block, "NUM", next_id, proc_ctx, registry, 1.0);
            emit_host_stmt(ops, next_id, HostOp::LooksGoForwardBackwardLayers, vec![fb, n], src);
        }
        // Sound
        "sound_play" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "SOUND_MENU", "SOUND_MENU", next_id, proc_ctx, registry, "",
            );
            emit_host_stmt(ops, next_id, HostOp::SoundPlay, vec![a], src);
        }
        "sound_playuntildone" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "SOUND_MENU", "SOUND_MENU", next_id, proc_ctx, registry, "",
            );
            emit_host_stmt(ops, next_id, HostOp::SoundPlayUntilDone, vec![a], src);
        }
        "sound_stopallsounds" => {
            emit_host_stmt(ops, next_id, HostOp::SoundStopAllSounds, vec![], src);
        }
        "sound_changeeffectby" => {
            let e = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "EFFECT", "EFFECT", next_id, proc_ctx, registry, "pitch",
            );
            let v = resolve_or_default_f64(ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, registry, 10.0);
            emit_host_stmt(ops, next_id, HostOp::SoundChangeEffectBy, vec![e, v], src);
        }
        "sound_seteffectto" => {
            let e = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "EFFECT", "EFFECT", next_id, proc_ctx, registry, "pitch",
            );
            let v = resolve_or_default_f64(ops, module, ctx, blocks, block, "VALUE", next_id, proc_ctx, registry, 100.0);
            emit_host_stmt(ops, next_id, HostOp::SoundSetEffectTo, vec![e, v], src);
        }
        "sound_cleareffects" => {
            emit_host_stmt(ops, next_id, HostOp::SoundClearEffects, vec![], src);
        }
        "sound_changevolumeby" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "VOLUME", next_id, proc_ctx, registry, -10.0);
            emit_host_stmt(ops, next_id, HostOp::SoundChangeVolumeBy, vec![a], src);
        }
        "sound_setvolumeto" => {
            let a = resolve_or_default_f64(ops, module, ctx, blocks, block, "VOLUME", next_id, proc_ctx, registry, 100.0);
            emit_host_stmt(ops, next_id, HostOp::SoundSetVolumeTo, vec![a], src);
        }
        // Sensing statements
        "sensing_askandwait" => {
            let q = resolve_value(
                ops, module, ctx, blocks, block, "QUESTION", next_id, proc_ctx, 0, registry,
            ).unwrap_or_else(|| emit_const_str(ops, module, next_id, ""));
            emit_host_stmt(ops, next_id, HostOp::SensingAskAndWait, vec![q], src);
        }
        "sensing_resettimer" => {
            emit_host_stmt(ops, next_id, HostOp::SensingResetTimer, vec![], src);
        }
        "sensing_setdragmode" => {
            let a = resolve_input_or_field_str(
                ops, module, ctx, blocks, block, "DRAG_MODE", "DRAG_MODE", next_id, proc_ctx, registry, "draggable",
            );
            emit_host_stmt(ops, next_id, HostOp::SensingSetDragMode, vec![a], src);
        }
        "procedures_call" => {
            let proccode = block
                .mutation
                .as_ref()
                .and_then(|m| m.proccode.clone())
                .unwrap_or_default();
            if let Some(pid) = ctx.proc_by_code.get(&proccode).copied() {
                let arg_ids = ctx
                    .procs
                    .iter()
                    .find(|p| p.proc_id == pid)
                    .map(|p| p.arg_ids.clone())
                    .unwrap_or_default();
                let mut args = Vec::with_capacity(arg_ids.len());
                for aid in &arg_ids {
                    if let Some(v) =
                        resolve_value(ops, module, ctx, blocks, block, aid, next_id, proc_ctx, 0, registry)
                    {
                        args.push(v);
                    } else {
                        args.push(emit_const_str(ops, module, next_id, ""));
                    }
                }
                let mut node = OpNode::void(Op::CtrlCall { proc_id: pid, args });
                node.source = src;
                ops.push(node);
            } else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
            }
        }
        // Definitions / prototypes never appear inside chains; ignore.
        "procedures_definition" | "procedures_prototype" => {}
        _ => {
            // Reporter used as a statement: evaluate and drop.
            // Try reporter lowering first (covers data_variable etc. used as stack).
            if lower_reporter_for_block(ops, module, ctx, blocks, block, next_id, proc_ctx, 0, registry)
                .is_some()
            {
                if let Some(last) = ops.last_mut() {
                    if last.source.is_none() {
                        last.source = src;
                    }
                }
                // Also drain any substacks so no code is lost for unknown C-blocks.
                for key in ["SUBSTACK", "SUBSTACK2"] {
                    if let Some(sub) = substack_id(block, key) {
                        emit_chain(ops, module, ctx, blocks, Some(sub), next_id, proc_ctx, registry);
                    }
                }
            } else {
                emit_host_fallback(ops, module, ctx, blocks, block, next_id, proc_ctx, registry);
            }
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn emit_host_fallback(
    ops: &mut Vec<OpNode>,
    module: &mut Module,
    ctx: &TargetCtx,
    blocks: &BTreeMap<String, Sb3Block>,
    block: &Sb3Block,
    next_id: &mut u32,
    proc_ctx: Option<&ProcEmitCtx>,
    registry: &ExtensionRegistry,
) {
    // Legacy fallback is now an unknown-extension ExtCall preserving inputs & fields.
    emit_unknown_ext_stmt(ops, module, ctx, blocks, block, next_id, proc_ctx, registry, source_ref(&ctx.name, block));
}

// ---------------------------------------------------------------------------
// yield / recursion analysis
// ---------------------------------------------------------------------------

fn region_has_yield(region: &Region) -> bool {
    for n in &region.ops {
        // Any op whose static effects include MAY_YIELD marks the script/procedure yielding.
        // This covers Op::Yield, yielding HostOps (HostOp::may_yield), and yielding ExtCalls.
        if n.effects.intersects(EffectMask::MAY_YIELD) {
            return true;
        }
        match &n.op {
            Op::Yield(_) => return true,
            Op::Host { op, .. } => {
                if op.may_yield() {
                    return true;
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                if region_has_yield(then_region) {
                    return true;
                }
                if let Some(e) = else_region {
                    if region_has_yield(e) {
                        return true;
                    }
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                if region_has_yield(body) {
                    return true;
                }
            }
            Op::CtrlForEach { body, .. } => {
                if region_has_yield(body) {
                    return true;
                }
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                if region_has_yield(cond_region) || region_has_yield(body_region) {
                    return true;
                }
            }
            _ => {}
        }
    }
    false
}

fn region_calls_proc(region: &Region, pid: u32) -> bool {
    for n in &region.ops {
        match &n.op {
            Op::CtrlCall { proc_id, .. } => {
                if *proc_id == pid {
                    return true;
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                if region_calls_proc(then_region, pid) {
                    return true;
                }
                if let Some(e) = else_region {
                    if region_calls_proc(e, pid) {
                        return true;
                    }
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                if region_calls_proc(body, pid) {
                    return true;
                }
            }
            Op::CtrlForEach { body, .. } => {
                if region_calls_proc(body, pid) {
                    return true;
                }
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                if region_calls_proc(cond_region, pid) || region_calls_proc(body_region, pid) {
                    return true;
                }
            }
            _ => {}
        }
    }
    false
}

// ---------------------------------------------------------------------------
// entry point
// ---------------------------------------------------------------------------

pub fn lower_project(project: &Sb3Project) -> Result<Module> {
    lower_project_with_extensions(project, &ExtensionRegistry::new())
}

pub fn lower_project_with_extensions(
    project: &Sb3Project,
    registry: &ExtensionRegistry,
) -> Result<Module> {
    let mut module = Module::empty(project.name.clone());

    // ---- broadcasts (global) ----
    let mut broadcast_pairs: Vec<(String, String)> = Vec::new();
    for t in &project.targets {
        for (id, name) in &t.broadcasts {
            if !broadcast_pairs.iter().any(|(i, _)| i == id) {
                broadcast_pairs.push((id.clone(), name.clone()));
            }
        }
    }

    // ---- stage globals for cloning ----
    let stage_target = project.targets.iter().find(|t| t.is_stage);
    let stage_vars = stage_target
        .map(|t| t.variables.clone())
        .unwrap_or_default();
    let stage_lists = stage_target.map(|t| t.lists.clone()).unwrap_or_default();

    // Pre-scan hats for undeclared broadcasts (collected in hat_kind).
    // We do a first pass below per-target; keep a shared list.
    let mut extra_broadcasts: Vec<(String, String)> = Vec::new();

    let mut targets_out: Vec<Target> = Vec::new();

    for (ti, starget) in project.targets.iter().enumerate() {
        let kind = if starget.is_stage {
            TargetKind::Stage
        } else {
            TargetKind::Sprite
        };

        // ---- variables: own + cloned stage globals ----
        let mut var_decls: Vec<VarDecl> = Vec::new();
        let mut var_map: HashMap<String, u32> = HashMap::new();
        for v in &starget.variables {
            let id = var_decls.len() as u32;
            var_map.insert(v.id.clone(), id);
            var_decls.push(VarDecl {
                id,
                scratch_id: v.id.clone(),
                name: v.name.clone(),
                scope: if starget.is_stage {
                    VariableScope::Global
                } else {
                    VariableScope::Sprite
                },
                initial_number: json_to_f64(&v.value),
                facts: crate::ir::VarFacts {
                    type_mask: TypeMask::from_f64(json_to_f64(&v.value)),
                    is_cloud: v.is_cloud,
                    ..Default::default()
                },
            });
        }
        if !starget.is_stage {
            for sv in &stage_vars {
                if var_map.contains_key(&sv.id) {
                    continue;
                }
                let id = var_decls.len() as u32;
                var_map.insert(sv.id.clone(), id);
                var_decls.push(VarDecl {
                    id,
                    scratch_id: sv.id.clone(),
                    name: sv.name.clone(),
                    scope: VariableScope::Global,
                    initial_number: json_to_f64(&sv.value),
                    facts: crate::ir::VarFacts {
                        type_mask: TypeMask::from_f64(json_to_f64(&sv.value)),
                        is_cloud: sv.is_cloud,
                        ..Default::default()
                    },
                });
            }
        }

        let mut list_decls: Vec<ListDecl> = Vec::new();
        let mut list_map: HashMap<String, u32> = HashMap::new();
        for l in &starget.lists {
            let id = list_decls.len() as u32;
            list_map.insert(l.id.clone(), id);
            list_decls.push(ListDecl {
                id,
                scratch_id: l.id.clone(),
                name: l.name.clone(),
                scope: if starget.is_stage {
                    VariableScope::Global
                } else {
                    VariableScope::Sprite
                },
                initial_numbers: l.values.iter().map(json_to_f64).collect(),
                facts: crate::ir::ListFacts {
                    elem_mask: TypeMask::ANY,
                    ..Default::default()
                },
            });
        }
        if !starget.is_stage {
            for sl in &stage_lists {
                if list_map.contains_key(&sl.id) {
                    continue;
                }
                let id = list_decls.len() as u32;
                list_map.insert(sl.id.clone(), id);
                list_decls.push(ListDecl {
                    id,
                    scratch_id: sl.id.clone(),
                    name: sl.name.clone(),
                    scope: VariableScope::Global,
                    initial_numbers: sl.values.iter().map(json_to_f64).collect(),
                    facts: crate::ir::ListFacts {
                        elem_mask: TypeMask::ANY,
                        ..Default::default()
                    },
                });
            }
        }

        // ---- procedures: collect definitions ----
        let mut procs: Vec<ProcInfo> = Vec::new();
        let mut proc_by_code: HashMap<String, u32> = HashMap::new();
        for (bid, b) in &starget.blocks {
            if b.opcode != "procedures_definition" {
                continue;
            }
            let proto_id = substack_id(b, "custom_block").or_else(|| {
                // custom_block is stored in inputs.custom_block = [1, protoId]
                input_array(b, "custom_block")
                    .and_then(|arr| arr.get(1).and_then(|v| v.as_str()).map(str::to_string))
            });
            let Some(pid) = proto_id else { continue };
            let Some(proto) = starget.blocks.get(&pid) else {
                continue;
            };
            let proccode = proto
                .mutation
                .as_ref()
                .and_then(|m| m.proccode.clone())
                .unwrap_or_else(|| format!("proc_{bid}"));
            let warp = proto.mutation.as_ref().map(|m| m.warp).unwrap_or(false);
            let arg_ids = proto
                .mutation
                .as_ref()
                .map(|m| m.argument_ids.clone())
                .unwrap_or_default();
            let arg_names = proto
                .mutation
                .as_ref()
                .map(|m| m.argument_names.clone())
                .unwrap_or_default();
            let proc_id = procs.len() as u32;
            // Keep first definition per proccode.
            if proc_by_code.contains_key(&proccode) {
                continue;
            }
            let proccode_sid = module.intern_string(proccode.clone());
            proc_by_code.insert(proccode.clone(), proc_id);
            procs.push(ProcInfo {
                proc_id,
                proccode,
                proccode_sid,
                warp,
                arg_ids,
                arg_names,
                def_block_id: bid.clone(),
                body_start: b.next.clone(),
            });
        }

        let ctx = TargetCtx {
            name: starget.name.clone(),
            var_map,
            list_map,
            procs,
            proc_by_code,
        };

        // ---- lower procedures ----
        let mut procedures_out: Vec<Procedure> = Vec::new();
        for pi in 0..ctx.procs.len() {
            let (proccode_sid, warp, arg_ids, arg_names, body_start, proc_id) = {
                let p = &ctx.procs[pi];
                (
                    p.proccode_sid,
                    p.warp,
                    p.arg_ids.clone(),
                    p.arg_names.clone(),
                    p.body_start.clone(),
                    p.proc_id,
                )
            };
            let mut next_id: u32 = 0;
            let mut params = Vec::new();
            let mut by_arg_id = HashMap::new();
            let mut by_arg_name = HashMap::new();
            for (i, aid) in arg_ids.iter().enumerate() {
                let vid = next_id;
                next_id += 1;
                params.push(BlockParam {
                    id: vid,
                    ty: ValType::Any,
                    mask: TypeMask::ANY,
                });
                by_arg_id.insert(aid.clone(), vid);
                if let Some(nm) = arg_names.get(i) {
                    by_arg_name.insert(nm.clone(), vid);
                }
            }
            // Also map names that appear without ids (defensive).
            for nm in &arg_names {
                if !by_arg_name.contains_key(nm) {
                    // map to first unmapped param? skip.
                }
            }
            let proc_ctx = ProcEmitCtx {
                params: params.iter().map(|p| p.id).collect(),
                by_arg_id,
                by_arg_name,
            };
            let mut body_ops = Vec::new();
            emit_chain(
                &mut body_ops,
                &mut module,
                &ctx,
                &starget.blocks,
                body_start,
                &mut next_id,
                Some(&proc_ctx),
                registry,
            );
            let body = Region {
                params: Vec::new(),
                ops: body_ops,
            };
            let may_yield = region_has_yield(&body);
            let is_recursive = region_calls_proc(&body, proc_id);
            let effects = region_effects(&body);
            // params field uses BlockParam list; keep mask ANY.
            let _ = proc_ctx.params;
            procedures_out.push(Procedure {
                id: proc_id,
                proccode: proccode_sid,
                warp,
                may_yield,
                is_recursive,
                params,
                return_type: None,
                effects,
                body,
            });
        }

        // ---- lower scripts ----
        let mut scripts_out: Vec<Script> = Vec::new();
        let def_ids: HashSet<String> = ctx.procs.iter().map(|p| p.def_block_id.clone()).collect();
        // Collect prototype ids to skip.
        let mut proto_ids: HashSet<String> = HashSet::new();
        for b in starget.blocks.values() {
            if b.opcode == "procedures_definition" {
                if let Some(arr) = b.inputs.get("custom_block").and_then(|v| v.as_array()) {
                    if let Some(s) = arr.get(1).and_then(|v| v.as_str()) {
                        proto_ids.insert(s.to_string());
                    }
                }
            }
        }

        // Deterministic order: sorted block ids.
        let mut top_ids: Vec<String> = starget
            .blocks
            .iter()
            .filter(|(_, b)| b.top_level || b.parent.is_none())
            .map(|(k, _)| k.clone())
            .collect();
        top_ids.sort();

        for tid in top_ids {
            let Some(blk) = starget.blocks.get(&tid) else {
                continue;
            };
            if blk.opcode == "procedures_definition" || blk.opcode == "procedures_prototype" {
                continue;
            }
            if def_ids.contains(&tid) || proto_ids.contains(&tid) {
                continue;
            }
            // Only start chains at hats or at statement stacks.
            // Skip pure reporter blocks floating at top level.
            let is_hat = is_hat_opcode(&blk.opcode);
            let is_reporter = is_menu_opcode(&blk.opcode)
                || matches!(
                    blk.opcode.as_str(),
                    "procedures_call"
                        | "operator_add"
                        | "operator_subtract"
                        | "operator_multiply"
                        | "operator_divide"
                        | "operator_mod"
                        | "operator_round"
                        | "operator_mathop"
                        | "operator_equals"
                        | "operator_lt"
                        | "operator_gt"
                        | "operator_and"
                        | "operator_or"
                        | "operator_not"
                        | "operator_join"
                        | "operator_random"
                        | "operator_letter_of"
                        | "operator_length"
                        | "operator_contains"
                        | "data_itemoflist"
                        | "data_lengthoflist"
                        | "data_variable"
                        | "data_itemnumoflist"
                        | "data_listcontainsitem"
                        | "data_listcontents"
                        | "motion_xposition"
                        | "motion_yposition"
                        | "motion_direction"
                        | "looks_costumenumbername"
                        | "looks_backdropnumbername"
                        | "looks_size"
                        | "sound_volume"
                        | "control_get_counter"
                        | "sensing_touchingobject"
                        | "sensing_touchingcolor"
                        | "sensing_coloristouchingcolor"
                        | "sensing_distanceto"
                        | "sensing_answer"
                        | "sensing_keypressed"
                        | "sensing_mousedown"
                        | "sensing_mousex"
                        | "sensing_mousey"
                        | "sensing_loudness"
                        | "sensing_loud"
                        | "sensing_timer"
                        | "sensing_of"
                        | "sensing_current"
                        | "sensing_dayssince2000"
                        | "sensing_username"
                        | "argument_reporter_string_number"
                        | "argument_reporter_boolean"
                )
                || registry.get(&blk.opcode).is_some();
            let is_stmt_start = !is_hat && !is_reporter;
            // procedures_call IS a valid statement start.
            let is_call = blk.opcode == "procedures_call";
            if !is_hat && !is_stmt_start && !is_call {
                // Unknown top-level reporter: skip.
                if !is_hat {
                    // Still allow unknown *statement-like* opcodes: they fall into
                    // is_stmt_start=false only for known reporters. For anything else
                    // (e.g. motion_*, looks_*) is_stmt_start is true. Good.
                    continue;
                }
            }

            let hat = if is_hat {
                hat_kind(&mut module, blk, &mut extra_broadcasts)
            } else {
                HatKind::Unknown(blk.opcode.clone())
            };
            // Merge newly found broadcasts.
            for (bid, name) in extra_broadcasts.drain(..) {
                if !broadcast_pairs.iter().any(|(i, _)| i == &bid) {
                    broadcast_pairs.push((bid, name));
                }
            }

            let mut next_id: u32 = 0;
            let mut body_ops = Vec::new();
            if is_hat {
                emit_chain(
                    &mut body_ops,
                    &mut module,
                    &ctx,
                    &starget.blocks,
                    blk.next.clone(),
                    &mut next_id,
                    None, registry,
                );
            } else {
                emit_chain(
                    &mut body_ops,
                    &mut module,
                    &ctx,
                    &starget.blocks,
                    Some(tid.clone()),
                    &mut next_id,
                    None, registry,
                );
            }
            let body = Region {
                params: Vec::new(),
                ops: body_ops,
            };
            let may_yield = region_has_yield(&body);
            let script_id = scripts_out.len() as u32;
            let edge_activated = matches!(hat, HatKind::WhenGreaterThan(_));
            scripts_out.push(Script {
                id: script_id,
                hat,
                restart_existing: true,
                edge_activated,
                single_spawn: false,
                warp: false,
                may_yield,
                body,
                source: Some(SourceRef {
                    target: starget.name.clone(),
                    block_id: blk.id.clone(),
                    opcode: blk.opcode.clone(),
                }),
            });
        }

        targets_out.push(Target {
            id: ti as u32,
            kind,
            name: starget.name.clone(),
            variables: var_decls,
            lists: list_decls,
            procedures: procedures_out,
            scripts: scripts_out,
        });
    }

    // ---- broadcasts decls ----
    let mut broadcasts_out = Vec::new();
    for (i, (_, name)) in broadcast_pairs.iter().enumerate() {
        let sid = module.intern_string(name.clone());
        broadcasts_out.push(BroadcastDecl {
            id: i as u32,
            name: sid,
        });
    }
    module.broadcasts = broadcasts_out;

    module.targets = targets_out;
    module.scratch_meta = Some(ScratchMetadata {
        monitors: project.monitors.clone(),
        extensions: project.extensions.clone(),
        meta: project.meta.clone(),
    });

    // Ensure EffectMask import is used even when empty; recompute proc effects
    // already done above.
    let _ = EffectMask::PURE;

    Ok(module)
}

// ---------------------------------------------------------------------------
// unit tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{ExtBlockSpec, ValueId, verify_module};
    use crate::parser::{Sb3List, Sb3Project, Sb3Target, Sb3Variable};
    use serde_json::json;

    fn inp(s: &str) -> JsonValue {
        json!([1, s])
    }

    fn num_in(n: f64) -> JsonValue {
        json!([1, n.to_string()])
    }

    fn fields(pairs: &[(&str, &str, &str)]) -> BTreeMap<String, Vec<JsonValue>> {
        pairs
            .iter()
            .map(|(k, d, i)| {
                (
                    k.to_string(),
                    vec![JsonValue::from(*d), JsonValue::from(*i)],
                )
            })
            .collect()
    }

    fn inputs(pairs: &[(&str, JsonValue)]) -> BTreeMap<String, JsonValue> {
        pairs
            .iter()
            .map(|(k, v)| (k.to_string(), v.clone()))
            .collect()
    }

    struct B {
        id: &'static str,
        op: &'static str,
        ins: Vec<(&'static str, JsonValue)>,
        flds: Vec<(&'static str, &'static str, &'static str)>,
        next: Option<&'static str>,
        top: bool,
        parent: Option<&'static str>,
    }

    fn stmt(id: &'static str, op: &'static str, next: Option<&'static str>) -> B {
        B {
            id,
            op,
            ins: vec![],
            flds: vec![],
            next,
            top: false,
            parent: Some("hat"),
        }
    }

    fn project(
        blocks: Vec<B>,
        vars: Vec<(&str, &str)>,
        lists: Vec<(&str, &str)>,
        hat_op: &str,
        hat_fields: Vec<(&'static str, &'static str, &'static str)>,
        hat_next: Option<&'static str>,
    ) -> Sb3Project {
        let mut map = BTreeMap::new();
        map.insert(
            "hat".to_string(),
            Sb3Block {
                id: "hat".to_string(),
                opcode: hat_op.to_string(),
                next: hat_next.map(str::to_string),
                parent: None,
                inputs: BTreeMap::new(),
                fields: fields(&hat_fields),
                top_level: true,
                mutation: None,
            },
        );
        for b in blocks {
            map.insert(
                b.id.to_string(),
                Sb3Block {
                    id: b.id.to_string(),
                    opcode: b.op.to_string(),
                    next: b.next.map(str::to_string),
                    parent: b.parent.map(str::to_string),
                    inputs: inputs(&b.ins),
                    fields: fields(&b.flds),
                    top_level: b.top,
                    mutation: None,
                },
            );
        }
        Sb3Project {
            name: "test".to_string(),
            targets: vec![Sb3Target {
                is_stage: true,
                name: "Stage".to_string(),
                variables: vars
                    .iter()
                    .map(|(id, name)| Sb3Variable {
                        id: id.to_string(),
                        name: name.to_string(),
                        value: json!(0),
                        is_cloud: false,
                    })
                    .collect(),
                lists: lists
                    .iter()
                    .map(|(id, name)| Sb3List {
                        id: id.to_string(),
                        name: name.to_string(),
                        values: vec![],
                    })
                    .collect(),
                broadcasts: BTreeMap::new(),
                blocks: map,
            }],
            monitors: vec![],
            extensions: vec![],
            meta: JsonValue::Null,
        }
    }

    fn script_ops(module: &Module, idx: usize) -> Vec<Op> {
        let mut out = Vec::new();
        let region = &module.targets[0].scripts[idx].body;
        collect_ops(region, &mut out);
        out
    }

    fn collect_ops(region: &Region, out: &mut Vec<Op>) {
        for n in &region.ops {
            out.push(n.op.clone());
            match &n.op {
                Op::CtrlIf {
                    then_region,
                    else_region,
                    ..
                } => {
                    collect_ops(then_region, out);
                    if let Some(e) = else_region {
                        collect_ops(e, out);
                    }
                }
                Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                    collect_ops(body, out)
                }
                Op::CtrlForEach { body, .. } => collect_ops(body, out),
                Op::CtrlWhile {
                    cond_region,
                    body_region,
                    ..
                } => {
                    collect_ops(cond_region, out);
                    collect_ops(body_region, out);
                }
                _ => {}
            }
        }
    }

    fn has_host(ops: &[Op], want: HostOp) -> bool {
        ops.iter().any(|o| matches!(o, Op::Host { op, .. } if *op == want))
    }

    fn const_f64_of(module: &Module, idx: usize, id: ValueId) -> Option<f64> {
        for n in &module.targets[0].scripts[idx].body.ops {
            if let Op::ConstF64(v) = n.op {
                if n.results.first().map(|r| r.id) == Some(id) {
                    return Some(v);
                }
            }
        }
        None
    }

    #[test]
    fn motion_lowering() {
        let p = project(
            vec![
                B { id: "m1", op: "motion_movesteps", ins: vec![("STEPS", num_in(10.0))], flds: vec![], next: Some("m2"), top: false, parent: Some("hat") },
                B { id: "m2", op: "motion_turnright", ins: vec![("DEGREES", num_in(15.0))], flds: vec![], next: Some("m3"), top: false, parent: Some("m1") },
                B { id: "m3", op: "motion_turnleft", ins: vec![("DEGREES", num_in(15.0))], flds: vec![], next: Some("m4"), top: false, parent: Some("m2") },
                B { id: "m4", op: "motion_goto", ins: vec![("TO", inp("_mouse_"))], flds: vec![], next: Some("m5"), top: false, parent: Some("m3") },
                B { id: "m5", op: "motion_gotoxy", ins: vec![("X", num_in(1.0)), ("Y", num_in(2.0))], flds: vec![], next: Some("m6"), top: false, parent: Some("m4") },
                B { id: "m6", op: "motion_glideto", ins: vec![("SECS", num_in(1.0)), ("TO", inp("_mouse_"))], flds: vec![], next: Some("m7"), top: false, parent: Some("m5") },
                B { id: "m7", op: "motion_glidesecstoxy", ins: vec![("SECS", num_in(1.0)), ("X", num_in(0.0)), ("Y", num_in(0.0))], flds: vec![], next: Some("m8"), top: false, parent: Some("m6") },
                B { id: "m8", op: "motion_pointindirection", ins: vec![("DIRECTION", num_in(90.0))], flds: vec![], next: Some("m9"), top: false, parent: Some("m7") },
                B { id: "m9", op: "motion_pointtowards", ins: vec![("TOWARDS", inp("_mouse_"))], flds: vec![], next: Some("m10"), top: false, parent: Some("m8") },
                B { id: "m10", op: "motion_changexby", ins: vec![("DX", num_in(10.0))], flds: vec![], next: Some("m11"), top: false, parent: Some("m9") },
                B { id: "m11", op: "motion_setx", ins: vec![("X", num_in(0.0))], flds: vec![], next: Some("m12"), top: false, parent: Some("m10") },
                B { id: "m12", op: "motion_changeyby", ins: vec![("DY", num_in(10.0))], flds: vec![], next: Some("m13"), top: false, parent: Some("m11") },
                B { id: "m13", op: "motion_sety", ins: vec![("Y", num_in(0.0))], flds: vec![], next: Some("m14"), top: false, parent: Some("m12") },
                B { id: "m14", op: "motion_ifonedgebounce", ins: vec![], flds: vec![], next: Some("m15"), top: false, parent: Some("m13") },
                B { id: "m15", op: "motion_setrotationstyle", ins: vec![], flds: vec![("STYLE", "left-right", "")], next: Some("m16"), top: false, parent: Some("m14") },
                B { id: "m16", op: "looks_say", ins: vec![("MESSAGE", inp("rx"))], flds: vec![], next: None, top: false, parent: Some("m15") },
                B { id: "rx", op: "motion_xposition", ins: vec![], flds: vec![], next: None, top: false, parent: Some("m16") },
                B { id: "ry", op: "motion_yposition", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "rd", op: "motion_direction", ins: vec![], flds: vec![], next: None, top: false, parent: None },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("m1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        for want in [
            HostOp::MotionMoveSteps,
            HostOp::MotionTurnRight,
            HostOp::MotionTurnLeft,
            HostOp::MotionGoto,
            HostOp::MotionGotoXY,
            HostOp::MotionGlideTo,
            HostOp::MotionGlideSecsToXY,
            HostOp::MotionPointInDirection,
            HostOp::MotionPointTowards,
            HostOp::MotionChangeXBy,
            HostOp::MotionSetX,
            HostOp::MotionChangeYBy,
            HostOp::MotionSetY,
            HostOp::MotionIfOnEdgeBounce,
            HostOp::MotionSetRotationStyle,
            HostOp::MotionXPosition,
            HostOp::LooksSay,
        ] {
            assert!(has_host(&ops, want), "missing {want:?}");
        }
        // Floating reporters must not create extra scripts.
        assert_eq!(m.targets[0].scripts.len(), 1);
        // Glide yields.
        assert!(m.targets[0].scripts[0].may_yield);
    }

    #[test]
    fn looks_sound_lowering() {
        let p = project(
            vec![
                B { id: "l1", op: "looks_say", ins: vec![("MESSAGE", inp("hi"))], flds: vec![], next: Some("l2"), top: false, parent: Some("hat") },
                B { id: "l2", op: "looks_sayforsecs", ins: vec![("MESSAGE", inp("hi")), ("SECS", num_in(2.0))], flds: vec![], next: Some("l3"), top: false, parent: Some("l1") },
                B { id: "l3", op: "looks_think", ins: vec![("MESSAGE", inp("hmm"))], flds: vec![], next: Some("l4"), top: false, parent: Some("l2") },
                B { id: "l4", op: "looks_thinkforsecs", ins: vec![("MESSAGE", inp("hmm")), ("SECS", num_in(1.0))], flds: vec![], next: Some("l5"), top: false, parent: Some("l3") },
                B { id: "l5", op: "looks_switchcostumeto", ins: vec![("COSTUME", inp("c1"))], flds: vec![], next: Some("l6"), top: false, parent: Some("l4") },
                B { id: "l6", op: "looks_nextcostume", ins: vec![], flds: vec![], next: Some("l7"), top: false, parent: Some("l5") },
                B { id: "l7", op: "looks_switchbackdropto", ins: vec![("BACKDROP", inp("b1"))], flds: vec![], next: Some("l8"), top: false, parent: Some("l6") },
                B { id: "l8", op: "looks_switchbackdroptoandwait", ins: vec![("BACKDROP", inp("b1"))], flds: vec![], next: Some("l9"), top: false, parent: Some("l7") },
                B { id: "l9", op: "looks_nextbackdrop", ins: vec![], flds: vec![], next: Some("l10"), top: false, parent: Some("l8") },
                B { id: "l10", op: "looks_changesizeby", ins: vec![("CHANGE", num_in(10.0))], flds: vec![], next: Some("l11"), top: false, parent: Some("l9") },
                B { id: "l11", op: "looks_setsizeto", ins: vec![("SIZE", num_in(100.0))], flds: vec![], next: Some("l12"), top: false, parent: Some("l10") },
                B { id: "l12", op: "looks_changeeffectby", ins: vec![("CHANGE", num_in(25.0))], flds: vec![("EFFECT", "color", "")], next: Some("l13"), top: false, parent: Some("l11") },
                B { id: "l13", op: "looks_seteffectto", ins: vec![("VALUE", num_in(50.0))], flds: vec![("EFFECT", "ghost", "")], next: Some("l14"), top: false, parent: Some("l12") },
                B { id: "l14", op: "looks_cleargraphiceffects", ins: vec![], flds: vec![], next: Some("l15"), top: false, parent: Some("l13") },
                B { id: "l15", op: "looks_show", ins: vec![], flds: vec![], next: Some("l16"), top: false, parent: Some("l14") },
                B { id: "l16", op: "looks_hide", ins: vec![], flds: vec![], next: Some("l17"), top: false, parent: Some("l15") },
                B { id: "l17", op: "looks_gotofrontback", ins: vec![], flds: vec![("FRONT_BACK", "front", "")], next: Some("l18"), top: false, parent: Some("l16") },
                B { id: "l18", op: "looks_goforwardbackwardlayers", ins: vec![("NUM", num_in(1.0))], flds: vec![("FORWARD_BACKWARD", "forward", "")], next: Some("s1"), top: false, parent: Some("l17") },
                B { id: "s1", op: "sound_play", ins: vec![("SOUND_MENU", inp("pop"))], flds: vec![], next: Some("s2"), top: false, parent: Some("l18") },
                B { id: "s2", op: "sound_playuntildone", ins: vec![("SOUND_MENU", inp("pop"))], flds: vec![], next: Some("s3"), top: false, parent: Some("s1") },
                B { id: "s3", op: "sound_stopallsounds", ins: vec![], flds: vec![], next: Some("s4"), top: false, parent: Some("s2") },
                B { id: "s4", op: "sound_changeeffectby", ins: vec![("VALUE", num_in(10.0))], flds: vec![("EFFECT", "pitch", "")], next: Some("s5"), top: false, parent: Some("s3") },
                B { id: "s5", op: "sound_seteffectto", ins: vec![("VALUE", num_in(10.0))], flds: vec![("EFFECT", "pan", "")], next: Some("s6"), top: false, parent: Some("s4") },
                B { id: "s6", op: "sound_cleareffects", ins: vec![], flds: vec![], next: Some("s7"), top: false, parent: Some("s5") },
                B { id: "s7", op: "sound_changevolumeby", ins: vec![("VOLUME", num_in(-10.0))], flds: vec![], next: Some("s8"), top: false, parent: Some("s6") },
                B { id: "s8", op: "sound_setvolumeto", ins: vec![("VOLUME", num_in(100.0))], flds: vec![], next: Some("s9"), top: false, parent: Some("s7") },
                B { id: "s9", op: "looks_say", ins: vec![("MESSAGE", inp("rc"))], flds: vec![], next: None, top: false, parent: Some("s8") },
                B { id: "rc", op: "looks_costumenumbername", ins: vec![], flds: vec![("NUMBER_NAME", "number", "")], next: None, top: false, parent: Some("s9") },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("l1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        for want in [
            HostOp::LooksSay,
            HostOp::LooksSayForSecs,
            HostOp::LooksThink,
            HostOp::LooksThinkForSecs,
            HostOp::LooksSwitchCostumeTo,
            HostOp::LooksNextCostume,
            HostOp::LooksSwitchBackdropTo,
            HostOp::LooksSwitchBackdropToAndWait,
            HostOp::LooksNextBackdrop,
            HostOp::LooksChangeSizeBy,
            HostOp::LooksSetSizeTo,
            HostOp::LooksChangeEffectBy,
            HostOp::LooksSetEffectTo,
            HostOp::LooksClearGraphicEffects,
            HostOp::LooksShow,
            HostOp::LooksHide,
            HostOp::LooksGotoFrontBack,
            HostOp::LooksGoForwardBackwardLayers,
            HostOp::LooksCostumeNumberName,
            HostOp::SoundPlay,
            HostOp::SoundPlayUntilDone,
            HostOp::SoundStopAllSounds,
            HostOp::SoundChangeEffectBy,
            HostOp::SoundSetEffectTo,
            HostOp::SoundClearEffects,
            HostOp::SoundChangeVolumeBy,
            HostOp::SoundSetVolumeTo,
        ] {
            assert!(has_host(&ops, want), "missing {want:?}");
        }
        assert!(m.targets[0].scripts[0].may_yield);
    }

    #[test]
    fn pen_lowering() {
        let p = project(
            vec![
                B { id: "p1", op: "pen_clear", ins: vec![], flds: vec![], next: Some("p2"), top: false, parent: Some("hat") },
                B { id: "p2", op: "pen_stamp", ins: vec![], flds: vec![], next: Some("p3"), top: false, parent: Some("p1") },
                B { id: "p3", op: "pen_penDown", ins: vec![], flds: vec![], next: Some("p4"), top: false, parent: Some("p2") },
                B { id: "p4", op: "pen_setPenColorToColor", ins: vec![("COLOR", num_in(0.0))], flds: vec![], next: Some("p5"), top: false, parent: Some("p3") },
                B { id: "p5", op: "pen_changePenColorParamBy", ins: vec![("VALUE", num_in(10.0))], flds: vec![("COLOR_PARAM", "color", "")], next: Some("p6"), top: false, parent: Some("p4") },
                B { id: "p6", op: "pen_setPenColorParamTo", ins: vec![("VALUE", num_in(50.0))], flds: vec![("COLOR_PARAM", "saturation", "")], next: Some("p7"), top: false, parent: Some("p5") },
                B { id: "p7", op: "pen_changePenSizeBy", ins: vec![("SIZE", num_in(1.0))], flds: vec![], next: Some("p8"), top: false, parent: Some("p6") },
                B { id: "p8", op: "pen_setPenSizeTo", ins: vec![("SIZE", num_in(1.0))], flds: vec![], next: Some("p9"), top: false, parent: Some("p7") },
                B { id: "p9", op: "pen_setPenHueToNumber", ins: vec![("HUE", num_in(10.0))], flds: vec![], next: Some("p10"), top: false, parent: Some("p8") },
                B { id: "p10", op: "pen_changePenShadeBy", ins: vec![("SHADE", num_in(10.0))], flds: vec![], next: Some("p11"), top: false, parent: Some("p9") },
                B { id: "p11", op: "pen_penUp", ins: vec![], flds: vec![], next: None, top: false, parent: Some("p10") },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("p1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        for want in [
            HostOp::PenClear,
            HostOp::PenStamp,
            HostOp::PenDown,
            HostOp::PenUp,
            HostOp::PenSetColorToColor,
            HostOp::PenChangeColorParamBy,
            HostOp::PenSetColorParamTo,
            HostOp::PenChangeSizeBy,
            HostOp::PenSetSizeTo,
            HostOp::PenSetHueLegacy,
            HostOp::PenChangeShadeLegacy,
        ] {
            assert!(has_host(&ops, want), "missing {want:?}");
        }
    }

    #[test]
    fn sensing_lowering() {
        let p = project(
            vec![
                B { id: "q1", op: "sensing_askandwait", ins: vec![("QUESTION", inp("name?"))], flds: vec![], next: Some("q2"), top: false, parent: Some("hat") },
                B { id: "q2", op: "sensing_resettimer", ins: vec![], flds: vec![], next: Some("q3"), top: false, parent: Some("q1") },
                B { id: "q3", op: "sensing_setdragmode", ins: vec![], flds: vec![("DRAG_MODE", "draggable", "")], next: Some("q4"), top: false, parent: Some("q2") },
                B { id: "q4", op: "looks_say", ins: vec![("MESSAGE", inp("r1"))], flds: vec![], next: None, top: false, parent: Some("q3") },
                B { id: "r1", op: "sensing_touchingobject", ins: vec![("TOUCHINGOBJECTMENU", inp("_mouse_"))], flds: vec![], next: None, top: false, parent: Some("q4") },
                B { id: "r2", op: "sensing_touchingcolor", ins: vec![("COLOR", num_in(0.0))], flds: vec![], next: None, top: false, parent: None },
                B { id: "r3", op: "sensing_coloristouchingcolor", ins: vec![("COLOR", num_in(0.0)), ("COLOR2", num_in(0.0))], flds: vec![], next: None, top: false, parent: None },
                B { id: "r4", op: "sensing_distanceto", ins: vec![("DISTANCETOMENU", inp("_mouse_"))], flds: vec![], next: None, top: false, parent: None },
                B { id: "r5", op: "sensing_answer", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r6", op: "sensing_keypressed", ins: vec![("KEY_OPTION", inp("space"))], flds: vec![], next: None, top: false, parent: None },
                B { id: "r7", op: "sensing_mousedown", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r8", op: "sensing_mousex", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r9", op: "sensing_mousey", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r10", op: "sensing_loudness", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r11", op: "sensing_loud", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r12", op: "sensing_timer", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r13", op: "sensing_of", ins: vec![("OBJECT", inp("_stage_"))], flds: vec![("PROPERTY", "x position", "")], next: None, top: false, parent: None },
                B { id: "r14", op: "sensing_current", ins: vec![("CURRENTMENU", inp("YEAR"))], flds: vec![], next: None, top: false, parent: None },
                B { id: "r15", op: "sensing_dayssince2000", ins: vec![], flds: vec![], next: None, top: false, parent: None },
                B { id: "r16", op: "sensing_username", ins: vec![], flds: vec![], next: None, top: false, parent: None },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("q1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        for want in [
            HostOp::SensingAskAndWait,
            HostOp::SensingResetTimer,
            HostOp::SensingSetDragMode,
            HostOp::SensingTouchingObject,
        ] {
            assert!(has_host(&ops, want), "missing {want:?}");
        }
        // Ask-and-wait yields, so the script must be marked accordingly.
        assert!(m.targets[0].scripts[0].may_yield);
        // All other sensing reporters are covered via direct unit checks below
        // using the lookups that only run when referenced; reference each one.
        let mut refd = project(
            vec![
                B { id: "q1", op: "sensing_askandwait", ins: vec![("QUESTION", inp("name?"))], flds: vec![], next: None, top: false, parent: Some("hat") },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("q1"),
        );
        // Attach every sensing reporter as MESSAGE of its own say block.
        let reporters = [
            "sensing_touchingcolor",
            "sensing_coloristouchingcolor",
            "sensing_distanceto",
            "sensing_answer",
            "sensing_keypressed",
            "sensing_mousedown",
            "sensing_mousex",
            "sensing_mousey",
            "sensing_loudness",
            "sensing_loud",
            "sensing_timer",
            "sensing_of",
            "sensing_current",
            "sensing_dayssince2000",
            "sensing_username",
        ];
        {
            let t = &mut refd.targets[0];
            let mut prev = "q1".to_string();
            for (i, op) in reporters.iter().enumerate() {
                let sid = format!("s{i}");
                let rid = format!("r{i}");
                t.blocks.insert(
                    sid.clone(),
                    Sb3Block {
                        id: sid.clone(),
                        opcode: "looks_say".to_string(),
                        next: None,
                        parent: Some(prev.clone()),
                        inputs: inputs(&[("MESSAGE", inp(&rid))]),
                        fields: BTreeMap::new(),
                        top_level: false,
                        mutation: None,
                    },
                );
                let mut ins = BTreeMap::new();
                let mut flds = BTreeMap::new();
                match *op {
                    "sensing_touchingcolor" | "sensing_coloristouchingcolor" => {
                        ins.insert("COLOR".to_string(), num_in(0.0));
                        ins.insert("COLOR2".to_string(), num_in(0.0));
                    }
                    "sensing_distanceto" => {
                        ins.insert("DISTANCETOMENU".to_string(), inp("_mouse_"));
                    }
                    "sensing_keypressed" => {
                        ins.insert("KEY_OPTION".to_string(), inp("space"));
                    }
                    "sensing_of" => {
                        ins.insert("OBJECT".to_string(), inp("_stage_"));
                        flds.insert(
                            "PROPERTY".to_string(),
                            vec![JsonValue::from("x position"), JsonValue::from("")],
                        );
                    }
                    "sensing_current" => {
                        ins.insert("CURRENTMENU".to_string(), inp("YEAR"));
                    }
                    _ => {}
                }
                t.blocks.insert(
                    rid.clone(),
                    Sb3Block {
                        id: rid.clone(),
                        opcode: op.to_string(),
                        next: None,
                        parent: Some(sid.clone()),
                        inputs: ins,
                        fields: flds,
                        top_level: false,
                        mutation: None,
                    },
                );
                if let Some(prev_b) = t.blocks.get_mut(&prev) {
                    prev_b.next = Some(sid.clone());
                }
                prev = sid;
            }
        }
        let m2 = lower_project(&refd).unwrap();
        verify_module(&m2).unwrap();
        let ops2 = script_ops(&m2, 0);
        for want in [
            HostOp::SensingTouchingColor,
            HostOp::SensingColorIsTouchingColor,
            HostOp::SensingDistanceTo,
            HostOp::SensingAnswer,
            HostOp::SensingKeyPressed,
            HostOp::SensingMouseDown,
            HostOp::SensingMouseX,
            HostOp::SensingMouseY,
            HostOp::SensingLoudness,
            HostOp::SensingLoud,
            HostOp::SensingTimer,
            HostOp::SensingOf,
            HostOp::SensingCurrent,
            HostOp::SensingDaysSince2000,
            HostOp::SensingUsername,
        ] {
            assert!(has_host(&ops2, want), "missing {want:?}");
        }
    }

    #[test]
    fn list_lowering() {
        let p = project(
            vec![
                B { id: "d1", op: "data_addtolist", ins: vec![("ITEM", inp("a"))], flds: vec![("LIST", "my list", "list1")], next: Some("d2"), top: false, parent: Some("hat") },
                B { id: "d2", op: "data_insertatlist", ins: vec![("INDEX", num_in(1.0)), ("ITEM", inp("b"))], flds: vec![("LIST", "my list", "list1")], next: Some("d3"), top: false, parent: Some("d1") },
                B { id: "d3", op: "data_replaceitemoflist", ins: vec![("INDEX", num_in(1.0)), ("ITEM", inp("c"))], flds: vec![("LIST", "my list", "list1")], next: Some("d4"), top: false, parent: Some("d2") },
                B { id: "d4", op: "data_deleteoflist", ins: vec![("INDEX", num_in(1.0))], flds: vec![("LIST", "my list", "list1")], next: Some("d5"), top: false, parent: Some("d3") },
                B { id: "d5", op: "data_deletealloflist", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: Some("d6"), top: false, parent: Some("d4") },
                B { id: "d6", op: "data_setvariableto", ins: vec![("VALUE", inp("g1"))], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d7"), top: false, parent: Some("d5") },
                B { id: "d7", op: "data_changevariableby", ins: vec![("VALUE", inp("g2"))], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d8"), top: false, parent: Some("d6") },
                B { id: "d8", op: "data_showvariable", ins: vec![], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d9"), top: false, parent: Some("d7") },
                B { id: "d9", op: "data_hidevariable", ins: vec![], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d10"), top: false, parent: Some("d8") },
                B { id: "d10", op: "data_showlist", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: Some("d11"), top: false, parent: Some("d9") },
                B { id: "d11", op: "data_hidelist", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d10") },
                B { id: "g1", op: "data_itemoflist", ins: vec![("INDEX", num_in(1.0))], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d6") },
                B { id: "g2", op: "data_itemnumoflist", ins: vec![("ITEM", inp("a"))], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d7") },
                B { id: "g3", op: "data_lengthoflist", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: None },
                B { id: "g4", op: "data_listcontainsitem", ins: vec![("ITEM", inp("a"))], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: None },
                B { id: "g5", op: "data_listcontents", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: None },
            ],
            vec![("var1", "my variable")],
            vec![("list1", "my list")],
            "event_whenflagclicked",
            vec![],
            Some("d1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        assert!(ops.iter().any(|o| matches!(o, Op::ListPush { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListInsert { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListReplace { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListDelete { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListDeleteAll { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListGet { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::ListIndexOf { .. })));
        assert!(ops.iter().any(|o| matches!(o, Op::VarSet { .. })));
        assert!(has_host(&ops, HostOp::DataShowVariable));
        assert!(has_host(&ops, HostOp::DataHideVariable));
        assert!(has_host(&ops, HostOp::DataShowList));
        assert!(has_host(&ops, HostOp::DataHideList));
        // Pure list reporters only lower when referenced; check one directly
        // via a second project that references them.
        let mut p2 = project(
            vec![
                B { id: "d1", op: "data_setvariableto", ins: vec![("VALUE", inp("g3"))], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d2"), top: false, parent: Some("hat") },
                B { id: "d2", op: "data_setvariableto", ins: vec![("VALUE", inp("g4"))], flds: vec![("VARIABLE", "my variable", "var1")], next: Some("d3"), top: false, parent: Some("d1") },
                B { id: "d3", op: "looks_say", ins: vec![("MESSAGE", inp("g5"))], flds: vec![], next: None, top: false, parent: Some("d2") },
                B { id: "g3", op: "data_lengthoflist", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d1") },
                B { id: "g4", op: "data_listcontainsitem", ins: vec![("ITEM", inp("a"))], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d2") },
                B { id: "g5", op: "data_listcontents", ins: vec![], flds: vec![("LIST", "my list", "list1")], next: None, top: false, parent: Some("d3") },
            ],
            vec![("var1", "my variable")],
            vec![("list1", "my list")],
            "event_whenflagclicked",
            vec![],
            Some("d1"),
        );
        let _ = &mut p2;
        let m2 = lower_project(&p2).unwrap();
        verify_module(&m2).unwrap();
        let ops2 = script_ops(&m2, 0);
        assert!(ops2.iter().any(|o| matches!(o, Op::ListLen(_))));
        assert!(ops2.iter().any(|o| matches!(o, Op::ListContains { .. })));
        assert!(ops2.iter().any(|o| matches!(o, Op::ListContents(_))));
    }

    #[test]
    fn string_math_lowering() {
        let variants = [
            ("abs", Op::F64Abs(0)),
            ("floor", Op::F64Floor(0)),
            ("ceiling", Op::F64Ceil(0)),
            ("sqrt", Op::F64Sqrt(0)),
            ("sin", Op::F64Sin(0)),
            ("cos", Op::F64Cos(0)),
            ("tan", Op::F64Tan(0)),
            ("asin", Op::F64Asin(0)),
            ("acos", Op::F64Acos(0)),
            ("atan", Op::F64Atan(0)),
            ("ln", Op::F64Ln(0)),
            ("log", Op::F64Log10(0)),
            ("e ^", Op::F64Exp(0)),
            ("10 ^", Op::F64Pow10(0)),
        ];
        let mut blocks: Vec<B> = Vec::new();
        let mut prev = "hat".to_string();
        let mut first: Option<&'static str> = None;
        // Leak boxed ids for 'static refs.
        let mut ids: Vec<String> = Vec::new();
        for (i, (_name, _)) in variants.iter().enumerate() {
            ids.push(format!("say{i}"));
            ids.push(format!("mm{i}"));
        }
        let id = |n: usize| -> &'static str {
            let s: &'static str = Box::leak(ids[n].clone().into_boxed_str());
            s
        };
        for (i, (name, _)) in variants.iter().enumerate() {
            let sid = id(2 * i);
            let mid = id(2 * i + 1);
            if first.is_none() {
                first = Some(sid);
            }
            blocks.push(B {
                id: sid,
                op: "looks_say",
                ins: vec![("MESSAGE", inp(mid))],
                flds: vec![],
                next: None,
                top: false,
                parent: Some(Box::leak(prev.clone().into_boxed_str())),
            });
            blocks.push(B {
                id: mid,
                op: "operator_mathop",
                ins: vec![("NUM", num_in(4.0))],
                flds: vec![("OPERATOR", name, "")],
                next: None,
                top: false,
                parent: Some(sid),
            });
            prev = sid.to_string();
        }
        // Wire the say chain.
        for i in 0..variants.len() {
            let sid = id(2 * i);
            let next = if i + 1 < variants.len() {
                Some(id(2 * (i + 1)))
            } else {
                Some("say_rnd")
            };
            let b = blocks.iter_mut().find(|b| b.id == sid).unwrap();
            b.next = next;
        }
        blocks.push(B {
            id: "say_rnd",
            op: "looks_say",
            ins: vec![("MESSAGE", inp("rnd"))],
            flds: vec![],
            next: Some("say_join"),
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "say_join",
            op: "looks_say",
            ins: vec![("MESSAGE", inp("join"))],
            flds: vec![],
            next: Some("say_letter"),
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "say_letter",
            op: "looks_say",
            ins: vec![("MESSAGE", inp("letter"))],
            flds: vec![],
            next: Some("say_len"),
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "say_len",
            op: "looks_say",
            ins: vec![("MESSAGE", inp("len"))],
            flds: vec![],
            next: Some("say_cont"),
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "say_cont",
            op: "looks_say",
            ins: vec![("MESSAGE", inp("cont"))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "rnd",
            op: "operator_random",
            ins: vec![("FROM", num_in(1.0)), ("TO", num_in(10.0))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "join",
            op: "operator_join",
            ins: vec![("STRING1", inp("a")), ("STRING2", inp("b"))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "letter",
            op: "operator_letter_of",
            ins: vec![("LETTER", num_in(1.0)), ("STRING", inp("abc"))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "len",
            op: "operator_length",
            ins: vec![("STRING", inp("abc"))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        blocks.push(B {
            id: "cont",
            op: "operator_contains",
            ins: vec![("STRING1", inp("abc")), ("STRING2", inp("b"))],
            flds: vec![],
            next: None,
            top: false,
            parent: None,
        });
        let p = project(
            blocks,
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            first,
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        for (_, want) in &variants {
            let name = format!("{want:?}").split('(').next().unwrap().to_string();
            assert!(
                ops.iter().any(|o| format!("{o:?}").starts_with(&name)),
                "missing {name}"
            );
        }
        assert!(ops.iter().any(|o| matches!(o, Op::ScRandom(..))));
    }

    #[test]
    fn extension_registry_lowering() {
        let mut reg = ExtensionRegistry::new();
        reg.register(ExtBlockSpec {
            opcode: "music_playNoteForBeats".to_string(),
            input_names: vec!["BEATS".to_string(), "NOTE".to_string()],
            field_names: vec![],
            result_type: None,
            effects: EffectMask::WRITES_HOST | EffectMask::MAY_YIELD,
        });
        reg.register(ExtBlockSpec {
            opcode: "tw_getLastKeyPressed".to_string(),
            input_names: vec![],
            field_names: vec![],
            result_type: Some((ValType::Str, TypeMask::STRING)),
            effects: EffectMask::READS_HOST,
        });
        let p = project(
            vec![
                B { id: "e1", op: "music_playNoteForBeats", ins: vec![("BEATS", num_in(0.5)), ("NOTE", num_in(60.0))], flds: vec![], next: Some("e2"), top: false, parent: Some("hat") },
                B { id: "e2", op: "looks_say", ins: vec![("MESSAGE", inp("ek"))], flds: vec![], next: Some("e3"), top: false, parent: Some("e1") },
                B { id: "e3", op: "foo_unknownBlock", ins: vec![("FOO", num_in(3.0))], flds: vec![("BAR", "baz", "")], next: None, top: false, parent: Some("e2") },
                B { id: "ek", op: "tw_getLastKeyPressed", ins: vec![], flds: vec![], next: None, top: false, parent: Some("e2") },
            ],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("e1"),
        );
        let m = lower_project_with_extensions(&p, &reg).unwrap();
        verify_module(&m).unwrap();
        let body = &m.targets[0].scripts[0].body;
        // Custom statement: ordered args (BEATS then NOTE), custom effects.
        let stmt = body
            .ops
            .iter()
            .find(|n| matches!(&n.op, Op::ExtCall { opcode, .. } if m.string(*opcode) == "music_playNoteForBeats"))
            .expect("ext stmt");
        assert!(stmt.effects.contains(EffectMask::MAY_YIELD));
        if let Op::ExtCall { args, .. } = &stmt.op {
            assert_eq!(args.len(), 2);
            assert_eq!(const_f64_of(&m, 0, args[0]), Some(0.5));
            assert_eq!(const_f64_of(&m, 0, args[1]), Some(60.0));
        } else {
            unreachable!();
        }
        // Custom reporter: declared result type + effects.
        let rep = body
            .ops
            .iter()
            .find(|n| matches!(&n.op, Op::ExtCall { opcode, .. } if m.string(*opcode) == "tw_getLastKeyPressed"))
            .expect("ext reporter");
        assert_eq!(rep.effects, EffectMask::READS_HOST);
        assert_eq!(rep.results.len(), 1);
        assert_eq!(rep.results[0].ty, ValType::Str);
        // Unknown opcode: ExtCall preserving inputs & fields with ALL effects.
        let unk = body
            .ops
            .iter()
            .find(|n| matches!(&n.op, Op::ExtCall { opcode, .. } if m.string(*opcode) == "foo_unknownBlock"))
            .expect("unknown ext");
        assert_eq!(unk.effects, EffectMask::ALL);
        if let Op::ExtCall { args, fields, .. } = &unk.op {
            assert_eq!(args.len(), 1);
            assert_eq!(fields.len(), 1);
            assert_eq!(m.string(fields[0].0), "BAR");
            assert_eq!(m.string(fields[0].1), "baz");
        } else {
            unreachable!();
        }
        // MAY_YIELD from the extension propagates to the script.
        assert!(m.targets[0].scripts[0].may_yield);
    }

    #[test]
    fn control_event_lowering() {
        let p = project(
            vec![
                B { id: "c1", op: "control_wait_until", ins: vec![("CONDITION", inp("k1"))], flds: vec![], next: Some("c2"), top: false, parent: Some("hat") },
                B { id: "c2", op: "control_create_clone_of", ins: vec![("CLONE_OPTION", inp("_myself_"))], flds: vec![], next: Some("c3"), top: false, parent: Some("c1") },
                B { id: "c3", op: "control_incr_counter", ins: vec![], flds: vec![], next: Some("c4"), top: false, parent: Some("c2") },
                B { id: "c4", op: "control_clear_counter", ins: vec![], flds: vec![], next: Some("c5"), top: false, parent: Some("c3") },
                B { id: "c5", op: "control_for", ins: vec![("VALUE", num_in(4.0))], flds: vec![("VARIABLE", "i", "vari")], next: Some("c6"), top: false, parent: Some("c4") },
                B { id: "c6", op: "event_broadcast", ins: vec![("BROADCAST_INPUT", inp("go"))], flds: vec![], next: Some("c7"), top: false, parent: Some("c5") },
                B { id: "c7", op: "event_broadcastandwait", ins: vec![("BROADCAST_INPUT", inp("go"))], flds: vec![], next: Some("c8"), top: false, parent: Some("c6") },
                B { id: "c8", op: "control_delete_this_clone", ins: vec![], flds: vec![], next: None, top: false, parent: Some("c7") },
                B { id: "k1", op: "sensing_mousedown", ins: vec![], flds: vec![], next: None, top: false, parent: Some("c1") },
            ],
            vec![("vari", "i")],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("c1"),
        );
        let m = lower_project(&p).unwrap();
        verify_module(&m).unwrap();
        let ops = script_ops(&m, 0);
        assert!(ops.iter().any(|o| matches!(o, Op::CtrlWhile { .. })));
        assert!(has_host(&ops, HostOp::ControlCreateCloneOf));
        assert!(has_host(&ops, HostOp::ControlIncrCounter));
        assert!(has_host(&ops, HostOp::ControlClearCounter));
        assert!(ops.iter().any(|o| matches!(o, Op::CtrlForEach { .. })));
        assert!(has_host(&ops, HostOp::EventBroadcast));
        assert!(has_host(&ops, HostOp::EventBroadcastAndWait));
        assert!(ops.iter().any(|o| matches!(o, Op::CtrlStop(StopKind::DeleteClone))));
        assert!(m.targets[0].scripts[0].may_yield);

        // event_whengreaterthan hat: WhenGreaterThan + edge_activated.
        let p2 = project(
            vec![stmt("s1", "motion_movesteps", None)],
            vec![],
            vec![],
            "event_whengreaterthan",
            vec![("WHENGREATERTHANMENU", "TIMER", "")],
            Some("s1"),
        );
        // Fix parent of s1 (stmt() defaults to hat, which exists here).
        let m2 = lower_project(&p2).unwrap();
        verify_module(&m2).unwrap();
        assert!(matches!(
            m2.targets[0].scripts[0].hat,
            HatKind::WhenGreaterThan(_)
        ));
        assert!(m2.targets[0].scripts[0].edge_activated);
    }

    #[test]
    fn may_yield_propagation() {
        // Pure script: no yield.
        let pure = project(
            vec![stmt("s1", "looks_show", None)],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("s1"),
        );
        let m = lower_project(&pure).unwrap();
        verify_module(&m).unwrap();
        assert!(!m.targets[0].scripts[0].may_yield);

        // control_wait yields.
        let wait = project(
            vec![B { id: "s1", op: "control_wait", ins: vec![("DURATION", num_in(1.0))], flds: vec![], next: None, top: false, parent: Some("hat") }],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("s1"),
        );
        let m = lower_project(&wait).unwrap();
        verify_module(&m).unwrap();
        assert!(m.targets[0].scripts[0].may_yield);

        // Yielding host op (glide) propagates may_yield.
        let glide = project(
            vec![B { id: "s1", op: "motion_glidesecstoxy", ins: vec![("SECS", num_in(1.0)), ("X", num_in(0.0)), ("Y", num_in(0.0))], flds: vec![], next: None, top: false, parent: Some("hat") }],
            vec![],
            vec![],
            "event_whenflagclicked",
            vec![],
            Some("s1"),
        );
        let m = lower_project(&glide).unwrap();
        verify_module(&m).unwrap();
        assert!(m.targets[0].scripts[0].may_yield);
    }
}
