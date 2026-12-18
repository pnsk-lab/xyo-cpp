use std::collections::{BTreeSet, HashMap, HashSet};
use std::fmt::Write;

use serde::{Deserialize, Serialize};

use crate::ir::{
    EffectMask, HatKind, HostOp, ListId, Module, Op, Region, Target, ValueId, VarId, VariableScope,
};

/// Fine-grained per-target attribute key (matching `xyo-cpp/src/engine/deps.hpp::TF`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TargetField {
    X,
    Y,
    Dir,
    Size,
    Visible,
    RotStyle,
    Costume,
    Effect,
    Layer,
    Bubble,
    Drag,
    Volume,
    Sfx,
}

/// Fine-grained runtime-wide shared state key (matching `xyo-cpp/src/engine/deps.hpp::GK` + `Pen`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum GlobalKey {
    Io,
    Timer,
    Monitor,
    Say,
    Audio,
    Counter,
    Backdrop,
    Pen,
}

/// Memory resource key tracked for inter-script conflict detection.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum MemKey {
    /// Target variable (global-scope vars are normalized to `target_id = 0`).
    Var { target_id: u32, var_id: VarId },
    /// Target list (global-scope lists are normalized to `target_id = 0`).
    List { target_id: u32, list_id: ListId },
    /// Specific sprite/stage attribute (e.g. `X`, `Y`, `Dir`, `Costume`).
    Field { target_id: u32, field: TargetField },
    /// Runtime-wide shared state (e.g. `Timer`, `Pen`, `Backdrop`).
    Global { key: GlobalKey },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AccessNoteKind {
    Unknown,
    Spawn,
    MainThread,
    VarDynamic,
}

/// Diagnostic note explaining why a script cannot be offloaded to a worker thread.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AccessNote {
    pub kind: AccessNoteKind,
    pub op: String,
    pub detail: String,
}

/// Static memory access and safety summary for one script (including transitive procedure calls).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ScriptSummary {
    pub target_id: u32,
    pub script_id: u32,
    pub hat: HatKind,
    pub reads: BTreeSet<MemKey>,
    pub writes: BTreeSet<MemKey>,
    pub spawns_or_stops: bool,
    pub has_unknown: bool,
    pub var_dynamic: bool,
    pub main_thread: bool,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub notes: Vec<AccessNote>,
}

impl ScriptSummary {
    /// True when the script does not mutate scheduler topology or execute unknown ops.
    pub fn safe(&self) -> bool {
        !self.spawns_or_stops && !self.has_unknown
    }

    /// True when the script is eligible for off-main-thread parallel worker execution.
    pub fn worker_safe(&self) -> bool {
        self.safe() && !self.main_thread
    }

    /// Bernstein data-dependency check: `(W1 ∩ W2) ∪ (W1 ∩ R2) ∪ (R1 ∩ W2) ≠ ∅`.
    /// Read-read never conflicts.
    pub fn conflicts_memory(&self, other: &Self) -> bool {
        for w in &self.writes {
            if other.writes.contains(w) || other.reads.contains(w) {
                return true;
            }
        }
        for r in &self.reads {
            if other.writes.contains(r) {
                return true;
            }
        }
        false
    }

    fn push_note(&mut self, kind: AccessNoteKind, op: impl Into<String>, detail: impl Into<String>) {
        if self.notes.len() >= 8 {
            return;
        }
        let op = op.into();
        if self.notes.iter().any(|n| n.kind == kind && n.op == op) {
            return;
        }
        self.notes.push(AccessNote {
            kind,
            op,
            detail: detail.into(),
        });
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", content = "value", rename_all = "snake_case")]
pub enum SpawnKind {
    Broadcast(String),
    BackdropSwitch(String),
    Clone,
}

/// Directed edge representing one script spawning/triggering another script's hat.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpawnEdge {
    pub from_script: usize,
    pub to_script: usize,
    pub kind: SpawnKind,
}

/// Script dependency, conflict, and event-spawn graph for a `Module`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct DependencyGraph {
    pub scripts: Vec<ScriptSummary>,
    /// Undirected conflict edges `(i, j)` with `i < j`.
    pub conflicts: Vec<(usize, usize)>,
    /// Connected components of `scripts` (scripts in distinct groups are mutually independent).
    pub parallel_groups: Vec<Vec<usize>>,
    /// Directed event-trigger edges (broadcast / backdrop switch / clone).
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub spawn_edges: Vec<SpawnEdge>,
}

impl DependencyGraph {
    /// Emit Graphviz DOT representation showing scripts, conflict edges, and spawn edges.
    pub fn to_dot(&self) -> String {
        let mut out = String::new();
        let _ = writeln!(out, "graph dependencies {{");
        for (i, s) in self.scripts.iter().enumerate() {
            let tag = if s.worker_safe() {
                "worker"
            } else if s.safe() {
                "main"
            } else {
                "serial"
            };
            let _ = writeln!(
                out,
                "  {i} [label=\"t{}:s{} ({tag})\"];",
                s.target_id, s.script_id
            );
        }
        for &(a, b) in &self.conflicts {
            let _ = writeln!(out, "  {a} -- {b};");
        }
        for edge in &self.spawn_edges {
            let lbl = match &edge.kind {
                SpawnKind::Broadcast(name) => format!("broadcast:{name}"),
                SpawnKind::BackdropSwitch(name) => format!("backdrop:{name}"),
                SpawnKind::Clone => "clone".to_string(),
            };
            let _ = writeln!(
                out,
                "  {} -- {} [style=dashed, label=\"{}\"];",
                edge.from_script, edge.to_script, lbl
            );
        }
        let _ = writeln!(out, "}}");
        out
    }
}

#[derive(Default)]
struct SpawnIntent {
    broadcasts: BTreeSet<String>,
    backdrops: BTreeSet<String>,
    clones_target: bool,
}

/// Analyze script memory dependencies, worker-safety, parallel groups, and event-spawn edges.
pub fn analyze_dependencies(module: &Module) -> DependencyGraph {
    let mut scripts = Vec::new();
    let mut spawn_intents = Vec::new();

    for target in &module.targets {
        for script in &target.scripts {
            let mut summary = ScriptSummary {
                target_id: target.id,
                script_id: script.id,
                hat: script.hat.clone(),
                reads: BTreeSet::new(),
                writes: BTreeSet::new(),
                spawns_or_stops: false,
                has_unknown: false,
                var_dynamic: false,
                main_thread: false,
                notes: Vec::new(),
            };
            let mut intent = SpawnIntent::default();
            let mut visited_procs = HashSet::new();
            let mut const_strings = HashMap::new();
            walk_region(
                module,
                target,
                &script.body,
                &mut summary,
                &mut intent,
                &mut visited_procs,
                &mut const_strings,
            );
            scripts.push(summary);
            spawn_intents.push(intent);
        }
    }

    // Build conflict edges
    let n = scripts.len();
    let mut conflicts = Vec::new();
    let mut uf = UnionFind::new(n);

    for i in 0..n {
        for j in (i + 1)..n {
            let conflict = !scripts[i].safe()
                || !scripts[j].safe()
                || scripts[i].conflicts_memory(&scripts[j]);
            if conflict {
                conflicts.push((i, j));
                uf.union(i, j);
            }
        }
    }

    let mut groups_map: HashMap<usize, Vec<usize>> = HashMap::new();
    for i in 0..n {
        let root = uf.find(i);
        groups_map.entry(root).or_default().push(i);
    }
    let mut parallel_groups: Vec<Vec<usize>> = groups_map.into_values().collect();
    for g in &mut parallel_groups {
        g.sort_unstable();
    }
    parallel_groups.sort_by_key(|g| g.first().copied().unwrap_or(0));

    // Build directed event-spawn edges
    let mut spawn_edges = Vec::new();
    for (from_idx, intent) in spawn_intents.iter().enumerate() {
        let from_tid = scripts[from_idx].target_id;
        for (to_idx, target_script) in scripts.iter().enumerate() {
            match &target_script.hat {
                HatKind::Broadcast(name) if intent.broadcasts.contains(name) => {
                    spawn_edges.push(SpawnEdge {
                        from_script: from_idx,
                        to_script: to_idx,
                        kind: SpawnKind::Broadcast(name.clone()),
                    });
                }
                HatKind::BackdropSwitch(name) if intent.backdrops.contains(name) => {
                    spawn_edges.push(SpawnEdge {
                        from_script: from_idx,
                        to_script: to_idx,
                        kind: SpawnKind::BackdropSwitch(name.clone()),
                    });
                }
                HatKind::CloneStart
                    if intent.clones_target && target_script.target_id == from_tid =>
                {
                    spawn_edges.push(SpawnEdge {
                        from_script: from_idx,
                        to_script: to_idx,
                        kind: SpawnKind::Clone,
                    });
                }
                _ => {}
            }
        }
    }

    DependencyGraph {
        scripts,
        conflicts,
        parallel_groups,
        spawn_edges,
    }
}

fn var_key(target: &Target, var_id: VarId) -> MemKey {
    let tid = target
        .variables
        .iter()
        .find(|v| v.id == var_id)
        .map(|v| match v.scope {
            VariableScope::Global => 0,
            VariableScope::Sprite => target.id,
        })
        .unwrap_or(target.id);
    MemKey::Var {
        target_id: tid,
        var_id,
    }
}

fn list_key(target: &Target, list_id: ListId) -> MemKey {
    let tid = target
        .lists
        .iter()
        .find(|l| l.id == list_id)
        .map(|l| match l.scope {
            VariableScope::Global => 0,
            VariableScope::Sprite => target.id,
        })
        .unwrap_or(target.id);
    MemKey::List {
        target_id: tid,
        list_id,
    }
}

fn walk_region(
    module: &Module,
    target: &Target,
    region: &Region,
    summary: &mut ScriptSummary,
    intent: &mut SpawnIntent,
    visited_procs: &mut HashSet<u32>,
    const_strings: &mut HashMap<ValueId, String>,
) {
    let tid = target.id;
    for node in &region.ops {
        match &node.op {
            Op::ConstStr(sid) => {
                if let Some(r) = node.results.first() {
                    const_strings.insert(r.id, module.string(*sid).to_string());
                }
            }
            Op::VarGet(v) | Op::VarGetF64(v) => {
                summary.reads.insert(var_key(target, *v));
            }
            Op::VarSet { var, .. } | Op::VarSetF64 { var, .. } => {
                summary.writes.insert(var_key(target, *var));
            }
            Op::ListGet { list, .. }
            | Op::ListGetF64 { list, .. }
            | Op::ListLen(list)
            | Op::ListIndexOf { list, .. }
            | Op::ListContains { list, .. }
            | Op::ListContents(list) => {
                summary.reads.insert(list_key(target, *list));
            }
            Op::ListReplace { list, .. }
            | Op::ListReplaceF64 { list, .. }
            | Op::ListPush { list, .. }
            | Op::ListInsert { list, .. }
            | Op::ListDelete { list, .. }
            | Op::ListDeleteAll { list } => {
                summary.writes.insert(list_key(target, *list));
            }
            Op::ListZip { dst, lhs, rhs, .. } => {
                summary.reads.insert(list_key(target, *lhs));
                summary.reads.insert(list_key(target, *rhs));
                summary.writes.insert(list_key(target, *dst));
            }
            Op::ListMapScalar { dst, src, .. } => {
                summary.reads.insert(list_key(target, *src));
                summary.writes.insert(list_key(target, *dst));
            }
            Op::ScRandom(_, _) => {
                summary.reads.insert(MemKey::Global { key: GlobalKey::Io });
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                walk_region(
                    module,
                    target,
                    then_region,
                    summary,
                    intent,
                    visited_procs,
                    const_strings,
                );
                if let Some(er) = else_region {
                    walk_region(
                        module,
                        target,
                        er,
                        summary,
                        intent,
                        visited_procs,
                        const_strings,
                    );
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                walk_region(
                    module,
                    target,
                    body,
                    summary,
                    intent,
                    visited_procs,
                    const_strings,
                );
            }
            Op::CtrlForEach { var, body, .. } => {
                summary.writes.insert(var_key(target, *var));
                walk_region(
                    module,
                    target,
                    body,
                    summary,
                    intent,
                    visited_procs,
                    const_strings,
                );
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                walk_region(
                    module,
                    target,
                    cond_region,
                    summary,
                    intent,
                    visited_procs,
                    const_strings,
                );
                walk_region(
                    module,
                    target,
                    body_region,
                    summary,
                    intent,
                    visited_procs,
                    const_strings,
                );
            }
            Op::CtrlCall { proc_id, .. } => {
                if let Some(proc_decl) = target
                    .procedures
                    .iter()
                    .find(|p| p.id == *proc_id)
                    .or_else(|| target.procedures.get(*proc_id as usize))
                {
                    if visited_procs.insert(proc_decl.id) {
                        walk_region(
                            module,
                            target,
                            &proc_decl.body,
                            summary,
                            intent,
                            visited_procs,
                            const_strings,
                        );
                    }
                } else {
                    summary.has_unknown = true;
                    summary.push_note(
                        AccessNoteKind::Unknown,
                        "ctrl.call",
                        format!("unresolved procedure @{proc_id}"),
                    );
                }
            }
            Op::CtrlStop(_) => {
                summary.spawns_or_stops = true;
                summary.push_note(AccessNoteKind::Spawn, "ctrl.stop", "stops thread(s)");
            }
            Op::Host { op, args } => {
                record_host_op(tid, *op, args, summary, intent, const_strings);
            }
            Op::ExtCall { opcode, .. } => {
                let op_name = module.string(*opcode).to_string();
                if node.effects.intersects(EffectMask::SPAWNS_OR_STOPS) {
                    summary.spawns_or_stops = true;
                    summary.push_note(
                        AccessNoteKind::Spawn,
                        op_name.clone(),
                        "extension op spawns/stops threads",
                    );
                }
                if !node.effects.is_pure() {
                    summary.has_unknown = true;
                    summary.push_note(
                        AccessNoteKind::Unknown,
                        op_name,
                        "impure extension op treated conservatively",
                    );
                }
            }
            Op::HostCall { name, .. } => {
                summary.has_unknown = true;
                summary.push_note(
                    AccessNoteKind::Unknown,
                    module.string(*name),
                    "untyped host.call",
                );
            }
            _ => {}
        }
    }
}

fn record_host_op(
    tid: u32,
    op: HostOp,
    args: &[ValueId],
    summary: &mut ScriptSummary,
    intent: &mut SpawnIntent,
    const_strings: &HashMap<ValueId, String>,
) {
    let rf = |s: &mut ScriptSummary, field: TargetField| {
        s.reads.insert(MemKey::Field {
            target_id: tid,
            field,
        });
    };
    let wf = |s: &mut ScriptSummary, field: TargetField| {
        s.writes.insert(MemKey::Field {
            target_id: tid,
            field,
        });
        s.main_thread = true;
        s.push_note(
            AccessNoteKind::MainThread,
            op.name(),
            "mutates target visual/renderer field",
        );
    };
    let rg = |s: &mut ScriptSummary, key: GlobalKey| {
        s.reads.insert(MemKey::Global { key });
    };
    let wg = |s: &mut ScriptSummary, key: GlobalKey| {
        s.writes.insert(MemKey::Global { key });
    };

    match op {
        // Motion
        HostOp::MotionMoveSteps => {
            rf(summary, TargetField::Dir);
            wf(summary, TargetField::X);
            wf(summary, TargetField::Y);
        }
        HostOp::MotionTurnRight | HostOp::MotionTurnLeft | HostOp::MotionPointInDirection => {
            wf(summary, TargetField::Dir);
        }
        HostOp::MotionPointTowards => {
            rf(summary, TargetField::X);
            rf(summary, TargetField::Y);
            rg(summary, GlobalKey::Io);
            wf(summary, TargetField::Dir);
        }
        HostOp::MotionGoto | HostOp::MotionGlideTo => {
            rg(summary, GlobalKey::Io);
            wf(summary, TargetField::X);
            wf(summary, TargetField::Y);
        }
        HostOp::MotionGotoXY | HostOp::MotionGlideSecsToXY => {
            wf(summary, TargetField::X);
            wf(summary, TargetField::Y);
        }
        HostOp::MotionChangeXBy | HostOp::MotionSetX => wf(summary, TargetField::X),
        HostOp::MotionChangeYBy | HostOp::MotionSetY => wf(summary, TargetField::Y),
        HostOp::MotionIfOnEdgeBounce => {
            rf(summary, TargetField::RotStyle);
            wf(summary, TargetField::X);
            wf(summary, TargetField::Y);
            wf(summary, TargetField::Dir);
        }
        HostOp::MotionSetRotationStyle => wf(summary, TargetField::RotStyle),
        HostOp::MotionXPosition => rf(summary, TargetField::X),
        HostOp::MotionYPosition => rf(summary, TargetField::Y),
        HostOp::MotionDirection => rf(summary, TargetField::Dir),

        // Looks
        HostOp::LooksSay
        | HostOp::LooksSayForSecs
        | HostOp::LooksThink
        | HostOp::LooksThinkForSecs => {
            wf(summary, TargetField::Bubble);
            wg(summary, GlobalKey::Say);
        }
        HostOp::LooksSwitchCostumeTo | HostOp::LooksNextCostume => {
            wf(summary, TargetField::Costume);
        }
        HostOp::LooksSwitchBackdropTo | HostOp::LooksSwitchBackdropToAndWait => {
            wg(summary, GlobalKey::Backdrop);
            summary.spawns_or_stops = true;
            summary.push_note(
                AccessNoteKind::Spawn,
                op.name(),
                "switches backdrop and starts backdrop hats",
            );
            if let Some(arg) = args.first() {
                if let Some(name) = const_strings.get(arg) {
                    intent.backdrops.insert(name.clone());
                }
            }
        }
        HostOp::LooksNextBackdrop => {
            wg(summary, GlobalKey::Backdrop);
            summary.spawns_or_stops = true;
            summary.push_note(
                AccessNoteKind::Spawn,
                op.name(),
                "advances backdrop and starts backdrop hats",
            );
        }
        HostOp::LooksChangeSizeBy | HostOp::LooksSetSizeTo => wf(summary, TargetField::Size),
        HostOp::LooksChangeEffectBy
        | HostOp::LooksSetEffectTo
        | HostOp::LooksClearGraphicEffects => wf(summary, TargetField::Effect),
        HostOp::LooksShow | HostOp::LooksHide => wf(summary, TargetField::Visible),
        HostOp::LooksGotoFrontBack | HostOp::LooksGoForwardBackwardLayers => {
            wf(summary, TargetField::Layer);
            summary.spawns_or_stops = true;
            summary.push_note(
                AccessNoteKind::Spawn,
                op.name(),
                "reorders global drawable layers",
            );
        }
        HostOp::LooksCostumeNumberName => rf(summary, TargetField::Costume),
        HostOp::LooksBackdropNumberName => rg(summary, GlobalKey::Backdrop),
        HostOp::LooksSize => rf(summary, TargetField::Size),

        // Sound
        HostOp::SoundPlay | HostOp::SoundPlayUntilDone | HostOp::SoundStopAllSounds => {
            wg(summary, GlobalKey::Audio);
            summary.main_thread = true;
            summary.push_note(AccessNoteKind::MainThread, op.name(), "audio engine call");
        }
        HostOp::SoundChangeEffectBy | HostOp::SoundSetEffectTo | HostOp::SoundClearEffects => {
            wf(summary, TargetField::Sfx);
        }
        HostOp::SoundChangeVolumeBy | HostOp::SoundSetVolumeTo => {
            wf(summary, TargetField::Volume);
        }
        HostOp::SoundVolume => rf(summary, TargetField::Volume),

        // Event
        HostOp::EventBroadcast | HostOp::EventBroadcastAndWait => {
            summary.spawns_or_stops = true;
            summary.push_note(AccessNoteKind::Spawn, op.name(), "spawns broadcast hats");
            if let Some(arg) = args.first() {
                if let Some(name) = const_strings.get(arg) {
                    intent.broadcasts.insert(name.clone());
                }
            }
        }

        // Control
        HostOp::ControlCreateCloneOf => {
            summary.spawns_or_stops = true;
            summary.push_note(AccessNoteKind::Spawn, op.name(), "spawns clone target");
            intent.clones_target = true;
        }
        HostOp::ControlGetCounter => rg(summary, GlobalKey::Counter),
        HostOp::ControlIncrCounter | HostOp::ControlClearCounter => {
            wg(summary, GlobalKey::Counter);
        }

        // Sensing
        HostOp::SensingTouchingObject
        | HostOp::SensingTouchingColor
        | HostOp::SensingColorIsTouchingColor => {
            rf(summary, TargetField::X);
            rf(summary, TargetField::Y);
            rg(summary, GlobalKey::Io);
            summary.main_thread = true;
            summary.push_note(
                AccessNoteKind::MainThread,
                op.name(),
                "renderer hit-test requires main thread",
            );
        }
        HostOp::SensingDistanceTo => {
            rf(summary, TargetField::X);
            rf(summary, TargetField::Y);
            rg(summary, GlobalKey::Io);
        }
        HostOp::SensingAskAndWait => {
            wg(summary, GlobalKey::Io);
            summary.main_thread = true;
            summary.push_note(AccessNoteKind::MainThread, op.name(), "interactive prompt");
        }
        HostOp::SensingAnswer
        | HostOp::SensingKeyPressed
        | HostOp::SensingMouseDown
        | HostOp::SensingMouseX
        | HostOp::SensingMouseY
        | HostOp::SensingLoudness
        | HostOp::SensingLoud
        | HostOp::SensingCurrent
        | HostOp::SensingDaysSince2000
        | HostOp::SensingUsername => rg(summary, GlobalKey::Io),
        HostOp::SensingSetDragMode => wf(summary, TargetField::Drag),
        HostOp::SensingTimer => rg(summary, GlobalKey::Timer),
        HostOp::SensingResetTimer => wg(summary, GlobalKey::Timer),
        HostOp::SensingOf => {
            summary.var_dynamic = true;
            summary.has_unknown = true;
            summary.push_note(
                AccessNoteKind::VarDynamic,
                op.name(),
                "dynamic cross-target property/variable lookup",
            );
        }

        // Data UI monitors
        HostOp::DataShowVariable
        | HostOp::DataHideVariable
        | HostOp::DataShowList
        | HostOp::DataHideList => {
            wg(summary, GlobalKey::Monitor);
            summary.spawns_or_stops = true;
            summary.push_note(AccessNoteKind::Spawn, op.name(), "mutates monitor list");
        }

        // Pen
        HostOp::PenClear
        | HostOp::PenStamp
        | HostOp::PenDown
        | HostOp::PenUp
        | HostOp::PenSetColorToColor
        | HostOp::PenChangeColorParamBy
        | HostOp::PenSetColorParamTo
        | HostOp::PenChangeSizeBy
        | HostOp::PenSetSizeTo
        | HostOp::PenSetHueLegacy
        | HostOp::PenChangeHueLegacy
        | HostOp::PenSetShadeLegacy
        | HostOp::PenChangeShadeLegacy => {
            wg(summary, GlobalKey::Pen);
            summary.main_thread = true;
            summary.push_note(AccessNoteKind::MainThread, op.name(), "pen canvas mutation");
        }
    }
}

struct UnionFind {
    parent: Vec<usize>,
}

impl UnionFind {
    fn new(n: usize) -> Self {
        Self {
            parent: (0..n).collect(),
        }
    }

    fn find(&mut self, mut x: usize) -> usize {
        while self.parent[x] != x {
            self.parent[x] = self.parent[self.parent[x]];
            x = self.parent[x];
        }
        x
    }

    fn union(&mut self, a: usize, b: usize) {
        let ra = self.find(a);
        let rb = self.find(b);
        if ra != rb {
            if ra < rb {
                self.parent[rb] = ra;
            } else {
                self.parent[ra] = rb;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{OpNode, Procedure, Script, TargetKind, TypeMask, ValType, VarDecl, VarFacts};

    fn make_var(id: VarId, name: &str, scope: VariableScope) -> VarDecl {
        VarDecl {
            id,
            scratch_id: format!("v_{id}"),
            name: name.to_string(),
            scope,
            initial_number: 0.0,
            facts: VarFacts::default(),
        }
    }

    fn make_script(id: u32, hat: HatKind, ops: Vec<OpNode>) -> Script {
        Script {
            id,
            hat,
            restart_existing: true,
            edge_activated: false,
            single_spawn: false,
            warp: true,
            may_yield: false,
            body: Region {
                params: Vec::new(),
                ops,
            },
            source: None,
        }
    }

    #[test]
    fn disjoint_var_writes_land_in_separate_parallel_groups() {
        let mut m = Module::empty("disjoint");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![
                make_var(0, "a", VariableScope::Global),
                make_var(1, "b", VariableScope::Global),
            ],
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![
                make_script(
                    0,
                    HatKind::GreenFlag,
                    vec![
                        OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::void(Op::VarSetF64 { var: 0, value: 0 }),
                    ],
                ),
                make_script(
                    1,
                    HatKind::GreenFlag,
                    vec![
                        OpNode::single(Op::ConstF64(2.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::void(Op::VarSetF64 { var: 1, value: 0 }),
                    ],
                ),
            ],
        });

        let g = analyze_dependencies(&m);
        assert!(g.conflicts.is_empty());
        assert_eq!(g.parallel_groups, vec![vec![0], vec![1]]);
        assert!(g.scripts[0].worker_safe());
        assert!(g.scripts[1].worker_safe());
    }

    #[test]
    fn read_read_on_same_var_does_not_conflict() {
        let mut m = Module::empty("rr");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![make_var(0, "x", VariableScope::Global)],
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![
                make_script(
                    0,
                    HatKind::GreenFlag,
                    vec![OpNode::single(Op::VarGetF64(0), 0, ValType::F64, TypeMask::NUMBER)],
                ),
                make_script(
                    1,
                    HatKind::GreenFlag,
                    vec![OpNode::single(Op::VarGetF64(0), 0, ValType::F64, TypeMask::NUMBER)],
                ),
            ],
        });

        let g = analyze_dependencies(&m);
        assert!(g.conflicts.is_empty());
        assert_eq!(g.parallel_groups, vec![vec![0], vec![1]]);
    }

    #[test]
    fn write_read_on_global_var_across_targets_conflicts() {
        let mut m = Module::empty("global_wr");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![make_var(0, "score", VariableScope::Global)],
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![make_script(
                0,
                HatKind::GreenFlag,
                vec![
                    OpNode::single(Op::ConstF64(5.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                    OpNode::void(Op::VarSetF64 { var: 0, value: 0 }),
                ],
            )],
        });
        m.targets.push(Target {
            id: 1,
            kind: TargetKind::Sprite,
            name: "Sprite1".to_string(),
            variables: vec![make_var(0, "score", VariableScope::Global)],
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![make_script(
                0,
                HatKind::GreenFlag,
                vec![OpNode::single(Op::VarGetF64(0), 0, ValType::F64, TypeMask::NUMBER)],
            )],
        });

        let g = analyze_dependencies(&m);
        assert_eq!(g.conflicts, vec![(0, 1)]);
        assert_eq!(g.parallel_groups, vec![vec![0, 1]]);
    }

    #[test]
    fn fine_grained_target_fields_avoid_false_conflicts() {
        let mut m = Module::empty("fields");
        m.targets.push(Target {
            id: 1,
            kind: TargetKind::Sprite,
            name: "Sprite1".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![
                // Writes X only
                make_script(
                    0,
                    HatKind::GreenFlag,
                    vec![
                        OpNode::single(Op::ConstF64(10.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::void(Op::Host {
                            op: HostOp::MotionSetX,
                            args: vec![0],
                        }),
                    ],
                ),
                // Reads Costume only (different TargetField -> no conflict!)
                make_script(
                    1,
                    HatKind::GreenFlag,
                    vec![OpNode::single(
                        Op::Host {
                            op: HostOp::LooksCostumeNumberName,
                            args: Vec::new(),
                        },
                        0,
                        ValType::Any,
                        TypeMask::ANY,
                    )],
                ),
            ],
        });

        let g = analyze_dependencies(&m);
        assert!(g.conflicts.is_empty());
        assert_eq!(g.parallel_groups, vec![vec![0], vec![1]]);
        assert!(g.scripts[0].main_thread);
        assert!(!g.scripts[0].worker_safe());
        assert!(g.scripts[1].worker_safe());
    }

    #[test]
    fn sensing_of_records_var_dynamic_and_note() {
        let mut m = Module::empty("sensing_of");
        m.targets.push(Target {
            id: 1,
            kind: TargetKind::Sprite,
            name: "Sprite1".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![make_script(
                0,
                HatKind::GreenFlag,
                vec![OpNode::single(
                    Op::Host {
                        op: HostOp::SensingOf,
                        args: Vec::new(),
                    },
                    0,
                    ValType::Any,
                    TypeMask::ANY,
                )],
            )],
        });

        let g = analyze_dependencies(&m);
        assert!(g.scripts[0].var_dynamic);
        assert!(g.scripts[0].has_unknown);
        assert!(
            g.scripts[0]
                .notes
                .iter()
                .any(|n| n.kind == AccessNoteKind::VarDynamic)
        );
    }

    #[test]
    fn builds_broadcast_and_clone_spawn_edges() {
        let mut m = Module::empty("spawns");
        let go_sid = m.intern_string("go");
        m.targets.push(Target {
            id: 1,
            kind: TargetKind::Sprite,
            name: "Sprite1".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![
                make_script(
                    0,
                    HatKind::GreenFlag,
                    vec![
                        OpNode::single(Op::ConstStr(go_sid), 0, ValType::Str, TypeMask::STRING),
                        OpNode::void(Op::Host {
                            op: HostOp::EventBroadcast,
                            args: vec![0],
                        }),
                        OpNode::void(Op::Host {
                            op: HostOp::ControlCreateCloneOf,
                            args: Vec::new(),
                        }),
                    ],
                ),
                make_script(1, HatKind::Broadcast("go".to_string()), Vec::new()),
                make_script(2, HatKind::CloneStart, Vec::new()),
            ],
        });

        let g = analyze_dependencies(&m);
        assert!(g.spawn_edges.contains(&SpawnEdge {
            from_script: 0,
            to_script: 1,
            kind: SpawnKind::Broadcast("go".to_string()),
        }));
        assert!(g.spawn_edges.contains(&SpawnEdge {
            from_script: 0,
            to_script: 2,
            kind: SpawnKind::Clone,
        }));
        let dot = g.to_dot();
        assert!(dot.contains("broadcast:go"));
        assert!(dot.contains("clone"));
    }

    #[test]
    fn recursive_procedure_call_terminates_with_cycle_guard() {
        let mut m = Module::empty("rec");
        let p_sid = m.intern_string("loop");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![make_var(0, "x", VariableScope::Global)],
            lists: Vec::new(),
            procedures: vec![Procedure {
                id: 0,
                proccode: p_sid,
                warp: true,
                may_yield: false,
                is_recursive: true,
                params: Vec::new(),
                return_type: None,
                effects: EffectMask::READS_VAR,
                body: Region {
                    params: Vec::new(),
                    ops: vec![
                        OpNode::single(Op::VarGetF64(0), 0, ValType::F64, TypeMask::NUMBER),
                        OpNode::void(Op::CtrlCall {
                            proc_id: 0,
                            args: Vec::new(),
                        }),
                    ],
                },
            }],
            scripts: vec![make_script(
                0,
                HatKind::GreenFlag,
                vec![OpNode::void(Op::CtrlCall {
                    proc_id: 0,
                    args: Vec::new(),
                })],
            )],
        });

        let g = analyze_dependencies(&m);
        assert!(g.scripts[0].reads.contains(&MemKey::Var {
            target_id: 0,
            var_id: 0
        }));
    }
}
