pub mod analysis;
pub mod cli;
pub mod ir;
pub mod lower;
pub mod opt;
pub mod parser;
pub mod printer;

#[cfg(test)]
mod tests {
    use crate::ir::verify_module;
    use crate::lower::lower_project;
    use crate::opt::optimize_module;
    use crate::parser::parse_sb3_json;
    use crate::printer::print_module;

    #[test]
    fn e2e_parse_lower_opt_verify_and_print() {
        let project_json = r#"{
            "targets": [{
                "isStage": true,
                "name": "Stage",
                "variables": { "v1": ["counter", 0] },
                "lists": {},
                "broadcasts": {},
                "blocks": {
                    "hat": { "opcode": "event_whenflagclicked", "next": "rep", "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
                    "rep": { "opcode": "control_repeat", "next": null, "parent": "hat", "inputs": { "TIMES": [1, [6, "10"]], "SUBSTACK": [2, "chg"] }, "fields": {}, "topLevel": false },
                    "chg": { "opcode": "data_changevariableby", "next": null, "parent": "rep", "inputs": { "VALUE": [3, "add", [4, "0"]] }, "fields": { "VARIABLE": ["counter", "v1"] }, "topLevel": false },
                    "add": { "opcode": "operator_add", "next": null, "parent": "chg", "inputs": { "NUM1": [1, [4, "2"]], "NUM2": [1, [4, "3"]] }, "fields": {}, "topLevel": false }
                }
            }],
            "monitors": [],
            "extensions": [],
            "meta": { "semver": "3.0.0" }
        }"#;

        let ast = parse_sb3_json(project_json, "e2e_counter").expect("parse sb3");
        let mut module = lower_project(&ast).expect("lower to IR");
        verify_module(&module).expect("verify unoptimized IR");

        let _stats = optimize_module(&mut module);
        verify_module(&module).expect("verify optimized IR");

        let printed = print_module(&module);
        assert!(printed.contains("e2e_counter"));
        assert!(printed.contains("@counter"));

        let json = serde_json::to_string_pretty(&module).expect("serialize JSON");
        let roundtrip: crate::ir::Module = serde_json::from_str(&json).expect("deserialize JSON");
        assert_eq!(module, roundtrip);
    }
}
