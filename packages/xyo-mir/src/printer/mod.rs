use std::collections::HashMap;
use std::fmt::Write as _;

use crate::ir::{
    BlockParam, HatKind, ListBinOp, Module, Op, OpNode, OpResult, PollOp, Procedure, Region,
    Script, StopKind, Target, YieldKind,
};

/// Human-readable one-way pretty printer for the IR.
///
/// Names (`@var`, `@list`, `@proc`) and string-pool literals (`"..."`)
/// are resolved inline so the output reads without side tables.
pub fn print_module(module: &Module) -> String {
    let mut p = Printer {
        module,
        out: String::new(),
        indent: 0,
    };
    p.print_module();
    p.out
}

struct Ctx {
    vars: HashMap<u32, String>,
    lists: HashMap<u32, String>,
    procs: HashMap<u32, String>,
}

impl Ctx {
    fn for_target(module: &Module, target: &Target) -> Self {
        let vars = target
            .variables
            .iter()
            .map(|v| (v.id, sanitize_bare(&v.name).to_string()))
            .collect();
        let lists = target
            .lists
            .iter()
            .map(|l| (l.id, sanitize_bare(&l.name).to_string()))
            .collect();
        let procs = target
            .procedures
            .iter()
            .map(|pr| (pr.id, module.string(pr.proccode).to_string()))
            .collect();
        Self { vars, lists, procs }
    }

    fn var(&self, id: u32) -> String {
        match self.vars.get(&id) {
            Some(n) => format!("@{n}"),
            None => format!("@var{id}"),
        }
    }

    fn list(&self, id: u32) -> String {
        match self.lists.get(&id) {
            Some(n) => format!("@{n}"),
            None => format!("@list{id}"),
        }
    }

    fn proc(&self, id: u32) -> String {
        match self.procs.get(&id) {
            Some(n) => format!("@{}", sanitize_bare(n)),
            None => format!("@proc{id}"),
        }
    }
}

struct Printer<'a> {
    module: &'a Module,
    out: String,
    indent: usize,
}

impl<'a> Printer<'a> {
    fn print_module(&mut self) {
        let _ = writeln!(self.out, "module {:?} v{} {{", self.module.name, self.module.schema_version);
        self.indent += 1;

        if !self.module.features.is_empty() {
            self.line(&format!("features: {}", self.module.features.join(", ")));
        }
        if !self.module.strings.is_empty() {
            self.line("strings {");
            self.indent += 1;
            for (i, s) in self.module.strings.iter().enumerate() {
                self.line(&format!("${i} = {:?}", s));
            }
            self.indent -= 1;
            self.line("}");
        }
        if !self.module.broadcasts.is_empty() {
            self.line("broadcasts {");
            self.indent += 1;
            for b in &self.module.broadcasts {
                self.line(&format!("${} = {:?}", b.id, self.module.string(b.name)));
            }
            self.indent -= 1;
            self.line("}");
        }
        for target in &self.module.targets {
            self.print_target(target);
        }

        self.indent -= 1;
        self.line("}");
    }

    fn print_target(&mut self, target: &Target) {
        self.line(&format!(
            "target {} {} {:?} {{",
            target.id, target.kind, target.name
        ));
        self.indent += 1;
        let ctx = Ctx::for_target(self.module, target);

        for v in &target.variables {
            self.line(&format!(
                "var {}: {} init={} ({})",
                ctx.var(v.id),
                "any",
                fmt_f64(v.initial_number),
                v.scope
            ));
        }
        for l in &target.lists {
            let elems: Vec<String> = l.initial_numbers.iter().map(|n| fmt_f64(*n)).collect();
            self.line(&format!("list {} = [{}]", ctx.list(l.id), elems.join(", ")));
        }
        for proc in &target.procedures {
            self.print_procedure(proc, &ctx);
        }
        for script in &target.scripts {
            self.print_script(script, &ctx);
        }

        self.indent -= 1;
        self.line("}");
    }

    fn print_procedure(&mut self, proc: &Procedure, ctx: &Ctx) {
        let proccode = self.module.string(proc.proccode);
        let warp = if proc.warp { " warp" } else { "" };
        let params = proc
            .params
            .iter()
            .map(|p| format!("%{}: {}", p.id, p.ty))
            .collect::<Vec<_>>()
            .join(", ");
        self.line(&format!(
            "proc {}({:?}{}){} {{",
            ctx.proc(proc.id),
            proccode,
            if params.is_empty() { String::new() } else { format!("; {params}") },
            warp
        ));
        self.indent += 1;
        self.print_region_body(&proc.body, ctx);
        self.indent -= 1;
        self.line("}");
    }

    fn print_script(&mut self, script: &Script, ctx: &Ctx) {
        let mut flags = Vec::new();
        if script.warp {
            flags.push("warp");
        }
        if script.may_yield {
            flags.push("may_yield");
        }
        if script.restart_existing {
            flags.push("restart");
        }
        if script.single_spawn {
            flags.push("single_spawn");
        }
        if script.edge_activated {
            flags.push("edge");
        }
        let flag_str = if flags.is_empty() {
            String::new()
        } else {
            format!(" {}", flags.join(" "))
        };
        self.line(&format!(
            "script {} on {}{} {{",
            script.id,
            print_hat(&script.hat),
            flag_str
        ));
        self.indent += 1;
        self.print_region_body(&script.body, ctx);
        self.indent -= 1;
        self.line("}");
    }

    fn print_region_body(&mut self, region: &Region, ctx: &Ctx) {
        if !region.params.is_empty() {
            self.line(&format!("^entry({}):", print_params(&region.params)));
        }
        for node in &region.ops {
            self.print_node(node, ctx);
        }
    }

    fn print_region_block(&mut self, region: &Region, ctx: &Ctx) {
        // Used for nested `{ ... }` blocks: params header + ops, indented one more.
        if !region.params.is_empty() {
            self.line(&format!("^entry({}):", print_params(&region.params)));
        }
        self.indent += 1;
        for node in &region.ops {
            self.print_node(node, ctx);
        }
        self.indent -= 1;
    }

    fn print_node(&mut self, node: &OpNode, ctx: &Ctx) {
        match &node.op {
            Op::CtrlIf { cond, then_region, else_region } => {
                let prefix = results_prefix(&node.results);
                self.line(&format!("{prefix}ctrl.if %{} {{", cond));
                self.print_region_block(then_region, ctx);
                match else_region {
                    Some(else_r) => {
                        self.line("} else {");
                        self.print_region_block(else_r, ctx);
                        self.line("}");
                    }
                    None => self.line("}"),
                }
            }
            Op::CtrlRepeat { count, init_args, body } => {
                let prefix = results_prefix(&node.results);
                self.line(&format!(
                    "{prefix}ctrl.repeat %{} init({}) {{",
                    count,
                    join_values(init_args)
                ));
                self.print_region_block(body, ctx);
                self.line("}");
            }
            Op::CtrlForEach { var, count, init_args, body } => {
                let prefix = results_prefix(&node.results);
                self.line(&format!(
                    "{prefix}ctrl.foreach {} x %{} init({}) {{",
                    ctx.var(*var),
                    count,
                    join_values(init_args)
                ));
                self.print_region_block(body, ctx);
                self.line("}");
            }
            Op::CtrlWhile { init_args, cond_region, body_region } => {
                let prefix = results_prefix(&node.results);
                self.line(&format!(
                    "{prefix}ctrl.while init({}) cond {{",
                    join_values(init_args)
                ));
                self.print_region_block(cond_region, ctx);
                self.line("} do {");
                self.print_region_block(body_region, ctx);
                self.line("}");
            }
            Op::CtrlForever { init_args, body } => {
                self.line(&format!("ctrl.forever init({}) {{", join_values(init_args)));
                self.print_region_block(body, ctx);
                self.line("}");
            }
            _ => {
                let prefix = results_prefix(&node.results);
                let body = print_simple_op(&node.op, self.module, ctx);
                self.line(&format!("{prefix}{body}"));
            }
        }
    }

    fn line(&mut self, s: &str) {
        for _ in 0..self.indent {
            self.out.push_str("  ");
        }
        self.out.push_str(s);
        self.out.push('\n');
    }
}

fn results_prefix(results: &[OpResult]) -> String {
    if results.is_empty() {
        return String::new();
    }
    let parts: Vec<String> = results.iter().map(|r| format!("%{}: {}", r.id, r.ty)).collect();
    format!("{} = ", parts.join(", "))
}

fn join_values(ids: &[u32]) -> String {
    ids.iter().map(|id| format!("%{id}")).collect::<Vec<_>>().join(", ")
}

fn print_params(params: &[BlockParam]) -> String {
    params.iter().map(|p| format!("%{}: {}", p.id, p.ty)).collect::<Vec<_>>().join(", ")
}

fn print_hat(hat: &HatKind) -> String {
    match hat {
        HatKind::GreenFlag => "green_flag".to_string(),
        HatKind::KeyPressed(k) => format!("key_pressed({k:?})"),
        HatKind::SpriteClicked => "sprite_clicked".to_string(),
        HatKind::StageClicked => "stage_clicked".to_string(),
        HatKind::BackdropSwitch(b) => format!("backdrop_switch({b:?})"),
        HatKind::Broadcast(b) => format!("broadcast({b:?})"),
        HatKind::WhenGreaterThan(t) => format!("when_greater_than({t:?})"),
        HatKind::CloneStart => "clone_start".to_string(),
        HatKind::Unknown(s) => format!("unknown({s:?})"),
    }
}

fn binop_sym(op: ListBinOp) -> &'static str {
    match op {
        ListBinOp::Add => "+",
        ListBinOp::Sub => "-",
        ListBinOp::Mul => "*",
        ListBinOp::Div => "/",
    }
}

fn print_simple_op(op: &Op, module: &Module, ctx: &Ctx) -> String {
    match op {
        Op::ConstF64(f) => format!("const.f64 {}", fmt_f64(*f)),
        Op::ConstI64(i) => format!("const.i64 {i}"),
        Op::ConstBool(b) => format!("const.bool {b}"),
        Op::ConstStr(sid) => format!("const.str {:?}", module.string(*sid)),

        Op::CastToNum(v) => format!("cast.num %{v}"),
        Op::CastToNumOrNan(v) => format!("cast.num_or_nan %{v}"),
        Op::CastToBool(v) => format!("cast.bool %{v}"),
        Op::CastToStr(v) => format!("cast.str %{v}"),
        Op::CastBox(v) => format!("cast.box %{v}"),

        Op::ScAdd(a, b) => format!("sc.add %{a}, %{b}"),
        Op::ScSub(a, b) => format!("sc.sub %{a}, %{b}"),
        Op::ScMul(a, b) => format!("sc.mul %{a}, %{b}"),
        Op::ScDiv(a, b) => format!("sc.div %{a}, %{b}"),
        Op::ScMod(a, b) => format!("sc.mod %{a}, %{b}"),
        Op::ScEq(a, b) => format!("sc.eq %{a}, %{b}"),
        Op::ScLt(a, b) => format!("sc.lt %{a}, %{b}"),
        Op::ScGt(a, b) => format!("sc.gt %{a}, %{b}"),
        Op::ScJoin(a, b) => format!("sc.join %{a}, %{b}"),
        Op::ScLetterOf(a, b) => format!("sc.letter_of %{a}, %{b}"),
        Op::ScStrLen(v) => format!("sc.str_len %{v}"),
        Op::ScStrContains(a, b) => format!("sc.str_contains %{a}, %{b}"),
        Op::ScRandom(a, b) => format!("sc.random %{a}, %{b}"),

        Op::F64Add(a, b) => format!("f64.add %{a}, %{b}"),
        Op::F64Sub(a, b) => format!("f64.sub %{a}, %{b}"),
        Op::F64Mul(a, b) => format!("f64.mul %{a}, %{b}"),
        Op::F64Div(a, b) => format!("f64.div %{a}, %{b}"),
        Op::F64Mod(a, b) => format!("f64.mod %{a}, %{b}"),
        Op::F64Neg(v) => format!("f64.neg %{v}"),
        Op::F64Abs(v) => format!("f64.abs %{v}"),
        Op::F64Floor(v) => format!("f64.floor %{v}"),
        Op::F64Ceil(v) => format!("f64.ceil %{v}"),
        Op::F64Round(v) => format!("f64.round %{v}"),
        Op::F64Sqrt(v) => format!("f64.sqrt %{v}"),
        Op::F64Sin(v) => format!("f64.sin %{v}"),
        Op::F64Cos(v) => format!("f64.cos %{v}"),
        Op::F64Tan(v) => format!("f64.tan %{v}"),
        Op::F64Asin(v) => format!("f64.asin %{v}"),
        Op::F64Acos(v) => format!("f64.acos %{v}"),
        Op::F64Atan(v) => format!("f64.atan %{v}"),
        Op::F64Ln(v) => format!("f64.ln %{v}"),
        Op::F64Log10(v) => format!("f64.log10 %{v}"),
        Op::F64Exp(v) => format!("f64.exp %{v}"),
        Op::F64Pow10(v) => format!("f64.pow10 %{v}"),
        Op::F64Eq(a, b) => format!("f64.eq %{a}, %{b}"),
        Op::F64Lt(a, b) => format!("f64.lt %{a}, %{b}"),
        Op::F64Gt(a, b) => format!("f64.gt %{a}, %{b}"),

        Op::I64Add(a, b) => format!("i64.add %{a}, %{b}"),
        Op::I64Sub(a, b) => format!("i64.sub %{a}, %{b}"),
        Op::I64Mul(a, b) => format!("i64.mul %{a}, %{b}"),
        Op::I64Eq(a, b) => format!("i64.eq %{a}, %{b}"),
        Op::I64Lt(a, b) => format!("i64.lt %{a}, %{b}"),
        Op::I64Gt(a, b) => format!("i64.gt %{a}, %{b}"),
        Op::I64ToF64(v) => format!("i64.to_f64 %{v}"),
        Op::F64ToI64(v) => format!("f64.to_i64 %{v}"),

        Op::BoolNot(v) => format!("bool.not %{v}"),
        Op::BoolAnd(a, b) => format!("bool.and %{a}, %{b}"),
        Op::BoolOr(a, b) => format!("bool.or %{a}, %{b}"),

        Op::VarGet(var) => format!("var.get {}", ctx.var(*var)),
        Op::VarSet { var, value } => format!("var.set {}, %{value}", ctx.var(*var)),
        Op::VarGetF64(var) => format!("var.get.f64 {}", ctx.var(*var)),
        Op::VarSetF64 { var, value } => format!("var.set.f64 {}, %{value}", ctx.var(*var)),

        Op::ListGet { list, index } => format!("list.get {}[%{index}]", ctx.list(*list)),
        Op::ListGetF64 { list, index } => format!("list.get.f64 {}[%{index}]", ctx.list(*list)),
        Op::ListReplace { list, index, value } => {
            format!("list.set {}[%{index}], %{value}", ctx.list(*list))
        }
        Op::ListReplaceF64 { list, index, value } => {
            format!("list.set.f64 {}[%{index}], %{value}", ctx.list(*list))
        }
        Op::ListPush { list, value } => format!("list.push {}, %{value}", ctx.list(*list)),
        Op::ListInsert { list, index, value } => {
            format!("list.insert {}[%{index}], %{value}", ctx.list(*list))
        }
        Op::ListDelete { list, index } => format!("list.delete {}[%{index}]", ctx.list(*list)),
        Op::ListDeleteAll { list } => format!("list.clear {}", ctx.list(*list)),
        Op::ListLen(list) => format!("list.len {}", ctx.list(*list)),
        Op::ListIndexOf { list, item } => {
            format!("list.index_of {}, %{item}", ctx.list(*list))
        }
        Op::ListContains { list, item } => {
            format!("list.contains {}, %{item}", ctx.list(*list))
        }
        Op::ListContents(list) => format!("list.contents {}", ctx.list(*list)),

        Op::ListZip { dst, lhs, rhs, op, len } => format!(
            "list.zip {} = {} {} {} (len=%{len})",
            ctx.list(*dst),
            ctx.list(*lhs),
            binop_sym(*op),
            ctx.list(*rhs),
        ),
        Op::ListMapScalar { dst, src, scalar, op, len } => format!(
            "list.map.scalar {} = {} {} %{scalar} (len=%{len})",
            ctx.list(*dst),
            ctx.list(*src),
            binop_sym(*op),
        ),

        Op::CtrlYieldValues(vs) => {
            if vs.is_empty() {
                "ctrl.yield".to_string()
            } else {
                format!("ctrl.yield {}", join_values(vs))
            }
        }
        Op::CtrlContinue(vs) => {
            if vs.is_empty() {
                "ctrl.continue".to_string()
            } else {
                format!("ctrl.continue {}", join_values(vs))
            }
        }
        Op::CtrlCall { proc_id, args } => {
            format!("ctrl.call {}({})", ctx.proc(*proc_id), join_values(args))
        }
        Op::CtrlReturn(v) => match v {
            Some(v) => format!("ctrl.return %{v}"),
            None => "ctrl.return".to_string(),
        },
        Op::CtrlStop(k) => format!("ctrl.stop {}", print_stop(*k)),

        Op::Yield(k) => format!("yield {}", print_yield(*k)),

        Op::Host { op, args } => format!("{}({})", op.name(), join_values(args)),

        Op::ExtCall { opcode, args, fields } => {
            let base = format!("ext.call {:?}({})", module.string(*opcode), join_values(args));
            if fields.is_empty() {
                base
            } else {
                let fs: Vec<String> = fields
                    .iter()
                    .map(|(k, v)| format!("{}={:?}", module.string(*k), module.string(*v)))
                    .collect();
                format!("{base} [{}]", fs.join(", "))
            }
        }

        Op::HostCall { name, args } => {
            format!("host.call {:?}({})", module.string(*name), join_values(args))
        }

        // Structured control ops are handled by `print_node`; fall back to
        // a compact form if somehow routed here.
        Op::CtrlIf { cond, .. } => format!("ctrl.if %{cond} {{ ... }}"),
        Op::CtrlRepeat { count, init_args, .. } => {
            format!("ctrl.repeat %{count} init({}) {{ ... }}", join_values(init_args))
        }
        Op::CtrlForEach { var, count, init_args, .. } => format!(
            "ctrl.foreach {} x %{count} init({}) {{ ... }}",
            ctx.var(*var),
            join_values(init_args)
        ),
        Op::CtrlWhile { init_args, .. } => {
            format!("ctrl.while init({}) {{ ... }}", join_values(init_args))
        }
        Op::CtrlForever { init_args, .. } => {
            format!("ctrl.forever init({}) {{ ... }}", join_values(init_args))
        }
    }
}

fn print_stop(kind: StopKind) -> &'static str {
    match kind {
        StopKind::ThisScript => "this_script",
        StopKind::OtherScriptsInSprite => "other_scripts_in_sprite",
        StopKind::All => "all",
        StopKind::DeleteClone => "delete_clone",
    }
}

fn print_yield(kind: YieldKind) -> String {
    match kind {
        YieldKind::Loop => "loop".to_string(),
        YieldKind::WarpCheck => "warp_check".to_string(),
        YieldKind::Tick => "tick".to_string(),
        YieldKind::RecursiveCall => "recursive_call".to_string(),
        YieldKind::WaitPoll(op) => format!("wait_poll({})", print_poll(op)),
    }
}

fn print_poll(op: PollOp) -> &'static str {
    match op {
        PollOp::WaitSecs => "wait_secs",
        PollOp::Glide => "glide",
        PollOp::BroadcastAndWait => "broadcast_and_wait",
        PollOp::AskAndWait => "ask_and_wait",
        PollOp::PlaySoundUntilDone => "play_sound_until_done",
    }
}

fn fmt_f64(f: f64) -> String {
    if f.is_nan() {
        "nan".to_string()
    } else if f.is_infinite() {
        if f.is_sign_positive() { "inf".to_string() } else { "-inf".to_string() }
    } else {
        format!("{f:?}")
    }
}

/// Make a name safe to print after `@`: bare words stay bare,
/// anything else is quoted (`@"my var"`).
fn sanitize_bare(name: &str) -> String {
    if !name.is_empty()
        && name.chars().all(|c| c.is_alphanumeric() || c == '_' || c == '-')
        && !name.chars().next().is_some_and(|c| c.is_ascii_digit())
    {
        name.to_string()
    } else {
        format!("{name:?}")
    }
}

#[cfg(test)]
mod tests {
    use super::print_module;
    use crate::ir::{
        BlockParam, HatKind, ListDecl, Module, Op, OpNode, OpResult, Region, Script, Target,
        TargetKind, VarDecl, VariableScope,
    };
    use crate::ir::{ListFacts, TypeMask, ValType, VarFacts};

    fn arith_module() -> Module {
        let mut m = Module::empty("arith");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![],
            lists: vec![],
            procedures: vec![],
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body: Region {
                    params: vec![],
                    ops: vec![
                        OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(Op::ConstF64(2.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(Op::F64Add(0, 1), 2, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::void(Op::Yield(crate::ir::YieldKind::WaitPoll(
                            crate::ir::PollOp::WaitSecs,
                        ))),
                    ],
                },
                source: None,
            }],
        });
        m
    }

    #[test]
    fn prints_arithmetic_readably() {
        let m = arith_module();
        let out = print_module(&m);
        assert!(out.contains("%2: f64 = f64.add %0, %1"), "got:\n{out}");
        assert!(out.contains("%0: f64 = const.f64 1.0"), "got:\n{out}");
        assert!(out.contains("yield wait_poll(wait_secs)"), "got:\n{out}");
        // No Rust-debug noise for ops.
        assert!(!out.contains("F64Add"), "got:\n{out}");
    }

    fn repeat_module() -> Module {
        let mut m = Module::empty("repeat");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![VarDecl {
                id: 0,
                scratch_id: "v".to_string(),
                name: "counter".to_string(),
                scope: VariableScope::Global,
                initial_number: 0.0,
                facts: VarFacts::default(),
            }],
            lists: vec![],
            procedures: vec![],
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body: Region {
                    params: vec![],
                    ops: vec![
                        OpNode::single(Op::ConstF64(3.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(Op::ConstF64(0.0), 1, ValType::F64, TypeMask::NUMBER_ZERO),
                        OpNode::new(
                            Op::CtrlRepeat {
                                count: 0,
                                init_args: vec![1],
                                body: Region {
                                    params: vec![BlockParam {
                                        id: 2,
                                        ty: ValType::F64,
                                        mask: TypeMask::NUMBER_REAL,
                                    }],
                                    ops: vec![
                                        OpNode::single(
                                            Op::VarGetF64(0),
                                            3,
                                            ValType::F64,
                                            TypeMask::NUMBER_REAL,
                                        ),
                                        OpNode::void(Op::CtrlContinue(vec![3])),
                                    ],
                                },
                            },
                            vec![OpResult { id: 4, ty: ValType::F64, mask: TypeMask::NUMBER_REAL }],
                        ),
                        OpNode::void(Op::VarSetF64 { var: 0, value: 4 }),
                    ],
                },
                source: None,
            }],
        });
        m
    }

    #[test]
    fn prints_ctrl_repeat_with_names() {
        let m = repeat_module();
        let out = print_module(&m);
        assert!(out.contains("ctrl.repeat %0 init(%1)"), "got:\n{out}");
        assert!(out.contains("^entry(%2: f64)"), "got:\n{out}");
        assert!(out.contains("ctrl.continue %3"), "got:\n{out}");
        assert!(out.contains("var.set.f64 @counter, %4"), "got:\n{out}");
    }

    #[test]
    fn prints_ctrl_if_then_else() {
        let then_region = Region {
            params: vec![],
            ops: vec![OpNode::single(
                Op::ConstF64(1.0),
                1,
                ValType::F64,
                TypeMask::NUMBER_POS_INT,
            )],
        };
        let else_region = Region {
            params: vec![],
            ops: vec![OpNode::single(
                Op::ConstF64(2.0),
                2,
                ValType::F64,
                TypeMask::NUMBER_POS_INT,
            )],
        };
        let mut m = Module::empty("cond");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![],
            lists: vec![],
            procedures: vec![],
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body: Region {
                    params: vec![],
                    ops: vec![
                        OpNode::single(Op::ConstBool(true), 0, ValType::Bool, TypeMask::BOOLEAN),
                        OpNode::void(Op::CtrlIf {
                            cond: 0,
                            then_region,
                            else_region: Some(else_region),
                        }),
                    ],
                },
                source: None,
            }],
        });
        let out = print_module(&m);
        assert!(out.contains("ctrl.if %0 {"), "got:\n{out}");
        assert!(out.contains("} else {"), "got:\n{out}");
    }

    fn list_module() -> Module {
        let mut m = Module::empty("lists");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![],
            lists: vec![
                ListDecl {
                    id: 0,
                    scratch_id: "a".to_string(),
                    name: "A".to_string(),
                    scope: VariableScope::Global,
                    initial_numbers: vec![],
                    facts: ListFacts::default(),
                },
                ListDecl {
                    id: 1,
                    scratch_id: "b".to_string(),
                    name: "B".to_string(),
                    scope: VariableScope::Global,
                    initial_numbers: vec![],
                    facts: ListFacts::default(),
                },
                ListDecl {
                    id: 2,
                    scratch_id: "c".to_string(),
                    name: "C".to_string(),
                    scope: VariableScope::Global,
                    initial_numbers: vec![],
                    facts: ListFacts::default(),
                },
            ],
            procedures: vec![],
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body: Region {
                    params: vec![],
                    ops: vec![
                        OpNode::single(Op::ListLen(0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(Op::ConstF64(2.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::void(Op::ListZip {
                            dst: 2,
                            lhs: 0,
                            rhs: 1,
                            op: crate::ir::ListBinOp::Add,
                            len: 0,
                        }),
                        OpNode::void(Op::ListMapScalar {
                            dst: 2,
                            src: 0,
                            scalar: 1,
                            op: crate::ir::ListBinOp::Mul,
                            len: 0,
                        }),
                    ],
                },
                source: None,
            }],
        });
        m
    }

    #[test]
    fn prints_list_zip() {
        let m = list_module();
        let out = print_module(&m);
        assert!(out.contains("list.zip @C = @A + @B (len=%0)"), "got:\n{out}");
    }

    #[test]
    fn prints_list_map_scalar() {
        let m = list_module();
        let out = print_module(&m);
        assert!(
            out.contains("list.map.scalar @C = @A * %1 (len=%0)"),
            "got:\n{out}"
        );
    }

    fn single_list_target(name: &str) -> Module {
        let mut m = Module::empty(name);
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![],
            lists: vec![ListDecl {
                id: 0,
                scratch_id: "l".to_string(),
                name: "L".to_string(),
                scope: VariableScope::Global,
                initial_numbers: vec![],
                facts: ListFacts::default(),
            }],
            procedures: vec![],
            scripts: vec![],
        });
        m
    }

    fn print_ops(ops: Vec<OpNode>, hat: HatKind) -> String {
        let mut m = single_list_target("t");
        m.targets[0].scripts.push(Script {
            id: 0,
            hat,
            restart_existing: false,
            edge_activated: false,
            single_spawn: false,
            warp: false,
            may_yield: false,
            body: Region { params: vec![], ops },
            source: None,
        });
        print_module(&m)
    }

    #[test]
    fn prints_hat_when_greater_than() {
        let out = print_ops(vec![], HatKind::WhenGreaterThan("LOUDNESS".to_string()));
        assert!(out.contains(r#"when_greater_than("LOUDNESS")"#), "got:\n{out}");
    }

    #[test]
    fn prints_new_string_ops() {
        let out = print_ops(
            vec![
                OpNode::single(Op::ScLetterOf(0, 1), 2, ValType::Any, TypeMask::ANY),
                OpNode::single(Op::ScStrLen(0), 3, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(
                    Op::ScStrContains(0, 1),
                    4,
                    ValType::Bool,
                    TypeMask::BOOLEAN,
                ),
                OpNode::single(Op::ScRandom(0, 1), 5, ValType::F64, TypeMask::NUMBER_REAL),
            ],
            HatKind::GreenFlag,
        );
        assert!(out.contains("sc.letter_of %0, %1"), "got:\n{out}");
        assert!(out.contains("sc.str_len %0"), "got:\n{out}");
        assert!(out.contains("sc.str_contains %0, %1"), "got:\n{out}");
        assert!(out.contains("sc.random %0, %1"), "got:\n{out}");
    }

    #[test]
    fn prints_new_f64_math_ops() {
        let out = print_ops(
            vec![
                OpNode::single(Op::F64Asin(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Acos(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Atan(0), 3, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Ln(0), 4, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Log10(0), 5, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Exp(0), 6, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Pow10(0), 7, ValType::F64, TypeMask::NUMBER_REAL),
            ],
            HatKind::GreenFlag,
        );
        for expected in [
            "f64.asin %0",
            "f64.acos %0",
            "f64.atan %0",
            "f64.ln %0",
            "f64.log10 %0",
            "f64.exp %0",
            "f64.pow10 %0",
        ] {
            assert!(out.contains(expected), "missing {expected}, got:\n{out}");
        }
    }

    #[test]
    fn prints_new_list_ops() {
        let out = print_ops(
            vec![
                OpNode::void(Op::ListInsert { list: 0, index: 1, value: 2 }),
                OpNode::single(
                    Op::ListIndexOf { list: 0, item: 1 },
                    3,
                    ValType::F64,
                    TypeMask::NUMBER_REAL,
                ),
                OpNode::single(
                    Op::ListContains { list: 0, item: 1 },
                    4,
                    ValType::Bool,
                    TypeMask::BOOLEAN,
                ),
                OpNode::single(Op::ListContents(0), 5, ValType::Any, TypeMask::ANY),
            ],
            HatKind::GreenFlag,
        );
        assert!(out.contains("list.insert @L[%1], %2"), "got:\n{out}");
        assert!(out.contains("list.index_of @L, %1"), "got:\n{out}");
        assert!(out.contains("list.contains @L, %1"), "got:\n{out}");
        assert!(out.contains("list.contents @L"), "got:\n{out}");
    }

    #[test]
    fn prints_host_ops() {
        use crate::ir::HostOp;
        let out = print_ops(
            vec![
                OpNode::void(Op::Host { op: HostOp::MotionMoveSteps, args: vec![0] }),
                OpNode::single(
                    Op::Host { op: HostOp::SensingMouseX, args: vec![] },
                    1,
                    ValType::F64,
                    TypeMask::NUMBER_REAL,
                ),
            ],
            HatKind::GreenFlag,
        );
        assert!(out.contains("motion.move_steps(%0)"), "got:\n{out}");
        assert!(out.contains("%1: f64 = sensing.mouse_x()"), "got:\n{out}");
    }

    #[test]
    fn prints_ext_call() {
        let mut m = single_list_target("t");
        let opcode = m.intern_string("music_playNote");
        let field = m.intern_string("NOTE");
        let val = m.intern_string("60");
        m.targets[0].scripts.push(Script {
            id: 0,
            hat: HatKind::GreenFlag,
            restart_existing: false,
            edge_activated: false,
            single_spawn: false,
            warp: false,
            may_yield: false,
            body: Region {
                params: vec![],
                ops: vec![
                    OpNode::void(Op::ExtCall {
                        opcode,
                        args: vec![0, 1],
                        fields: vec![(field, val)],
                    }),
                    OpNode::void(Op::ExtCall { opcode, args: vec![], fields: vec![] }),
                ],
            },
            source: None,
        });
        let out = print_module(&m);
        assert!(
            out.contains(r#"ext.call "music_playNote"(%0, %1) [NOTE="60"]"#),
            "got:\n{out}"
        );
        assert!(out.contains(r#"ext.call "music_playNote"()"#), "got:\n{out}");
    }
}
