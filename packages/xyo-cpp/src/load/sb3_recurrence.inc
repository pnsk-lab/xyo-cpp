// ---- 線形漸化式ループの行列累乗化 --------------------------------------
// ガード付き fast path（O(log N) の行列累乗）と、元の逐次ループを else に
// 残す。整数・範囲を実行時に検査し、外れたら逐次へフォールバックするので
// 意味は変えない（フレーム送りは warp 文脈だけ既定で対象）。

constexpr int64_t kRecCoeffLimit = 1000000000LL;
constexpr uint64_t kRecCap = (uint64_t(1) << 52);
constexpr uint64_t kRecVLimit = 256;
constexpr uint64_t kRecMaxTrip = 1000000000ULL;
// 法 m の剰余行列累乗: 剰余同士の積が double の厳密整数範囲に収まる最大 m。
constexpr uint64_t kRecModLimit = 1ULL << 26;   // (m-1)^2 < 2^52
constexpr uint64_t kRecModMaxTrip = 1ULL << 52;

struct RecVar {
    std::string id;
    std::string name;
};

struct RecProv {
    int kind = 0;          // 0=numeric, 1=raw copy of initial var, 2=raw literal
    int initIdx = -1;
    JsonValue literal;
};

struct RecVal {
    bool ok = false;
    std::vector<int64_t> vec;
    int rawKind = 0;       // 0=arith, 1=raw var, 2=raw literal
    std::string rawVarId;
    JsonValue rawLiteral;
    bool residue = false;  // mod m の剰余 [0,m) に収まると言えるか
};

struct RecGen {
    JsonObject& blocks;
    JsonObject& vars;
    size_t& idCounter;
    size_t& varCounter;

    std::string newBlockId() { return freshBlockId(blocks, idCounter); }

    std::string addShell(const std::string& opcode, const std::string& parent,
                         JsonObject inputs = {}, JsonObject fields = {}) {
        const std::string id = newBlockId();
        JsonObject o;
        o["opcode"] = JsonValue(opcode);
        o["next"] = JsonValue();
        o["parent"] = parent.empty() ? JsonValue() : JsonValue(parent);
        o["inputs"] = JsonValue(std::move(inputs));
        o["fields"] = JsonValue(std::move(fields));
        o["topLevel"] = JsonValue(false);
        o["shadow"] = JsonValue(false);
        blocks[id] = JsonValue(std::move(o));
        return id;
    }

    RecVar addVar(const std::string& base) {
        std::string id;
        do {
            id = "__xyo_rec_v" + std::to_string(varCounter++);
        } while (vars.count(id) != 0);
        auto nameUsed = [&](const std::string& n) {
            for (const auto& [k, v] : vars) {
                (void)k;
                if (v.isArray() && v.size() > 0 && v.at(0).isString() &&
                    v.at(0).asString() == n)
                    return true;
            }
            return false;
        };
        std::string name;
        do {
            name = "__xyo_rec_" + base + "_" +
                   std::to_string(varCounter++);
        } while (nameUsed(name));
        JsonArray def;
        def.push_back(JsonValue(name));
        def.push_back(JsonValue(0.0));
        vars[id] = JsonValue(std::move(def));
        return RecVar{id, name};
    }

    JsonValue varInput(const RecVar& v) const {
        JsonArray prim;
        prim.push_back(JsonValue(12.0));
        prim.push_back(JsonValue(v.name));
        prim.push_back(JsonValue(v.id));
        JsonArray shadow;
        shadow.push_back(JsonValue(4.0));
        shadow.push_back(JsonValue(std::string("0")));
        JsonArray a;
        a.push_back(JsonValue(3.0));
        a.push_back(JsonValue(std::move(prim)));
        a.push_back(JsonValue(std::move(shadow)));
        return JsonValue(std::move(a));
    }

    JsonValue blockInput(const std::string& id) const {
        JsonArray shadow;
        shadow.push_back(JsonValue(4.0));
        shadow.push_back(JsonValue(std::string("0")));
        JsonArray a;
        a.push_back(JsonValue(3.0));
        a.push_back(JsonValue(id));
        a.push_back(JsonValue(std::move(shadow)));
        return JsonValue(std::move(a));
    }

    JsonValue litInput(int64_t v) const {
        JsonArray prim;
        prim.push_back(JsonValue(4.0));
        prim.push_back(JsonValue(std::to_string(v)));
        JsonArray a;
        a.push_back(JsonValue(1.0));
        a.push_back(JsonValue(std::move(prim)));
        return JsonValue(std::move(a));
    }

    JsonValue rawLitInput(const JsonValue& prim) const {
        JsonArray a;
        a.push_back(JsonValue(1.0));
        a.push_back(prim);
        return JsonValue(std::move(a));
    }
};

using RecInputFn = std::function<JsonValue(const std::string&)>;

JsonValue recBuildAnd(RecGen& g,
                      const std::vector<RecInputFn>& conds,
                      size_t lo, size_t hi, const std::string& parent) {
    if (hi - lo == 1) return conds[lo](parent);
    const size_t mid = (lo + hi) / 2;
    const std::string id = g.addShell("operator_and", parent);
    JsonValue l = recBuildAnd(g, conds, lo, mid, id);
    JsonValue r = recBuildAnd(g, conds, mid, hi, id);
    JsonObject in;
    in["OPERAND1"] = l;
    in["OPERAND2"] = r;
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(id);
}

struct RecMatrix {
    int d = 0;
    std::vector<uint64_t> a;
    uint64_t& at(int i, int j) { return a[size_t(i) * d + j]; }
    uint64_t at(int i, int j) const { return a[size_t(i) * d + j]; }
};

uint64_t recSatAdd(uint64_t x, uint64_t y) {
    if (x >= kRecCap || y >= kRecCap) return kRecCap;
    const uint64_t s = x + y;
    return s >= kRecCap ? kRecCap : s;
}
uint64_t recSatMul(uint64_t x, uint64_t y) {
    if (x == 0 || y == 0) return 0;
    if (x >= kRecCap || y >= kRecCap) return kRecCap;
    const __uint128_t p = __uint128_t(x) * y;
    return p >= kRecCap ? kRecCap : uint64_t(p);
}

RecMatrix recMatMul(const RecMatrix& x, const RecMatrix& y) {
    RecMatrix r;
    r.d = x.d;
    r.a.assign(size_t(r.d) * r.d, 0);
    for (int i = 0; i < r.d; ++i)
        for (int j = 0; j < r.d; ++j) {
            uint64_t sum = 0;
            for (int k = 0; k < r.d; ++k)
                sum = recSatAdd(sum, recSatMul(x.at(i, k), y.at(k, j)));
            r.at(i, j) = sum;
        }
    return r;
}
RecMatrix recMatAdd(const RecMatrix& x, const RecMatrix& y) {
    RecMatrix r;
    r.d = x.d;
    r.a.resize(size_t(r.d) * r.d);
    for (size_t i = 0; i < r.a.size(); ++i)
        r.a[i] = recSatAdd(x.a[i], y.a[i]);
    return r;
}

/// sum_{t=0}^{count-1} A^t の最大行和（飽和演算）。
uint64_t recPowerSumRowBound(const RecMatrix& A, uint64_t count) {
    const int d = A.d;
    RecMatrix I;
    I.d = d;
    I.a.assign(size_t(d) * d, 0);
    for (int i = 0; i < d; ++i) I.at(i, i) = 1;
    struct Pair {
        RecMatrix P, S;
    };
    auto combine = [&](const Pair& x, const Pair& y) -> Pair {
        Pair r;
        r.P = recMatMul(x.P, y.P);
        r.S = recMatAdd(x.S, recMatMul(x.P, y.S));
        return r;
    };
    Pair acc{I, RecMatrix{}};
    acc.S.d = d;
    acc.S.a.assign(size_t(d) * d, 0);
    Pair block{A, I};
    uint64_t n = count;
    while (n > 0) {
        if (n & 1ULL) acc = combine(acc, block);
        n >>= 1;
        if (n) block = combine(block, block);
    }
    uint64_t maxRow = 0;
    for (int i = 0; i < d; ++i) {
        uint64_t sum = 0;
        for (int j = 0; j < d; ++j)
            sum = recSatAdd(sum, acc.S.at(i, j));
        if (sum > maxRow) maxRow = sum;
    }
    return maxRow;
}

bool recVecHasVar(const std::vector<int64_t>& v, int k) {
    for (int i = 0; i < k; ++i)
        if (v[size_t(i)] != 0) return true;
    return false;
}

struct RecParseCtx {
    const JsonObject& blocks;
    const std::map<std::string, int>& index;
    int k;
    const std::vector<std::vector<int64_t>>& curVec;
    const std::vector<bool>& curResidue;
};

bool recParseInput(RecParseCtx& c, const JsonValue& inputArr,
                   RecVal& out, int depth = 0);

bool recParseBlockRef(RecParseCtx& c, const std::string& blockId,
                      RecVal& out, int depth) {
    if (depth > 64) return false;
    auto it = c.blocks.find(blockId);
    if (it == c.blocks.end()) return false;
    const JsonValue& b = it->second;
    const std::string op = str(b.get("opcode"));
    auto zero = [&]() {
        out.vec.assign(static_cast<size_t>(c.k + 1), 0);
    };
    if (op == "data_variable") {
        const JsonValue& f = b.get("fields").get("VARIABLE");
        if (!f.isArray() || f.size() < 2 || !f.at(1).isString())
            return false;
        const std::string id = f.at(1).asString();
        auto vit = c.index.find(id);
        if (vit == c.index.end()) return false;
        out.ok = true;
        out.vec = c.curVec[size_t(vit->second)];
        out.rawKind = 1;
        out.rawVarId = id;
        out.residue = c.curResidue[size_t(vit->second)];
        return true;
    }
    auto literalFromBlock = [&](const char* field, int typeCode) {
        const JsonValue& f = b.get("fields").get(field);
        if (!f.isArray() || f.size() < 1) return false;
        JsonArray prim;
        prim.push_back(JsonValue(double(typeCode)));
        prim.push_back(f.at(0));
        out.rawLiteral = JsonValue(std::move(prim));
        Value val;
        if (!primitiveLiteralValue(out.rawLiteral, val)) return false;
        const double d = cast::toNumber(val);
        if (!std::isfinite(d) || d != std::floor(d) ||
            std::fabs(d) > double(kRecCoeffLimit))
            return false;
        zero();
        out.vec[size_t(c.k)] = int64_t(d);
        out.ok = true;
        out.rawKind = 2;
        return true;
    };
    if (op == "math_number" || op == "math_positive_number" ||
        op == "math_whole_number" || op == "math_integer" ||
        op == "math_angle") {
        int type = op == "math_number" ? 4 : op == "math_positive_number" ? 5
                 : op == "math_whole_number" ? 6 : op == "math_integer" ? 7 : 8;
        return literalFromBlock("NUM", type);
    }
    if (op == "text") return literalFromBlock("TEXT", 10);
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply") {
        RecVal a, d;
        if (!recParseInput(c, b.get("inputs").get("NUM1"), a, depth + 1) ||
            !recParseInput(c, b.get("inputs").get("NUM2"), d, depth + 1))
            return false;
        std::vector<int64_t> r(static_cast<size_t>(c.k + 1), 0);
        if (op == "operator_add" || op == "operator_subtract") {
            for (int i = 0; i <= c.k; ++i) {
                const __int128 sum = __int128(a.vec[size_t(i)]) +
                    (op == "operator_add" ? __int128(d.vec[size_t(i)])
                                          : -__int128(d.vec[size_t(i)]));
                if (sum > kRecCoeffLimit || sum < -kRecCoeffLimit)
                    return false;
                r[size_t(i)] = int64_t(sum);
            }
        } else {
            const bool aConst = !recVecHasVar(a.vec, c.k);
            const bool dConst = !recVecHasVar(d.vec, c.k);
            if (!aConst && !dConst) return false;
            const int64_t scalar = aConst ? a.vec[size_t(c.k)]
                                          : d.vec[size_t(c.k)];
            const auto& src = aConst ? d.vec : a.vec;
            for (int i = 0; i <= c.k; ++i) {
                const __int128 prod = __int128(src[size_t(i)]) * scalar;
                if (prod > kRecCoeffLimit || prod < -kRecCoeffLimit)
                    return false;
                r[size_t(i)] = int64_t(prod);
            }
        }
        out.vec = std::move(r);
        out.ok = true;
        out.rawKind = 0;
        out.residue = false;
        return true;
    }
    if (op == "operator_mod") {
        // 除数（定数/読み取り専用変数）は事前スキャンで検証済み。
        RecVal a;
        if (!recParseInput(c, b.get("inputs").get("NUM1"), a, depth + 1))
            return false;
        out = std::move(a);
        out.rawKind = 0;
        out.residue = true;   // 正の法 m での結果は [0,m)
        return true;
    }
    return false;
}

bool recParseInput(RecParseCtx& c, const JsonValue& inputArr, RecVal& out,
                   int depth) {
    if (!inputArr.isArray() || inputArr.size() < 2) return false;
    const JsonValue& v = inputArr.at(1);
    if (v.isString())
        return recParseBlockRef(c, v.asString(), out, depth);
    if (!v.isArray() || v.size() < 2 || !v.at(0).isNumber()) return false;
    const int type = int(v.at(0).asNumber());
    if (type == 12) {
        if (v.size() < 3 || !v.at(2).isString()) return false;
        const std::string id = v.at(2).asString();
        auto vit = c.index.find(id);
        if (vit == c.index.end()) return false;
        out.ok = true;
        out.vec = c.curVec[size_t(vit->second)];
        out.rawKind = 1;
        out.rawVarId = id;
        out.residue = c.curResidue[size_t(vit->second)];
        return true;
    }
    if ((type >= 4 && type <= 8) || type == 10) {
        Value val;
        if (!primitiveLiteralValue(v, val)) return false;
        const double d = cast::toNumber(val);
        if (!std::isfinite(d) || d != std::floor(d) ||
            std::fabs(d) > double(kRecCoeffLimit))
            return false;
        out.ok = true;
        out.vec.assign(static_cast<size_t>(c.k + 1), 0);
        out.vec[size_t(c.k)] = int64_t(d);
        out.rawKind = 2;
        out.rawLiteral = v;
        out.residue = false;
        return true;
    }
    return false;
}

void recScanVarsInValue(const JsonValue& v,
                        std::map<std::string, std::string>& idToName,
                        int depth = 0) {
    if (depth > 64) return;
    if (v.isArray()) {
        const JsonArray& a = v.asArray();
        if (a.size() >= 3 && a[0].isNumber() &&
            int(a[0].asNumber()) == 12 && a[2].isString())
            idToName.emplace(a[2].asString(),
                             a[1].isString() ? a[1].asString() : "");
        for (const JsonValue& e : a) recScanVarsInValue(e, idToName, depth + 1);
    } else if (v.isObject()) {
        for (const auto& [k, e] : v.asObject()) {
            (void)k;
            recScanVarsInValue(e, idToName, depth + 1);
        }
    }
}

JsonValue recVarField(const RecVar& v) {
    JsonArray f;
    f.push_back(JsonValue(v.name));
    f.push_back(JsonValue(v.id));
    return JsonValue(std::move(f));
}

std::string recSetLiteral(RecGen& g, const RecVar& v, int64_t lit) {
    const std::string id = g.addShell("data_setvariableto", "");
    JsonObject fields;
    fields["VARIABLE"] = recVarField(v);
    g.blocks[id].objectRef()["fields"] = JsonValue(std::move(fields));
    JsonObject in;
    in["VALUE"] = g.litInput(lit);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return id;
}
std::string recSetRawLiteral(RecGen& g, const RecVar& v,
                             const JsonValue& prim) {
    const std::string id = g.addShell("data_setvariableto", "");
    JsonObject fields;
    fields["VARIABLE"] = recVarField(v);
    g.blocks[id].objectRef()["fields"] = JsonValue(std::move(fields));
    JsonObject in;
    in["VALUE"] = g.rawLitInput(prim);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return id;
}
std::string recSetVarCopy(RecGen& g, const RecVar& dst, const RecVar& src) {
    const std::string id = g.addShell("data_setvariableto", "");
    JsonObject fields;
    fields["VARIABLE"] = recVarField(dst);
    g.blocks[id].objectRef()["fields"] = JsonValue(std::move(fields));
    JsonObject in;
    in["VALUE"] = g.varInput(src);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return id;
}
std::string recSetExpr(RecGen& g, const RecVar& v, const RecInputFn& val) {
    const std::string id = g.addShell("data_setvariableto", "");
    JsonObject fields;
    fields["VARIABLE"] = recVarField(v);
    g.blocks[id].objectRef()["fields"] = JsonValue(std::move(fields));
    JsonObject in;
    in["VALUE"] = val(id);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return id;
}

JsonValue recDotExpr(RecGen& g,
                     const std::vector<std::pair<RecVar, RecVar>>& pairs,
                     const std::string& parent) {
    std::function<JsonValue(size_t, size_t, const std::string&)> rec =
        [&](size_t lo, size_t hi, const std::string& par) -> JsonValue {
        if (hi - lo == 1) {
            const std::string id = g.addShell("operator_multiply", par);
            JsonObject in;
            in["NUM1"] = g.varInput(pairs[lo].first);
            in["NUM2"] = g.varInput(pairs[lo].second);
            g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
            return g.blockInput(id);
        }
        const size_t mid = (lo + hi) / 2;
        const std::string id = g.addShell("operator_add", par);
        JsonValue l = rec(lo, mid, id);
        JsonValue r = rec(mid, hi, id);
        JsonObject in;
        in["NUM1"] = l;
        in["NUM2"] = r;
        g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
        return g.blockInput(id);
    };
    return rec(0, pairs.size(), parent);
}

int64_t recFloorMod(int64_t v, int64_t m) {
    int64_t r = v % m;
    if (r < 0) r += m;
    return r;
}

JsonValue recModDotExpr(RecGen& g,
                        const std::vector<std::pair<RecVar, RecVar>>& pairs,
                        const JsonValue& modInput,
                        const std::string& parent) {
    std::function<JsonValue(size_t, size_t, const std::string&)> rec =
        [&](size_t lo, size_t hi, const std::string& par) -> JsonValue {
        if (hi - lo == 1) {
            const std::string modId = g.addShell("operator_mod", par);
            const std::string mulId = g.addShell("operator_multiply", modId);
            JsonObject min;
            min["NUM1"] = g.varInput(pairs[lo].first);
            min["NUM2"] = g.varInput(pairs[lo].second);
            g.blocks[mulId].objectRef()["inputs"] = JsonValue(std::move(min));
            JsonObject mo;
            mo["NUM1"] = g.blockInput(mulId);
            mo["NUM2"] = modInput;
            g.blocks[modId].objectRef()["inputs"] = JsonValue(std::move(mo));
            return g.blockInput(modId);
        }
        const size_t mid = (lo + hi) / 2;
        const std::string id = g.addShell("operator_add", par);
        JsonValue l = rec(lo, mid, id);
        JsonValue r = rec(mid, hi, id);
        JsonObject in;
        in["NUM1"] = l;
        in["NUM2"] = r;
        g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
        return g.blockInput(id);
    };
    const std::string rootMod = g.addShell("operator_mod", parent);
    JsonValue inner = rec(0, pairs.size(), rootMod);
    JsonObject in;
    in["NUM1"] = inner;
    in["NUM2"] = modInput;
    g.blocks[rootMod].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(rootMod);
}

std::vector<std::string> recMatMulStmtsMod(
    RecGen& g,
    const std::vector<std::vector<RecVar>>& A,
    const std::vector<std::vector<RecVar>>& B,
    const std::vector<std::vector<RecVar>>& T,
    const JsonValue& modInput) {
    const int d = int(A.size());
    std::vector<std::string> stmts;
    for (int i = 0; i < d; ++i)
        for (int j = 0; j < d; ++j) {
            std::vector<std::pair<RecVar, RecVar>> pairs;
            for (int l = 0; l < d; ++l)
                pairs.push_back({A[size_t(i)][size_t(l)],
                                 B[size_t(l)][size_t(j)]});
            stmts.push_back(recSetExpr(g, T[size_t(i)][size_t(j)],
                [&](const std::string& par) {
                    return recModDotExpr(g, pairs, modInput, par);
                }));
        }
    return stmts;
}

JsonValue recCompareVarInput(RecGen& g, const std::string& opcode,
                             const RecVar& v, const JsonValue& rhs,
                             const std::string& parent) {
    const std::string id = g.addShell(opcode, parent);
    JsonObject in;
    in["OPERAND1"] = g.varInput(v);
    in["OPERAND2"] = rhs;
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(id);
}

std::string recSetModdedLiteral(RecGen& g, const RecVar& v, int64_t lit,
                                const JsonValue& modInput) {
    return recSetExpr(g, v, [&](const std::string& par) {
        const std::string modId = g.addShell("operator_mod", par);
        JsonObject in;
        in["NUM1"] = g.litInput(lit);
        in["NUM2"] = modInput;
        g.blocks[modId].objectRef()["inputs"] = JsonValue(std::move(in));
        return g.blockInput(modId);
    });
}

std::vector<std::string> recMatMulStmts(
    RecGen& g,
    const std::vector<std::vector<RecVar>>& A,
    const std::vector<std::vector<RecVar>>& B,
    const std::vector<std::vector<RecVar>>& T) {
    const int d = int(A.size());
    std::vector<std::string> stmts;
    for (int i = 0; i < d; ++i)
        for (int j = 0; j < d; ++j) {
            std::vector<std::pair<RecVar, RecVar>> pairs;
            for (int l = 0; l < d; ++l)
                pairs.push_back({A[size_t(i)][size_t(l)],
                                 B[size_t(l)][size_t(j)]});
            stmts.push_back(recSetExpr(g, T[size_t(i)][size_t(j)],
                [&](const std::string& par) {
                    return recDotExpr(g, pairs, par);
                }));
        }
    return stmts;
}

void recLink(JsonObject& blocks, const std::vector<std::string>& ids,
             const std::string& parent) {
    if (ids.empty()) return;
    blocks[ids[0]].objectRef()["parent"] = parent.empty()
        ? JsonValue() : JsonValue(parent);
    for (size_t i = 0; i + 1 < ids.size(); ++i) {
        blocks[ids[i]].objectRef()["next"] = JsonValue(ids[i + 1]);
        blocks[ids[i + 1]].objectRef()["parent"] = JsonValue(ids[i]);
    }
    blocks[ids.back()].objectRef()["next"] = JsonValue();
}

std::string recIf(RecGen& g, const RecInputFn& cond,
                  const std::vector<std::string>& body) {
    const std::string id = g.addShell("control_if", "");
    JsonObject in;
    in["CONDITION"] = cond(id);
    if (!body.empty()) {
        recLink(g.blocks, body, id);
        JsonArray sub;
        sub.push_back(JsonValue(2.0));
        sub.push_back(JsonValue(body[0]));
        in["SUBSTACK"] = JsonValue(std::move(sub));
    }
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return id;
}

JsonValue recCompareVarLit(RecGen& g, const std::string& opcode,
                           const RecVar& v, int64_t lit,
                           const std::string& parent) {
    const std::string id = g.addShell(opcode, parent);
    JsonObject in;
    in["OPERAND1"] = g.varInput(v);
    in["OPERAND2"] = g.litInput(lit);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(id);
}

JsonValue recRoundVar(RecGen& g, const RecVar& v, const std::string& parent) {
    const std::string id = g.addShell("operator_round", parent);
    JsonObject in;
    in["NUM"] = g.varInput(v);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(id);
}

JsonValue recAbsVar(RecGen& g, const RecVar& v, const std::string& parent) {
    const std::string id = g.addShell("operator_mathop", parent);
    JsonObject fields;
    JsonArray op;
    op.push_back(JsonValue(std::string("abs")));
    op.push_back(JsonValue());
    fields["OPERATOR"] = JsonValue(std::move(op));
    g.blocks[id].objectRef()["fields"] = JsonValue(std::move(fields));
    JsonObject in;
    in["NUM"] = g.varInput(v);
    g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
    return g.blockInput(id);
}


bool recInsertGuarded(RecGen& g, const std::string& loopId,
                      const JsonValue& timesIn, const RecVar& nVar,
                      const std::vector<RecInputFn>& conds,
                      const std::vector<std::string>& fastStmts,
                      size_t& idCounter) {
    JsonObject& blocks = g.blocks;
    auto oit = blocks.find(loopId);
    if (oit == blocks.end()) return false;
    const JsonValue oldLoop = oit->second;
    const std::string oldParent = blockParent(oldLoop);
    const std::string oldNext = str(oldLoop.get("next"));
    const bool oldTop = oldLoop.get("topLevel").isBool() &&
                        oldLoop.get("topLevel").asBool();
    const bool hadParent = !oldParent.empty() && blocks.count(oldParent) != 0;

    const std::string setN = g.addShell("data_setvariableto", "");
    JsonObject nfields;
    nfields["VARIABLE"] = recVarField(nVar);
    g.blocks[setN].objectRef()["fields"] = JsonValue(std::move(nfields));
    const std::string roundId = g.addShell("operator_round", setN);
    JsonValue timesCopy;
    if (timesIn.at(1).isString() &&
        blocks.count(timesIn.at(1).asString())) {
        CloneOut c = cloneChain(blocks, timesIn.at(1).asString(), roundId,
                                false, nullptr, false, idCounter, 0);
        if (c.head.empty()) return false;
        timesCopy = g.blockInput(c.head);
    } else {
        timesCopy = timesIn;
    }
    JsonObject rin;
    rin["NUM"] = timesCopy;
    g.blocks[roundId].objectRef()["inputs"] = JsonValue(std::move(rin));
    JsonObject sin;
    sin["VALUE"] = g.blockInput(roundId);
    g.blocks[setN].objectRef()["inputs"] = JsonValue(std::move(sin));

    const std::string ifElse = g.addShell("control_if_else", setN);
    g.blocks[setN].objectRef()["next"] = JsonValue(ifElse);
    if (fastStmts.empty() || conds.empty()) return false;
    JsonValue cond = recBuildAnd(g, conds, 0, conds.size(), ifElse);
    JsonObject iin;
    iin["CONDITION"] = cond;
    recLink(g.blocks, fastStmts, ifElse);
    JsonArray subFast;
    subFast.push_back(JsonValue(2.0));
    subFast.push_back(JsonValue(fastStmts[0]));
    iin["SUBSTACK"] = JsonValue(std::move(subFast));
    JsonArray subElse;
    subElse.push_back(JsonValue(2.0));
    subElse.push_back(JsonValue(loopId));
    iin["SUBSTACK2"] = JsonValue(std::move(subElse));
    g.blocks[ifElse].objectRef()["inputs"] = JsonValue(std::move(iin));
    g.blocks[loopId].objectRef()["parent"] = JsonValue(ifElse);
    g.blocks[loopId].objectRef()["next"] = JsonValue();
    g.blocks[loopId].objectRef()["topLevel"] = JsonValue(false);
    g.blocks[ifElse].objectRef()["next"] = oldNext.empty()
        ? JsonValue() : JsonValue(oldNext);
    if (!oldNext.empty() && blocks.count(oldNext))
        blocks[oldNext].objectRef()["parent"] = JsonValue(ifElse);
    g.blocks[setN].objectRef()["parent"] = oldParent.empty()
        ? JsonValue() : JsonValue(oldParent);
    if (oldTop) {
        g.blocks[setN].objectRef()["topLevel"] = JsonValue(true);
        if (oldLoop.has("x"))
            g.blocks[setN].objectRef()["x"] = oldLoop.get("x");
        if (oldLoop.has("y"))
            g.blocks[setN].objectRef()["y"] = oldLoop.get("y");
    }
    bool linked = false;
    if (hadParent) {
        JsonValue& p = blocks[oldParent];
        if (p.get("next").isString() &&
            p.get("next").asString() == loopId) {
            p.objectRef()["next"] = JsonValue(setN);
            linked = true;
        } else {
            for (auto& [name, arrV] :
                 p.objectRef()["inputs"].objectRef()) {
                (void)name;
                if (!arrV.isArray()) continue;
                JsonArray& arr = arrV.arrayRef();
                for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
                    if (arr[i].isString() &&
                        arr[i].asString() == loopId) {
                        arr[i] = JsonValue(setN);
                        linked = true;
                        break;
                    }
                }
                if (linked) break;
            }
        }
    }
    if (!linked && oldTop) {
        g.blocks[setN].objectRef()["parent"] = JsonValue();
        g.blocks[setN].objectRef()["topLevel"] = JsonValue(true);
        if (oldLoop.has("x"))
            g.blocks[setN].objectRef()["x"] = oldLoop.get("x");
        if (oldLoop.has("y"))
            g.blocks[setN].objectRef()["y"] = oldLoop.get("y");
    }
    return true;
}


bool recExtractModDivisor(const JsonObject& blocks, const JsonValue& inputArr,
                          bool& isVar, int64_t& value, std::string& varId) {
    if (!inputArr.isArray() || inputArr.size() < 2) return false;
    const JsonValue& v = inputArr.at(1);
    auto fromPrim = [&](const JsonValue& prim) -> bool {
        Value val;
        if (!primitiveLiteralValue(prim, val)) return false;
        const double d = cast::toNumber(val);
        if (!std::isfinite(d) || d != std::floor(d) || d <= 0 ||
            d > double(kRecCoeffLimit))
            return false;
        isVar = false;
        value = int64_t(d);
        return true;
    };
    if (v.isArray()) {
        if (v.size() >= 3 && v.at(0).isNumber() &&
            int(v.at(0).asNumber()) == 12 && v.at(2).isString()) {
            isVar = true;
            varId = v.at(2).asString();
            return true;
        }
        return fromPrim(v);
    }
    if (!v.isString()) return false;
    auto it = blocks.find(v.asString());
    if (it == blocks.end()) return false;
    const JsonValue& b = it->second;
    const std::string op = str(b.get("opcode"));
    if (op == "data_variable") {
        const JsonValue& f = b.get("fields").get("VARIABLE");
        if (!f.isArray() || f.size() < 2 || !f.at(1).isString()) return false;
        isVar = true;
        varId = f.at(1).asString();
        return true;
    }
    if (op == "math_number" || op == "math_positive_number" ||
        op == "math_whole_number" || op == "math_integer" ||
        op == "math_angle") {
        const JsonValue& f = b.get("fields").get("NUM");
        if (!f.isArray() || f.size() < 1) return false;
        JsonArray prim;
        prim.push_back(JsonValue(4.0));
        prim.push_back(f.at(0));
        return fromPrim(JsonValue(std::move(prim)));
    }
    if (op == "text") {
        const JsonValue& f = b.get("fields").get("TEXT");
        if (!f.isArray() || f.size() < 1) return false;
        JsonArray prim;
        prim.push_back(JsonValue(10.0));
        prim.push_back(f.at(0));
        return fromPrim(JsonValue(std::move(prim)));
    }
    return false;
}

bool optimizeRecurrenceLoop(JsonObject& blocks, JsonObject& vars,
                            const std::string& loopId,
                            Sb3RewriteStats& stats,
                            const Sb3RewriteOptions& opt,
                            size_t& idCounter, size_t& varCounter) {
    auto lit = blocks.find(loopId);
    if (lit == blocks.end()) return false;
    const JsonValue loopBlk = lit->second;
    if (str(loopBlk.get("opcode")) != "control_repeat") return false;
    if (!opt.unrollNonWarp &&
        !callSiteInWarpDefinition(blocks, loopId))
        return false;
    const JsonValue& timesIn = loopBlk.get("inputs").get("TIMES");
    if (!timesIn.isArray() || timesIn.size() < 2) return false;
    if (timesIn.at(1).isString()) {
        const std::string tid = timesIn.at(1).asString();
        if (!blocks.count(tid) || !isPureExpr(blocks, tid)) return false;
    }
    std::string bodyId;
    const JsonValue& sub = loopBlk.get("inputs").get("SUBSTACK");
    if (sub.isArray() && sub.size() >= 2 && sub.at(1).isString())
        bodyId = sub.at(1).asString();
    if (bodyId.empty() || !blocks.count(bodyId)) return false;
    std::set<std::string> bodyIds;
    collectSubtreeIds(blocks, bodyId, bodyIds);

    std::map<std::string, std::string> idToName;
    for (const std::string& id : bodyIds) {
        auto bit = blocks.find(id);
        if (bit == blocks.end()) continue;
        const JsonValue& b = bit->second;
        const std::string op = str(b.get("opcode"));
        if (op == "data_setvariableto" || op == "data_changevariableby" ||
            op == "data_variable") {
            const JsonValue& f = b.get("fields").get("VARIABLE");
            if (f.isArray() && f.size() > 1 && f.at(1).isString())
                idToName.emplace(f.at(1).asString(),
                                 f.at(0).isString() ? f.at(0).asString() : "");
        }
        recScanVarsInValue(b.get("inputs"), idToName);
    }
    {
        std::string cur = bodyId;
        std::set<std::string> seen;
        while (!cur.empty()) {
            if (!seen.insert(cur).second) return false;
            auto bit = blocks.find(cur);
            if (bit == blocks.end()) return false;
            const std::string op = str(bit->second.get("opcode"));
            if (op != "data_setvariableto" &&
                op != "data_changevariableby")
                return false;
            cur = str(bit->second.get("next"));
        }
    }
    if (idToName.empty()) return false;
    const int k = int(idToName.size());
    if (k <= 0 || k > 4) return false;
    const int d = k + 1;
    std::vector<RecVar> stateVars;
    std::map<std::string, int> index;
    for (const auto& [id, name] : idToName) {
        index[id] = int(stateVars.size());
        stateVars.push_back(RecVar{id, name});
    }
    // 書き込まれる変数（本文全体で事前収集）。
    std::vector<bool> written(static_cast<size_t>(k), false);
    {
        std::string cur = bodyId;
        while (!cur.empty()) {
            auto bit = blocks.find(cur);
            if (bit == blocks.end()) return false;
            const JsonValue& vf = bit->second.get("fields").get("VARIABLE");
            if (vf.isArray() && vf.size() > 1 && vf.at(1).isString()) {
                auto vit = index.find(vf.at(1).asString());
                if (vit != index.end()) written[size_t(vit->second)] = true;
            }
            cur = str(bit->second.get("next"));
        }
    }
    // 法（operator_mod の除数）を事前に検出・検証する。
    bool modSeen = false;
    bool modIsVar = false;
    int64_t modConst = 0;
    std::string modVarId;
    int modVarIdx = -1;
    for (const std::string& id : bodyIds) {
        auto bit = blocks.find(id);
        if (bit == blocks.end()) continue;
        if (str(bit->second.get("opcode")) != "operator_mod") continue;
        bool isVar = false;
        int64_t val = 0;
        std::string varId;
        if (!recExtractModDivisor(blocks,
                bit->second.get("inputs").get("NUM2"), isVar, val, varId))
            return false;
        if (modSeen) {
            if (modIsVar != isVar) return false;
            if (isVar ? (varId != modVarId) : (val != modConst)) return false;
        } else {
            modSeen = true;
            modIsVar = isVar;
            modConst = val;
            modVarId = varId;
        }
    }
    if (modSeen) {
        if (modIsVar) {
            auto vit = index.find(modVarId);
            if (vit == index.end()) return false;
            modVarIdx = vit->second;
            if (written[size_t(modVarIdx)]) return false;
        } else if (modConst < 2 ||
                   uint64_t(modConst) > kRecModLimit) {
            return false;
        }
    }
    std::vector<std::vector<int64_t>> curVec(
        static_cast<size_t>(k),
        std::vector<int64_t>(static_cast<size_t>(k + 1), 0));
    for (int i = 0; i < k; ++i) curVec[size_t(i)][size_t(i)] = 1;
    std::vector<RecProv> prov(static_cast<size_t>(k));
    for (int i = 0; i < k; ++i) {
        prov[size_t(i)].kind = 1;
        prov[size_t(i)].initIdx = i;
    }
    std::vector<bool> curResidue(static_cast<size_t>(k), modSeen);
    RecParseCtx pctx{blocks, index, k, curVec, curResidue};
    {
        std::string cur = bodyId;
        while (!cur.empty()) {
            auto bit = blocks.find(cur);
            const JsonValue& b = bit->second;
            const std::string op = str(b.get("opcode"));
            const JsonValue& vf = b.get("fields").get("VARIABLE");
            if (!vf.isArray() || vf.size() < 2 || !vf.at(1).isString())
                return false;
            auto vit = index.find(vf.at(1).asString());
            if (vit == index.end()) return false;
            const int vi = vit->second;
            RecVal rv;
            if (!recParseInput(pctx, b.get("inputs").get("VALUE"), rv))
                return false;
            if (op == "data_setvariableto") {
                if (rv.rawKind == 1) {
                    auto sit = index.find(rv.rawVarId);
                    if (sit == index.end()) return false;
                    prov[size_t(vi)] = prov[size_t(sit->second)];
                } else if (rv.rawKind == 2) {
                    RecProv p;
                    p.kind = 2;
                    p.literal = rv.rawLiteral;
                    prov[size_t(vi)] = std::move(p);
                } else {
                    RecProv p;
                    p.kind = 0;
                    prov[size_t(vi)] = std::move(p);
                }
                curVec[size_t(vi)] = std::move(rv.vec);
                if (modSeen) {
                    if (rv.rawKind == 1) {
                        curResidue[size_t(vi)] = rv.residue;
                    } else if (rv.rawKind == 2) {
                        const int64_t lit = (rv.vec.size() > size_t(k))
                            ? rv.vec[size_t(k)] : 0;
                        curResidue[size_t(vi)] = modIsVar
                            ? (lit == 0 || lit == 1)
                            : (lit >= 0 && lit < modConst);
                    } else {
                        curResidue[size_t(vi)] = rv.residue;
                    }
                }
            } else {
                std::vector<int64_t> sum(static_cast<size_t>(k + 1));
                bool zeroExpr = (rv.vec[size_t(k)] == 0);
                for (int i = 0; i <= k; ++i) {
                    const __int128 s =
                        __int128(curVec[size_t(vi)][size_t(i)]) +
                        rv.vec[size_t(i)];
                    if (s > kRecCoeffLimit || s < -kRecCoeffLimit)
                        return false;
                    sum[size_t(i)] = int64_t(s);
                    if (i < k && rv.vec[size_t(i)] != 0) zeroExpr = false;
                }
                const bool oldRes = curResidue[size_t(vi)];
                curVec[size_t(vi)] = std::move(sum);
                prov[size_t(vi)] = RecProv{};
                if (modSeen)
                    curResidue[size_t(vi)] = oldRes && zeroExpr;
            }
            cur = str(b.get("next"));
        }
    }
    if (modSeen) {
        for (int i = 0; i < k; ++i)
            if (written[size_t(i)] && !curResidue[size_t(i)])
                return false;
    }
    struct RecPlan {
        int kind = 0;   // 0=matrix numeric, 1=raw literal, 2=raw init var
        int initIdx = -1;
        JsonValue literal;
        size_t threshold = 1;
    };
    std::vector<RecPlan> plans(static_cast<size_t>(k));
    std::vector<int> state(static_cast<size_t>(k), 0);
    std::function<bool(int)> resolve = [&](int i) -> bool {
        if (state[size_t(i)] == 2) return true;
        if (state[size_t(i)] == 1) return false;
        state[size_t(i)] = 1;
        RecPlan p;
        if (prov[size_t(i)].kind == 0) {
            p.kind = 0;
            p.threshold = 1;
        } else if (prov[size_t(i)].kind == 2) {
            p.kind = 1;
            p.literal = prov[size_t(i)].literal;
            p.threshold = 1;
        } else {
            const int j = prov[size_t(i)].initIdx;
            if (j < 0 || j >= k) return false;
            if (!written[size_t(j)]) {
                p.kind = 2;
                p.initIdx = j;
                p.threshold = 1;
            } else {
                if (!resolve(j)) return false;
                p = plans[size_t(j)];
                p.threshold += 1;
            }
        }
        state[size_t(i)] = 2;
        plans[size_t(i)] = std::move(p);
        return true;
    };
    size_t maxThreshold = 1;
    for (int i = 0; i < k; ++i) {
        if (!written[size_t(i)]) continue;
        if (!resolve(i)) return false;
        if (plans[size_t(i)].threshold > maxThreshold)
            maxThreshold = plans[size_t(i)].threshold;
    }
    if (maxThreshold > kRecMaxTrip) return false;
    std::vector<std::vector<int64_t>> Mrows(
        size_t(k + 1), std::vector<int64_t>(size_t(d), 0));
    for (int i = 0; i < k; ++i) Mrows[size_t(i)] = curVec[size_t(i)];
    Mrows[size_t(k)][size_t(k)] = 1;
    // 1 変数の加算漸化式 x -> x + c は動的な範囲ガード付きの O(1) 式にする。
    if (!modSeen && k == 1 && written[0] && prov[0].kind == 0 &&
        Mrows[0][0] == 1) {
        const int64_t c = Mrows[0][1];
        const uint64_t absC = c < 0 ? uint64_t(-c) : uint64_t(c);
        const uint64_t maxN = absC == 0 ? 1000000000000ULL
                                        : (kRecCap / absC);
        if (maxN >= 1 && blocks.size() + 80 <= opt.maxBlocks) {
            RecGen g{blocks, vars, idCounter, varCounter};
            RecVar nVar = g.addVar("n");
            const RecVar xVar = stateVars[0];
            std::vector<RecInputFn> conds;
            conds.push_back([&](const std::string& par) {
                return recCompareVarLit(g, "operator_gt", nVar, 0, par);
            });
            conds.push_back([&](const std::string& par) {
                return recCompareVarLit(g, "operator_lt", nVar,
                                        int64_t(maxN) + 1, par);
            });
            conds.push_back([&](const std::string& par) {
                const std::string id = g.addShell("operator_equals", par);
                JsonValue round = recRoundVar(g, xVar, id);
                JsonObject in;
                in["OPERAND1"] = round;
                in["OPERAND2"] = g.varInput(xVar);
                g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
                return g.blockInput(id);
            });
            conds.push_back([&](const std::string& par) {
                const std::string ltId = g.addShell("operator_lt", par);
                const std::string sumId = g.addShell("operator_add", ltId);
                JsonValue absX = recAbsVar(g, xVar, sumId);
                const std::string mulId =
                    g.addShell("operator_multiply", sumId);
                JsonObject min;
                min["NUM1"] = g.litInput(int64_t(absC));
                min["NUM2"] = g.varInput(nVar);
                g.blocks[mulId].objectRef()["inputs"] =
                    JsonValue(std::move(min));
                JsonObject sin;
                sin["NUM1"] = absX;
                sin["NUM2"] = g.blockInput(mulId);
                g.blocks[sumId].objectRef()["inputs"] =
                    JsonValue(std::move(sin));
                JsonObject lin;
                lin["OPERAND1"] = g.blockInput(sumId);
                lin["OPERAND2"] = g.litInput(int64_t(kRecCap) + 1);
                g.blocks[ltId].objectRef()["inputs"] =
                    JsonValue(std::move(lin));
                return g.blockInput(ltId);
            });
            std::vector<std::string> fastStmts;
            fastStmts.push_back(recSetExpr(g, xVar,
                [&](const std::string& par) -> JsonValue {
                    const std::string addId =
                        g.addShell("operator_add", par);
                    const std::string mulId =
                        g.addShell("operator_multiply", addId);
                    JsonObject min;
                    min["NUM1"] = g.litInput(c);
                    min["NUM2"] = g.varInput(nVar);
                    g.blocks[mulId].objectRef()["inputs"] =
                        JsonValue(std::move(min));
                    JsonObject ain;
                    ain["NUM1"] = g.varInput(xVar);
                    ain["NUM2"] = g.blockInput(mulId);
                    g.blocks[addId].objectRef()["inputs"] =
                        JsonValue(std::move(ain));
                    return g.blockInput(addId);
                }));
            if (recInsertGuarded(g, loopId, timesIn, nVar, conds,
                                 fastStmts, idCounter)) {
                ++stats.recurrencesOptimized;
                stats.log.push_back(
                    "recurrence: translation x+=" + std::to_string(c) +
                    ", n<=" + std::to_string(maxN));
                return true;
            }
            return false;
        }
    }
    uint64_t nLimit = 0;
    if (modSeen) {
        if (modIsVar) {
            for (int i = 0; i < k; ++i) {
                if (i == modVarIdx) {
                    for (int j = 0; j < d; ++j) {
                        const int64_t want = (j == i) ? 1 : 0;
                        if (Mrows[size_t(i)][size_t(j)] != want) return false;
                    }
                } else if (Mrows[size_t(i)][size_t(modVarIdx)] != 0) {
                    return false;
                }
            }
        }
        if (maxThreshold > kRecModMaxTrip) return false;
        nLimit = kRecModMaxTrip;
    } else {
        RecMatrix absM;
        absM.d = d;
        absM.a.assign(size_t(d) * d, 0);
        for (int i = 0; i < d; ++i)
            for (int j = 0; j < d; ++j) {
                const int64_t v = Mrows[size_t(i)][size_t(j)];
                if (v > kRecCoeffLimit || v < -kRecCoeffLimit) return false;
                const uint64_t av = uint64_t(v < 0 ? -v : v);
                if (av >= kRecCap) return false;
                absM.at(i, j) = av;
            }
        auto fits = [&](uint64_t n) {
            if (n > kRecMaxTrip) return false;
            const uint64_t bound = recPowerSumRowBound(absM, n + 1);
            return recSatMul(bound, kRecVLimit) < kRecCap;
        };
        if (!fits(1)) return false;
        uint64_t lo = 1;
        uint64_t hi = kRecMaxTrip;
        if (fits(hi)) {
            lo = hi;
        } else {
            while (lo < hi) {
                const uint64_t mid = lo + (hi - lo + 1) / 2;
                if (fits(mid))
                    lo = mid;
                else
                    hi = mid - 1;
            }
        }
        nLimit = lo;
    }
    if (nLimit < maxThreshold) return false;
    const size_t est = size_t(modSeen ? 12 : 6) * size_t(d) * size_t(d) *
                           size_t(d) +
                       size_t(d) * size_t(d) * 8 + size_t(k) * 8 + 100;
    if (blocks.size() + est > opt.maxBlocks) return false;

    RecGen g{blocks, vars, idCounter, varCounter};
    const RecVar modVar = (modSeen && modIsVar)
        ? stateVars[size_t(modVarIdx)] : RecVar{};
    const JsonValue modInput = modSeen
        ? (modIsVar ? g.varInput(modVar) : g.litInput(modConst))
        : JsonValue();
    RecVar nVar = g.addVar("n");
    RecVar eVar = g.addVar("e");
    std::vector<RecVar> saved;
    for (int i = 0; i < d; ++i)
        saved.push_back(g.addVar("s" + std::to_string(i)));
    std::vector<std::vector<RecVar>> base(
        static_cast<size_t>(d), std::vector<RecVar>(static_cast<size_t>(d)));
    std::vector<std::vector<RecVar>> res(
        static_cast<size_t>(d), std::vector<RecVar>(static_cast<size_t>(d)));
    std::vector<std::vector<RecVar>> tmp(
        static_cast<size_t>(d), std::vector<RecVar>(static_cast<size_t>(d)));
    for (int i = 0; i < d; ++i)
        for (int j = 0; j < d; ++j) {
            base[size_t(i)][size_t(j)] =
                g.addVar("b" + std::to_string(i) + "_" + std::to_string(j));
            res[size_t(i)][size_t(j)] =
                g.addVar("r" + std::to_string(i) + "_" + std::to_string(j));
            tmp[size_t(i)][size_t(j)] =
                g.addVar("t" + std::to_string(i) + "_" + std::to_string(j));
        }

    std::vector<RecInputFn> conds;
    conds.push_back([&](const std::string& par) {
        return recCompareVarLit(g, "operator_gt", nVar,
                                int64_t(maxThreshold) - 1, par);
    });
    conds.push_back([&](const std::string& par) {
        return recCompareVarLit(g, "operator_lt", nVar,
                                int64_t(nLimit) + 1, par);
    });
    for (int si = 0; si < k; ++si) {
        const RecVar v = stateVars[size_t(si)];
        conds.push_back([&, v](const std::string& par) {
            const std::string id = g.addShell("operator_equals", par);
            JsonValue round = recRoundVar(g, v, id);
            JsonObject in;
            in["OPERAND1"] = round;
            in["OPERAND2"] = g.varInput(v);
            g.blocks[id].objectRef()["inputs"] = JsonValue(std::move(in));
            return g.blockInput(id);
        });
        if (!modSeen) {
            conds.push_back([&, v](const std::string& par) {
                const std::string notId = g.addShell("operator_not", par);
                const std::string gtId = g.addShell("operator_gt", notId);
                JsonValue absVal = recAbsVar(g, v, gtId);
                JsonObject gin;
                gin["OPERAND1"] = absVal;
                gin["OPERAND2"] = g.litInput(int64_t(kRecVLimit));
                g.blocks[gtId].objectRef()["inputs"] = JsonValue(std::move(gin));
                JsonObject nin;
                nin["OPERAND"] = g.blockInput(gtId);
                g.blocks[notId].objectRef()["inputs"] = JsonValue(std::move(nin));
                return g.blockInput(notId);
            });
        } else if (modIsVar && si == modVarIdx) {
            conds.push_back([&, v](const std::string& par) {
                return recCompareVarLit(g, "operator_gt", v, 1, par);
            });
            conds.push_back([&, v](const std::string& par) {
                return recCompareVarLit(g, "operator_lt", v,
                                        int64_t(kRecModLimit) + 1, par);
            });
        } else {
            conds.push_back([&, v](const std::string& par) {
                return recCompareVarLit(g, "operator_gt", v, -1, par);
            });
            if (modIsVar) {
                const RecVar mv = stateVars[size_t(modVarIdx)];
                conds.push_back([&, v, mv](const std::string& par) {
                    return recCompareVarInput(g, "operator_lt", v,
                                              g.varInput(mv), par);
                });
            } else {
                conds.push_back([&, v](const std::string& par) {
                    return recCompareVarLit(g, "operator_lt", v, modConst,
                                            par);
                });
            }
        }
    }

    std::vector<std::string> fastStmts;
    for (int i = 0; i < k; ++i)
        fastStmts.push_back(recSetVarCopy(g, saved[size_t(i)],
                                          stateVars[size_t(i)]));
    for (int i = k; i < d; ++i)
        fastStmts.push_back(recSetLiteral(g, saved[size_t(i)], 1));
    for (int i = 0; i < d; ++i)
        for (int j = 0; j < d; ++j) {
            if (modSeen) {
                if (modIsVar) {
                    fastStmts.push_back(recSetModdedLiteral(
                        g, base[size_t(i)][size_t(j)],
                        Mrows[size_t(i)][size_t(j)], modInput));
                } else {
                    fastStmts.push_back(recSetLiteral(
                        g, base[size_t(i)][size_t(j)],
                        recFloorMod(Mrows[size_t(i)][size_t(j)], modConst)));
                }
            } else {
                fastStmts.push_back(recSetLiteral(
                    g, base[size_t(i)][size_t(j)],
                    Mrows[size_t(i)][size_t(j)]));
            }
            fastStmts.push_back(recSetLiteral(
                g, res[size_t(i)][size_t(j)], i == j ? 1 : 0));
        }
    fastStmts.push_back(recSetVarCopy(g, eVar, nVar));

    const std::string fastLoopId = g.addShell("control_repeat_until", "");
    JsonObject loopIn;
    {
        const std::string notId = g.addShell("operator_not", fastLoopId);
        const std::string gtId = g.addShell("operator_gt", notId);
        JsonObject gin;
        gin["OPERAND1"] = g.varInput(eVar);
        gin["OPERAND2"] = g.litInput(0);
        g.blocks[gtId].objectRef()["inputs"] = JsonValue(std::move(gin));
        JsonObject nin;
        nin["OPERAND"] = g.blockInput(gtId);
        g.blocks[notId].objectRef()["inputs"] = JsonValue(std::move(nin));
        loopIn["CONDITION"] = g.blockInput(notId);
    }
    std::vector<std::string> loopBody;
    {
        std::vector<std::string> thenBody = modSeen
            ? recMatMulStmtsMod(g, res, base, tmp, modInput)
            : recMatMulStmts(g, res, base, tmp);
        for (int i = 0; i < d; ++i)
            for (int j = 0; j < d; ++j)
                thenBody.push_back(recSetVarCopy(
                    g, res[size_t(i)][size_t(j)],
                    tmp[size_t(i)][size_t(j)]));
        const std::string ifId = g.addShell("control_if", fastLoopId);
        JsonObject cin;
        {
            const std::string modId = g.addShell("operator_mod", ifId);
            JsonObject min;
            min["NUM1"] = g.varInput(eVar);
            min["NUM2"] = g.litInput(2);
            g.blocks[modId].objectRef()["inputs"] = JsonValue(std::move(min));
            const std::string eqId = g.addShell("operator_equals", ifId);
            JsonObject ein;
            ein["OPERAND1"] = g.blockInput(modId);
            ein["OPERAND2"] = g.litInput(1);
            g.blocks[eqId].objectRef()["inputs"] = JsonValue(std::move(ein));
            cin["CONDITION"] = g.blockInput(eqId);
        }
        recLink(g.blocks, thenBody, ifId);
        JsonArray sub2;
        sub2.push_back(JsonValue(2.0));
        sub2.push_back(JsonValue(thenBody[0]));
        cin["SUBSTACK"] = JsonValue(std::move(sub2));
        g.blocks[ifId].objectRef()["inputs"] = JsonValue(std::move(cin));
        loopBody.push_back(ifId);
    }
    {
        const std::string setE = g.addShell("data_setvariableto", fastLoopId);
        JsonObject fields;
        fields["VARIABLE"] = recVarField(eVar);
        g.blocks[setE].objectRef()["fields"] = JsonValue(std::move(fields));
        const std::string floorId = g.addShell("operator_mathop", setE);
        JsonObject ff;
        JsonArray op;
        op.push_back(JsonValue(std::string("floor")));
        op.push_back(JsonValue());
        ff["OPERATOR"] = JsonValue(std::move(op));
        g.blocks[floorId].objectRef()["fields"] = JsonValue(std::move(ff));
        const std::string divId = g.addShell("operator_divide", floorId);
        JsonObject din;
        din["NUM1"] = g.varInput(eVar);
        din["NUM2"] = g.litInput(2);
        g.blocks[divId].objectRef()["inputs"] = JsonValue(std::move(din));
        JsonObject fin;
        fin["NUM"] = g.blockInput(divId);
        g.blocks[floorId].objectRef()["inputs"] = JsonValue(std::move(fin));
        JsonObject sin;
        sin["VALUE"] = g.blockInput(floorId);
        g.blocks[setE].objectRef()["inputs"] = JsonValue(std::move(sin));
        loopBody.push_back(setE);
    }
    {
        std::vector<std::string> thenBody = modSeen
            ? recMatMulStmtsMod(g, base, base, tmp, modInput)
            : recMatMulStmts(g, base, base, tmp);
        for (int i = 0; i < d; ++i)
            for (int j = 0; j < d; ++j)
                thenBody.push_back(recSetVarCopy(
                    g, base[size_t(i)][size_t(j)],
                    tmp[size_t(i)][size_t(j)]));
        const std::string ifId = g.addShell("control_if", fastLoopId);
        JsonObject cin;
        {
            const std::string gtId = g.addShell("operator_gt", ifId);
            JsonObject gin;
            gin["OPERAND1"] = g.varInput(eVar);
            gin["OPERAND2"] = g.litInput(0);
            g.blocks[gtId].objectRef()["inputs"] = JsonValue(std::move(gin));
            cin["CONDITION"] = g.blockInput(gtId);
        }
        recLink(g.blocks, thenBody, ifId);
        JsonArray sub2;
        sub2.push_back(JsonValue(2.0));
        sub2.push_back(JsonValue(thenBody[0]));
        cin["SUBSTACK"] = JsonValue(std::move(sub2));
        g.blocks[ifId].objectRef()["inputs"] = JsonValue(std::move(cin));
        loopBody.push_back(ifId);
    }
    recLink(g.blocks, loopBody, fastLoopId);
    JsonArray loopSub;
    loopSub.push_back(JsonValue(2.0));
    loopSub.push_back(JsonValue(loopBody[0]));
    loopIn["SUBSTACK"] = JsonValue(std::move(loopSub));
    g.blocks[fastLoopId].objectRef()["inputs"] = JsonValue(std::move(loopIn));
    fastStmts.push_back(fastLoopId);

    for (int i = 0; i < k; ++i) {
        if (!written[size_t(i)]) continue;
        const RecPlan& p = plans[size_t(i)];
        if (p.kind == 1) {
            fastStmts.push_back(recSetRawLiteral(g, stateVars[size_t(i)],
                                                 p.literal));
        } else if (p.kind == 2) {
            fastStmts.push_back(recSetVarCopy(
                g, stateVars[size_t(i)], saved[size_t(p.initIdx)]));
        } else {
            std::vector<std::pair<RecVar, RecVar>> pairs;
            for (int j = 0; j < d; ++j)
                pairs.push_back({res[size_t(i)][size_t(j)],
                                 saved[size_t(j)]});
            fastStmts.push_back(recSetExpr(g, stateVars[size_t(i)],
                [&](const std::string& par) {
                    return modSeen
                        ? recModDotExpr(g, pairs, modInput, par)
                        : recDotExpr(g, pairs, par);
                }));
        }
    }

    if (!recInsertGuarded(g, loopId, timesIn, nVar, conds, fastStmts,
                           idCounter))
        return false;
    ++stats.recurrencesOptimized;
    std::string rlog = "recurrence: " + std::to_string(k) +
                       " vars, d=" + std::to_string(d) +
                       ", n<=" + std::to_string(nLimit) +
                       ", n>=" + std::to_string(maxThreshold);
    if (modSeen)
        rlog += std::string(" mod=") +
                (modIsVar ? modVarId : std::to_string(modConst));
    stats.log.push_back(std::move(rlog));
    return true;
}

void recurrencePass(JsonObject& blocks, JsonObject& vars,
                    Sb3RewriteStats& stats, const Sb3RewriteOptions& opt,
                    size_t& idCounter, size_t& varCounter) {
    std::vector<std::string> loopIds;
    for (const auto& [bid, b] : blocks)
        if (str(b.get("opcode")) == "control_repeat")
            loopIds.push_back(bid);
    for (const std::string& loopId : loopIds) {
        if (!blocks.count(loopId)) continue;
        (void)optimizeRecurrenceLoop(blocks, vars, loopId, stats, opt,
                                     idCounter, varCounter);
    }
}
