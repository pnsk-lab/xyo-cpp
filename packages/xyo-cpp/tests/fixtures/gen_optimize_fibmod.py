#!/usr/bin/env python3
"""`xyo optimize` の漸化式（fib mod）デモ sb3 を生成する。

  python3 tests/fixtures/gen_optimize_fibmod.py [out.sb3]

warp 手続き fib の中で
    repeat n { set t to (a + b) mod m; set a to b; set b to t }
を実行し、結果 b をリスト output に追加する（a=0,b=1,n=1e9,m=1e6 →
fib(1e9+1) mod 1e6 = 937501）。optimize は法 m 付きの行列累乗
（O(log n)、積は |m|<=2^26 で厳密整数）へ変換し、実行時ガードを
外れたら元の逐次ループへフォールバックする。
"""
import hashlib
import json
import os
import sys
import zipfile

BG_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">
<rect width="480" height="360" fill="#f7f9fc"/>
<text x="240" y="42" font-family="sans-serif" font-size="18" text-anchor="middle" fill="#334">xyo optimize demo: fib mod m</text>
</svg>'''
SPRITE_SVG = '''<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96" viewBox="0 0 96 96">
<rect x="8" y="8" width="80" height="80" rx="12" fill="#0f9d8a"/>
<text x="48" y="58" font-family="sans-serif" font-size="36" text-anchor="middle" fill="#fff">%</text>
</svg>'''


def make_project(n=1000000000, m=1000000):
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

    def chain(ids, parent):
        if not ids:
            return
        b[ids[0]]["parent"] = parent
        for x, y in zip(ids, ids[1:]):
            b[x]["next"] = y
            b[y]["parent"] = x

    def set_var(name, vid, value, parent=None):
        bid = nid()
        put(bid, "data_setvariableto", parent=parent,
            fields={"VARIABLE": [name, vid]})
        b[bid]["inputs"] = {"VALUE": value}
        return bid

    # t = (a + b) mod m
    tset = nid()
    put(tset, "data_setvariableto", fields={"VARIABLE": ["t", "vt"]})
    sum_id = nid()
    put(sum_id, "operator_add", parent=tset,
        inputs={"NUM1": var("a", "va"), "NUM2": var("b", "vb")})
    mod_id = nid()
    put(mod_id, "operator_mod", parent=tset,
        inputs={"NUM1": [3, sum_id, [4, "0"]],
                "NUM2": var("m", "vm")})
    b[tset]["inputs"] = {"VALUE": [3, mod_id, [4, "0"]]}
    aset = set_var("a", "va", var("b", "vb"))
    bset = set_var("b", "vb", var("t", "vt"))
    chain([tset, aset, bset], "rep")
    rep = nid()
    put(rep, "control_repeat",
        inputs={"TIMES": var("n", "vn"), "SUBSTACK": [2, tset]})
    outadd = nid()
    put(outadd, "data_addtolist", fields={"LIST": ["output", "lout"]},
        inputs={"ITEM": var("b", "vb")})
    chain([rep, outadd], "fib_def")
    put("fib_def", "procedures_definition", top_level=True, next_id=rep,
        inputs={"custom_block": [1, "fib_proto"]})
    put("fib_proto", "procedures_prototype", parent="fib_def", shadow=True,
        mutation={"tagName": "mutation", "children": [],
                  "proccode": "fib", "argumentids": "[]",
                  "argumentnames": "[]", "argumentdefaults": "[]",
                  "warp": "true"})
    chain([rep, outadd], "fib_def")

    delout = nid()
    put(delout, "data_deletealloflist", fields={"LIST": ["output", "lout"]})
    seta = set_var("a", "va", [1, [4, "0"]], delout)
    setb = set_var("b", "vb", [1, [4, "1"]], seta)
    setn = set_var("n", "vn", [1, [4, str(n)]], setb)
    setm = set_var("m", "vm", [1, [4, str(m)]], setn)
    call = nid()
    put(call, "procedures_call", parent=setm,
        mutation={"tagName": "mutation", "children": [],
                  "proccode": "fib", "argumentids": "[]", "warp": "true"})
    outmain = nid()
    put(outmain, "data_addtolist", fields={"LIST": ["output", "lout"]},
        inputs={"ITEM": var("b", "vb")})
    hat = nid("hat")
    put(hat, "event_whenflagclicked", top_level=True)
    chain([hat, delout, seta, setb, setn, setm, call, outmain], None)
    b[hat]["parent"] = None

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
            {"isStage": False, "name": "FibMod",
             "variables": {"va": ["a", 0], "vb": ["b", 1],
                           "vt": ["t", 0], "vn": ["n", n], "vm": ["m", m]},
             "lists": {"lout": ["output", []]},
             "broadcasts": {}, "blocks": b, "comments": {},
             "costumes": [{"name": "fibmod", "dataFormat": "svg",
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
    out = sys.argv[1] if len(sys.argv) > 1 else "examples/optimize_fibmod.sb3"
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    project, assets = make_project()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("project.json", json.dumps(project, separators=(",", ":")))
        for name, data in assets.items():
            z.writestr(name, data)
    print("wrote", out)


if __name__ == "__main__":
    main()
