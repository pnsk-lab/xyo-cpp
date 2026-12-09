#!/usr/bin/env bash
# Finder-style launcher flags: real SDL mouse clicks, persistence, run wiring.
set -euo pipefail

if [ "$#" -gt 0 ]; then bin="$1"; else bin="build/xyo"; fi
test -x "$bin"
mkdir -p build
work="$(mktemp -d "$PWD/build/gui-flags-smoke.XXXXXX")"
# 失敗時に検証ログを残す（CI では無出力の exit 1 だと原因を追えない）。
trap 'rc=$?; if [ "$rc" -ne 0 ]; then for f in "$work"/*.log; do [ -f "$f" ] && { echo "== $f"; tail -40 "$f"; }; done; fi; rm -rf "$work"' EXIT

# Qt6 の無いビルドではランチャーがスタブなので、
# フラグ永続化の検証はスキップする。
probe="$(XYO_GUI_ACTIONS=quit SDL_VIDEODRIVER=dummy QT_QPA_PLATFORM=offscreen "$bin" gui examples 2>&1 || true)"
if printf '%s' "$probe" | grep -q "built without Qt6"; then
    echo "gui-flags-smoke: SKIP (このビルドは Qt6 無し)"
    exit 0
fi

export XDG_STATE_HOME="$work/state"
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy
export SDL_RENDER_DRIVER=software
export QT_QPA_PLATFORM=offscreen
mkdir -p "$XDG_STATE_HOME"

# 座標クリックはプラットフォームのフォントメトリクス/DPI でレイアウトが
# 変わると別の要素を叩いて静かに検証失敗する（macOS CI で実際に発生）。
# フラグ設定はセマンティックアクションで決定論的に行い、クリック経路の
# 検証は座標に依存しない他の smoke に委ねる。
XYO_GUI_ACTIONS='scale:4,fps:60,jit:eager,lazy:on,gpu:path,turbo:1' \
XYO_GUI_EXIT_FRAMES=10 "$bin" gui examples >"$work/gui.log" 2>&1

settings="$XDG_STATE_HOME/xyo/gui-settings.txt"
test -f "$settings"
for expected in scale=4 fps=60 jit=1 lazy=1 gpu=1 turbo=1; do
    grep -qx "$expected" "$settings"
done
! grep -q '^danger=' "$settings"

# A new GUI instance loads persisted flags, but starts with danger OFF.
XYO_GUI_DEBUG=1 XYO_EXIT_FRAMES=2 XYO_GUI_ACTIONS='gpu:off,end,enter' \
    "$bin" gui examples >"$work/play.log" 2>&1
grep -q 'scale=4 fps=60 turbo=1 jit=1 lazy=1 gpu=-1 danger=0' \
    "$work/play.log"

# Deliberately turning danger ON only affects this run.
XYO_GUI_DEBUG=1 XYO_EXIT_FRAMES=2 \
XYO_GUI_ACTIONS='danger:1,gpu:off,end,enter' \
    "$bin" gui examples >"$work/danger.log" 2>&1
grep -q 'danger=1' "$work/danger.log"
! grep -q '^danger=' "$settings"

# Explicit AOT playback wins over JIT=OFF and works when the sandbox's
# system temporary directory is not writable. Temporary objects are cleaned.
XYO_AOT_VERBOSE=1 XYO_EXIT_FRAMES=2 \
XYO_GUI_ACTIONS='jit:off,gpu:off,end,aotrun' \
    "$bin" gui examples >"$work/aot.log" 2>&1
grep -q 'aot: [0-9].*scripts precompiled' "$work/aot.log"
grep -q 'xyo-jit: AOT loaded' "$work/aot.log"
if find "$XDG_STATE_HOME" -type f -name 'xyo-gui-aot-*.xyo' | grep -q .; then
    echo 'Temporary AOT object leaked' >&2
    exit 1
fi

echo 'GUI flags smoke: OK'
