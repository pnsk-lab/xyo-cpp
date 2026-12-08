// xyo-cpp GPU parallel-loop VM, WebGPU/WGSL port of gpu_vm.comp.
// Buffer layout and opcode semantics are intentionally identical.

@group(0) @binding(0) var<storage, read> pr: array<f32>;
@group(0) @binding(1) var<storage, read> code: array<u32>;
@group(0) @binding(2) var<storage, read_write> recs: array<vec4f>;
@group(0) @binding(3) var<storage, read_write> cnts: array<u32>;
@group(0) @binding(4) var<storage, read_write> lout: array<f32>;
@group(0) @binding(5) var<storage, read> globs: array<f32>;

var<private> lane: u32;
var<private> iter: u32;
var<private> maxPerLane: u32;
var<private> nWb: u32;
var<private> stride: u32;
var<private> seed: u32;
var<private> posX: f32;
var<private> posY: f32;
var<private> penSize: f32;
var<private> hC: f32;
var<private> sC: f32;
var<private> vC: f32;
var<private> tC: f32;
var<private> shC: f32;
var<private> rgba: vec4f;
var<private> penDown: bool;
var<private> guarded: bool;
var<private> slots: array<f32, 96>;
var<private> st: array<f32, 128>;
var<private> sp: i32 = 0;
var<private> recN: u32 = 0u;
var<private> flags: u32 = 0u;
var<private> wbMask: array<u32, 4>;

fn finitef(x: f32) -> bool {
    return x == x && abs(x) <= 3.402823466e38;
}

fn hsv2rgb(h100: f32, s100: f32, v100: f32) -> vec3f {
    var h = h100 * 3.6 % 360.0;
    if h < 0.0 { h += 360.0; }
    let s = clamp(s100 / 100.0, 0.0, 1.0);
    let v = clamp(v100 / 100.0, 0.0, 1.0);
    let i = i32(floor(h / 60.0));
    let f = h / 60.0 - f32(i);
    let p = v * (1.0 - s);
    let q = v * (1.0 - s * f);
    let t = v * (1.0 - s * (1.0 - f));
    var r = vec3f(v, t, p);
    if i == 1 { r = vec3f(q, v, p); }
    else if i == 2 { r = vec3f(p, v, t); }
    else if i == 3 { r = vec3f(p, q, v); }
    else if i == 4 { r = vec3f(t, p, v); }
    else if i == 5 { r = vec3f(v, p, q); }
    return floor(r * 255.0) / 255.0;
}

fn rgb2hsv(c255: vec3f) -> vec3f {
    let c = c255 / 255.0;
    let x = min(c.r, min(c.g, c.b));
    let v = max(c.r, max(c.g, c.b));
    var h = 0.0;
    var s = 0.0;
    if x != v {
        let f = select(select(c.r - c.g, c.b - c.r, c.g == x), c.g - c.b, c.r == x);
        let i = select(select(1.0, 5.0, c.g == x), 3.0, c.r == x);
        h = ((i - f / (v - x)) * 60.0) % 360.0;
        s = (v - x) / v;
    }
    return vec3f(h, s, v);
}

fn updRgba() {
    rgba = vec4f(hsv2rgb(hC, sC, vC), 1.0 - tC / 100.0);
}

fn rnd() -> f32 {
    seed ^= seed << 13u;
    seed ^= seed >> 17u;
    seed ^= seed << 5u;
    return min(f32(seed) * (1.0 / 4294967296.0), bitcast<f32>(0x3f7fffffu));
}

fn wrapC(vin: f32) -> f32 {
    var v = vin % 100.0;
    if v < 0.0 { v += 100.0; }
    return v;
}

fn push(v: f32) {
    st[sp] = v;
    sp += 1;
}

fn pop() -> f32 {
    sp -= 1;
    return st[sp];
}

fn stroke(x0: f32, y0: f32, x1: f32, y1: f32) {
    if !finitef(x0) || !finitef(y0) || !finitef(x1) || !finitef(y1) { return; }
    if recN < maxPerLane {
        let i = (lane * maxPerLane + recN) * 3u;
        recs[i] = vec4f(x0, y0, x1, y1);
        recs[i + 1u] = vec4f(penSize, rgba.r, rgba.g, rgba.b);
        recs[i + 2u] = vec4f(rgba.a, 0.0, 0.0, 0.0);
    }
    recN += 1u;
}

fn gotoXY(nxin: f32, nyin: f32) {
    var nx = nxin;
    var ny = nyin;
    let fl = pr[8];
    let fr = pr[9];
    let fb = pr[10];
    let ft = pr[11];
    if nx > fr { nx = floor(fr); }
    else if nx < fl { nx = ceil(fl); }
    if ny > ft { ny = floor(ft); }
    else if ny < fb { ny = ceil(fb); }
    if penDown { stroke(posX, posY, nx, ny); }
    posX = nx;
    posY = ny;
    flags |= 1u;
}

fn writeBack() {
    let base = lane * stride;
    lout[base] = bitcast<f32>(flags | select(0u, 8u, penDown));
    lout[base + 1u] = posX;
    lout[base + 2u] = posY;
    lout[base + 3u] = penSize;
    lout[base + 4u] = hC;
    lout[base + 5u] = sC;
    lout[base + 6u] = vC;
    lout[base + 7u] = tC;
    let mw = (nWb + 31u) / 32u;
    for (var i = 0u; i < mw && i < 4u; i++) {
        lout[base + 8u + i] = bitcast<f32>(wbMask[i]);
    }
    for (var i = 0u; i < nWb; i++) {
        lout[base + 8u + mw + i] = slots[u32(pr[20u + i])];
    }
    lout[base + 8u + mw + nWb] = shC;
    cnts[lane] = recN | select(0u, 0x80000000u, guarded);
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3u) {
    lane = gid.x;
    if lane >= u32(pr[15]) { return; }
    iter = lane + u32(pr[27u + u32(pr[13])]);
    guarded = false;
    maxPerLane = u32(pr[14]);
    nWb = u32(pr[13]);
    stride = u32(pr[18]);
    seed = (iter * 2654435761u) ^ bitcast<u32>(pr[16]);
    if seed == 0u { seed = 2654435769u; }
    posX = pr[0];
    posY = pr[1];
    penSize = pr[2];
    hC = pr[3];
    sC = pr[4];
    vC = pr[5];
    tC = pr[6];
    let eBase = 20u + nWb;
    let lane0 = iter == 0u;
    penDown = select(pr[eBase] != 0.0, pr[7] != 0.0, lane0);
    if !lane0 {
        let am = u32(pr[eBase + 1u]);
        if (am & 1u) != 0u { penSize = pr[eBase + 2u]; }
        if (am & 2u) != 0u { hC = pr[eBase + 3u]; }
        if (am & 4u) != 0u { sC = pr[eBase + 4u]; }
        if (am & 8u) != 0u { vC = pr[eBase + 5u]; }
        if (am & 16u) != 0u { tC = pr[eBase + 6u]; }
    }
    for (var i = 0; i < 4; i++) { wbMask[i] = 0u; }
    for (var i = 0; i < 96; i++) { slots[i] = 0.0; }
    updRgba();

    let codeLen = u32(pr[17]);
    var pc = 0u;
    for (var guard = 0u; guard < 200000u; guard++) {
        if pc >= codeLen { break; }
        let op = code[pc * 2u];
        let ar = code[pc * 2u + 1u];
        pc += 1u;
        switch op {
            case 0u: { writeBack(); return; }
            case 1u: { push(bitcast<f32>(ar)); }
            case 2u: { push(f32(iter)); }
            case 3u: { push(slots[ar]); }
            case 4u: { slots[ar] = pop(); }
            case 5u: {
                let s = ar & 0xffffu;
                let w = ar >> 16u;
                slots[s] = pop();
                if w < 128u { wbMask[w / 32u] |= 1u << (w % 32u); }
            }
            case 6u: { push(globs[ar]); }
            case 7u: { push(posX); }
            case 8u: { push(posY); }
            case 9u: { let b = pop(); let a = pop(); push(a + b); }
            case 10u: { let b = pop(); let a = pop(); push(a - b); }
            case 11u: { let b = pop(); let a = pop(); push(a * b); }
            case 12u: { let b = pop(); let a = pop(); push(a / b); }
            case 13u: { let b = pop(); let a = pop(); push(a - b * floor(a / b)); }
            case 14u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a < b)); }
            case 15u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a > b)); }
            case 16u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a == b)); }
            case 17u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a <= b)); }
            case 18u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a >= b)); }
            case 19u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a != b)); }
            case 20u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a != 0.0 && b != 0.0)); }
            case 21u: { let b = pop(); let a = pop(); push(select(0.0, 1.0, a != 0.0 || b != 0.0)); }
            case 22u: { push(select(0.0, 1.0, pop() == 0.0)); }
            case 23u: { push(-pop()); }
            case 24u: {
                let a = pop();
                var r = 0.0;
                switch ar {
                    case 0u: { r = abs(a); }
                    case 1u: { r = floor(a); }
                    case 2u: { r = ceil(a); }
                    case 3u: { r = sqrt(a); }
                    case 4u: { r = sin(a * 0.017453292519943295); }
                    case 5u: { r = cos(a * 0.017453292519943295); }
                    case 6u: { r = tan(a * 0.017453292519943295); }
                    case 7u: { r = asin(clamp(a, -1.0, 1.0)) * 57.29577951308232; }
                    case 8u: { r = acos(clamp(a, -1.0, 1.0)) * 57.29577951308232; }
                    case 9u: { r = atan(a) * 57.29577951308232; }
                    case 10u: { r = log(a); }
                    case 11u: { r = log(a) / log(10.0); }
                    case 12u: { r = exp(a); }
                    case 13u: { r = pow(10.0, a); }
                    case 14u: { r = floor(a + 0.5); }
                    default: { r = 0.0; }
                }
                push(r);
            }
            case 25u: {
                let to = pop();
                let fromValue = pop();
                let lo = min(fromValue, to);
                let hi = max(fromValue, to);
                var r: f32;
                if floor(lo) == lo && floor(hi) == hi && lo > -2147483648.0 && hi < 2147483648.0 {
                    r = clamp(lo + floor(rnd() * (hi - lo + 1.0)), lo, hi);
                } else {
                    r = lo + rnd() * (hi - lo);
                }
                push(r);
            }
            case 26u: { pc = ar; }
            case 27u: { if pop() == 0.0 { pc = ar; } }
            case 28u: { let y = pop(); let x = pop(); gotoXY(x, y); flags |= 64u | 128u; }
            case 29u: { gotoXY(pop(), posY); flags |= 64u; }
            case 30u: { gotoXY(posX, pop()); flags |= 128u; }
            case 31u: { gotoXY(posX + pop(), posY); flags |= 64u; }
            case 32u: { gotoXY(posX, posY + pop()); flags |= 128u; }
            case 33u: {
                penDown = true;
                flags |= 4u;
                stroke(posX, posY, posX, posY);
            }
            case 34u: { penDown = false; flags |= 4u; }
            case 35u: {
                let sv = pop();
                penSize = select(max(sv, 0.0), clamp(sv, 1.0, 1200.0), pr[19] != 0.0);
                flags |= 2u | 256u;
            }
            case 36u: {
                let sv = pop();
                penSize = select(max(penSize + sv, 0.0), clamp(penSize + sv, 1.0, 1200.0), pr[19] != 0.0);
                flags |= 2u | 256u;
            }
            case 37u: {
                let n = pop();
                let nn = select(floor(n), floor(4294967296.0 + n), n < 0.0);
                let ci = u32(nn % 4294967296.0);
                let a = (ci >> 24u) & 0xffu;
                let hsv = rgb2hsv(vec3f(f32((ci >> 16u) & 0xffu), f32((ci >> 8u) & 0xffu), f32(ci & 0xffu)));
                hC = hsv.x / 3.6;
                sC = hsv.y * 100.0;
                vC = hsv.z * 100.0;
                tC = select(0.0, 100.0 * (1.0 - f32(a) / 255.0), a > 0u && a < 255u);
                shC = vC / 2.0;
                updRgba();
                flags |= 2u | 16u | 512u | 1024u | 2048u | 4096u;
            }
            case 38u, 39u: {
                let v = pop();
                let chg = op == 39u;
                if ar == 0u { hC = wrapC(v + select(0.0, hC, chg)); }
                else if ar == 1u { sC = clamp(v + select(0.0, sC, chg), 0.0, 100.0); }
                else if ar == 2u { vC = clamp(v + select(0.0, vC, chg), 0.0, 100.0); }
                else { tC = clamp(v + select(0.0, tC, chg), 0.0, 100.0); }
                updRgba();
                flags |= 2u | (512u << ar);
            }
            default: { guarded = true; writeBack(); return; }
        }
    }
    guarded = true;
    writeBack();
}
