use std::collections::{HashMap, HashSet};

use thiserror::Error;

use crate::ir::model::{BlockParam, Module, Op, OpNode, OpResult, Region, ValueId};
use crate::ir::types::ValType;

#[derive(Debug, Error)]
pub enum VerifyError {
    #[error("unsupported schema_version {0} (expected 2)")]
    UnsupportedVersion(u32),
    #[error("duplicate SSA value definition %{0}")]
    DuplicateValue(ValueId),
    #[error("use of undefined SSA value %{0}")]
    UndefinedValue(ValueId),
    #[error("type mismatch for %{value}: expected {expected}, got {actual}")]
    TypeMismatch {
        value: ValueId,
        expected: ValType,
        actual: ValType,
    },
    #[error("invalid var id @{0}")]
    InvalidVar(u32),
    #[error("invalid list id @{0}")]
    InvalidList(u32),
    #[error("invalid string id #{0}")]
    InvalidString(u32),
    #[error("control flow arity mismatch: {0}")]
    ArityMismatch(String),
    #[error("yield op found inside non-yielding script/procedure")]
    UnexpectedYield,
}

struct ScopeCtx<'a> {
    module: &'a Module,
    var_count: usize,
    list_count: usize,
    allow_yield: bool,
    defined: HashMap<ValueId, ValType>,
    all_defs: HashSet<ValueId>,
}

impl<'a> ScopeCtx<'a> {
    fn define(&mut self, id: ValueId, ty: ValType) -> Result<(), VerifyError> {
        if !self.all_defs.insert(id) {
            return Err(VerifyError::DuplicateValue(id));
        }
        self.defined.insert(id, ty);
        Ok(())
    }

    fn require(&self, id: ValueId) -> Result<ValType, VerifyError> {
        self.defined
            .get(&id)
            .copied()
            .ok_or(VerifyError::UndefinedValue(id))
    }

    fn require_type(&self, id: ValueId, expected: ValType) -> Result<(), VerifyError> {
        let actual = self.require(id)?;
        if actual != expected {
            return Err(VerifyError::TypeMismatch {
                value: id,
                expected,
                actual,
            });
        }
        Ok(())
    }

    fn check_var(&self, var: u32) -> Result<(), VerifyError> {
        if (var as usize) >= self.var_count {
            return Err(VerifyError::InvalidVar(var));
        }
        Ok(())
    }

    fn check_list(&self, list: u32) -> Result<(), VerifyError> {
        if (list as usize) >= self.list_count {
            return Err(VerifyError::InvalidList(list));
        }
        Ok(())
    }

    fn check_str(&self, s: u32) -> Result<(), VerifyError> {
        if (s as usize) >= self.module.strings.len() {
            return Err(VerifyError::InvalidString(s));
        }
        Ok(())
    }
}

pub fn verify_module(module: &Module) -> Result<(), VerifyError> {
    if module.schema_version != 2 {
        return Err(VerifyError::UnsupportedVersion(module.schema_version));
    }
    for target in &module.targets {
        for proc_decl in &target.procedures {
            if (proc_decl.proccode as usize) >= module.strings.len() {
                return Err(VerifyError::InvalidString(proc_decl.proccode));
            }
            let mut ctx = ScopeCtx {
                module,
                var_count: target.variables.len(),
                list_count: target.lists.len(),
                allow_yield: proc_decl.may_yield,
                defined: HashMap::new(),
                all_defs: HashSet::new(),
            };
            for p in &proc_decl.params {
                ctx.define(p.id, p.ty)?;
            }
            verify_region(&mut ctx, &proc_decl.body, None)?;
        }
        for script in &target.scripts {
            let mut ctx = ScopeCtx {
                module,
                var_count: target.variables.len(),
                list_count: target.lists.len(),
                allow_yield: script.may_yield,
                defined: HashMap::new(),
                all_defs: HashSet::new(),
            };
            verify_region(&mut ctx, &script.body, None)?;
        }
    }
    Ok(())
}

fn verify_region(
    ctx: &mut ScopeCtx<'_>,
    region: &Region,
    expected_terminator_types: Option<&[ValType]>,
) -> Result<(), VerifyError> {
    let saved_defined = ctx.defined.clone();
    for p in &region.params {
        ctx.define(p.id, p.ty)?;
    }

    for node in &region.ops {
        verify_op(ctx, node)?;
    }

    if let Some(expected) = expected_terminator_types {
        if let Some(last) = region.ops.last() {
            match &last.op {
                Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => {
                    if vals.len() != expected.len() {
                        return Err(VerifyError::ArityMismatch(format!(
                            "terminator yielded {} values, expected {}",
                            vals.len(),
                            expected.len()
                        )));
                    }
                    for (v, &exp_ty) in vals.iter().zip(expected.iter()) {
                        ctx.require_type(*v, exp_ty)?;
                    }
                }
                _ => {
                    if !expected.is_empty() {
                        return Err(VerifyError::ArityMismatch(format!(
                            "region missing terminator for {} expected values",
                            expected.len()
                        )));
                    }
                }
            }
        } else if !expected.is_empty() {
            return Err(VerifyError::ArityMismatch(format!(
                "empty region cannot produce {} values",
                expected.len()
            )));
        }
    }

    ctx.defined = saved_defined;
    Ok(())
}

fn verify_op(ctx: &mut ScopeCtx<'_>, node: &OpNode) -> Result<(), VerifyError> {
    match &node.op {
        Op::ConstF64(_) => check_single_result(node, ValType::F64)?,
        Op::ConstI64(_) => check_single_result(node, ValType::I64)?,
        Op::ConstBool(_) => check_single_result(node, ValType::Bool)?,
        Op::ConstStr(s) => {
            ctx.check_str(*s)?;
            check_single_result(node, ValType::Str)?;
        }
        Op::CastToNum(v) | Op::CastToNumOrNan(v) => {
            ctx.require(*v)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::CastToBool(v) => {
            ctx.require(*v)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::CastToStr(v) => {
            ctx.require(*v)?;
            check_single_result(node, ValType::Str)?;
        }
        Op::CastBox(v) => {
            ctx.require(*v)?;
            check_single_result(node, ValType::Any)?;
        }
        Op::ScAdd(a, b)
        | Op::ScSub(a, b)
        | Op::ScMul(a, b)
        | Op::ScDiv(a, b)
        | Op::ScMod(a, b)
        | Op::ScJoin(a, b)
        | Op::ScLetterOf(a, b) => {
            ctx.require(*a)?;
            ctx.require(*b)?;
            check_single_result(node, ValType::Any)?;
        }
        Op::ScStrLen(a) => {
            ctx.require(*a)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::ScRandom(a, b) => {
            ctx.require(*a)?;
            ctx.require(*b)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::ScEq(a, b) | Op::ScLt(a, b) | Op::ScGt(a, b) | Op::ScStrContains(a, b) => {
            ctx.require(*a)?;
            ctx.require(*b)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::F64Add(a, b)
        | Op::F64Sub(a, b)
        | Op::F64Mul(a, b)
        | Op::F64Div(a, b)
        | Op::F64Mod(a, b) => {
            ctx.require_type(*a, ValType::F64)?;
            ctx.require_type(*b, ValType::F64)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::F64Neg(a)
        | Op::F64Abs(a)
        | Op::F64Floor(a)
        | Op::F64Ceil(a)
        | Op::F64Round(a)
        | Op::F64Sqrt(a)
        | Op::F64Sin(a)
        | Op::F64Cos(a)
        | Op::F64Tan(a)
        | Op::F64Asin(a)
        | Op::F64Acos(a)
        | Op::F64Atan(a)
        | Op::F64Ln(a)
        | Op::F64Log10(a)
        | Op::F64Exp(a)
        | Op::F64Pow10(a) => {
            ctx.require_type(*a, ValType::F64)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::F64Eq(a, b) | Op::F64Lt(a, b) | Op::F64Gt(a, b) => {
            ctx.require_type(*a, ValType::F64)?;
            ctx.require_type(*b, ValType::F64)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::I64Add(a, b) | Op::I64Sub(a, b) | Op::I64Mul(a, b) => {
            ctx.require_type(*a, ValType::I64)?;
            ctx.require_type(*b, ValType::I64)?;
            check_single_result(node, ValType::I64)?;
        }
        Op::I64Eq(a, b) | Op::I64Lt(a, b) | Op::I64Gt(a, b) => {
            ctx.require_type(*a, ValType::I64)?;
            ctx.require_type(*b, ValType::I64)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::I64ToF64(a) => {
            ctx.require_type(*a, ValType::I64)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::F64ToI64(a) => {
            ctx.require_type(*a, ValType::F64)?;
            check_single_result(node, ValType::I64)?;
        }
        Op::BoolNot(a) => {
            ctx.require_type(*a, ValType::Bool)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::BoolAnd(a, b) | Op::BoolOr(a, b) => {
            ctx.require_type(*a, ValType::Bool)?;
            ctx.require_type(*b, ValType::Bool)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::VarGet(v) => {
            ctx.check_var(*v)?;
            check_single_result(node, ValType::Any)?;
        }
        Op::VarSet { var, value } => {
            ctx.check_var(*var)?;
            ctx.require(*value)?;
        }
        Op::VarGetF64(v) => {
            ctx.check_var(*v)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::VarSetF64 { var, value } => {
            ctx.check_var(*var)?;
            ctx.require_type(*value, ValType::F64)?;
        }
        Op::ListGet { list, index } => {
            ctx.check_list(*list)?;
            ctx.require(*index)?;
            check_single_result(node, ValType::Any)?;
        }
        Op::ListGetF64 { list, index } => {
            ctx.check_list(*list)?;
            ctx.require_type(*index, ValType::I64)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::ListReplace { list, index, value } => {
            ctx.check_list(*list)?;
            ctx.require(*index)?;
            ctx.require(*value)?;
        }
        Op::ListReplaceF64 { list, index, value } => {
            ctx.check_list(*list)?;
            ctx.require_type(*index, ValType::I64)?;
            ctx.require_type(*value, ValType::F64)?;
        }
        Op::ListPush { list, value } => {
            ctx.check_list(*list)?;
            ctx.require(*value)?;
        }
        Op::ListInsert { list, index, value } => {
            ctx.check_list(*list)?;
            ctx.require(*index)?;
            ctx.require(*value)?;
        }
        Op::ListDelete { list, index } => {
            ctx.check_list(*list)?;
            ctx.require(*index)?;
        }
        Op::ListDeleteAll { list } => {
            ctx.check_list(*list)?;
        }
        Op::ListLen(list) => {
            ctx.check_list(*list)?;
            check_single_result(node, ValType::I64)?;
        }
        Op::ListIndexOf { list, item } => {
            ctx.check_list(*list)?;
            ctx.require(*item)?;
            check_single_result(node, ValType::F64)?;
        }
        Op::ListContains { list, item } => {
            ctx.check_list(*list)?;
            ctx.require(*item)?;
            check_single_result(node, ValType::Bool)?;
        }
        Op::ListContents(list) => {
            ctx.check_list(*list)?;
            check_single_result(node, ValType::Str)?;
        }
        Op::ListZip {
            dst, lhs, rhs, len, ..
        } => {
            ctx.check_list(*dst)?;
            ctx.check_list(*lhs)?;
            ctx.check_list(*rhs)?;
            ctx.require_type(*len, ValType::I64)?;
        }
        Op::ListMapScalar {
            dst,
            src,
            scalar,
            len,
            ..
        } => {
            ctx.check_list(*dst)?;
            ctx.check_list(*src)?;
            ctx.require_type(*scalar, ValType::F64)?;
            ctx.require_type(*len, ValType::I64)?;
        }
        Op::CtrlIf {
            cond,
            then_region,
            else_region,
        } => {
            ctx.require_type(*cond, ValType::Bool)?;
            let res_types: Vec<ValType> = node.results.iter().map(|r| r.ty).collect();
            verify_region(ctx, then_region, Some(&res_types))?;
            if let Some(er) = else_region {
                verify_region(ctx, er, Some(&res_types))?;
            } else if !res_types.is_empty() {
                return Err(VerifyError::ArityMismatch(
                    "ctrl.if with results requires else_region".to_string(),
                ));
            }
        }
        Op::CtrlRepeat {
            count,
            init_args,
            body,
        } => {
            ctx.require(*count)?;
            verify_loop_region(ctx, init_args, body, &node.results)?;
        }
        Op::CtrlForEach {
            var,
            count,
            init_args,
            body,
        } => {
            ctx.check_var(*var)?;
            ctx.require(*count)?;
            verify_loop_region(ctx, init_args, body, &node.results)?;
        }
        Op::CtrlWhile {
            init_args,
            cond_region,
            body_region,
        } => {
            verify_init_args(ctx, init_args, &cond_region.params)?;
            verify_region(ctx, cond_region, Some(&[ValType::Bool]))?;
            verify_loop_region(ctx, init_args, body_region, &node.results)?;
        }
        Op::CtrlForever { init_args, body } => {
            verify_init_args(ctx, init_args, &body.params)?;
            let param_types: Vec<ValType> = body.params.iter().map(|p| p.ty).collect();
            verify_region(ctx, body, Some(&param_types))?;
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => {
            for v in vals {
                ctx.require(*v)?;
            }
        }
        Op::CtrlCall { args, .. } => {
            for a in args {
                ctx.require(*a)?;
            }
        }
        Op::CtrlReturn(val) => {
            if let Some(v) = val {
                ctx.require(*v)?;
            }
        }
        Op::CtrlStop(_) => {}
        Op::Yield(_) => {
            if !ctx.allow_yield {
                return Err(VerifyError::UnexpectedYield);
            }
        }
        Op::Host { op, args } => {
            if op.may_yield() && !ctx.allow_yield {
                return Err(VerifyError::UnexpectedYield);
            }
            for a in args {
                ctx.require(*a)?;
            }
            if let Some((expected_ty, _)) = op.result_type() {
                check_single_result(node, expected_ty)?;
            }
        }
        Op::ExtCall {
            opcode,
            args,
            fields,
        } => {
            ctx.check_str(*opcode)?;
            for a in args {
                ctx.require(*a)?;
            }
            for (k, v) in fields {
                ctx.check_str(*k)?;
                ctx.check_str(*v)?;
            }
        }
        Op::HostCall { name, args } => {
            ctx.check_str(*name)?;
            for a in args {
                ctx.require(*a)?;
            }
        }
    }

    for res in &node.results {
        ctx.define(res.id, res.ty)?;
    }
    Ok(())
}

fn check_single_result(node: &OpNode, expected: ValType) -> Result<(), VerifyError> {
    if node.results.len() != 1 {
        return Err(VerifyError::ArityMismatch(format!(
            "expected 1 result ({expected}), got {}",
            node.results.len()
        )));
    }
    let r = &node.results[0];
    if r.ty != expected {
        return Err(VerifyError::TypeMismatch {
            value: r.id,
            expected,
            actual: r.ty,
        });
    }
    Ok(())
}

fn verify_init_args(
    ctx: &ScopeCtx<'_>,
    init_args: &[ValueId],
    params: &[BlockParam],
) -> Result<(), VerifyError> {
    if init_args.len() != params.len() {
        return Err(VerifyError::ArityMismatch(format!(
            "loop init_args ({}) != region params ({})",
            init_args.len(),
            params.len()
        )));
    }
    for (arg, param) in init_args.iter().zip(params.iter()) {
        ctx.require_type(*arg, param.ty)?;
    }
    Ok(())
}

fn verify_loop_region(
    ctx: &mut ScopeCtx<'_>,
    init_args: &[ValueId],
    body: &Region,
    results: &[OpResult],
) -> Result<(), VerifyError> {
    verify_init_args(ctx, init_args, &body.params)?;
    if results.len() != body.params.len() {
        return Err(VerifyError::ArityMismatch(format!(
            "loop results ({}) != iter_args ({})",
            results.len(),
            body.params.len()
        )));
    }
    for (r, p) in results.iter().zip(body.params.iter()) {
        if r.ty != p.ty {
            return Err(VerifyError::TypeMismatch {
                value: r.id,
                expected: p.ty,
                actual: r.ty,
            });
        }
    }
    let param_types: Vec<ValType> = body.params.iter().map(|p| p.ty).collect();
    verify_region(ctx, body, Some(&param_types))
}
