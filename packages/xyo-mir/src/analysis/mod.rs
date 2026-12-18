//! Script-level thread dependency, conflict, and event-spawn analysis.

mod deps;

pub use deps::{
    AccessNote, AccessNoteKind, DependencyGraph, GlobalKey, MemKey, ScriptSummary, SpawnEdge,
    SpawnKind, TargetField, analyze_dependencies,
};
