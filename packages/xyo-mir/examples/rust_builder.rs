use anyhow::Result;
use xyo_mir::ir::{
    HatKind, ListDecl, ListFacts, Module, Op, OpNode, Region, Script, Target, TargetKind,
    TypeMask, ValType, VarDecl, VarFacts, VariableScope, verify_module,
};
use xyo_mir::opt::optimize_module;
use xyo_mir::printer::print_module;

fn main() -> Result<()> {
    // Build a list addition loop: for i in 1..=4: C[i] = A[i] + B[i]
    let mut module = Module::empty("list_add_demo");
    let body = Region {
        params: Vec::new(),
        ops: vec![
            OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
            OpNode::void(Op::CtrlForEach {
                var: 0,
                count: 0,
                init_args: Vec::new(),
                body: Region {
                    params: Vec::new(),
                    ops: vec![
                        OpNode::single(Op::VarGetF64(0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(Op::F64ToI64(1), 2, ValType::I64, TypeMask::NUMBER_POS_INT),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 2 },
                            3,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 1, index: 2 },
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(Op::F64Add(3, 4), 5, ValType::F64, TypeMask::NUMBER_REAL),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 2,
                            index: 2,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ],
                },
            }),
        ],
    };

    module.targets.push(Target {
        id: 0,
        kind: TargetKind::Stage,
        name: "Stage".to_string(),
        variables: vec![VarDecl {
            id: 0,
            scratch_id: "v_i".to_string(),
            name: "i".to_string(),
            scope: VariableScope::Global,
            initial_number: 0.0,
            facts: VarFacts {
                type_mask: TypeMask::NUMBER_POS_INT,
                ..Default::default()
            },
        }],
        lists: vec![
            ListDecl {
                id: 0,
                scratch_id: "l_a".to_string(),
                name: "A".to_string(),
                scope: VariableScope::Global,
                initial_numbers: vec![1.0, 2.0, 3.0, 4.0],
                facts: ListFacts {
                    elem_mask: TypeMask::NUMBER_REAL,
                    dense_numeric: true,
                    ..Default::default()
                },
            },
            ListDecl {
                id: 1,
                scratch_id: "l_b".to_string(),
                name: "B".to_string(),
                scope: VariableScope::Global,
                initial_numbers: vec![10.0, 20.0, 30.0, 40.0],
                facts: ListFacts {
                    elem_mask: TypeMask::NUMBER_REAL,
                    dense_numeric: true,
                    ..Default::default()
                },
            },
            ListDecl {
                id: 2,
                scratch_id: "l_c".to_string(),
                name: "C".to_string(),
                scope: VariableScope::Global,
                initial_numbers: vec![0.0, 0.0, 0.0, 0.0],
                facts: ListFacts {
                    elem_mask: TypeMask::NUMBER_REAL,
                    dense_numeric: true,
                    ..Default::default()
                },
            },
        ],
        procedures: Vec::new(),
        scripts: vec![Script {
            id: 0,
            hat: HatKind::GreenFlag,
            restart_existing: true,
            edge_activated: false,
            single_spawn: true,
            warp: true,
            may_yield: false,
            body,
            source: None,
        }],
    });

    println!("=== Before opt ===");
    println!("{}", print_module(&module));

    let stats = optimize_module(&mut module);
    verify_module(&module)?;

    println!("=== After opt ({stats:?}) ===");
    println!("{}", print_module(&module));
    Ok(())
}
