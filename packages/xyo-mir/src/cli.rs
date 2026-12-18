use std::path::{Path, PathBuf};

use anyhow::{Context, Result};
use clap::{Parser, Subcommand, ValueEnum};

use crate::analysis::analyze_dependencies;
use crate::ir::{Module, verify_module};
use crate::lower::lower_project;
use crate::opt::optimize_module;
use crate::parser::parse_sb3_file;
use crate::printer::print_module;

#[derive(Debug, Parser)]
#[command(name = "xyo-mir")]
#[command(about = "Pure Scratch Structured SSA IR toolkit (parser / lower / opt / printer)")]
pub struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Debug, Subcommand)]
enum Command {
    /// Parse .sb3 / project.json and lower to IR (JSON or human-readable text).
    Lower {
        input: PathBuf,
        #[arg(short, long)]
        output: Option<PathBuf>,
        #[arg(long, value_enum, default_value_t = OutFormat::Text)]
        format: OutFormat,
        #[arg(long)]
        opt: bool,
    },
    /// Run optimization layers on a MIR JSON (or .sb3 / project.json).
    Opt {
        input: PathBuf,
        #[arg(short, long)]
        output: Option<PathBuf>,
        #[arg(long, value_enum, default_value_t = OutFormat::Json)]
        format: OutFormat,
    },
    /// Pretty-print a MIR JSON (or .sb3 / project.json) in human-readable form.
    Print {
        input: PathBuf,
        #[arg(long)]
        opt: bool,
    },
    /// Verify a MIR JSON (or .sb3 / project.json).
    Verify { input: PathBuf },
    /// Analyze script memory dependencies & parallel execution groups (JSON or Graphviz DOT).
    Deps {
        input: PathBuf,
        #[arg(long)]
        dot: bool,
    },
}

#[derive(Debug, Clone, Copy, ValueEnum)]
enum OutFormat {
    Json,
    Text,
}

fn load_module(path: &Path) -> Result<Module> {
    if path.extension().and_then(|s| s.to_str()) == Some("sb3") {
        let project = parse_sb3_file(path)?;
        return lower_project(&project);
    }
    let text = std::fs::read_to_string(path)
        .with_context(|| format!("failed to read {}", path.display()))?;
    if let Ok(m) = serde_json::from_str::<Module>(&text) {
        return Ok(m);
    }
    let project = parse_sb3_file(path)?;
    lower_project(&project)
}

pub fn run() -> Result<()> {
    let cli = Cli::parse();
    match cli.command {
        Command::Lower {
            input,
            output,
            format,
            opt,
        } => {
            let project = parse_sb3_file(&input)?;
            let mut module = lower_project(&project)?;
            if opt {
                optimize_module(&mut module);
            }
            verify_module(&module)?;
            let rendered = match format {
                OutFormat::Json => serde_json::to_string_pretty(&module)?,
                OutFormat::Text => print_module(&module),
            };
            if let Some(out) = output {
                std::fs::write(&out, rendered)?;
            } else {
                println!("{rendered}");
            }
        }
        Command::Opt {
            input,
            output,
            format,
        } => {
            let mut module = load_module(&input)?;
            let stats = optimize_module(&mut module);
            verify_module(&module)?;
            let rendered = match format {
                OutFormat::Json => serde_json::to_string_pretty(&module)?,
                OutFormat::Text => print_module(&module),
            };
            if let Some(out) = output {
                std::fs::write(&out, rendered)?;
            } else {
                println!("{rendered}");
            }
            eprintln!("opt stats: {stats:?}");
        }
        Command::Print { input, opt } => {
            let mut module = load_module(&input)?;
            if opt {
                optimize_module(&mut module);
            }
            verify_module(&module)?;
            println!("{}", print_module(&module));
        }
        Command::Verify { input } => {
            let module = load_module(&input)?;
            verify_module(&module)?;
            println!("ok: {} ({} targets)", module.name, module.targets.len());
        }
        Command::Deps { input, dot } => {
            let mut module = load_module(&input)?;
            optimize_module(&mut module);
            let graph = analyze_dependencies(&module);
            if dot {
                println!("{}", graph.to_dot());
            } else {
                println!("{}", serde_json::to_string_pretty(&graph)?);
            }
        }
    }
    Ok(())
}
