#!/usr/bin/env python3
"""`xyo optimize` の漸化式（線形 recurrence）デモ sb3 を生成する。

  python3 tests/fixtures/gen_optimize_fib.py [out.sb3]

warp 手続き fib の中で
    repeat n { set t to a + b; set a to b; set b to t }
を実行し、結果 b をリスト output に追加する（a=0,b=1 で b=fib(n+1)）。
optimize はこのループをガード付き行列累乗 O(log n) に変換し、次のような
実行時検査に外れた場合だけ元の逐次ループへフォールバックする:
  - n が 2..61（この漸化式の厳密整数範囲）
  - a,b,t が整数かつ |値| <= 256
"""
import hashlib
import json
import os
import sys
import zipfile

BG_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">
<rect width="480" height="360" fill="#f7f9fc"/>
<text x="240" y="42" font-family="sans-serif" font-size="18" text-anchor="middle" fill="#334">xyo optimize demo: linear recurrence</text>
</svg>'''
SPRITE_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96" viewBox="0 0 96 96">
<rect x="8" y="8" width="80" height="80" rx="12" fill="#8a5cf6"/>
<text x="48" y="58" font-family="sans-serif" font-size="36" text-anchor="middle" fill="#fff">F</text>
</svg>'''


def make_project(n=60):
    b = {}
    counter = [0]

    def nid(prefix="b"):
        counter[0] += 1
        return f"{prefix}{counter[0]}"

    def put(bid, opcode, parent=None, next_id=None, inputs=None, fields=None,
            top_level=False, shadow=False, mutation=None):
        obj = {"opcode": opcode, "next": next_id, "parent": parent,
               "inputs": inputs or {}, "fields": fields or {},
               "topLevel": bool(top_level), "shadow": bool(shadow)}
        if top_level:
            obj["x"] = 0
            obj["y"] = 0
        if mutation is not None:
            obj["mutation"] = mutation
        b[bid] = obj
        return bid

    def var(name, vid):
        return [3, [12, name, vid], [4, "0"]]

    def add(parent, left, right):
        bid = nid()
        put(bid, "operator_add", parent=parent)
        b[bid]["inputs"] = {"NUM1": left, "NUM2": right}
        return [3, bid, [4, "0"]]

    def set_var(name, vid, value, parent=None):
        bid = nid()
        put(bid, "data_setvariableto", parent=parent,
            fields={"VARIABLE": [name, vid]})
        b[bid]["inputs"] = {"VALUE": value}
        return bid

    def chain(ids, parent):
        if not ids:
            return
        b[ids[0]]["parent"] = parent
        for x, y in zip(ids, ids[1:]):
            b[x]["next"] = y
            b[y]["parent"] = x

    # fib procedure body
    t_set = set_var("t", "vt", add(None, var("a", "va"), var("b", "vb")))
    # fix parent of the operator_add block to t_set
    for bid, blk in b.items():
        if isinstance(blk, dict) and blk.get("opcode") == "operator_add" and blk.get("parent") is None:
            blk["parent"] = t_set
    a_set = set_var("a", "va", var("b", "vb"))
    b_set = set_var("b", "vb", var("t", "vt"))
    repeat_id = nid()
    put(repeat_id, "control_repeat")
    body = [t_set, a_set, b_set]
    chain(body, repeat_id)
    b[repeat_id]["inputs"] = {
        "TIMES": var("n", "vn"),
        "SUBSTACK": [2, body[0]],
    }
    out_add = nid()
    put(out_add, "data_addtolist", parent=None, fields={"LIST": ["output", "lout"]})
    b[out_add]["inputs"] = {"ITEM": var("b", "vb")}
    fib_body = [repeat_id, out_add]
    chain(fib_body, "fib_def")

    put("fib_def", "procedures_definition", parent=None, next_id=fib_body[0],
        inputs={"custom_block": [1, "fib_proto"]}, top_level=True)
    put("fib_proto", "procedures_prototype", parent="fib_def", shadow=True,
        mutation={"tagName": "mutation", "children": [],
                  "proccode": "fib", "argumentids": "[]",
                  "argumentnames": "[]", "argumentdefaults": "[]",
                  "warp": "true"})
    chain(fib_body, "fib_def")

    # main script: clear output, set a=0,b=1,n=60, call fib
    del_out = nid()
    put(del_out, "data_deletealloflist", fields={"LIST": ["output", "lout"]})
    set_a = set_var("a", "va", [1, [4, "0"]], del_out)
    set_b = set_var("b", "vb", [1, [4, "1"]], set_a)
    set_n = set_var("n", "vn", [1, [4, str(n)]], set_b)
    call = nid()
    put(call, "procedures_call", parent=set_n,
        mutation={"tagName": "mutation", "children": [],
                  "proccode": "fib", "argumentids": "[]", "warp": "true"})
    hat = nid("hat")
    put(hat, "event_whenflagclicked", top_level=True, next_id=del_out)
    chain([del_out, set_a, set_b, set_n, call], hat)

    bg = BG_SVG.encode()
    sp = SPRITE_SVG.encode()
    bg_id = hashlib.md5(bg).hexdigest()
    sp_id = hashlib.md5(sp).hexdigest()
    project = {
        "targets": [
            {"isStage": True, "name": "Stage",
             "variables": {}, "lists": {}, "broadcasts": {},
             "blocks": {}, "comments": {},
             "costumes": [{"name": "backdrop", "dataFormat": "svg",
                           "assetId": bg_id, "md5ext": bg_id + ".svg",
                           "rotationCenterX": 240, "rotationCenterY": 180}],
             "sounds": [], "currentCostume": 0, "volume": 100,
             "layerOrder": 0, "tempo": 60, "videoTransparency": 50,
             "videoState": "on", "textToSpeechLanguage": None},
            {"isStage": False, "name": "Fib",
             "variables": {"va": ["a", 0], "vb": ["b", 1],
                           "vt": ["t", 0], "vn": ["n", n]},
             "lists": {"lout": ["output", []]},
             "broadcasts": {}, "blocks": b, "comments": {},
             "costumes": [{"name": "fib", "dataFormat": "svg",
                           "assetId": sp_id, "md5ext": sp_id + ".svg",
                           "rotationCenterX": 48, "rotationCenterY": 48}],
             "sounds": [], "currentCostume": 0, "volume": 100,
             "visible": True, "x": 0, "y": 0, "size": 100,
             "direction": 90, "draggable": False,
             "rotationStyle": "all around", "layerOrder": 1},
        ],
        "monitors": [], "extensions": [], "meta": {"semver": "3.0.0"},
    }
    return project, {bg_id + ".svg": bg, sp_id + ".svg": sp}


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "examples/optimize_fib.sb3"
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    project, assets = make_project()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("project.json", json.dumps(project, separators=(",", ":")))
        for name, data in assets.items():
            z.writestr(name, data)
    print("wrote", out)


if __name__ == "__main__":
    main()
