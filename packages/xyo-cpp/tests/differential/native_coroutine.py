#!/usr/bin/env python3
"""Differential regression: native stackless coroutine lowering.

The native x86-64 backend lowers eligible scripts whose entry and reachable
acyclic procedure graph suspend only through supported sites (loop_yield /
warp_yield, wait / wait_until / bcastwait / empty_repeat, blocking direct
helpers expanded to begin/step form, sound volume changes, and synchronous
parfor.try).  Entry roots and lazily-allocated child procedure frames are
heap-allocated and driven as stackless coroutines instead of Fibers.  The
scheduler contract is identical to the LLVM switched-resume path (coroResume /
coroDone / coroDestroy + JitCtx::coroHandle/coroFrame plus child frames in
coroFrames scanned as GC roots while suspended).

This test builds small self-contained projects and checks:

  loops        nested repeat / repeat_until / while / if-else; frame state
               across suspend/resume must match the interpreter exactly.
  stop_forever forever + "stop this script" inside the coroutine entry.
  proc_call    loop calling non-yielding statement and reporter procedures
               (out-of-line calls that complete before any suspension).
  gc_strings   strings/lists kept live across yields while a 1 MiB GC
               threshold forces collection; the suspended heap frame is the
               only root for those values.
  wait_loop    a loop containing `wait` is lowered as begin/poll/suspend
               (xyo.wait); the old Fiber fallback is no longer needed.
  stop_all     a second script stops all scripts while the first is suspended
               inside a loop coroutine; the handle must be destroyed cleanly.
  yield_calls  Phase 2: procedures that themselves suspend (nested call chain,
               entry -> outer -> spin); the call sites propagate suspension
               and resume child frames lazily.
  yield_reporter  a yielding reporter procedure with an argument and return
               value called inside a loop (result delivered in rax across
               suspend/resume).
  yield_six_args  a yielding reporter with 6 arguments (2 on the stack) to
               verify argument evaluation/cleanup before suspension.
  yield_warp_inherit  warped procedure calling a non-warp yielding procedure
               (warp inheritance across suspend/resume) plus a non-warp
               yielding procedure called directly from the entry.
  yield_stop_proc  "stop this script" inside a yielding procedure must unwind
               through the coroutine call sites and complete the script.
  yield_stop_all_proc  "stop all" inside a yielding procedure; leftover child
               handles are released by clear_frames on retirement.
  yield_stop_all_nested  external stop all while the main script is
               suspended inside a child coroutine frame (retirement must
               destroy the root handle and clear_frames the child handles).
  yield_recursion  a recursive procedure with a yielding loop must fall back
               to coro=0 (cycles are not stackless-lowered).
  yield_gc_proc  GC stress (1 MiB threshold) with the allocating loop inside
               a yielding procedure (child frame is registered in coroFrames).
  wait_until   two scripts: one loops until x reaches 5, the other waits with
               xyo.wait_until (condition + scheduler yield) and then sets y.
  bcastwait    broadcast-and-wait between two scripts on the same target
               (sender xyo.bcastwait polls a receiver coroutine's completion).
  glide        motion_glidesecstoxy (begin/step poll loop in coroutine form),
               checking final coordinates.
  saysecs      looks_sayforsecs (bubble begin + one suspension) completes and
               the script continues.
  empty_repeat warp procedure with an empty repeat body (xyo.empty_repeat
               begin/step split helper instead of the Fiber loop).
  parfor       warp procedure with a parallel append loop (xyo.parfor.try is
               synchronous and worker bodies never yield; allowed in coro).
  compat_fallback  xyo.compat ops still fall back to Fiber (coro=0) because
               their C++ resume loop can yield internally.

For each fixture the final variable dump must agree across interpreter,
LLVM, native Fiber (XYO_NATIVE_CORO=0) and native coroutine
(XYO_NATIVE_CORO=1); native runs must report `coro=1` for eligible fixtures
and `coro=0` for the recursion/compat fixtures.
"""
from __future__ import annotations

import argparse
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class Builder:
    """Small SB3 block-graph builder for the fixtures below."""

    def __init__(self, variables=None, lists=None, broadcasts=None):
        self.blocks: dict = {}
        self.n = 0
        self.vars = dict(variables or {})
        self.lists = dict(lists or {})
        self.broadcasts = dict(broadcasts or {})
        self.procs: dict = {}

    def new(self, opcode, nxt=None, parent=None, inputs=None, fields=None,
            top=False, shadow=False, mutation=None):
        self.n += 1
        bid = f"b{self.n}"
        block = {"opcode": opcode, "next": nxt, "parent": parent,
                 "inputs": inputs or {}, "fields": fields or {},
                 "topLevel": top, "shadow": shadow}
        if mutation is not None:
            block["mutation"] = mutation
        self.blocks[bid] = block
        return bid

    # ---- expressions ----------------------------------------------------
    def num(self, v):
        return [1, [4, str(v)]]

    def text(self, s):
        return [1, [10, str(s)]]

    def var(self, name):
        bid = self.new("data_variable",
                       fields={"VARIABLE": [name, self.vars[name]]})
        return [3, bid, [10, ""]]

    def op(self, opcode, fields=None, inputs=None, boolean=False):
        bid = self.new(opcode, fields=fields or {}, inputs=inputs or {})
        return [2, bid] if boolean else [3, bid, [10, ""]]

    # ---- statements (chained via explicit next ids) ---------------------
    def stmt(self, opcode, fields=None, inputs=None, mutation=None):
        return self.new(opcode, fields=fields or {}, inputs=inputs or {},
                        mutation=mutation)

    def chain(self, items):
        """items: list of block ids created with parent=None; link next/parent."""
        for a, b in zip(items, items[1:]):
            self.blocks[a]["next"] = b
            self.blocks[b]["parent"] = a
        return items[0] if items else None

    def script(self, body, x=0, y=0):
        hat = self.new("event_whenflagclicked", top=True,
                       inputs={}, fields={})
        self.blocks[hat]["x"] = x
        self.blocks[hat]["y"] = y
        first = self.chain(body)
        self.blocks[hat]["next"] = first
        if first:
            self.blocks[first]["parent"] = hat
        return hat

    # ---- procedure helpers ---------------------------------------------
    def define(self, proccode, argnames, body, warp=False, reporter=False,
               x=0, y=0):
        argids = [f"arg{i}" for i in range(len(argnames))]
        mut = {
            "tagName": "mutation", "children": [],
            "proccode": proccode,
            "argumentids": json.dumps(argids),
            "argumentnames": json.dumps(argnames),
            "argumentdefaults": json.dumps(["0"] * len(argnames)),
            "warp": "true" if warp else "false",
            ("return" if reporter else "x-ret"): "true",
        }
        self.procs[proccode] = mut
        d = self.new("procedures_definition", top=True, inputs={},
                     fields={})
        self.blocks[d]["x"], self.blocks[d]["y"] = x, y
        proto = self.new("procedures_prototype", parent=d, shadow=True,
                         mutation=json.loads(json.dumps(mut)))
        self.blocks[d]["inputs"]["custom_block"] = [1, proto]
        for aid, an in zip(argids, argnames):
            sh = self.new("argument_reporter_string_number", parent=proto,
                          shadow=True, fields={"VALUE": [an, None]})
            self.blocks[proto]["inputs"][aid] = [1, sh]
        first = self.chain(body)
        self.blocks[d]["next"] = first
        if first:
            self.blocks[first]["parent"] = d
        return d

    def call(self, proccode, args=(), as_value=False):
        mut = json.loads(json.dumps(self.procs[proccode]))
        argids = json.loads(mut["argumentids"])
        inputs = dict(zip(argids, args))
        bid = self.new("procedures_call", inputs=inputs, mutation=mut)
        return [2, bid] if as_value else bid

    # ---- project write --------------------------------------------------
    def write(self, path: Path, extra_targets=None, extra_broadcasts=None):
        sprite_vars = {self.vars[n]: [n, 0] for n in self.vars}
        sprite_lists = {self.lists[n]: [n, []] for n in self.lists}
        stage_broadcasts = dict(self.broadcasts)
        stage_broadcasts.update(extra_broadcasts or {})
        sprite = {
            "isStage": False, "name": "Sprite1",
            "variables": sprite_vars, "lists": sprite_lists,
            "broadcasts": {}, "blocks": self.blocks, "comments": {},
            "currentCostume": 0,
            "costumes": [{"name": "c", "dataFormat": "svg", "assetId": "a",
                          "md5ext": "svg", "rotationCenterX": 0,
                          "rotationCenterY": 0}],
            "sounds": [], "volume": 100, "layerOrder": 0, "tempo": 60,
            "videoTransparency": 50, "textToSpeechLanguage": None,
        }
        stage = {
            "isStage": True, "name": "Stage", "variables": {}, "lists": {},
            "broadcasts": stage_broadcasts, "blocks": {}, "comments": {},
            "currentCostume": 0,
            "costumes": [{"name": "b", "dataFormat": "svg", "assetId": "bb",
                          "md5ext": "svg", "rotationCenterX": 240,
                          "rotationCenterY": 180}],
            "sounds": [], "volume": 100, "layerOrder": 0, "tempo": 60,
            "videoTransparency": 50, "textToSpeechLanguage": None,
        }
        targets = [stage, sprite] + list(extra_targets or [])
        project = {
            "targets": targets, "monitors": [], "extensions": [],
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


# ---------------------------------------------------------------- fixtures

def build_loops(b: Builder):
    v = b.vars
    # hat: x=0,y=0,z=0; repeat 1000 { ifelse x%2==0 {y+=1} else {y+=2}; x+=1 }
    # repeat_until x>=1005 { x+=1; y+=10 }
    # while x<1010 { x+=1; y+=1 }
    # repeat 10 { repeat 20 { z+=1 } }
    cond = b.op("operator_equals",
                inputs={"OPERAND1": b.op("operator_mod", inputs={
                    "NUM1": b.var("x"), "NUM2": b.num(2)}),
                        "OPERAND2": b.num(0)}, boolean=True)
    then_ch = b.stmt("data_changevariableby",
                     inputs={"VALUE": b.num(1)},
                     fields={"VARIABLE": ["y", v["y"]]})
    else_ch = b.stmt("data_changevariableby",
                     inputs={"VALUE": b.num(2)},
                     fields={"VARIABLE": ["y", v["y"]]})
    b.chain([then_ch])
    b.chain([else_ch])
    ifelse = b.stmt("control_if_else",
                    inputs={"CONDITION": cond, "SUBSTACK": [2, then_ch],
                            "SUBSTACK2": [2, else_ch]})
    b.blocks[then_ch]["parent"] = ifelse
    b.blocks[else_ch]["parent"] = ifelse
    incx = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                  fields={"VARIABLE": ["x", v["x"]]})
    b.chain([ifelse, incx])
    b.blocks[ifelse]["parent"] = None
    rep = b.stmt("control_repeat", inputs={"TIMES": b.num(1000),
                                           "SUBSTACK": [2, ifelse]})
    b.blocks[ifelse]["parent"] = rep

    # repeat until x >= 1005 { x += 1; y += 10 }
    cond_u = b.op("operator_not", inputs={
        "OPERAND": b.op("operator_lt", inputs={
            "OPERAND1": b.var("x"), "OPERAND2": b.num(1005)}, boolean=True)},
        boolean=True)
    ux = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["x", v["x"]]})
    uy = b.stmt("data_changevariableby", inputs={"VALUE": b.num(10)},
                fields={"VARIABLE": ["y", v["y"]]})
    b.chain([ux, uy])
    until = b.stmt("control_repeat_until",
                   inputs={"CONDITION": cond_u, "SUBSTACK": [2, ux]})
    b.blocks[ux]["parent"] = until

    # while x < 1010 { x += 1; y += 1 }
    cond_w = b.op("operator_lt", inputs={
        "OPERAND1": b.var("x"), "OPERAND2": b.num(1010)}, boolean=True)
    wx = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["x", v["x"]]})
    wy = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["y", v["y"]]})
    b.chain([wx, wy])
    whileb = b.stmt("control_while",
                    inputs={"CONDITION": cond_w, "SUBSTACK": [2, wx]})
    b.blocks[wx]["parent"] = whileb

    # repeat 10 { repeat 20 { z += 1 } }
    zin = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["z", v["z"]]})
    inner = b.stmt("control_repeat",
                   inputs={"TIMES": b.num(20), "SUBSTACK": [2, zin]})
    b.blocks[zin]["parent"] = inner
    outer = b.stmt("control_repeat",
                   inputs={"TIMES": b.num(10), "SUBSTACK": [2, inner]})
    b.blocks[inner]["parent"] = outer
    b.chain([rep, until, whileb, outer])
    b.blocks[rep]["parent"] = until
    b.blocks[until]["parent"] = whileb
    b.blocks[whileb]["parent"] = outer
    sx = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["x", v["x"]]})
    sy = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["y", v["y"]]})
    sz = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["z", v["z"]]})
    b.chain([sx, sy, sz, rep])
    b.blocks[rep]["parent"] = sz
    b.script([sx, sy, sz, rep])


def build_stop_forever(b: Builder):
    v = b.vars
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["a", v["a"]]})
    cond = b.op("operator_gt", inputs={
        "OPERAND1": b.var("a"), "OPERAND2": b.num(99999)}, boolean=True)
    stop = b.stmt("control_stop", fields={"STOP_OPTION": ["this script", None]})
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, stop]})
    b.blocks[stop]["parent"] = iff
    b.chain([inc, iff])
    b.blocks[iff]["parent"] = inc
    forever = b.stmt("control_forever", inputs={"SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = forever
    b.script([forever])


def build_proc_call(b: Builder):
    v = b.vars
    # def bump(): change t by 1     (statement proc, no yields)
    bi = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["t", v["t"]]})
    b.chain([bi])
    b.define("bump", [], [bi])

    # def inc %s (n): return n + 1  (reporter proc, no yields)
    arg = b.new("argument_reporter_string_number",
                fields={"VALUE": ["n", None]})
    plus = b.op("operator_add", inputs={
        "NUM1": [3, arg, [10, ""]], "NUM2": b.num(1)})
    ret = b.stmt("procedures_return", inputs={"VALUE": plus})
    b.chain([ret])
    b.define("inc %s", ["n"], [ret], reporter=True)

    # script: s=0; t=0; repeat 2000 { s = inc(s) }; repeat 1000 { bump() }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    call_inc = b.call("inc %s", [b.var("s")], as_value=True)
    set_s = b.stmt("data_setvariableto", inputs={"VALUE": call_inc},
                   fields={"VARIABLE": ["s", v["s"]]})
    rep1 = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(2000), "SUBSTACK": [2, set_s]})
    b.blocks[set_s]["parent"] = rep1
    call_bump = b.call("bump", [])
    rep2 = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(1000), "SUBSTACK": [2, call_bump]})
    b.blocks[call_bump]["parent"] = rep2
    b.chain([ss, st, rep1, rep2])
    b.blocks[rep1]["parent"] = st
    b.blocks[rep2]["parent"] = rep1
    b.script([ss, st, rep1, rep2])


def arg_value(b: Builder, name: str):
    """Standalone argument reporter block usable inside a procedure body."""
    bid = b.new("argument_reporter_string_number",
                fields={"VALUE": [name, None]})
    return [3, bid, [10, ""]]


def build_yield_proc_call(b: Builder):
    v = b.vars
    # def spin(): repeat 1000 { change s by 1 }
    inc_s = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["s", v["s"]]})
    b.chain([inc_s])
    spin_rep = b.stmt("control_repeat",
                      inputs={"TIMES": b.num(1000), "SUBSTACK": [2, inc_s]})
    b.blocks[inc_s]["parent"] = spin_rep
    b.define("spin", [], [spin_rep])
    # def outer(): repeat 5 { call spin(); change t by 1 }
    call_spin = b.call("spin", [])
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["t", v["t"]]})
    b.chain([call_spin, inc_t])
    outer_rep = b.stmt("control_repeat",
                       inputs={"TIMES": b.num(5), "SUBSTACK": [2, call_spin]})
    b.blocks[call_spin]["parent"] = outer_rep
    b.define("outer", [], [outer_rep])
    # entry: s=0; t=0; u=0; repeat 3 { call outer(); change u by 1 }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    su = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["u", v["u"]]})
    call_outer = b.call("outer", [])
    inc_u = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["u", v["u"]]})
    b.chain([call_outer, inc_u])
    entry_rep = b.stmt("control_repeat",
                       inputs={"TIMES": b.num(3), "SUBSTACK": [2, call_outer]})
    b.blocks[call_outer]["parent"] = entry_rep
    b.chain([ss, st, su, entry_rep])
    b.blocks[entry_rep]["parent"] = su
    b.script([ss, st, su, entry_rep])


def build_yield_reporter(b: Builder):
    v = b.vars
    # def addloops %s (n): s=0; repeat n { change s by 1 }; return s
    s0 = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    inc_s = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["s", v["s"]]})
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": arg_value(b, "n"),
                         "SUBSTACK": [2, inc_s]})
    b.blocks[inc_s]["parent"] = rep
    ret = b.stmt("procedures_return", inputs={"VALUE": b.var("s")})
    b.chain([s0, rep, ret])
    b.blocks[rep]["parent"] = s0
    b.blocks[ret]["parent"] = rep
    b.define("addloops %s", ["n"], [s0, rep, ret], reporter=True)
    # entry: s=0; t=0; repeat 5 { change t by call addloops(10) }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    callv = b.call("addloops %s", [b.num(10)], as_value=True)
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": callv},
                   fields={"VARIABLE": ["t", v["t"]]})
    loop = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(5), "SUBSTACK": [2, inc_t]})
    b.blocks[inc_t]["parent"] = loop
    b.chain([ss, st, loop])
    b.blocks[loop]["parent"] = st
    b.script([ss, st, loop])


def build_yield_six_args(b: Builder):
    v = b.vars
    names = ["a", "b", "c", "d", "e", "f"]
    # def sum6(a..f): s=0; repeat 3 { change s by a+b+c+d+e+f }; return s
    s0 = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    total = arg_value(b, names[0])
    for nm in names[1:]:
        total = b.op("operator_add", inputs={"NUM1": total,
                                             "NUM2": arg_value(b, nm)})
    inc = b.stmt("data_changevariableby", inputs={"VALUE": total},
                 fields={"VARIABLE": ["s", v["s"]]})
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(3), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    ret = b.stmt("procedures_return", inputs={"VALUE": b.var("s")})
    b.chain([s0, rep, ret])
    b.blocks[rep]["parent"] = s0
    b.blocks[ret]["parent"] = rep
    b.define("sum6 %s %s %s %s %s %s", names, [s0, rep, ret], reporter=True)
    # entry: s=0; t=0; repeat 4 { change t by call sum6(1..6) }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    callv = b.call("sum6 %s %s %s %s %s %s",
                   [b.num(1), b.num(2), b.num(3), b.num(4), b.num(5),
                    b.num(6)], as_value=True)
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": callv},
                   fields={"VARIABLE": ["t", v["t"]]})
    loop = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(4), "SUBSTACK": [2, inc_t]})
    b.blocks[inc_t]["parent"] = loop
    b.chain([ss, st, loop])
    b.blocks[loop]["parent"] = st
    b.script([ss, st, loop])


def build_yield_warp_inherit(b: Builder):
    v = b.vars
    # def nw1(): repeat 50 { change s by 1 }   (non-warp, inherited warp)
    inc_s = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["s", v["s"]]})
    rep1 = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(50), "SUBSTACK": [2, inc_s]})
    b.blocks[inc_s]["parent"] = rep1
    b.define("nw1", [], [rep1])
    # def w(): warp; repeat 10 { change t by 1; call nw1() }
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["t", v["t"]]})
    call_nw1 = b.call("nw1", [])
    b.chain([inc_t, call_nw1])
    repw = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(10), "SUBSTACK": [2, inc_t]})
    b.blocks[inc_t]["parent"] = repw
    b.define("w", [], [repw], warp=True)
    # def nw2(): repeat 100 { change t by 1 }  (non-warp called from entry)
    inc_t2 = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                    fields={"VARIABLE": ["t", v["t"]]})
    rep2 = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(100), "SUBSTACK": [2, inc_t2]})
    b.blocks[inc_t2]["parent"] = rep2
    b.define("nw2", [], [rep2])
    # entry: s=0;t=0;u=0; repeat 5 { call w(); change u by 1 }; repeat 7 { call nw2() }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    su = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["u", v["u"]]})
    call_w = b.call("w", [])
    inc_u = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["u", v["u"]]})
    b.chain([call_w, inc_u])
    repa = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(5), "SUBSTACK": [2, call_w]})
    b.blocks[call_w]["parent"] = repa
    call_nw2 = b.call("nw2", [])
    repb = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(7), "SUBSTACK": [2, call_nw2]})
    b.blocks[call_nw2]["parent"] = repb
    b.chain([ss, st, su, repa, repb])
    b.blocks[repa]["parent"] = su
    b.blocks[repb]["parent"] = repa
    b.script([ss, st, su, repa, repb])


def build_yield_stop_proc(b: Builder):
    v = b.vars
    # def worker(): repeat 1000 { change s by 1; if s==500 { stop this script } }
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["s", v["s"]]})
    cond = b.op("operator_equals", inputs={
        "OPERAND1": b.var("s"), "OPERAND2": b.num(500)}, boolean=True)
    stop = b.stmt("control_stop", fields={"STOP_OPTION": ["this script", None]})
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, stop]})
    b.blocks[stop]["parent"] = iff
    b.chain([inc, iff])
    b.blocks[iff]["parent"] = inc
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(1000), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    b.define("worker", [], [rep])
    # entry: s=0; t=0; repeat 10 { call worker(); change t by 1 }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    callw = b.call("worker", [])
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["t", v["t"]]})
    b.chain([callw, inc_t])
    loop = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(10), "SUBSTACK": [2, callw]})
    b.blocks[callw]["parent"] = loop
    b.chain([ss, st, loop])
    b.blocks[loop]["parent"] = st
    b.script([ss, st, loop])


def build_yield_stop_all_proc(b: Builder):
    v = b.vars
    # def worker(): repeat 1000 { change s by 1; if s==300 { stop all } }
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["s", v["s"]]})
    cond = b.op("operator_equals", inputs={
        "OPERAND1": b.var("s"), "OPERAND2": b.num(300)}, boolean=True)
    stop = b.stmt("control_stop", fields={"STOP_OPTION": ["all", None]})
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, stop]})
    b.blocks[stop]["parent"] = iff
    b.chain([inc, iff])
    b.blocks[iff]["parent"] = inc
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(1000), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    b.define("worker", [], [rep])
    # entry: s=0; t=0; repeat 5 { call worker(); change t by 1 }
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    st = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["t", v["t"]]})
    callw = b.call("worker", [])
    inc_t = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["t", v["t"]]})
    b.chain([callw, inc_t])
    loop = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(5), "SUBSTACK": [2, callw]})
    b.blocks[callw]["parent"] = loop
    b.chain([ss, st, loop])
    b.blocks[loop]["parent"] = st
    b.script([ss, st, loop])


def build_yield_stop_all_nested(b: Builder, path: Path):
    """Main sprite calls a forever-yielding procedure; a second sprite runs
    a long loop and stops all while main is suspended inside the child frame."""
    v = b.vars
    inc_a = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["a", v["a"]]})
    b.chain([inc_a])
    forever = b.stmt("control_forever", inputs={"SUBSTACK": [2, inc_a]})
    b.blocks[inc_a]["parent"] = forever
    b.define("work", [], [forever])
    callw = b.call("work", [])
    b.script([callw])

    b2 = Builder({"b": "vb"}, {})
    bi = b2.stmt("data_changevariableby", inputs={"VALUE": b2.num(1)},
                 fields={"VARIABLE": ["b", "vb"]})
    rep = b2.stmt("control_repeat",
                  inputs={"TIMES": b2.num(50000), "SUBSTACK": [2, bi]})
    b2.blocks[bi]["parent"] = rep
    stop = b2.stmt("control_stop", fields={"STOP_OPTION": ["all", None]})
    b2.chain([rep, stop])
    b2.blocks[rep]["parent"] = None
    b2.blocks[stop]["parent"] = rep
    b2.script([rep, stop])
    sprite2 = {
        "isStage": False, "name": "Sprite2",
        "variables": {"vb": ["b", 0]}, "lists": {},
        "broadcasts": {}, "blocks": b2.blocks, "comments": {},
        "currentCostume": 0,
        "costumes": [{"name": "c", "dataFormat": "svg", "assetId": "a",
                      "md5ext": "svg", "rotationCenterX": 0,
                      "rotationCenterY": 0}],
        "sounds": [], "volume": 100, "layerOrder": 1, "tempo": 60,
        "videoTransparency": 50, "textToSpeechLanguage": None,
    }
    b.write(path, extra_targets=[sprite2])


def build_yield_recursion(b: Builder):
    v = b.vars
    # Pre-register the recursive procedure signature so the self-call inside
    # its body can be built before define() runs.
    b.procs["down %s"] = {
        "tagName": "mutation", "children": [], "proccode": "down %s",
        "argumentids": json.dumps(["arg0"]),
        "argumentnames": json.dumps(["n"]),
        "argumentdefaults": json.dumps(["0"]),
        "warp": "false", "x-ret": "true",
    }
    # def down %s (n): if n>0 { change s by 1; call down(n-1) }; repeat 5 { change s by 1 }
    cond = b.op("operator_gt", inputs={
        "OPERAND1": arg_value(b, "n"), "OPERAND2": b.num(0)}, boolean=True)
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["s", v["s"]]})
    dec = b.op("operator_subtract", inputs={
        "NUM1": arg_value(b, "n"), "NUM2": b.num(1)})
    call = b.call("down %s", [dec])
    b.chain([inc, call])
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = iff
    b.blocks[call]["parent"] = inc
    loopinc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                     fields={"VARIABLE": ["s", v["s"]]})
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(5), "SUBSTACK": [2, loopinc]})
    b.blocks[loopinc]["parent"] = rep
    b.chain([iff, rep])
    b.blocks[iff]["parent"] = None
    b.blocks[rep]["parent"] = iff
    b.define("down %s", ["n"], [iff, rep])
    # entry: s=0; call down(3); call down(2)
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["s", v["s"]]})
    c1 = b.call("down %s", [b.num(3)])
    c2 = b.call("down %s", [b.num(2)])
    b.chain([ss, c1, c2])
    b.blocks[c1]["parent"] = ss
    b.blocks[c2]["parent"] = c1
    b.script([ss, c1, c2])


def build_yield_gc_proc(b: Builder):
    v = b.vars
    # def fill(): s="seed"; acc=""; i=0; repeat 60000 { ... }; checks; delete all L
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.text("seed")},
                fields={"VARIABLE": ["s", v["s"]]})
    sa = b.stmt("data_setvariableto", inputs={"VALUE": b.text("")},
                fields={"VARIABLE": ["acc", v["acc"]]})
    si = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["i", v["i"]]})
    tval = b.op("operator_join", inputs={
        "STRING1": b.text("v"), "STRING2": b.var("i")})
    set_t = b.stmt("data_setvariableto", inputs={"VALUE": tval},
                   fields={"VARIABLE": ["t", v["t"]]})
    add_l = b.stmt("data_addtolist", inputs={"ITEM": b.var("t")},
                   fields={"LIST": ["L", b.lists["L"]]})
    cond = b.op("operator_equals", inputs={
        "OPERAND1": b.op("operator_mod", inputs={
            "NUM1": b.var("i"), "NUM2": b.num(5)}),
        "OPERAND2": b.num(0)}, boolean=True)
    acc_join = b.op("operator_join", inputs={
        "STRING1": b.var("acc"), "STRING2": b.var("t")})
    set_acc = b.stmt("data_setvariableto", inputs={"VALUE": acc_join},
                     fields={"VARIABLE": ["acc", v["acc"]]})
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, set_acc]})
    b.blocks[set_acc]["parent"] = iff
    inc_i = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["i", v["i"]]})
    b.chain([set_t, add_l, iff, inc_i])
    b.blocks[add_l]["parent"] = set_t
    b.blocks[iff]["parent"] = add_l
    b.blocks[inc_i]["parent"] = iff
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(60000), "SUBSTACK": [2, set_t]})
    b.blocks[set_t]["parent"] = rep
    item1 = b.op("data_itemoflist", fields={"LIST": ["L", b.lists["L"]]},
                 inputs={"INDEX": b.num(1)})
    s_first = b.stmt("data_setvariableto", inputs={"VALUE": item1},
                     fields={"VARIABLE": ["first", v["first"]]})
    itemN = b.op("data_itemoflist", fields={"LIST": ["L", b.lists["L"]]},
                 inputs={"INDEX": b.num(60000)})
    s_last = b.stmt("data_setvariableto", inputs={"VALUE": itemN},
                    fields={"VARIABLE": ["last", v["last"]]})
    len_l = b.op("data_lengthoflist", fields={"LIST": ["L", b.lists["L"]]})
    s_llen = b.stmt("data_setvariableto", inputs={"VALUE": len_l},
                    fields={"VARIABLE": ["llen", v["llen"]]})
    len_acc = b.op("operator_length", inputs={"STRING": b.var("acc")})
    s_alen = b.stmt("data_setvariableto", inputs={"VALUE": len_acc},
                    fields={"VARIABLE": ["aclen", v["aclen"]]})
    s_acc2 = b.stmt("data_setvariableto", inputs={"VALUE": b.text("ok")},
                    fields={"VARIABLE": ["acc", v["acc"]]})
    del_l = b.stmt("data_deletealloflist",
                   fields={"LIST": ["L", b.lists["L"]]})
    tail = [s_first, s_last, s_llen, s_alen, s_acc2, del_l]
    b.chain(tail)
    b.blocks[s_first]["parent"] = rep
    b.chain([ss, sa, si, rep] + tail)
    b.blocks[sa]["parent"] = ss
    b.blocks[si]["parent"] = sa
    b.blocks[rep]["parent"] = si
    b.define("fill", [], [ss, sa, si, rep] + tail)
    # entry: round=0; repeat 2 { call fill(); change round by 1 }
    sr = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["round", v["round"]]})
    callf = b.call("fill", [])
    inc_r = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["round", v["round"]]})
    b.chain([callf, inc_r])
    loop = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(2), "SUBSTACK": [2, callf]})
    b.blocks[callf]["parent"] = loop
    b.chain([sr, loop])
    b.blocks[loop]["parent"] = sr
    b.script([sr, loop])


def build_wait_until_loop(b: Builder):
    v = b.vars
    # Script 1: x=0; repeat 5 { x += 1 }   (yields each iteration)
    s0 = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["x", v["x"]]})
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["x", v["x"]]})
    b.chain([inc])
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(5), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    b.chain([s0, rep])
    b.blocks[rep]["parent"] = s0
    b.script([s0, rep])
    # Script 2: wait until x > 4; set y=1
    cond = b.op("operator_gt", inputs={"OPERAND1": b.var("x"),
                                       "OPERAND2": b.num(4)}, boolean=True)
    wu = b.stmt("control_wait_until", inputs={"CONDITION": cond})
    sy = b.stmt("data_setvariableto", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["y", v["y"]]})
    b.chain([wu, sy])
    b.blocks[sy]["parent"] = wu
    b.script([wu, sy])


def build_bcastwait_coro(b: Builder):
    v = b.vars
    b.broadcasts = {"bmsg1": "go"}
    # Sender script: repeat 3 { a += 1; broadcast "go" and wait }
    inc_a = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["a", v["a"]]})
    bcast = b.stmt("event_broadcastandwait",
                   inputs={"BROADCAST_INPUT": [1, [11, "go", "bmsg1"]]})
    b.chain([inc_a, bcast])
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(3), "SUBSTACK": [2, inc_a]})
    b.blocks[inc_a]["parent"] = rep
    b.script([rep])
    # Receiver hat on the same target: repeat 10 { b += 1 }
    hat = b.new("event_whenbroadcastreceived", top=True,
                fields={"BROADCAST_OPTION": ["go", "bmsg1"]})
    inc_b = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["b", v["b"]]})
    b.chain([inc_b])
    rrep = b.stmt("control_repeat",
                  inputs={"TIMES": b.num(10), "SUBSTACK": [2, inc_b]})
    b.blocks[inc_b]["parent"] = rrep
    b.blocks[hat]["next"] = rrep
    b.blocks[rrep]["parent"] = hat


def build_glide_coro(b: Builder):
    v = b.vars
    goto = b.stmt("motion_gotoxy", inputs={"X": b.num(0), "Y": b.num(0)})
    glide = b.stmt("motion_glidesecstoxy",
                   inputs={"SECS": b.num(0.005), "X": b.num(100),
                           "Y": b.num(50)})
    fx = b.op("motion_xposition")
    fy = b.op("motion_yposition")
    sfx = b.stmt("data_setvariableto", inputs={"VALUE": fx},
                 fields={"VARIABLE": ["fx", v["fx"]]})
    sfy = b.stmt("data_setvariableto", inputs={"VALUE": fy},
                 fields={"VARIABLE": ["fy", v["fy"]]})
    b.chain([goto, glide, sfx, sfy])
    b.blocks[glide]["parent"] = goto
    b.blocks[sfx]["parent"] = glide
    b.blocks[sfy]["parent"] = sfx
    b.script([goto, glide, sfx, sfy])


def build_saysecs_coro(b: Builder):
    v = b.vars
    say = b.stmt("looks_sayforsecs",
                 inputs={"MESSAGE": b.text("hi"), "SECS": b.num(0.005)})
    sd = b.stmt("data_setvariableto", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["done", v["done"]]})
    b.chain([say, sd])
    b.blocks[sd]["parent"] = say
    b.script([say, sd])


def build_empty_repeat_coro(b: Builder):
    v = b.vars
    # def spin(n) warp: repeat n {} (empty body -> xyo.empty_repeat)
    rep = b.stmt("control_repeat", inputs={"TIMES": arg_value(b, "n")})
    b.define("spin %s", ["n"], [rep], warp=True)
    call = b.call("spin %s", [b.num(2000000)])
    sd = b.stmt("data_setvariableto", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["done", v["done"]]})
    b.chain([call, sd])
    b.blocks[sd]["parent"] = call
    b.script([call, sd])


def build_parfor_coro(b: Builder):
    v = b.vars
    # def fill(n) warp: repeat n { change i by 1; add i to L }
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["i", v["i"]]})
    addl = b.stmt("data_addtolist", inputs={"ITEM": b.var("i")},
                  fields={"LIST": ["L", b.lists["L"]]})
    b.chain([inc, addl])
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": arg_value(b, "n"), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    b.define("fill %s", ["n"], [rep], warp=True)
    call = b.call("fill %s", [b.num(5000)])
    lenl = b.op("data_lengthoflist", fields={"LIST": ["L", b.lists["L"]]})
    item = b.op("data_itemoflist", fields={"LIST": ["L", b.lists["L"]]},
                inputs={"INDEX": b.num(5000)})
    sl = b.stmt("data_setvariableto", inputs={"VALUE": lenl},
                fields={"VARIABLE": ["llen", v["llen"]]})
    si = b.stmt("data_setvariableto", inputs={"VALUE": item},
                fields={"VARIABLE": ["last", v["last"]]})
    del_l = b.stmt("data_deletealloflist",
                   fields={"LIST": ["L", b.lists["L"]]})
    b.chain([call, sl, si, del_l])
    b.blocks[sl]["parent"] = call
    b.blocks[si]["parent"] = sl
    b.blocks[del_l]["parent"] = si
    b.script([call, sl, si, del_l])


def build_compat_fallback(b: Builder):
    v = b.vars
    # Test runs with XYO_MLIR_COMPAT_FORCE=motion_gotoxy so the loop body
    # contains an xyo.compat.call.  A loop gives direct yield sites, but a
    # reachable compat op (whose C++ resume loop can yield internally) must
    # keep the whole script on the Fiber path (coro=0).
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["a", v["a"]]})
    goto = b.stmt("motion_gotoxy", inputs={"X": b.num(1), "Y": b.num(2)})
    b.chain([inc, goto])
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(3), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    b.blocks[goto]["parent"] = inc
    su = b.stmt("data_setvariableto", inputs={"VALUE": b.num(1)},
                fields={"VARIABLE": ["u", v["u"]]})
    b.script([rep, su])


def build_gc_strings(b: Builder):
    v = b.vars
    # s = "seed"; acc = ""; i = 0
    # repeat 100000 {
    #   t = join("v", i); add t to L
    #   if (i mod 5 == 0) { acc = join(acc, t) }
    #   i += 1
    # }
    # first = item 1 of L; last = item 100000 of L; llen = length of L
    # aclen = length of acc; acc = "ok"; delete all of L
    ss = b.stmt("data_setvariableto", inputs={"VALUE": b.text("seed")},
                fields={"VARIABLE": ["s", v["s"]]})
    sa = b.stmt("data_setvariableto", inputs={"VALUE": b.text("")},
                fields={"VARIABLE": ["acc", v["acc"]]})
    si = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["i", v["i"]]})
    tval = b.op("operator_join", inputs={
        "STRING1": b.text("v"), "STRING2": b.var("i")})
    set_t = b.stmt("data_setvariableto", inputs={"VALUE": tval},
                   fields={"VARIABLE": ["t", v["t"]]})
    add_l = b.stmt("data_addtolist", inputs={"ITEM": b.var("t")},
                   fields={"LIST": ["L", b.lists["L"]]})
    cond = b.op("operator_equals", inputs={
        "OPERAND1": b.op("operator_mod", inputs={
            "NUM1": b.var("i"), "NUM2": b.num(5)}),
        "OPERAND2": b.num(0)}, boolean=True)
    acc_join = b.op("operator_join", inputs={
        "STRING1": b.var("acc"), "STRING2": b.var("t")})
    set_acc = b.stmt("data_setvariableto", inputs={"VALUE": acc_join},
                     fields={"VARIABLE": ["acc", v["acc"]]})
    iff = b.stmt("control_if", inputs={"CONDITION": cond,
                                       "SUBSTACK": [2, set_acc]})
    b.blocks[set_acc]["parent"] = iff
    inc_i = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                   fields={"VARIABLE": ["i", v["i"]]})
    b.chain([set_t, add_l, iff, inc_i])
    b.blocks[set_t]["parent"] = None
    b.blocks[add_l]["parent"] = set_t
    b.blocks[iff]["parent"] = add_l
    b.blocks[inc_i]["parent"] = iff
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(100000), "SUBSTACK": [2, set_t]})
    b.blocks[set_t]["parent"] = rep
    # post-loop checks (small final dump)
    item1 = b.op("data_itemoflist", fields={"LIST": ["L", b.lists["L"]]},
                 inputs={"INDEX": b.num(1)})
    s_first = b.stmt("data_setvariableto", inputs={"VALUE": item1},
                     fields={"VARIABLE": ["first", v["first"]]})
    itemN = b.op("data_itemoflist", fields={"LIST": ["L", b.lists["L"]]},
                 inputs={"INDEX": b.num(100000)})
    s_last = b.stmt("data_setvariableto", inputs={"VALUE": itemN},
                    fields={"VARIABLE": ["last", v["last"]]})
    len_l = b.op("data_lengthoflist", fields={"LIST": ["L", b.lists["L"]]})
    s_llen = b.stmt("data_setvariableto", inputs={"VALUE": len_l},
                    fields={"VARIABLE": ["llen", v["llen"]]})
    len_acc = b.op("operator_length", inputs={"STRING": b.var("acc")})
    s_alen = b.stmt("data_setvariableto", inputs={"VALUE": len_acc},
                    fields={"VARIABLE": ["aclen", v["aclen"]]})
    s_acc2 = b.stmt("data_setvariableto", inputs={"VALUE": b.text("ok")},
                    fields={"VARIABLE": ["acc", v["acc"]]})
    del_l = b.stmt("data_deletealloflist",
                   fields={"LIST": ["L", b.lists["L"]]})
    tail = [s_first, s_last, s_llen, s_alen, s_acc2, del_l]
    b.chain(tail)
    b.blocks[s_first]["parent"] = rep
    b.chain([ss, sa, si, rep] + tail)
    b.blocks[sa]["parent"] = ss
    b.blocks[si]["parent"] = sa
    b.blocks[rep]["parent"] = si
    b.script([ss, sa, si, rep] + tail)


def build_wait_loop(b: Builder):
    v = b.vars
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["w", v["w"]]})
    wait = b.stmt("control_wait", inputs={"DURATION": b.num(0)})
    b.chain([inc, wait])
    b.blocks[wait]["parent"] = inc
    rep = b.stmt("control_repeat",
                 inputs={"TIMES": b.num(20), "SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = rep
    sw = b.stmt("data_setvariableto", inputs={"VALUE": b.num(0)},
                fields={"VARIABLE": ["w", v["w"]]})
    b.chain([sw, rep])
    b.blocks[rep]["parent"] = sw
    b.script([sw, rep])


def build_stop_all_pair(b: Builder):
    """Main sprite forever-increments `a` (coroutine). A second sprite
    increments `b` 50000 times in a loop and then executes stop all."""
    v = b.vars
    inc = b.stmt("data_changevariableby", inputs={"VALUE": b.num(1)},
                 fields={"VARIABLE": ["a", v["a"]]})
    b.chain([inc])
    forever = b.stmt("control_forever", inputs={"SUBSTACK": [2, inc]})
    b.blocks[inc]["parent"] = forever
    b.script([forever])

    # second target
    b2 = Builder({"b": "vb"}, {})
    bi = b2.stmt("data_changevariableby", inputs={"VALUE": b2.num(1)},
                 fields={"VARIABLE": ["b", "vb"]})
    rep = b2.stmt("control_repeat",
                  inputs={"TIMES": b2.num(50000), "SUBSTACK": [2, bi]})
    b2.blocks[bi]["parent"] = rep
    stop = b2.stmt("control_stop", fields={"STOP_OPTION": ["all", None]})
    b2.chain([rep, stop])
    b2.blocks[rep]["parent"] = None
    b2.blocks[stop]["parent"] = rep
    b2.script([rep, stop])
    sprite2 = {
        "isStage": False, "name": "Sprite2",
        "variables": {"vb": ["b", 0]}, "lists": {},
        "broadcasts": {}, "blocks": b2.blocks, "comments": {},
        "currentCostume": 0,
        "costumes": [{"name": "c", "dataFormat": "svg", "assetId": "a",
                      "md5ext": "svg", "rotationCenterX": 0,
                      "rotationCenterY": 0}],
        "sounds": [], "volume": 100, "layerOrder": 1, "tempo": 60,
        "videoTransparency": 50, "textToSpeechLanguage": None,
    }
    b.write(b_path_stopall, extra_targets=[sprite2])


# ---------------------------------------------------------------- runner

def run_project(binary: Path, sb3: Path, mode: str, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    env["XYO_DUMPVARS"] = "1"
    env["XYO_SEED"] = "42"
    if mode == "interp":
        env["XYO_JIT_DISABLE"] = "1"
    elif mode == "llvm":
        env["XYO_JIT_BACKEND"] = "llvm"
        env["XYO_JIT_MODE"] = "eager"
    elif mode == "native-fiber":
        env["XYO_JIT_BACKEND"] = "native"
        env["XYO_JIT_MODE"] = "eager"
        env["XYO_NATIVE_CORO"] = "0"
    elif mode == "native-coro":
        env["XYO_JIT_BACKEND"] = "native"
        env["XYO_JIT_MODE"] = "eager"
        env["XYO_NATIVE_CORO"] = "1"
        env["XYO_NATIVE_VERBOSE"] = "1"
    else:
        raise ValueError(mode)
    if extra_env:
        env.update(extra_env)
    res = subprocess.run(
        [str(binary), "run", str(sb3), "--fps", "0"], cwd=ROOT, env=env,
        capture_output=True, text=True, timeout=120,
    )
    if res.returncode:
        raise AssertionError(
            f"{mode}: exited {res.returncode}: {res.stderr[-800:]}")
    values = {}
    for line in res.stdout.splitlines():
        line = line.strip()
        if not line.startswith("var "):
            continue
        body = line[4:]
        if "/" in body:
            body = body.split("/", 1)[1]
        name = body.split("[", 1)[0]
        if "=" in line:
            value = line.rsplit("=", 1)[1].strip()
        else:
            # list dumps have no '=': "name[id] list[N] items..."
            value = line.split("]", 1)[1].strip()
        values[name] = value
    return values, res.stderr


checks = 0
failures = 0


def check(cond, message):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print("FAIL", message)


def compare_modes(binary, sb3, label, extra_env=None, expect_coro=None):
    """Run all four modes; assert equal dumps and native coro reporting."""
    dumps = {}
    stderrs = {}
    for mode in ("interp", "llvm", "native-fiber", "native-coro"):
        try:
            values, err = run_project(binary, sb3, mode, extra_env)
        except AssertionError as exc:
            check(False, f"{label}/{mode}: {exc}")
            return None
        dumps[mode] = values
        stderrs[mode] = err
    base = dumps["interp"]
    for mode in ("llvm", "native-fiber", "native-coro"):
        check(dumps[mode] == base,
              f"{label}/{mode}: dump {dumps[mode]} != interp {base}")
    err = stderrs["native-coro"]
    check("[native] compiled" in err, f"{label}: native did not compile")
    if expect_coro is True:
        check(re.search(r"\[native\] compiled .*coro=1", err) is not None,
              f"{label}: expected native coroutine, got: {err[-300:]}")
    elif expect_coro is False:
        check(re.search(r"\[native\] compiled .*coro=0", err) is not None,
              f"{label}: expected Fiber path, got: {err[-300:]}")
    if extra_env and extra_env.get("XYO_GC_DEBUG") == "1":
        check("[gc] collect" in stderrs["native-coro"],
              f"{label}: GC did not run in coroutine run")
    print(f"ok {label}: {base}")
    return base


b_path_stopall = None


def main() -> int:
    global b_path_stopall
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default=str(ROOT / "build" / "xyo"))
    args = parser.parse_args()
    binary = Path(args.binary)
    if not binary.exists():
        print(f"missing binary: {binary}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="xyo-native-coro-") as tmp:
        tmpdir = Path(tmp)

        # loops
        b = Builder({"x": "vx", "y": "vy", "z": "vz"})
        build_loops(b)
        p = tmpdir / "loops.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "loops", expect_coro=True)
        if vals is not None:
            check(vals.get("x") == "1010" and vals.get("y") == "1555" and
                  vals.get("z") == "200", f"loops expected values: {vals}")

        # stop this script inside forever
        b = Builder({"a": "va"})
        build_stop_forever(b)
        p = tmpdir / "stop_forever.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "stop_forever", expect_coro=True)
        if vals is not None:
            check(vals.get("a") == "100000",
                  f"stop_forever expected a=100000: {vals}")

        # non-yielding procedure calls inside a coroutine loop
        b = Builder({"s": "vs", "t": "vt"})
        build_proc_call(b)
        p = tmpdir / "proc_call.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "proc_call", expect_coro=True)
        if vals is not None:
            check(vals.get("s") == "2000" and vals.get("t") == "1000",
                  f"proc_call expected s=2000 t=1000: {vals}")

        # strings/lists live across yields + GC stress
        b = Builder({"s": "vs", "t": "vt", "acc": "vacc", "i": "vi",
                     "first": "vfirst", "last": "vlast", "llen": "vllen",
                     "aclen": "vaclen"}, {"L": "lL"})
        build_gc_strings(b)
        p = tmpdir / "gc_strings.sb3"
        b.write(p)
        env = {"XYO_GC_THRESHOLD": "1", "XYO_GC_DEBUG": "1"}
        vals = compare_modes(binary, p, "gc_strings", extra_env=env,
                             expect_coro=True)
        if vals is not None:
            check(vals.get("i") == "100000" and vals.get("first") == "v0" and
                  vals.get("last") == "v99999" and vals.get("llen") == "100000"
                  and vals.get("acc") == "ok" and
                  vals.get("aclen", "").isdigit() and
                  int(vals["aclen"]) > 10000,
                  f"gc_strings expected values: {vals}")

        # Phase 2: procedures that suspend at their own loops / call chains
        b = Builder({"s": "vs", "t": "vt", "u": "vu"})
        build_yield_proc_call(b)
        p = tmpdir / "yield_proc_call.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_proc_call", expect_coro=True)
        if vals is not None:
            check(vals.get("s") == "15000" and vals.get("t") == "15" and
                  vals.get("u") == "3",
                  f"yield_proc_call expected s=15000 t=15 u=3: {vals}")

        b = Builder({"s": "vs", "t": "vt"})
        build_yield_reporter(b)
        p = tmpdir / "yield_reporter.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_reporter", expect_coro=True)
        if vals is not None:
            check(vals.get("s") == "10" and vals.get("t") == "50",
                  f"yield_reporter expected s=10 t=50: {vals}")

        b = Builder({"s": "vs", "t": "vt"})
        build_yield_six_args(b)
        p = tmpdir / "yield_six_args.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_six_args", expect_coro=True)
        if vals is not None:
            check(vals.get("s") == "63" and vals.get("t") == "252",
                  f"yield_six_args expected s=63 t=252: {vals}")

        b = Builder({"s": "vs", "t": "vt", "u": "vu"})
        build_yield_warp_inherit(b)
        p = tmpdir / "yield_warp_inherit.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_warp_inherit",
                             expect_coro=True)
        if vals is not None:
            check(vals.get("s") == "2500" and vals.get("t") == "750" and
                  vals.get("u") == "5",
                  f"yield_warp_inherit expected s=2500 t=750 u=5: {vals}")

        b = Builder({"s": "vs", "t": "vt"})
        build_yield_stop_proc(b)
        p = tmpdir / "yield_stop_proc.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_stop_proc", expect_coro=True)
        if vals is not None:
            # "stop this script" inside a procedure returns from that
            # procedure call only (Scratch semantics); the caller loop runs
            # the procedure 10 times: 500 + 9 * 1000.
            check(vals.get("s") == "9500" and vals.get("t") == "10",
                  f"yield_stop_proc expected s=9500 t=10: {vals}")

        b = Builder({"s": "vs", "t": "vt"})
        build_yield_stop_all_proc(b)
        p = tmpdir / "yield_stop_all_proc.sb3"
        b.write(p)
        try:
            dumps = {}
            for mode in ("interp", "llvm", "native-fiber", "native-coro"):
                dumps[mode], err = run_project(binary, p, mode)
            check(all(dumps[m] == dumps["interp"] for m in dumps),
                  f"yield_stop_all_proc: dump mismatch {dumps}")
            check(dumps["interp"].get("s") == "300",
                  f"yield_stop_all_proc expected s=300: {dumps['interp']}")
            check(re.search(r"\[native\] compiled .*coro=1", err) is not None,
                  f"yield_stop_all_proc: expected coroutine: {err[-300:]}")
            print(f"ok yield_stop_all_proc: {dumps['interp']}")
        except AssertionError as exc:
            check(False, f"yield_stop_all_proc: {exc}")

        b = Builder({"a": "va"})
        p = tmpdir / "yield_stop_all_nested.sb3"
        build_yield_stop_all_nested(b, p)
        try:
            dumps = {}
            for mode in ("interp", "llvm", "native-fiber", "native-coro"):
                dumps[mode], err = run_project(binary, p, mode)
            check(all(dumps[m].get("b") == "50000" for m in dumps),
                  f"yield_stop_all_nested: expected b=50000 {dumps}")
            check(all(dumps[m].get("a") is not None and
                      float(dumps[m]["a"]) > 0 for m in dumps),
                  f"yield_stop_all_nested: expected a>0 {dumps}")
            check(all("50000" == dumps[m].get("b") for m in dumps),
                  f"yield_stop_all_nested: inconsistent dumps {dumps}")
            check(re.search(r"\[native\] compiled .*coro=1", err) is not None,
                  f"yield_stop_all_nested: expected coroutine: {err[-300:]}")
            print(f"ok yield_stop_all_nested: {dumps['native-coro']}")
        except AssertionError as exc:
            check(False, f"yield_stop_all_nested: {exc}")

        b = Builder({"s": "vs"})
        build_yield_recursion(b)
        p = tmpdir / "yield_recursion.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "yield_recursion", expect_coro=False)
        if vals is not None:
            check(vals.get("s") == "40",
                  f"yield_recursion expected s=40: {vals}")

        b = Builder({"s": "vs", "t": "vt", "acc": "vacc", "i": "vi",
                     "first": "vfirst", "last": "vlast", "llen": "vllen",
                     "aclen": "vaclen", "round": "vround"}, {"L": "lL"})
        build_yield_gc_proc(b)
        p = tmpdir / "yield_gc_proc.sb3"
        b.write(p)
        env = {"XYO_GC_THRESHOLD": "1", "XYO_GC_DEBUG": "1"}
        vals = compare_modes(binary, p, "yield_gc_proc", extra_env=env,
                             expect_coro=True)
        if vals is not None:
            check(vals.get("round") == "2" and vals.get("first") == "v0" and
                  vals.get("last") == "v59999" and vals.get("llen") == "60000"
                  and vals.get("acc") == "ok" and
                  vals.get("aclen", "").isdigit() and
                  int(vals["aclen"]) > 60000,
                  f"yield_gc_proc expected values: {vals}")

        # loop with wait is now stackless (begin/poll/suspend)
        b = Builder({"w": "vw"})
        build_wait_loop(b)
        p = tmpdir / "wait_loop.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "wait_loop", expect_coro=True)
        if vals is not None:
            check(vals.get("w") == "20", f"wait_loop expected w=20: {vals}")

        # yield helper ops (Phase 2b): wait_until, bcastwait, glide, saysecs,
        # empty_repeat, parfor
        b = Builder({"x": "vx", "y": "vy"})
        build_wait_until_loop(b)
        p = tmpdir / "wait_until_loop.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "wait_until_loop", expect_coro=True)
        if vals is not None:
            check(vals.get("x") == "5" and vals.get("y") == "1",
                  f"wait_until_loop expected x=5 y=1: {vals}")

        b = Builder({"a": "va", "b": "vb"})
        build_bcastwait_coro(b)
        p = tmpdir / "bcastwait_coro.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "bcastwait_coro", expect_coro=True)
        if vals is not None:
            check(vals.get("a") == "3" and vals.get("b") == "30",
                  f"bcastwait_coro expected a=3 b=30: {vals}")

        b = Builder({"fx": "vfx", "fy": "vfy"})
        build_glide_coro(b)
        p = tmpdir / "glide_coro.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "glide_coro", expect_coro=True)
        if vals is not None:
            check(vals.get("fx") == "100" and vals.get("fy") == "50",
                  f"glide_coro expected fx=100 fy=50: {vals}")

        b = Builder({"done": "vdone"})
        build_saysecs_coro(b)
        p = tmpdir / "saysecs_coro.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "saysecs_coro", expect_coro=True)
        if vals is not None:
            check(vals.get("done") == "1",
                  f"saysecs_coro expected done=1: {vals}")

        b = Builder({"done": "vdone"})
        build_empty_repeat_coro(b)
        p = tmpdir / "empty_repeat_coro.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "empty_repeat_coro",
                             expect_coro=True)
        if vals is not None:
            check(vals.get("done") == "1",
                  f"empty_repeat_coro expected done=1: {vals}")

        b = Builder({"i": "vi", "llen": "vllen", "last": "vlast"}, {"L": "vL"})
        build_parfor_coro(b)
        p = tmpdir / "parfor_coro.sb3"
        b.write(p)
        vals = compare_modes(binary, p, "parfor_coro", expect_coro=True)
        if vals is not None:
            check(vals.get("llen") == "5000" and vals.get("last") == "5000"
                  and vals.get("i") == "5000",
                  f"parfor_coro expected llen=5000 last=5000: {vals}")

        b = Builder({"a": "va", "u": "vu"})
        build_compat_fallback(b)
        p = tmpdir / "compat_fallback.sb3"
        b.write(p)
        vals = compare_modes(
            binary, p, "compat_fallback", expect_coro=False,
            extra_env={"XYO_MLIR_COMPAT_FORCE": "motion_gotoxy"})
        if vals is not None:
            check(vals.get("a") == "3" and vals.get("u") == "1",
                  f"compat_fallback expected a=3 u=1: {vals}")

        # cross-script stop all while another script is suspended in a coro
        b = Builder({"a": "va"})
        b_path_stopall = tmpdir / "stop_all.sb3"
        build_stop_all_pair(b)
        try:
            vals, err = run_project(binary, b_path_stopall, "native-coro")
            check(re.search(r"\[native\] compiled .*coro=1", err) is not None,
                  f"stop_all: expected coroutine scripts: {err[-300:]}")
            check(vals.get("b") == "50000",
                  f"stop_all expected b=50000: {vals}")
            araw = vals.get("a")
            check(araw is not None and float(araw) > 0,
                  f"stop_all expected a>0: {vals}")
            print(f"ok stop_all: {vals}")
        except AssertionError as exc:
            check(False, f"stop_all: {exc}")

    print(f"{checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
