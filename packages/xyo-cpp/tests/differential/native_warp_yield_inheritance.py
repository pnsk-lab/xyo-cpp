#!/usr/bin/env python3
"""Differential regression: runtime warp inheritance at loop-yield points.

Scratch warp mode is inherited: a non-warp procedure called from a warp
procedure runs in warp mode (isWarp=1), so its loops must not yield on every
iteration; only the 64-iteration warp budget check applies.  Called from a
non-warp context the same procedure yields every iteration.

The native x86 lowering used to decide this from the static `warp` attribute
of `xyo.loop_yield` alone, so a non-warp procedure invoked from a warp caller
yielded on every iteration (millions of yields in real projects such as TFG's
scanline renderer).  LLVM and the interpreter use the runtime `isWarp` flag.

Two green-flag scripts race around a shared counter `b`:

  warp fixture:    script A calls a warp procedure that calls a non-warp
                   procedure looping `a += 1` 200000 times, then records
                   `rec = b`.
  nonwarp fixture: script A calls the same non-warp procedure directly.

Script B increments `b` 20000 times in a non-warp loop.  With correct warp
inheritance A's loop runs without yielding, so `rec` stays tiny (0 or 1);
without inheritance A yields every iteration and `rec` reaches ~20000.
"""
from __future__ import annotations

import argparse
import io
import json
import os
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

LOOP_A = "200000"
LOOP_B = "20000"


def make_fixture(path: Path, warp_call: bool) -> None:
    blocks: dict = {}

    def add(bid, opcode, nxt=None, parent=None, inputs=None, fields=None,
            top=False, shadow=False, mutation=None):
        block = {"opcode": opcode, "next": nxt, "parent": parent,
                 "inputs": inputs or {}, "fields": fields or {}}
        if top:
            block["topLevel"] = True
        if shadow:
            block["shadow"] = True
        if mutation:
            block["mutation"] = mutation
        blocks[bid] = block

    def mutation(proccode, warp):
        return {
            "tagName": "mutation", "children": [],
            "proccode": proccode,
            "argumentids": "[]", "argumentnames": "[]",
            "argumentdefaults": "[]", "warp": warp,
        }

    # Script A: green flag -> (call outer ->) call work -> set rec = b
    add("hatA", "event_whenflagclicked", nxt="callA", top=True)
    if warp_call:
        add("callA", "procedures_call", nxt="setrec", parent="hatA",
            mutation=mutation("outer", "true"))
        add("defA", "procedures_definition", nxt="callB_in_A", top=True,
            inputs={"custom_block": [1, "protoA"]})
        add("protoA", "procedures_prototype", parent="defA", shadow=True,
            mutation=mutation("outer", "true"))
        add("callB_in_A", "procedures_call", nxt=None, parent="defA",
            mutation=mutation("work", "false"))
    else:
        add("callA", "procedures_call", nxt="setrec", parent="hatA",
            mutation=mutation("work", "false"))
    add("setrec", "data_setvariableto", nxt=None, parent="callA",
        inputs={"VALUE": [3, "bvar"]}, fields={"VARIABLE": ["rec", "rid"]})
    add("bvar", "data_variable", parent="setrec",
        fields={"VARIABLE": ["b", "bid"]})

    # work (non-warp): repeat 200000 { change a by 1 }
    add("defB", "procedures_definition", nxt="rep", top=True,
        inputs={"custom_block": [1, "protoB"]})
    add("protoB", "procedures_prototype", parent="defB", shadow=True,
        mutation=mutation("work", "false"))
    add("rep", "control_repeat", nxt=None, parent="defB",
        inputs={"TIMES": [1, [4, LOOP_A]], "SUBSTACK": [2, "chgA"]},
        fields={})
    add("chgA", "data_changevariableby", nxt=None, parent="rep",
        inputs={"VALUE": [1, [4, "1"]]}, fields={"VARIABLE": ["a", "aid"]})

    # Script B: green flag -> repeat 20000 { change b by 1 }
    add("hatB", "event_whenflagclicked", nxt="repB", top=True)
    add("repB", "control_repeat", nxt=None, parent="hatB",
        inputs={"TIMES": [1, [4, LOOP_B]], "SUBSTACK": [2, "chgB"]},
        fields={})
    add("chgB", "data_changevariableby", nxt=None, parent="repB",
        inputs={"VALUE": [1, [4, "1"]]}, fields={"VARIABLE": ["b", "bid"]})

    target = {
        "isStage": False, "name": "Sprite1",
        "variables": {"aid": ["a", 0], "bid": ["b", 0], "rid": ["rec", 0]},
        "lists": {}, "broadcasts": {}, "blocks": blocks, "comments": {},
        "currentCostume": 0,
        "costumes": [{"name": "c", "dataFormat": "svg", "assetId": "a",
                      "md5ext": "svg", "rotationCenterX": 0,
                      "rotationCenterY": 0}],
        "sounds": [], "volume": 100, "layerOrder": 0, "tempo": 60,
        "videoTransparency": 50, "textToSpeechLanguage": None,
    }
    stage = {
        "isStage": True, "name": "Stage", "variables": {}, "lists": {},
        "broadcasts": {}, "blocks": {}, "comments": {}, "currentCostume": 0,
        "costumes": [{"name": "b", "dataFormat": "svg", "assetId": "bb",
                      "md5ext": "svg", "rotationCenterX": 240,
                      "rotationCenterY": 180}],
        "sounds": [], "volume": 100, "layerOrder": 0, "tempo": 60,
        "videoTransparency": 50, "textToSpeechLanguage": None,
    }
    project = {
        "targets": [stage, target], "monitors": [], "extensions": [],
        "meta": {"semver": "3.0.0", "vm": "0.0.0", "agent": ""},
    }
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("project.json", json.dumps(project))
        zf.writestr("a.svg",
                    '<svg xmlns="http://www.w3.org/2000/svg" width="1" '
                    'height="1"></svg>')
        zf.writestr("bb.svg",
                    '<svg xmlns="http://www.w3.org/2000/svg" width="480" '
                    'height="360"></svg>')
    path.write_bytes(buf.getvalue())


def run_mode(binary: Path, sb3: Path, mode: str):
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    env["XYO_DUMPVARS"] = "1"
    env["XYO_SEED"] = "42"
    if mode == "interp":
        env["XYO_JIT_DISABLE"] = "1"
    else:
        env["XYO_JIT_BACKEND"] = mode
        env["XYO_MLIR"] = "1"
        env["XYO_JIT_MODE"] = "eager"
        if mode == "native":
            env["XYO_NATIVE_VERBOSE"] = "1"
    res = subprocess.run(
        [str(binary), "run", str(sb3), "--fps", "0"], cwd=ROOT, env=env,
        capture_output=True, text=True, timeout=60,
    )
    if res.returncode:
        raise AssertionError(
            f"{mode}: exited {res.returncode}: {res.stderr[-500:]}")
    if mode == "native" and "[native] compiled" not in res.stderr:
        raise AssertionError(
            f"native backend did not compile the fixture: {res.stderr[-500:]}")
    values = {}
    for line in res.stdout.splitlines():
        line = line.strip()
        if not line.startswith("var Sprite1/"):
            continue
        name = line.split("/", 1)[1].split("[", 1)[0]
        if name in ("a", "b", "rec"):
            values[name] = line.rsplit("=", 1)[1].strip()
    return values


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default=str(ROOT / "build" / "xyo"))
    args = parser.parse_args()
    binary = Path(args.binary)
    if not binary.exists():
        print(f"missing binary: {binary}", file=sys.stderr)
        return 2

    checks = 0
    failures = 0
    with tempfile.TemporaryDirectory(prefix="xyo-warp-yield-") as tmp:
        tmpdir = Path(tmp)
        warp_sb3 = tmpdir / "warp_inherit.sb3"
        plain_sb3 = tmpdir / "nonwarp_proc.sb3"
        make_fixture(warp_sb3, warp_call=True)
        make_fixture(plain_sb3, warp_call=False)
        for mode in ("interp", "llvm", "native"):
            for label, sb3, want_rec_small in (
                ("warp-inherited procedure", warp_sb3, True),
                ("direct non-warp procedure", plain_sb3, False),
            ):
                values = run_mode(binary, sb3, mode)
                checks += 2
                ok_a = values.get("a") == LOOP_A
                ok_b = values.get("b") == LOOP_B
                rec_raw = values.get("rec")
                ok_rec = False
                if rec_raw is not None:
                    try:
                        rec = float(rec_raw)
                        ok_rec = rec < 1000 if want_rec_small else rec > 10000
                    except ValueError:
                        ok_rec = False
                if not (ok_a and ok_b and ok_rec):
                    failures += 1
                    print(f"FAIL [{mode}] {label}: {values}")
                else:
                    print(f"ok   [{mode}] {label}: rec={rec_raw}")
    print(f"{checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
