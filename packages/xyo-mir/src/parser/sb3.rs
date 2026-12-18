use std::collections::BTreeMap;
use std::fs::File;
use std::io::Read;
use std::path::Path;

use anyhow::{Context, Result, anyhow};
use serde::{Deserialize, Serialize};
use serde_json::Value as JsonValue;
use zip::ZipArchive;

/// Parsed Scratch 3.0 project AST (completely independent of IR).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3Project {
    pub name: String,
    pub targets: Vec<Sb3Target>,
    pub monitors: Vec<JsonValue>,
    pub extensions: Vec<String>,
    pub meta: JsonValue,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3Target {
    pub is_stage: bool,
    pub name: String,
    pub variables: Vec<Sb3Variable>,
    pub lists: Vec<Sb3List>,
    pub broadcasts: BTreeMap<String, String>,
    pub blocks: BTreeMap<String, Sb3Block>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3Variable {
    pub id: String,
    pub name: String,
    pub value: JsonValue,
    pub is_cloud: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3List {
    pub id: String,
    pub name: String,
    pub values: Vec<JsonValue>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3Block {
    pub id: String,
    pub opcode: String,
    pub next: Option<String>,
    pub parent: Option<String>,
    pub inputs: BTreeMap<String, JsonValue>,
    pub fields: BTreeMap<String, Vec<JsonValue>>,
    pub top_level: bool,
    pub mutation: Option<Sb3Mutation>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Sb3Mutation {
    pub proccode: Option<String>,
    pub warp: bool,
    pub argument_ids: Vec<String>,
    pub argument_names: Vec<String>,
}

/// Parse a `.sb3` archive or raw `project.json` file into an `Sb3Project` AST.
pub fn parse_sb3_file(path: &Path) -> Result<Sb3Project> {
    let name = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("project")
        .to_string();
    let json_text = if path.extension().and_then(|s| s.to_str()) == Some("sb3") {
        let file = File::open(path).with_context(|| format!("failed to open {}", path.display()))?;
        let mut archive = ZipArchive::new(file)?;
        let mut proj = archive
            .by_name("project.json")
            .context("project.json not found in .sb3 archive")?;
        let mut buf = String::new();
        proj.read_to_string(&mut buf)?;
        buf
    } else {
        std::fs::read_to_string(path)
            .with_context(|| format!("failed to read {}", path.display()))?
    };
    parse_sb3_json(&json_text, name)
}

/// Parse a `project.json` string into an `Sb3Project` AST.
pub fn parse_sb3_json(json_str: &str, name: impl Into<String>) -> Result<Sb3Project> {
    let root: JsonValue = serde_json::from_str(json_str).context("invalid project.json")?;
    let targets_arr = root
        .get("targets")
        .and_then(|v| v.as_array())
        .ok_or_else(|| anyhow!("project.json missing targets array"))?;

    let mut targets = Vec::with_capacity(targets_arr.len());
    for t_val in targets_arr {
        let is_stage = t_val
            .get("isStage")
            .and_then(|v| v.as_bool())
            .unwrap_or(false);
        let t_name = t_val
            .get("name")
            .and_then(|v| v.as_str())
            .unwrap_or("Target")
            .to_string();

        let mut variables = Vec::new();
        if let Some(vars_obj) = t_val.get("variables").and_then(|v| v.as_object()) {
            for (id, entry) in vars_obj {
                if let Some(arr) = entry.as_array() {
                    let v_name = arr
                        .first()
                        .and_then(|v| v.as_str())
                        .unwrap_or("")
                        .to_string();
                    let value = arr.get(1).cloned().unwrap_or(JsonValue::from(0));
                    let is_cloud = arr.get(2).and_then(|v| v.as_bool()).unwrap_or(false);
                    variables.push(Sb3Variable {
                        id: id.clone(),
                        name: v_name,
                        value,
                        is_cloud,
                    });
                }
            }
        }

        let mut lists = Vec::new();
        if let Some(lists_obj) = t_val.get("lists").and_then(|v| v.as_object()) {
            for (id, entry) in lists_obj {
                if let Some(arr) = entry.as_array() {
                    let l_name = arr
                        .first()
                        .and_then(|v| v.as_str())
                        .unwrap_or("")
                        .to_string();
                    let values = arr
                        .get(1)
                        .and_then(|v| v.as_array())
                        .cloned()
                        .unwrap_or_default();
                    lists.push(Sb3List {
                        id: id.clone(),
                        name: l_name,
                        values,
                    });
                }
            }
        }

        let mut broadcasts = BTreeMap::new();
        if let Some(bc_obj) = t_val.get("broadcasts").and_then(|v| v.as_object()) {
            for (id, val) in bc_obj {
                if let Some(s) = val.as_str() {
                    broadcasts.insert(id.clone(), s.to_string());
                }
            }
        }

        let mut blocks = BTreeMap::new();
        if let Some(blocks_obj) = t_val.get("blocks").and_then(|v| v.as_object()) {
            for (bid, bval) in blocks_obj {
                let Some(bobj) = bval.as_object() else {
                    continue;
                };
                let opcode = bobj
                    .get("opcode")
                    .and_then(|v| v.as_str())
                    .unwrap_or("")
                    .to_string();
                let next = bobj.get("next").and_then(|v| v.as_str()).map(str::to_string);
                let parent = bobj
                    .get("parent")
                    .and_then(|v| v.as_str())
                    .map(str::to_string);
                let top_level = bobj
                    .get("topLevel")
                    .and_then(|v| v.as_bool())
                    .unwrap_or(false);

                let mut inputs = BTreeMap::new();
                if let Some(in_obj) = bobj.get("inputs").and_then(|v| v.as_object()) {
                    for (k, v) in in_obj {
                        inputs.insert(k.clone(), v.clone());
                    }
                }

                let mut fields = BTreeMap::new();
                if let Some(f_obj) = bobj.get("fields").and_then(|v| v.as_object()) {
                    for (k, v) in f_obj {
                        if let Some(arr) = v.as_array() {
                            fields.insert(k.clone(), arr.clone());
                        }
                    }
                }

                let mutation = bobj.get("mutation").and_then(|m| m.as_object()).map(|m| {
                    let proccode = m.get("proccode").and_then(|v| v.as_str()).map(str::to_string);
                    let warp = match m.get("warp") {
                        Some(JsonValue::Bool(b)) => *b,
                        Some(JsonValue::String(s)) => s == "true",
                        _ => false,
                    };
                    let parse_json_str_array = |key: &str| -> Vec<String> {
                        m.get(key)
                            .and_then(|v| v.as_str())
                            .and_then(|s| serde_json::from_str::<Vec<String>>(s).ok())
                            .unwrap_or_default()
                    };
                    Sb3Mutation {
                        proccode,
                        warp,
                        argument_ids: parse_json_str_array("argumentids"),
                        argument_names: parse_json_str_array("argumentnames"),
                    }
                });

                blocks.insert(
                    bid.clone(),
                    Sb3Block {
                        id: bid.clone(),
                        opcode,
                        next,
                        parent,
                        inputs,
                        fields,
                        top_level,
                        mutation,
                    },
                );
            }
        }

        targets.push(Sb3Target {
            is_stage,
            name: t_name,
            variables,
            lists,
            broadcasts,
            blocks,
        });
    }

    let monitors = root
        .get("monitors")
        .and_then(|v| v.as_array())
        .cloned()
        .unwrap_or_default();
    let extensions = root
        .get("extensions")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|v| v.as_str().map(str::to_string))
                .collect()
        })
        .unwrap_or_default();
    let meta = root.get("meta").cloned().unwrap_or(JsonValue::Null);

    Ok(Sb3Project {
        name: name.into(),
        targets,
        monitors,
        extensions,
        meta,
    })
}
