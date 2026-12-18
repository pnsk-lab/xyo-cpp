use std::collections::HashMap;

use serde::{Deserialize, Serialize};

use crate::ir::types::{EffectMask, TypeMask, ValType};

/// Specification for a pluggable Scratch extension block (e.g., music, translate,
/// TurboWarp extensions, or user-defined custom blocks).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ExtBlockSpec {
    /// Full Scratch opcode, e.g. `"music_playNoteForBeats"` or `"tw_getLastKeyPressed"`.
    pub opcode: String,
    /// Ordered input names to lower into `Op::ExtCall.args`.
    #[serde(default)]
    pub input_names: Vec<String>,
    /// Ordered field names to capture into `Op::ExtCall.fields`.
    #[serde(default)]
    pub field_names: Vec<String>,
    /// Result type for reporter blocks (`None` for statement blocks).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub result_type: Option<(ValType, TypeMask)>,
    /// Static side-effect classification (e.g. `PURE`, `READS_HOST`, `WRITES_HOST | MAY_YIELD`).
    pub effects: EffectMask,
}

/// Registry of pluggable extension block specifications used during SB3 -> IR lowering.
#[derive(Debug, Default, Clone)]
pub struct ExtensionRegistry {
    specs: HashMap<String, ExtBlockSpec>,
}

impl ExtensionRegistry {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn register(&mut self, spec: ExtBlockSpec) {
        self.specs.insert(spec.opcode.clone(), spec);
    }

    pub fn get(&self, opcode: &str) -> Option<&ExtBlockSpec> {
        self.specs.get(opcode)
    }

    pub fn is_empty(&self) -> bool {
        self.specs.is_empty()
    }

    pub fn len(&self) -> usize {
        self.specs.len()
    }
}
