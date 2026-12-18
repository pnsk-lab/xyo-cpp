#!/usr/bin/env python3
"""`xyo optimize` のデモ用 sb3 を生成する。

  python3 tests/fixtures/gen_optimize_demo.py [out.sb3]

4x4 の行列積 C = A * B を計算する Scratch プロジェクト:
  - setup  : 行列 A/B を 16 要素に初期化（非 warp、optimize が warp 化＆展開）
  - matmul : 3 重 repeat 4 の行列積（warp。最内ループと addValue 呼び出しを最適化）
  - addValue %s : acc に引数を足す小さな手続き（optimize がインライン化）
  - 定数式 `(2 * 2) - (2 * 2)` を C の初期値に、`1 - 1` を acc の初期値に使う
    （optimize が定数畳み込み）
最終結果はリスト C に 16 要素。`xyo run --print-list C` で確認できる。
"""
import hashlib
import json
import os
import sys
import zipfile

BG_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">
<rect width="480" height="360" fill="#f7f9fc"/>
<rect x="16" y="16" width="448" height="328" fill="#ffffff" stroke="#d0d7e2"/>
<text x="240" y="42" font-family="sans-serif" font-size="18" text-anchor="middle" fill="#334">xyo optimize demo: 4x4 matmul</text>
</svg>'''

CAT_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96" viewBox="0 0 96 96">
<rect x="8" y="8" width="80" height="80" rx="12" fill="#4c8bf5"/>
<text x="48" y="58" font-family="sans-serif" font-size="36" text-anchor="middle" fill="#fff">M</text>
</svg>'''


class Builder:
    def __init__(self):
        self.blocks = {}
        self.n = 0

    def new_id(self, prefix="b"):
        self.n += 1
        return f"{prefix}{self.n}"

    def put(self, bid, opcode, parent=None, next_id=None, inputs=None,
            fields=None, top_level=False, shadow=False, mutation=None):
        b = {
            "opcode": opcode,
            "next": next_id,
            "parent": parent,
            "inputs": inputs or {},
            "fields": fields or {},
            "topLevel": bool(top_level),
            "shadow": bool(shadow),
        }
        if top_level:
            b["x"] = 0
            b["y"] = 0
        if mutation is not None:
            b["mutation"] = mutation
        self.blocks[bid] = b
        return bid

    # ---- expression helpers: return the input descriptor array ----
    def expr(self, parent, e):
        kind = e[0]
        if kind == "num":
            return [1, [4, str(e[1])]]
        if kind == "whole":
            return [1, [6, str(e[1])]]
        if kind == "str":
            return [1, [10, e[1]]]
        if kind == "var":
            return [3, [12, e[1], e[2]], [4, "0"]]
        if kind in ("add", "sub", "mul", "mod"):
            opcode = {
                "add": "operator_add",
                "sub": "operator_subtract",
                "mul": "operator_multiply",
                "mod": "operator_mod",
            }[kind]
            bid = self.new_id()
            self.put(bid, opcode, parent=parent)
            a = self.expr(bid, e[1])
            b = self.expr(bid, e[2])
            self.blocks[bid]["inputs"] = {"NUM1": a, "NUM2": b}
            return [3, bid, [4, "0"]]
        if kind == "item":
            list_name, list_id, index_expr = e[1], e[2], e[3]
            bid = self.new_id()
            self.put(bid, "data_itemoflist", parent=parent,
                     fields={"LIST": [list_name, list_id]})
            idx = self.expr(bid, index_expr)
            self.blocks[bid]["inputs"] = {"INDEX": idx}
            return [3, bid, [7, "1"]]
        raise ValueError(f"unknown expr {e!r}")

    # ---- statement builders ----
    def set_var(self, name, vid, value_expr, parent=None):
        bid = self.new_id()
        self.put(bid, "data_setvariableto", parent=parent,
                 fields={"VARIABLE": [name, vid]})
        self.blocks[bid]["inputs"] = {"VALUE": self.expr(bid, value_expr)}
        return bid

    def change_var(self, name, vid, value_expr, parent=None):
        bid = self.new_id()
        self.put(bid, "data_changevariableby", parent=parent,
                 fields={"VARIABLE": [name, vid]})
        self.blocks[bid]["inputs"] = {"VALUE": self.expr(bid, value_expr)}
        return bid

    def list_delete_all(self, name, lid, parent=None):
        bid = self.new_id()
        self.put(bid, "data_deletealloflist", parent=parent,
                 fields={"LIST": [name, lid]})
        return bid

    def list_add(self, name, lid, value_expr, parent=None):
        bid = self.new_id()
        self.put(bid, "data_addtolist", parent=parent,
                 fields={"LIST": [name, lid]})
        self.blocks[bid]["inputs"] = {"ITEM": self.expr(bid, value_expr)}
        return bid

    def list_replace(self, name, lid, index_expr, value_expr, parent=None):
        bid = self.new_id()
        self.put(bid, "data_replaceitemoflist", parent=parent,
                 fields={"LIST": [name, lid]})
        idx = self.expr(bid, index_expr)
        val = self.expr(bid, value_expr)
        self.blocks[bid]["inputs"] = {"INDEX": idx, "ITEM": val}
        return bid

    def repeat(self, times, body_ids, parent=None):
        bid = self.new_id()
        self.put(bid, "control_repeat", parent=parent)
        self.blocks[bid]["inputs"] = {
            "TIMES": [1, [6, str(times)]],
            "SUBSTACK": [2, body_ids[0]],
        }
        self.link(body_ids, bid)
        return bid

    def link(self, ids, parent):
        if not ids:
            return
        self.blocks[ids[0]]["parent"] = parent
        for a, b in zip(ids, ids[1:]):
            self.blocks[a]["next"] = b
            self.blocks[b]["parent"] = a

    def proc_def(self, bid, proto_id, proccode, body_ids, parent=None,
                 arg_ids=None, arg_names=None, arg_defaults=None, warp=False,
                 arg_shadow_id=None):
        arg_ids = arg_ids or []
        arg_names = arg_names or []
        arg_defaults = arg_defaults or []
        mutation = {
            "tagName": "mutation", "children": [],
            "proccode": proccode,
            "argumentids": json.dumps(arg_ids),
            "argumentnames": json.dumps(arg_names),
            "argumentdefaults": json.dumps(arg_defaults),
            "warp": "true" if warp else "false",
        }
        self.put(bid, "procedures_definition", parent=parent,
                 next_id=body_ids[0] if body_ids else None,
                 inputs={"custom_block": [1, proto_id]},
                 top_level=True)
        pin = {}
        if arg_ids and arg_shadow_id:
            pin[arg_ids[0]] = [1, arg_shadow_id]
        self.put(proto_id, "procedures_prototype", parent=bid,
                 inputs=pin, shadow=True, mutation=mutation)
        if arg_ids and arg_shadow_id:
            self.put(arg_shadow_id, "argument_reporter_string_number",
                     parent=proto_id,
                     fields={"VALUE": [arg_names[0], None]}, shadow=True)
        self.link(body_ids, bid)

    def proc_call(self, proccode, parent=None, arg_ids=None, args=None,
                  warp=False):
        arg_ids = arg_ids or []
        mutation = {
            "tagName": "mutation", "children": [],
            "proccode": proccode,
            "argumentids": json.dumps(arg_ids),
            "warp": "true" if warp else "false",
        }
        bid = self.new_id()
        self.put(bid, "procedures_call", parent=parent, mutation=mutation)
        inputs = {}
        for aid, arg_expr in (args or {}).items():
            if isinstance(arg_expr, list):
                inputs[aid] = self.expr(bid, arg_expr)
            else:
                inputs[aid] = arg_expr
        self.blocks[bid]["inputs"] = inputs
        return bid

    def arg_reporter(self, name, parent):
        bid = self.new_id()
        self.put(bid, "argument_reporter_string_number", parent=parent,
                 fields={"VALUE": [name, None]})
        return bid


def build_sb3():
    b = Builder()
    # Variables
    V_ROW, V_COL, V_K, V_ACC, V_I = "v_row", "v_col", "v_k", "v_acc", "v_i"
    L_A, L_B, L_C = "l_A", "l_B", "l_C"

    # ---- setup: 16 要素を初期化 ----
    s0 = b.list_delete_all("A", L_A)
    s1 = b.list_delete_all("B", L_B)
    s2 = b.list_delete_all("C", L_C)
    s3 = b.set_var("i", V_I, ("num", 0))
    # repeat 16 本体
    a_mod = ("mod", ("var", "i", V_I), ("num", 5))
    a_val = ("add", a_mod, ("num", 1))
    b_mod = ("mod", ("mul", ("var", "i", V_I), ("num", 3)), ("num", 5))
    b_val = ("add", b_mod, ("num", 1))
    c_zero = ("sub", ("mul", ("num", 2), ("num", 2)),
              ("mul", ("num", 2), ("num", 2)))
    body_add_a = b.list_add("A", L_A, a_val)
    body_add_b = b.list_add("B", L_B, b_val)
    body_add_c = b.list_add("C", L_C, c_zero)
    body_inc_i = b.change_var("i", V_I, ("num", 1))
    body_init = [body_add_a, body_add_b, body_add_c, body_inc_i]
    b.link(body_init, None)
    loop_setup = b.repeat(16, body_init)
    b.link([loop_setup], "setup_def")
    b.link([s0, s1, s2, s3, loop_setup], "setup_def")
    b.proc_def("setup_def", "setup_proto", "setup",
               [s0, s1, s2, s3, loop_setup], warp=False)

    # ---- addValue(val): acc に val を足す ----
    change_acc = b.change_var("acc", V_ACC, ("num", 0))  # placeholder
    argrep = b.arg_reporter("val", change_acc)
    b.blocks[change_acc]["inputs"]["VALUE"] = [3, argrep, [10, "0"]]
    b.proc_def("add_def", "add_proto", "addValue %s", [change_acc],
               arg_ids=["argval"], arg_names=["val"], arg_defaults=["0"],
               warp=False, arg_shadow_id="add_proto_arg")
    b.blocks[change_acc]["parent"] = "add_def"

    # ---- matmul: 3 重 repeat 4 ----
    # innermost: call addValue( (item A idxA) * (item B idxB) ); change k by 1
    idx_a = ("add", ("add", ("mul", ("var", "row", V_ROW), ("num", 4)),
                     ("var", "k", V_K)), ("num", 1))
    idx_b = ("add", ("add", ("mul", ("var", "k", V_K), ("num", 4)),
                     ("var", "col", V_COL)), ("num", 1))
    prod = ("mul", ("item", "A", L_A, idx_a), ("item", "B", L_B, idx_b))
    inner_call_placeholder = b.proc_call("addValue %s", arg_ids=["argval"],
                                         args={})
    # attach product input after creation (needs expression parented to call)
    b.blocks[inner_call_placeholder]["inputs"]["argval"] = b.expr(
        inner_call_placeholder, prod)
    inner_inc_k = b.change_var("k", V_K, ("num", 1))
    inner_body = [inner_call_placeholder, inner_inc_k]
    b.link(inner_body, None)
    inner_loop = b.repeat(4, inner_body)

    # outer-inner body: set acc=0; set k=0; inner loop; replace C[idx]; col++
    set_acc = b.set_var("acc", V_ACC, ("sub", ("num", 1), ("num", 1)))
    set_k = b.set_var("k", V_K, ("num", 0))
    idx_c = ("add", ("add", ("mul", ("var", "row", V_ROW), ("num", 4)),
                     ("var", "col", V_COL)), ("num", 1))
    replace_c = b.list_replace("C", L_C, idx_c, ("var", "acc", V_ACC))
    inc_col = b.change_var("col", V_COL, ("num", 1))
    mid_body = [set_acc, set_k, inner_loop, replace_c, inc_col]
    b.link(mid_body, None)
    mid_loop = b.repeat(4, mid_body)

    # outer body: set col=0; mid loop; row++
    set_col = b.set_var("col", V_COL, ("num", 0))
    inc_row = b.change_var("row", V_ROW, ("num", 1))
    outer_body = [set_col, mid_loop, inc_row]
    b.link(outer_body, None)
    outer_loop = b.repeat(4, outer_body)

    set_row = b.set_var("row", V_ROW, ("num", 0))
    b.proc_def("matmul_def", "matmul_proto", "matmul",
               [set_row, outer_loop], warp=True)

    # ---- green flag script ----
    hat = b.new_id("hat")
    b.put(hat, "event_whenflagclicked", top_level=True)
    call_setup = b.proc_call("setup", parent=hat)
    call_matmul = b.proc_call("matmul", parent=call_setup, warp=True)
    b.blocks[hat]["next"] = call_setup
    b.blocks[call_setup]["next"] = call_matmul
    b.blocks[call_matmul]["next"] = None

    # First statement parents must point to definitions after chaining.
    # (link() above already fixed chains, but top-level script parents are
    #  patched here.)
    b.link([call_setup, call_matmul], hat)

    bg = BG_SVG.encode()
    cat = CAT_SVG.encode()
    bg_id = hashlib.md5(bg).hexdigest()
    cat_id = hashlib.md5(cat).hexdigest()
    project = {
        "targets": [
            {
                "isStage": True, "name": "Stage",
                "variables": {}, "lists": {}, "broadcasts": {},
                "blocks": {}, "comments": {},
                "costumes": [{
                    "name": "backdrop", "dataFormat": "svg",
                    "assetId": bg_id, "md5ext": bg_id + ".svg",
                    "rotationCenterX": 240, "rotationCenterY": 180,
                }],
                "sounds": [], "currentCostume": 0, "volume": 100,
                "layerOrder": 0, "tempo": 60, "videoTransparency": 50,
                "videoState": "on", "textToSpeechLanguage": None,
            },
            {
                "isStage": False, "name": "MatMul",
                "variables": {
                    V_ROW: ["row", 0],
                    V_COL: ["col", 0],
                    V_K: ["k", 0],
                    V_ACC: ["acc", 0],
                    V_I: ["i", 0],
                },
                "lists": {
                    L_A: ["A", []],
                    L_B: ["B", []],
                    L_C: ["C", []],
                },
                "broadcasts": {}, "blocks": b.blocks, "comments": {},
                "costumes": [{
                    "name": "matmul", "dataFormat": "svg",
                    "assetId": cat_id, "md5ext": cat_id + ".svg",
                    "rotationCenterX": 48, "rotationCenterY": 48,
                }],
                "sounds": [], "currentCostume": 0, "volume": 100,
                "visible": True, "x": 0, "y": 0, "size": 100,
                "direction": 90, "draggable": False,
                "rotationStyle": "all around", "layerOrder": 1,
            },
        ],
        "monitors": [], "extensions": [], "meta": {"semver": "3.0.0"},
    }
    return project, {bg_id + ".svg": bg, cat_id + ".svg": cat}


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "examples/optimize_demo.sb3"
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    project, assets = build_sb3()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("project.json", json.dumps(project, separators=(",", ":")))
        for name, data in assets.items():
            z.writestr(name, data)
    print("wrote", out)


if __name__ == "__main__":
    main()
