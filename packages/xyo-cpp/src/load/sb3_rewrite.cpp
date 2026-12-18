// xyo-cpp: sb3 の機械的な書き換え（意味を変えない範囲）。
#include "load/sb3_rewrite.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

#include "core/cast.hpp"
#include "core/fileio.hpp"
#include "core/jsnum.hpp"
#include "core/json.hpp"
#include "core/sstr.hpp"
#include "core/value.hpp"
#include "load/sb3_minify.hpp"
#include "load/zip.hpp"
#include "model/blocks.hpp"   // utf8ToU16
#include "rt/runtime_helpers.hpp"

namespace xyo {
namespace {

const std::string& str(const JsonValue& v) { return v.asString(); }

bool isLoopOp(const std::string& op) {
    return op == "control_forever" || op == "control_repeat" ||
           op == "control_repeat_until" || op == "control_while" ||
           op == "control_for_each";
}

/// ループ内で他のスクリプトへ実行機会を渡す op（= その手続きは warp にできない）
bool isYieldOp(const std::string& op) {
    static const std::unordered_set<std::string> k = {
        "control_wait", "control_wait_until",
        "event_broadcastandwait",
        "looks_sayforsecs", "looks_thinkforsecs",
        "looks_switchbackdroptoandwait",
        "sound_playuntildone",
        "sound_seteffectto", "sound_changeeffectby",
        "sound_setvolumeto", "sound_changevolumeby",
        "sensing_askandwait",
        "motion_glideto", "motion_glidesecstoxy",
        "control_deleteclone",
    };
    return k.count(op) != 0;
}

struct Subtree {
    size_t blocks = 0;
    bool loop = false;
    bool yields = false;
};

void walkTree(const JsonObject& blocks, const std::string& id, Subtree& st,
              int depth = 0) {
    if (id.empty() || depth > 1000) return;
    auto it = blocks.find(id);
    if (it == blocks.end()) return;
    const JsonValue& b = it->second;
    ++st.blocks;
    const std::string op = str(b.get("opcode"));
    if (isLoopOp(op)) st.loop = true;
    if (isYieldOp(op)) st.yields = true;
    for (const auto& [name, arr] : b.get("inputs").asObject()) {
        (void)name;
        if (arr.isArray() && arr.size() >= 2 && arr.at(1).isString())
            walkTree(blocks, arr.at(1).asString(), st, depth + 1);
    }
    walkTree(blocks, str(b.get("next")), st, depth + 1);
}

/// 変数 id → 書き込み/読み出し回数
struct VarUse {
    size_t writes = 0;
    size_t reads = 0;
    std::string setBlock;   // 唯一の書き込みが data_setvariableto のときその id
};

std::string varIdOf(const JsonValue& b) {
    const JsonValue& f = b.get("fields").get("VARIABLE");
    if (!f.isArray() || f.size() < 2) return "";
    return f.at(1).isString() ? f.at(1).asString() : "";
}

bool isWriteOp(const std::string& op) {
    return op == "data_setvariableto" || op == "data_changevariableby";
}

/// 式が純粋か（評価位置を数ブロック動かしても観測できないか）。
bool isPureExpr(const JsonObject& blocks, const std::string& id,
                int depth = 0) {
    if (id.empty() || depth > 64) return true;
    auto it = blocks.find(id);
    if (it == blocks.end()) return true;   // プリミティブ配列は定数
    const JsonValue& b = it->second;
    const std::string op = str(b.get("opcode"));
    if (op == "procedures_call" || op.rfind("sensing_", 0) == 0) return false;
    for (const char* pre : {"control_", "event_", "looks_", "motion_", "pen_",
                            "sound_", "music_", "video_"}) {
        if (op.rfind(pre, 0) == 0) return false;
    }
    if (isWriteOp(op) || op == "data_replaceitemoflist" ||
        op == "data_addtolist" || op == "data_deleteoflist" ||
        op == "data_deletealloflist" || op == "data_insertatlist")
        return false;
    for (const auto& [name, arr] : b.get("inputs").asObject()) {
        (void)name;
        if (arr.isArray() && arr.size() >= 2 && arr.at(1).isString() &&
            !isPureExpr(blocks, arr.at(1).asString(), depth + 1))
            return false;
    }
    return true;
}

/// 入力に埋め込まれた変数レポータ `[12, name, id]` を数える。
void countPrimReads(const JsonValue& v, std::map<std::string, size_t>* out) {
    if (v.isArray()) {
        const JsonArray& a = v.asArray();
        if (a.size() == 3 && a[0].isNumber() && a[0].asNumber() == 12 &&
            a[2].isString())
            ++(*out)[a[2].asString()];
        for (const JsonValue& e : a) countPrimReads(e, out);
    } else if (v.isObject()) {
        for (const auto& [k, e] : v.asObject()) {
            (void)k;
            if (k == "fields") continue;   // VARIABLE/LIST フィールドは読み出しではない
            countPrimReads(e, out);
        }
    }
}

/// ブロック木の中で var を読む入力サイト（owner, 入力名）を集める。
void collectSites(const JsonObject& blocks, const std::string& id,
                  const std::string& var,
                  std::vector<std::pair<std::string, std::string>>* out,
                  int depth) {
    if (id.empty() || depth > 64) return;
    auto it = blocks.find(id);
    if (it == blocks.end()) return;
    const JsonValue& b = it->second;
    if (str(b.get("opcode")) == "data_variable" && varIdOf(b) == var) {
        const std::string p = str(b.get("parent"));
        if (!p.empty()) {
            auto pit = blocks.find(p);
            if (pit == blocks.end()) return;
            for (const auto& [n2, a2] : pit->second.get("inputs").asObject()) {
                if (a2.isArray() && a2.size() >= 2 && a2.at(1).isString() &&
                    a2.at(1).asString() == id) {
                    out->push_back({p, n2});
                    return;
                }
            }
        }
        return;
    }
    for (const auto& [name, arr] : b.get("inputs").asObject()) {
        if (!arr.isArray() || arr.size() < 2) continue;
        const JsonValue& e = arr.at(1);
        if (e.isArray() && e.size() == 3 && e.at(0).isNumber() &&
            e.at(0).asNumber() == 12 && e.at(2).isString() &&
            e.at(2).asString() == var) {
            out->push_back({id, name});
        } else if (e.isString()) {
            collectSites(blocks, e.asString(), var, out, depth + 1);
        }
    }
}

/// ブロック id の parent を差し替える（next 連鎖 or SUBSTACK 入力のどちらか）。
void repointParent(JsonObject& blocks, const std::string& parent,
                   const std::string& from, const std::string& to) {
    auto pit = blocks.find(parent);
    if (pit == blocks.end()) return;
    JsonValue& p = pit->second;
    if (p.get("next").isString() && p.get("next").asString() == from) {
        p.objectRef()["next"] = to;
        return;
    }
    for (auto& [name, arr] : p.objectRef()["inputs"].objectRef()) {
        (void)name;
        if (arr.isArray() && arr.size() >= 2 && arr.at(1).isString() &&
            arr.at(1).asString() == from) {
            arr.arrayRef()[1] = to;
            return;
        }
    }
}

// ---- 最強モード用の書き換えヘルパ --------------------------------------
using BlockMap = JsonObject;

std::string blockParent(const JsonValue& b) {
    return b.get("parent").isString() ? b.get("parent").asString()
                                      : std::string();
}

/// mutation の文字列配列（`"[]"` のような JSON 文字列と配列の両方）を読む。
std::vector<std::string> parseStringArrayAttr(const JsonValue& v) {
    std::vector<std::string> out;
    JsonValue parsed;
    const JsonValue* arr = &v;
    if (v.isString()) {
        parsed = jsonParse(v.asString());
        arr = &parsed;
    }
    if (!arr->isArray()) return out;
    for (const JsonValue& e : arr->asArray())
        if (e.isString()) out.push_back(e.asString());
    return out;
}

bool mutationWarp(const JsonValue& mut) {
    const JsonValue& w = mut.get("warp");
    if (w.isBool()) return w.asBool();
    if (w.isNumber()) return w.asNumber() != 0.0;
    if (w.isString()) {
        const std::string s = w.asString();
        return s == "true" || s == "1";
    }
    return false;
}

/// sb3 の入力プリミティブ `[4, "10"]` `[10, "abc"]` などを Value にする。
bool primitiveLiteralValue(const JsonValue& prim, Value& out) {
    if (!prim.isArray()) return false;
    const JsonArray& a = prim.asArray();
    if (a.size() < 2 || !a[0].isNumber()) return false;
    const int type = int(a[0].asNumber());
    // 4..8 = 数値系プリミティブ、10 = 文字列。色(9)などは対象外。
    if (!((type >= 4 && type <= 8) || type == 10)) return false;
    const JsonValue& v = a[1];
    if (v.isString())
        out = Value::string(SStr::create(utf8ToU16(v.asString())));
    else if (v.isNumber())
        out = Value::num(v.asNumber());
    else if (v.isBool())
        out = Value::boolean(v.asBool());
    else
        return false;
    return true;
}

/// リテラルブロック（math_number / text など）のフィールド値を読む。
bool literalBlockValue(const JsonValue& b, Value& out) {
    const std::string op = str(b.get("opcode"));
    const char* fname = nullptr;
    if (op == "math_number" || op == "math_positive_number" ||
        op == "math_whole_number" || op == "math_integer" ||
        op == "math_angle")
        fname = "NUM";
    else if (op == "text")
        fname = "TEXT";
    else
        return false;
    if (b.get("next").isString()) return false;
    const JsonValue& f = b.get("fields").get(fname);
    if (!f.isArray() || f.size() < 1) return false;
    const JsonValue& v = f.at(0);
    if (v.isString())
        out = Value::string(SStr::create(utf8ToU16(v.asString())));
    else if (v.isNumber())
        out = Value::num(v.asNumber());
    else if (v.isBool())
        out = Value::boolean(v.asBool());
    else
        return false;
    return true;
}

/// ブロックの入力をリテラルとして評価できるなら Value を返す。
bool inputLiteralValue(const JsonObject& blocks, const JsonValue& b,
                       const char* inputName, Value& out) {
    const JsonValue& in = b.get("inputs").get(inputName);
    if (!in.isArray() || in.size() < 2) return false;
    const JsonValue& v = in.at(1);
    if (primitiveLiteralValue(v, out)) return true;
    if (v.isString()) {
        auto it = blocks.find(v.asString());
        if (it != blocks.end() && literalBlockValue(it->second, out))
            return true;
    }
    return false;
}

bool isTruthyInputContext(const std::string& op, const std::string& input) {
    if (input == "CONDITION" &&
        (op == "control_if" || op == "control_if_else" ||
         op == "control_repeat_until" || op == "control_while" ||
         op == "control_wait_until"))
        return true;
    if ((op == "operator_and" || op == "operator_or") &&
        (input == "OPERAND1" || input == "OPERAND2"))
        return true;
    if (op == "operator_not" && input == "OPERAND") return true;
    return false;
}

/// 演算子ブロックが全てリテラルなら Scratch 意味論で計算する。
/// 意味論は blocks/core.cpp の共有実装（cast / rt / jsnum）を呼ぶ。
bool evalConstantOpcode(const std::string& op, const JsonObject& blocks,
                        const JsonValue& b, Value& out) {
    auto getNum = [&](const char* n, double& d) -> bool {
        Value v;
        if (!inputLiteralValue(blocks, b, n, v)) return false;
        d = cast::toNumber(v);
        return true;
    };
    auto getVal = [&](const char* n, Value& v) -> bool {
        return inputLiteralValue(blocks, b, n, v);
    };
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_divide") {
        double a = 0, c = 0;
        if (!getNum("NUM1", a) || !getNum("NUM2", c)) return false;
        double r = op == "operator_add" ? a + c
                 : op == "operator_subtract" ? a - c
                 : op == "operator_multiply" ? a * c : a / c;
        out = Value::num(r);
        return true;
    }
    if (op == "operator_mod") {
        double a = 0, c = 0;
        if (!getNum("NUM1", a) || !getNum("NUM2", c)) return false;
        out = Value::num(rt::mod(a, c));
        return true;
    }
    if (op == "operator_round") {
        double a = 0;
        if (!getNum("NUM", a)) return false;
        out = Value::num(jsnum::jsRound(a));
        return true;
    }
    if (op == "operator_lt" || op == "operator_gt" ||
        op == "operator_equals") {
        Value a, c;
        if (!getVal("OPERAND1", a) || !getVal("OPERAND2", c)) return false;
        const double cmp = cast::compare(a, c);
        const bool r = op == "operator_lt" ? cmp < 0
                     : op == "operator_gt" ? cmp > 0 : cmp == 0;
        out = Value::boolean(r);
        return true;
    }
    if (op == "operator_and" || op == "operator_or") {
        Value a, c;
        if (!getVal("OPERAND1", a) || !getVal("OPERAND2", c)) return false;
        const bool r = op == "operator_and"
            ? (cast::toBoolean(a) && cast::toBoolean(c))
            : (cast::toBoolean(a) || cast::toBoolean(c));
        out = Value::boolean(r);
        return true;
    }
    if (op == "operator_not") {
        Value a;
        if (!getVal("OPERAND", a)) return false;
        out = Value::boolean(!cast::toBoolean(a));
        return true;
    }
    if (op == "operator_join") {
        Value a, c;
        if (!getVal("STRING1", a) || !getVal("STRING2", c)) return false;
        out = rt::join(a, c);
        return true;
    }
    if (op == "operator_letter_of") {
        Value a, c;
        if (!getVal("LETTER", a) || !getVal("STRING", c)) return false;
        out = rt::letterOf(a, c);
        return true;
    }
    if (op == "operator_length") {
        Value a;
        if (!getVal("STRING", a)) return false;
        out = Value::num(rt::strLength(a));
        return true;
    }
    if (op == "operator_contains") {
        Value a, c;
        if (!getVal("STRING1", a) || !getVal("STRING2", c)) return false;
        out = Value::boolean(rt::strContains(a, c));
        return true;
    }
    return false;
}

/// 畳み込み結果を sb3 の入力プリミティブへ。型が観測できない形だけ許可する。
bool foldResultPrimitive(const Value& v, const std::string& parentOp,
                         const std::string& inputName, JsonValue& out) {
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        JsonArray a;
        a.push_back(JsonValue(10.0));
        a.push_back(JsonValue(s ? SStr::toUtf8(s->view()) : std::string()));
        out = JsonValue(std::move(a));
        return true;
    }
    if (v.isBool()) {
        // 真偽値そのものは sb3 のリテラルに無い。truthy 文脈（条件や
        // and/or/not のオペランド）に限れば "true"/"false" 文字列と等価。
        if (!isTruthyInputContext(parentOp, inputName)) return false;
        JsonArray a;
        a.push_back(JsonValue(10.0));
        a.push_back(JsonValue(std::string(v.asBool() ? "true" : "false")));
        out = JsonValue(std::move(a));
        return true;
    }
    if (v.isNumber()) {
        const double d = v.asNumberUnchecked();
        // 整数だけを畳む（小数の数値→文字列化は say 等の表示で型差が出る）。
        if (!std::isfinite(d) || d != std::floor(d) ||
            (d == 0.0 && std::signbit(d)) ||
            std::fabs(d) > 9007199254740992.0)
            return false;
        JsonArray a;
        a.push_back(JsonValue(4.0));
        a.push_back(JsonValue(jsnum::toString(d)));
        out = JsonValue(std::move(a));
        return true;
    }
    return false;
}

/// child を参照している親の入力名と親 opcode を返す。
bool parentInputOf(const JsonObject& blocks, const std::string& child,
                   std::string& parentId, std::string& parentOp,
                   std::string& inputName) {
    auto it = blocks.find(child);
    if (it == blocks.end()) return false;
    parentId = blockParent(it->second);
    if (parentId.empty()) return false;
    auto pit = blocks.find(parentId);
    if (pit == blocks.end()) return false;
    const JsonValue& ins = pit->second.get("inputs");
    if (!ins.isObject()) return false;
    for (const auto& [name, arrV] : ins.asObject()) {
        const JsonArray& arr = arrV.asArray();
        for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
            if (arr[i].isString() && arr[i].asString() == child) {
                parentOp = str(pit->second.get("opcode"));
                inputName = name;
                return true;
            }
        }
    }
    return false;
}

bool replaceInputChildWithPrim(JsonObject& blocks,
                               const std::string& childId,
                               const JsonValue& prim) {
    auto it = blocks.find(childId);
    if (it == blocks.end()) return false;
    const std::string parentId = blockParent(it->second);
    if (parentId.empty()) return false;
    auto pit = blocks.find(parentId);
    if (pit == blocks.end()) return false;
    for (auto& [name, arrV] : pit->second.objectRef()["inputs"].objectRef()) {
        (void)name;
        if (!arrV.isArray()) continue;
        JsonArray& arr = arrV.arrayRef();
        for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
            if (arr[i].isString() && arr[i].asString() == childId) {
                if (i == 1) {
                    arr[0] = JsonValue(1.0);
                    arr[1] = prim;
                    if (arr.size() > 2) arr.resize(2);
                } else {
                    arr[2] = prim;
                }
                return true;
            }
        }
    }
    return false;
}

/// 入力側（next は含まない）のサブツリーを集めて消す。
void collectInputTree(const JsonObject& blocks, const std::string& id,
                      std::vector<std::string>& out,
                      std::set<std::string>& seen) {
    if (id.empty() || !seen.insert(id).second) return;
    auto it = blocks.find(id);
    if (it == blocks.end()) {
        seen.erase(id);
        return;
    }
    out.push_back(id);
    const JsonValue& ins = it->second.get("inputs");
    if (!ins.isObject()) return;
    for (const auto& [name, arrV] : ins.asObject()) {
        (void)name;
        const JsonArray& arr = arrV.asArray();
        for (size_t i = 1; i < arr.size() && i <= 2; ++i)
            if (arr[i].isString() && blocks.count(arr[i].asString()))
                collectInputTree(blocks, arr[i].asString(), out, seen);
    }
}

void eraseInputTree(JsonObject& blocks, const std::string& id) {
    std::vector<std::string> ids;
    std::set<std::string> seen;
    collectInputTree(blocks, id, ids, seen);
    for (const std::string& x : ids) blocks.erase(x);
}

/// ブロック＋next 連鎖（さらに各入力のサブツリー）の ID を集める。
void collectSubtreeIds(const JsonObject& blocks, const std::string& id,
                       std::set<std::string>& out, int depth = 0) {
    if (id.empty() || depth > 2000 || !out.insert(id).second) return;
    auto it = blocks.find(id);
    if (it == blocks.end()) return;
    const JsonValue& ins = it->second.get("inputs");
    if (ins.isObject()) {
        for (const auto& [name, arrV] : ins.asObject()) {
            (void)name;
            const JsonArray& arr = arrV.asArray();
            for (size_t i = 1; i < arr.size() && i <= 2; ++i)
                if (arr[i].isString())
                    collectSubtreeIds(blocks, arr[i].asString(), out,
                                      depth + 1);
        }
    }
    const std::string next = str(it->second.get("next"));
    if (!next.empty())
        collectSubtreeIds(blocks, next, out, depth + 1);
}

struct CloneOut {
    std::string head;
    std::string tail;
};

std::string freshBlockId(JsonObject& blocks, size_t& counter) {
    std::string id;
    do {
        id = "xyoO" + std::to_string(counter++);
    } while (blocks.count(id) != 0);
    return id;
}

/// ブロック木（next 連鎖 + 入力の reporter/SUBSTACK）を新しい ID で複製する。
/// args/substitute が非 null のとき、argument_reporter を呼び出し引数へ差し替える。
CloneOut cloneChain(JsonObject& blocks, const std::string& srcId,
                    const std::string& parentId, bool topLevel,
                    const std::map<std::string, JsonValue>* args,
                    bool substitute, size_t& idCounter, int depth) {
    CloneOut out;
    if (srcId.empty() || depth > 2000) return out;
    auto it = blocks.find(srcId);
    if (it == blocks.end()) return out;
    const JsonValue src = it->second;   // コピー（以降 map は変化する）
    const std::string op = str(src.get("opcode"));
    const std::string newId = freshBlockId(blocks, idCounter);
    JsonValue blk = src;
    blk.objectRef()["parent"] = parentId.empty()
        ? JsonValue() : JsonValue(parentId);
    blk.objectRef()["topLevel"] = JsonValue(topLevel);
    blk.objectRef()["next"] = JsonValue();
    if (blk.get("inputs").isObject()) {
        for (auto& [name, arrV] : blk.objectRef()["inputs"].objectRef()) {
            (void)name;
            if (!arrV.isArray()) continue;
            JsonArray& arr = arrV.arrayRef();
            if (arr.size() < 2) continue;
            for (size_t idx = 1; idx < arr.size() && idx <= 2; ++idx) {
                if (!arr[idx].isString()) continue;
                const std::string ref = arr[idx].asString();
                auto rit = blocks.find(ref);
                if (rit == blocks.end()) continue;
                bool substituted = false;
                if (substitute && args) {
                    const std::string rop =
                        str(rit->second.get("opcode"));
                    if (rop == "argument_reporter_string_number" ||
                        rop == "argument_reporter_boolean") {
                        const JsonValue& vf =
                            rit->second.get("fields").get("VALUE");
                        if (vf.isArray() && vf.size() > 0 &&
                            vf.at(0).isString()) {
                            auto ait = args->find(vf.at(0).asString());
                            if (ait != args->end()) {
                                const JsonValue& aval = ait->second;
                                if (aval.isString()) {
                                    CloneOut c = cloneChain(
                                        blocks, aval.asString(), newId,
                                        false, args, false, idCounter,
                                        depth + 1);
                                    if (!c.head.empty()) {
                                        arr[idx] = JsonValue(c.head);
                                        if (idx == 1 &&
                                            arr[0].isNumber() &&
                                            arr[0].asNumber() == 1)
                                            arr[0] = JsonValue(2.0);
                                    }
                                } else if (idx == 1) {
                                    arr[0] = JsonValue(1.0);
                                    arr[1] = aval;
                                    if (arr.size() > 2) arr.resize(2);
                                    break;
                                } else {
                                    arr[idx] = aval;
                                }
                                substituted = true;
                            }
                        }
                    }
                }
                if (substituted) continue;
                CloneOut c = cloneChain(blocks, ref, newId, false, args,
                                        substitute, idCounter, depth + 1);
                if (!c.head.empty()) arr[idx] = JsonValue(c.head);
            }
        }
    }
    blocks.emplace(newId, std::move(blk));
    const std::string srcNext = str(src.get("next"));
    if (!srcNext.empty() && blocks.count(srcNext)) {
        CloneOut n = cloneChain(blocks, srcNext, newId, false, args,
                                substitute, idCounter, depth + 1);
        if (!n.head.empty()) {
            blocks[newId].objectRef()["next"] = JsonValue(n.head);
            out.tail = n.tail;
        } else {
            out.tail = newId;
        }
    } else {
        out.tail = newId;
    }
    out.head = newId;
    return out;
}

/// oldId をチェーン newHead..newTail で置き換える（newHead が空なら next へ）。
/// oldId 自身とその入力サブツリーは消す（next は残す）。
bool spliceStatement(JsonObject& blocks, const std::string& oldId,
                     const std::string& newHead, const std::string& newTail) {
    auto it = blocks.find(oldId);
    if (it == blocks.end()) return false;
    const JsonValue old = it->second;
    const std::string parentId = blockParent(old);
    const std::string nextId = str(old.get("next"));
    const bool hadParent = !parentId.empty() && blocks.count(parentId) != 0;
    const std::string attach = newHead.empty() ? nextId : newHead;
    // 新しい鎖の末尾を元の next へつなぐ。
    if (!newTail.empty() && !nextId.empty()) {
        blocks[newTail].objectRef()["next"] = JsonValue(nextId);
        blocks[nextId].objectRef()["parent"] = JsonValue(newTail);
    }
    bool linked = false;
    if (hadParent) {
        JsonValue& p = blocks[parentId];
        if (p.get("next").isString() && p.get("next").asString() == oldId) {
            p.objectRef()["next"] = attach.empty()
                ? JsonValue() : JsonValue(attach);
            if (!attach.empty())
                blocks[attach].objectRef()["parent"] = JsonValue(parentId);
            linked = true;
        } else {
            for (auto& [name, arrV] : p.objectRef()["inputs"].objectRef()) {
                (void)name;
                if (!arrV.isArray()) continue;
                JsonArray& arr = arrV.arrayRef();
                for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
                    if (arr[i].isString() && arr[i].asString() == oldId) {
                        arr[i] = attach.empty() ? JsonValue()
                                                : JsonValue(attach);
                        if (!attach.empty())
                            blocks[attach].objectRef()["parent"] =
                                JsonValue(parentId);
                        linked = true;
                        break;
                    }
                }
                if (linked) break;
            }
        }
    }
    if (!linked && !attach.empty()) {
        // トップレベル（親なし）だった oldId の位置を引き継ぐ。
        blocks[attach].objectRef()["parent"] = JsonValue();
        blocks[attach].objectRef()["topLevel"] = JsonValue(true);
        if (old.has("x"))
            blocks[attach].objectRef()["x"] = old.get("x");
        if (old.has("y"))
            blocks[attach].objectRef()["y"] = old.get("y");
    }
    eraseInputTree(blocks, oldId);
    return true;
}

struct ProcInfo {
    bool valid = false;
    std::string defId, protoId, bodyId, proccode;
    bool warp = false;
    bool hasLoop = false;
    bool hasStop = false;
    bool hasReturn = false;
    size_t bodyBlocks = 0;
    std::set<std::string> bodyIds;
    std::vector<std::string> argIds;
    std::vector<std::string> argNames;
    bool recursive = false;
};

std::map<std::string, ProcInfo> collectProcedures(const JsonObject& blocks) {
    std::map<std::string, ProcInfo> procs;
    std::map<std::string, int> seen;
    for (const auto& [bid, b] : blocks) {
        if (str(b.get("opcode")) != "procedures_definition") continue;
        ProcInfo pi;
        pi.defId = bid;
        const JsonValue& cb = b.get("inputs").get("custom_block");
        if (cb.isArray() && cb.size() >= 2 && cb.at(1).isString())
            pi.protoId = cb.at(1).asString();
        if (pi.protoId.empty() || !blocks.count(pi.protoId)) continue;
        auto pit = blocks.find(pi.protoId);
        const JsonValue& mut = pit->second.get("mutation");
        if (!mut.isObject()) continue;
        pi.proccode = str(mut.get("proccode"));
        if (pi.proccode.empty()) continue;
        pi.warp = mutationWarp(mut);
        pi.argIds = parseStringArrayAttr(mut.get("argumentids"));
        pi.argNames = parseStringArrayAttr(mut.get("argumentnames"));
        if (pi.argIds.size() != pi.argNames.size()) continue;
        pi.bodyId = str(b.get("next"));
        if (pi.bodyId.empty() || !blocks.count(pi.bodyId)) continue;
        collectSubtreeIds(blocks, pi.bodyId, pi.bodyIds);
        pi.bodyBlocks = pi.bodyIds.size();
        for (const std::string& id : pi.bodyIds) {
            auto bit = blocks.find(id);
            if (bit == blocks.end()) continue;
            const std::string op = str(bit->second.get("opcode"));
            if (isLoopOp(op)) pi.hasLoop = true;
            if (op == "control_stop") pi.hasStop = true;
            if (op == "procedures_return") pi.hasReturn = true;
        }
        pi.valid = true;
        if (++seen[pi.proccode] > 1) {
            // 同名手続きが複数あると解決先が曖昧なのでインライン化しない。
            auto old = procs.find(pi.proccode);
            if (old != procs.end()) old->second.valid = false;
            continue;
        }
        procs[pi.proccode] = std::move(pi);
    }
    // 再帰（相互再帰を含む）を検出する。
    std::map<std::string, std::set<std::string>> graph;
    for (const auto& [code, pi] : procs) {
        if (!pi.valid) continue;
        for (const std::string& id : pi.bodyIds) {
            auto bit = blocks.find(id);
            if (bit == blocks.end()) continue;
            if (str(bit->second.get("opcode")) != "procedures_call") continue;
            const JsonValue& mut = bit->second.get("mutation");
            if (!mut.isObject()) continue;
            const std::string callee = str(mut.get("proccode"));
            if (!callee.empty()) graph[code].insert(callee);
        }
    }
    for (auto& [code, pi] : procs) {
        if (!pi.valid) continue;
        std::set<std::string> visit{code};
        std::vector<std::string> stack;
        for (const std::string& c : graph[code])
            stack.push_back(c);
        while (!stack.empty()) {
            const std::string cur = stack.back();
            stack.pop_back();
            if (cur == code) {
                pi.recursive = true;
                break;
            }
            if (!visit.insert(cur).second) continue;
            auto git = graph.find(cur);
            if (git == graph.end()) continue;
            for (const std::string& c : git->second) stack.push_back(c);
        }
    }
    return procs;
}

/// ブロック木が参照する変数 ID・リスト ID を集める。
void collectRefs(const JsonObject& blocks, const std::string& id,
                 std::set<std::string>& vars, std::set<std::string>& lists,
                 std::set<std::string>& seen, int depth = 0) {
    if (id.empty() || depth > 2000 || !seen.insert(id).second) return;
    auto it = blocks.find(id);
    if (it == blocks.end()) return;
    const JsonValue& b = it->second;
    const std::string op = str(b.get("opcode"));
    if (op == "data_variable") {
        const JsonValue& f = b.get("fields").get("VARIABLE");
        if (f.isArray() && f.size() > 1 && f.at(1).isString())
            vars.insert(f.at(1).asString());
    }
    if (op == "data_listcontents" || op == "data_itemoflist" ||
        op == "data_lengthoflist" || op == "data_itemnumoflist" ||
        op == "data_listcontainsitem") {
        const JsonValue& f = b.get("fields").get("LIST");
        if (f.isArray() && f.size() > 1 && f.at(1).isString())
            lists.insert(f.at(1).asString());
    }
    const JsonValue& ins = b.get("inputs");
    if (ins.isObject()) {
        for (const auto& [name, arrV] : ins.asObject()) {
            (void)name;
            const JsonArray& arr = arrV.asArray();
            // 埋め込みプリミティブ [12, name, id] / [13, name, id]
            for (size_t i = 1; i < arr.size(); ++i) {
                if (!arr[i].isArray()) continue;
                const JsonArray& p = arr[i].asArray();
                if (p.size() >= 3 && p[0].isNumber() && p[2].isString()) {
                    const int t = int(p[0].asNumber());
                    if (t == 12) vars.insert(p[2].asString());
                    if (t == 13) lists.insert(p[2].asString());
                }
            }
            for (size_t i = 1; i < arr.size() && i <= 2; ++i)
                if (arr[i].isString())
                    collectRefs(blocks, arr[i].asString(), vars, lists,
                                seen, depth + 1);
        }
    }
    const std::string next = str(b.get("next"));
    if (!next.empty())
        collectRefs(blocks, next, vars, lists, seen, depth + 1);
}

bool bodyChangesRefs(const JsonObject& blocks,
                     const std::set<std::string>& bodyIds,
                     const std::set<std::string>& vars,
                     const std::set<std::string>& lists,
                     bool hasCalls) {
    const bool hasRefs = !vars.empty() || !lists.empty();
    if (hasCalls && hasRefs) return true;
    for (const std::string& id : bodyIds) {
        auto it = blocks.find(id);
        if (it == blocks.end()) continue;
        const JsonValue& b = it->second;
        const std::string op = str(b.get("opcode"));
        if ((op == "event_broadcast" || op == "event_broadcastandwait" ||
             op == "procedures_call") && hasRefs)
            return true;
        if (op == "data_setvariableto" || op == "data_changevariableby") {
            const JsonValue& f = b.get("fields").get("VARIABLE");
            if (f.isArray() && f.size() > 1 && f.at(1).isString() &&
                vars.count(f.at(1).asString()))
                return true;
        }
        if (op == "data_replaceitemoflist" || op == "data_addtolist" ||
            op == "data_deleteoflist" || op == "data_deletealloflist" ||
            op == "data_insertatlist") {
            const JsonValue& f = b.get("fields").get("LIST");
            if (f.isArray() && f.size() > 1 && f.at(1).isString() &&
                lists.count(f.at(1).asString()))
                return true;
        }
    }
    return false;
}

bool callSiteIsStatement(const JsonObject& blocks, const std::string& callId) {
    auto it = blocks.find(callId);
    if (it == blocks.end()) return false;
    const std::string parentId = blockParent(it->second);
    if (parentId.empty() || !blocks.count(parentId)) return true;
    auto pit = blocks.find(parentId);
    if (pit == blocks.end()) return true;
    if (pit->second.get("next").isString() &&
        pit->second.get("next").asString() == callId)
        return true;
    for (const auto& [name, arrV] :
         pit->second.get("inputs").asObject()) {
        const JsonArray& arr = arrV.asArray();
        for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
            if (arr[i].isString() && arr[i].asString() == callId)
                return name == "SUBSTACK" || name == "SUBSTACK2";
        }
    }
    return false;
}

/// 呼び出しブロックが warp 手続き定義の中にあるか。
bool callSiteInWarpDefinition(const JsonObject& blocks,
                              const std::string& callId) {
    std::string cur = callId;
    std::set<std::string> seen;
    while (!cur.empty() && seen.insert(cur).second) {
        auto it = blocks.find(cur);
        if (it == blocks.end()) break;
        if (str(it->second.get("opcode")) == "procedures_definition") {
            const JsonValue& cb = it->second.get("inputs").get("custom_block");
            if (cb.isArray() && cb.size() >= 2 && cb.at(1).isString()) {
                auto pit = blocks.find(cb.at(1).asString());
                if (pit != blocks.end() &&
                    mutationWarp(pit->second.get("mutation")))
                    return true;
            }
            return false;
        }
        cur = blockParent(it->second);
    }
    return false;
}

void inlineProceduresPass(JsonObject& blocks, Sb3RewriteStats& stats,
                          const Sb3RewriteOptions& opt, size_t& idCounter) {
    std::map<std::string, ProcInfo> procs = collectProcedures(blocks);
    if (procs.empty()) return;
    for (int round = 0; round < 8; ++round) {
        std::vector<std::string> callIds;
        for (const auto& [bid, b] : blocks)
            if (str(b.get("opcode")) == "procedures_call")
                callIds.push_back(bid);
        bool changed = false;
        for (const std::string& callId : callIds) {
            auto cit = blocks.find(callId);
            if (cit == blocks.end()) continue;
            const JsonValue callBlk = cit->second;
            if (str(callBlk.get("opcode")) != "procedures_call") continue;
            if (!callSiteIsStatement(blocks, callId)) continue;
            const JsonValue& mut = callBlk.get("mutation");
            if (!mut.isObject()) continue;
            const std::string code = str(mut.get("proccode"));
            auto pit = procs.find(code);
            if (pit == procs.end()) continue;
            const ProcInfo& pi = pit->second;
            if (!pi.valid || pi.recursive || pi.hasStop || pi.hasReturn ||
                pi.bodyId.empty() || pi.bodyBlocks > opt.inlineLimitBlocks)
                continue;
            const bool callerWarp = callSiteInWarpDefinition(blocks, callId);
            if (!callerWarp && pi.warp && pi.hasLoop) continue;
            // 引数と使用回数を集める。
            std::map<std::string, JsonValue> argMap;
            std::map<std::string, size_t> argUses;
            for (const std::string& name : pi.argNames) argUses[name] = 0;
            for (const std::string& id : pi.bodyIds) {
                auto bit = blocks.find(id);
                if (bit == blocks.end()) continue;
                const std::string op = str(bit->second.get("opcode"));
                if (op != "argument_reporter_string_number" &&
                    op != "argument_reporter_boolean")
                    continue;
                const JsonValue& vf = bit->second.get("fields").get("VALUE");
                if (vf.isArray() && vf.size() > 0 && vf.at(0).isString()) {
                    auto uit = argUses.find(vf.at(0).asString());
                    if (uit != argUses.end()) ++uit->second;
                }
            }
            bool ok = true;
            size_t growth = pi.bodyBlocks;
            for (size_t ai = 0; ai < pi.argIds.size(); ++ai) {
                const std::string& argId = pi.argIds[ai];
                const std::string& argName = pi.argNames[ai];
                const JsonValue& inArr = callBlk.get("inputs").get(argId);
                if (!inArr.isArray() || inArr.size() < 2) {
                    ok = false;
                    break;
                }
                const JsonValue expr = inArr.at(1);
                if (expr.isNull()) { ok = false; break; }
                if (expr.isString()) {
                    const std::string blkId = expr.asString();
                    if (!blocks.count(blkId) ||
                        !isPureExpr(blocks, blkId)) {
                        ok = false;
                        break;
                    }
                    const size_t uses = argUses[argName];
                    if (uses > 0) {
                        std::set<std::string> vars, lists, seen;
                        collectRefs(blocks, blkId, vars, lists, seen);
                        bool hasCalls = false;
                        for (const std::string& id : pi.bodyIds) {
                            auto bit = blocks.find(id);
                            if (bit != blocks.end() &&
                                str(bit->second.get("opcode")) ==
                                    "procedures_call") {
                                hasCalls = true;
                                break;
                            }
                        }
                        if (bodyChangesRefs(blocks, pi.bodyIds, vars, lists,
                                            hasCalls)) {
                            ok = false;
                            break;
                        }
                    }
                    std::set<std::string> exprSeen;
                    std::vector<std::string> exprIds;
                    collectSubtreeIds(blocks, blkId, exprSeen);
                    growth += uses * exprSeen.size();
                } else if (!expr.isArray()) {
                    ok = false;
                    break;
                }
                argMap[argName] = expr;
            }
            if (!ok) continue;
            if (blocks.size() + growth > opt.maxBlocks) continue;
            CloneOut c = cloneChain(blocks, pi.bodyId, "", false, &argMap,
                                    true, idCounter, 0);
            if (c.head.empty()) continue;
            if (!spliceStatement(blocks, callId, c.head, c.tail)) {
                eraseInputTree(blocks, c.head);
                continue;
            }
            ++stats.procsInlined;
            stats.log.push_back(
                "inline proc: '" + pi.proccode + "' (" +
                std::to_string(pi.bodyBlocks) + " blocks)");
            changed = true;
        }
        if (!changed) break;
    }
}

void foldConstantsPass(JsonObject& blocks, Sb3RewriteStats& stats) {
    for (int round = 0; round < 8; ++round) {
        std::vector<std::string> ids;
        for (const auto& [bid, b] : blocks) {
            const std::string op = str(b.get("opcode"));
            if (op.rfind("operator_", 0) == 0) ids.push_back(bid);
        }
        bool changed = false;
        for (const std::string& id : ids) {
            auto it = blocks.find(id);
            if (it == blocks.end()) continue;
            if (it->second.get("next").isString()) continue;
            const std::string op = str(it->second.get("opcode"));
            if (op == "operator_random" || op == "operator_mathop") continue;
            Value val;
            if (!evalConstantOpcode(op, blocks, it->second, val)) continue;
            std::string parentId, parentOp, inputName;
            if (!parentInputOf(blocks, id, parentId, parentOp, inputName))
                continue;
            JsonValue prim;
            if (!foldResultPrimitive(val, parentOp, inputName, prim))
                continue;
            if (!replaceInputChildWithPrim(blocks, id, prim)) continue;
            eraseInputTree(blocks, id);
            ++stats.foldOps;
            changed = true;
        }
        if (!changed) break;
    }
}

void unrollLoopsPass(JsonObject& blocks, Sb3RewriteStats& stats,
                     const Sb3RewriteOptions& opt, size_t& idCounter) {
    // 1 パスだけ、かつ「本体に別のループを含まない最内ループ」だけを展開する。
    // 入れ子の定数ループを外側まで再帰的に展開すると指数爆発するため
    // （例: 12x12 の入れ子で 144 倍、3 段で数千倍）、外側は残す。
    std::vector<std::string> loopIds;
    std::map<std::string, bool> hasNestedLoop;
    for (const auto& [bid, b] : blocks) {
        if (str(b.get("opcode")) != "control_repeat") continue;
        loopIds.push_back(bid);
        std::string bodyId;
        const JsonValue& sub = b.get("inputs").get("SUBSTACK");
        if (sub.isArray() && sub.size() >= 2 && sub.at(1).isString())
            bodyId = sub.at(1).asString();
        bool nested = false;
        if (!bodyId.empty()) {
            std::set<std::string> bodySet;
            collectSubtreeIds(blocks, bodyId, bodySet);
            for (const std::string& id : bodySet) {
                auto bit = blocks.find(id);
                if (bit == blocks.end()) continue;
                if (isLoopOp(str(bit->second.get("opcode")))) {
                    nested = true;
                    break;
                }
            }
        }
        hasNestedLoop[bid] = nested;
    }
    for (const std::string& loopId : loopIds) {
        auto it = blocks.find(loopId);
        if (it == blocks.end()) continue;
        if (str(it->second.get("opcode")) != "control_repeat") continue;
        if (hasNestedLoop[loopId]) continue;
        Value timesVal;
        if (!inputLiteralValue(blocks, it->second, "TIMES", timesVal))
            continue;
        const double raw = cast::toNumber(timesVal);
        const double rounded = jsnum::jsRound(raw);
        if (!std::isfinite(rounded) || rounded < 0 ||
            rounded > double(opt.unrollLimit))
            continue;
        const size_t times = size_t(rounded);
        std::string bodyId;
        const JsonValue& sub = it->second.get("inputs").get("SUBSTACK");
        if (sub.isArray() && sub.size() >= 2 && sub.at(1).isString())
            bodyId = sub.at(1).asString();
        if (times > 0 && bodyId.empty()) continue;
        std::set<std::string> bodySet;
        if (!bodyId.empty())
            collectSubtreeIds(blocks, bodyId, bodySet);
        const size_t bodyBlocks = bodySet.size();
        if (times > 0 && !opt.unrollNonWarp &&
            !callSiteInWarpDefinition(blocks, loopId))
            continue;
        if (times > 1 && bodyBlocks > opt.unrollBodyLimit) continue;
        if (times > 1 && bodyBlocks > 0) {
            const size_t grow = (times - 1) * bodyBlocks;
            if (blocks.size() + grow > opt.maxBlocks) continue;
        }
        std::string firstHead, lastTail;
        if (times > 0) {
            for (size_t i = 0; i < times; ++i) {
                CloneOut c = cloneChain(blocks, bodyId, "", false,
                                        nullptr, false, idCounter, 0);
                if (c.head.empty()) break;
                if (firstHead.empty()) firstHead = c.head;
                if (!lastTail.empty()) {
                    blocks[lastTail].objectRef()["next"] =
                        JsonValue(c.head);
                    blocks[c.head].objectRef()["parent"] =
                        JsonValue(lastTail);
                }
                lastTail = c.tail;
            }
            if (firstHead.empty()) continue;
        }
        if (!spliceStatement(blocks, loopId, firstHead, lastTail))
            continue;
        ++stats.loopsUnrolled;
        stats.log.push_back("unroll: control_repeat x" +
                            std::to_string(times));
    }
}

#include "load/sb3_recurrence.inc"

} // namespace


Sb3RewriteResult rewriteSb3(const uint8_t* data, size_t size,
                           const Sb3RewriteOptions& options) {
    Sb3RewriteResult result;
    ZipReader zip;
    if (!ZipReader::open(data, size, zip)) {
        result.error = "zip open failed";
        return result;
    }
    const ZipEntry* pj = zip.find("project.json");
    if (!pj) {
        result.error = "project.json not found";
        return result;
    }
    std::vector<uint8_t> jsonData;
    if (!zip.extract(*pj, jsonData)) {
        result.error = "project.json extract failed";
        return result;
    }
    result.stats.projectJsonIn = jsonData.size();
    JsonValue root = jsonParse(std::string_view(
        reinterpret_cast<const char*>(jsonData.data()), jsonData.size()));
    if (!root.isObject() || !root.get("targets").isArray()) {
        result.error = "not an sb3 project.json";
        return result;
    }

    JsonArray& targets = root.objectRef()["targets"].arrayRef();
    for (const JsonValue& t : targets)
        result.stats.blocksBefore += t.get("blocks").size();

    // ---- 事前集計: 変数の使用回数・monitor・動的参照 --------------------
    std::map<std::string, VarUse> uses;
    std::set<std::string> monitored;
    bool hasSensingOf = false;
    for (JsonValue& t : targets) {
        for (const auto& [bid, b] : t.get("blocks").asObject()) {
            (void)bid;
            const std::string op = str(b.get("opcode"));
            if (op == "sensing_of") hasSensingOf = true;
            if (isWriteOp(op)) {
                const std::string v = varIdOf(b);
                if (v.empty()) continue;
                VarUse& u = uses[v];
                ++u.writes;
                if (op == "data_setvariableto") u.setBlock = bid;
            } else if (op == "data_variable") {
                const std::string v = varIdOf(b);
                if (!v.empty()) ++uses[v].reads;
            }
        }
    }
    for (const JsonValue& m : root.get("monitors").asArray()) {
        const JsonValue& v = m.get("params").get("VARIABLE");
        if (v.isString() && !v.asString().empty()) monitored.insert(v.asString());
    }

    // ---- 1) warp 化 ----------------------------------------------------
    for (JsonValue& t : targets) {
        JsonObject& blocks = t.objectRef()["blocks"].objectRef();
        std::vector<std::string> defs;
        for (const auto& [bid, b] : blocks)
            if (str(b.get("opcode")) == "procedures_definition")
                defs.push_back(bid);
        for (const std::string& defId : defs) {
            JsonValue& def = blocks[defId];
            const std::string body = str(def.get("next"));
            if (body.empty()) continue;
            ++result.stats.procsScanned;
            // prototype（mutation はこちらにある）
            std::string proto;
            const JsonValue& cb = def.get("inputs").get("custom_block");
            if (cb.isArray() && cb.size() >= 2 && cb.at(1).isString())
                proto = cb.at(1).asString();
            if (proto.empty()) {
                // `custom_block` は shadow 側に入ることがある
                const JsonValue& sh = cb.isArray() && cb.size() >= 3
                                          ? cb.at(2) : JsonValue();
                (void)sh;
            }
            if (proto.empty() || !blocks.count(proto)) continue;
            JsonValue& mut = blocks[proto].objectRef()["mutation"];
            if (!mut.isObject()) continue;
            if (str(mut.get("warp")) == "true") continue;
            if (!options.warp) continue;
            Subtree st;
            walkTree(blocks, body, st);
            if (!st.loop || st.yields) continue;
            if (st.blocks < options.warpMinBlocks) continue;
            mut.objectRef()["warp"] = std::string("true");
            ++result.stats.procsWarped;
            const std::string proccode = str(mut.get("proccode"));
            result.stats.log.push_back("warp: " + std::string(t.get("name").asString()) +
                                       " '" + proccode + "' (" +
                                       std::to_string(st.blocks) + " blocks)");
        }
    }

    // ---- 2) 手続きインライン化・定数畳み込み・ループ展開（最強モード）----
    if (options.inlineProcedures || options.foldConstants ||
        options.unrollLoops || options.optimizeRecurrences) {
        for (JsonValue& t : targets) {
            JsonObject& blocks = t.objectRef()["blocks"].objectRef();
            size_t idCounter = 0;
            size_t varCounter = 0;
            if (options.inlineProcedures)
                inlineProceduresPass(blocks, result.stats, options,
                                     idCounter);
            if (options.foldConstants)
                foldConstantsPass(blocks, result.stats);
            if (options.unrollLoops)
                unrollLoopsPass(blocks, result.stats, options, idCounter);
            if (options.optimizeRecurrences) {
                JsonValue& varsVal = t.objectRef()["variables"];
                if (!varsVal.isObject())
                    varsVal = JsonValue(JsonObject{});
                JsonObject& vars = varsVal.objectRef();
                recurrencePass(blocks, vars, result.stats, options,
                               idCounter, varCounter);
            }
        }
    }

    // ---- 3) 一時変数のインライン化 -------------------------------------
    // 変数の読み出しは `data_variable` ブロックと、入力に直接埋め込まれた
    // プリミティブ `[12, name, id]`（TW/Scratch 3 の圧縮表現）の両方がある。
    if (options.inlineTemps && !hasSensingOf) {
        // project 全体の読み出し数を数える（プリミティブ + ブロック）。
        std::map<std::string, size_t> reads;
        for (const JsonValue& t : targets)
            for (const auto& [bid, b] : t.get("blocks").asObject()) {
                (void)bid;
                countPrimReads(b, &reads);
            }
        for (JsonValue& t : targets) {
            JsonObject& blocks = t.objectRef()["blocks"].objectRef();
            std::vector<std::string> candidates;
            for (const auto& [bid, b] : blocks) {
                if (str(b.get("opcode")) != "data_setvariableto") continue;
                const std::string v = varIdOf(b);
                if (v.empty() || monitored.count(v)) continue;
                auto u = uses.find(v);
                if (u == uses.end() || u->second.writes != 1) continue;
                if (u->second.setBlock != bid) continue;
                auto r = reads.find(v);
                if (r == reads.end() || r->second != 1) continue;
                candidates.push_back(bid);
            }
            for (const std::string& setId : candidates) {
                auto sit = blocks.find(setId);
                if (sit == blocks.end()) continue;
                const JsonValue setBlk = sit->second;   // erase するのでコピー
                const std::string var = varIdOf(setBlk);
                const std::string next = str(setBlk.get("next"));
                if (next.empty() || !blocks.count(next)) continue;
                const std::string nextOp = str(blocks[next].get("opcode"));
                if (nextOp != "control_if" && nextOp != "control_if_else" &&
                    nextOp != "control_repeat_until" && nextOp != "control_while" &&
                    nextOp != "control_wait_until")
                    continue;
                const JsonValue cond = blocks[next].get("inputs").get("CONDITION");
                if (!cond.isArray() || cond.size() < 2) continue;
                // 条件の中の読み出しサイト（owner ブロック + 入力名）を集める
                std::vector<std::pair<std::string, std::string>> sites;
                if (cond.at(1).isString()) {
                    if (!blocks.count(cond.at(1).asString())) continue;
                    collectSites(blocks, cond.at(1).asString(), var, &sites, 0);
                }
                if (sites.size() != 1) continue;   // 条件内で 1 回だけ読む
                // 値の式（VALUE の 1 番目）が純粋であること
                const JsonValue& valArr = setBlk.get("inputs").get("VALUE");
                if (!valArr.isArray() || valArr.size() < 2) continue;
                const JsonValue val = valArr.at(1);
                if (val.isString() && !isPureExpr(blocks, val.asString()))
                    continue;
                // 置換
                const auto& [owner, input] = sites[0];
                JsonValue& dst = blocks[owner].objectRef()["inputs"]
                                        .objectRef()[input];
                JsonArray repl;
                if (val.isString()) {
                    blocks[val.asString()].objectRef()["parent"] = owner;
                    repl.push_back(JsonValue(3.0));
                    repl.push_back(val);
                    if (dst.isArray() && dst.size() >= 3)
                        repl.push_back(dst.at(2));   // 元の shadow を引き継ぐ
                } else {
                    repl.push_back(JsonValue(1.0));
                    repl.push_back(val);
                }
                dst = JsonValue(repl);
                // set を鎖から外す
                const std::string setParent = str(setBlk.get("parent"));
                if (setParent.empty()) {
                    JsonValue& nb = blocks[next];
                    nb.objectRef()["parent"] = JsonValue();
                    nb.objectRef()["topLevel"] = true;
                    nb.objectRef()["x"] = setBlk.get("x");
                    nb.objectRef()["y"] = setBlk.get("y");
                } else if (blocks.count(setParent)) {
                    repointParent(blocks, setParent, setId, next);
                    blocks[next].objectRef()["parent"] = setParent;
                } else {
                    continue;
                }
                blocks.erase(setId);
                ++result.stats.tempsInlined;
                result.stats.log.push_back(
                    "inline temp: " + std::string(t.get("name").asString()) + " " +
                    var + " -> " + nextOp);
            }
        }
    }

    // ---- 書き出し -------------------------------------------------------
    for (const JsonValue& t : targets)
        result.stats.blocksAfter += t.get("blocks").size();

    const std::string json = jsonStringify(root);
    result.stats.projectJsonOut = json.size();

    ZipWriter zw;
    const std::vector<uint8_t> projectBytes(json.begin(), json.end());
    zw.addFileCompressed("project.json", projectBytes, 9);
    for (const ZipEntry& e : zip.entries()) {
        if (e.name == "project.json") continue;
        if (!e.name.empty() && e.name.back() == '/') continue;
        std::vector<uint8_t> asset;
        if (!zip.extract(e, asset)) {
            result.error = "asset extract failed: " + e.name;
            return result;
        }
        if (zipShouldCompress(e.name))
            zw.addFileCompressed(e.name, asset, 9);
        else
            zw.addFile(e.name, asset);
    }
    result.data = zw.finish();
    if (result.data.empty()) {
        result.error = "zip write failed";
        return result;
    }
    // ---- 仕上げの minify（任意） ---------------------------------------
    if (options.minify) {
        Sb3MinifyOptions mo;
        mo.compactIds = true;
        mo.dropOrphanBlocks = true;
        mo.dropUnusedVariables = options.minifyAggressive;
        Sb3MinifyResult m = minifySb3(result.data.data(), result.data.size(), mo);
        if (!m.ok) {
            result.error = "minify failed: " + m.error;
            return result;
        }
        result.stats.blocksBefore = result.stats.blocksBefore;   // 変更前の値を保つ
        result.data = m.data;
    }
    result.stats.outputBytes = result.data.size();
    result.ok = true;
    return result;
}

Sb3RewriteResult rewriteSb3File(const char* inPath, const char* outPath,
                               const Sb3RewriteOptions& options) {
    Sb3RewriteResult result;
    FILE* in = fopenUtf8(inPath, "rb");
    if (!in) {
        result.error = std::string("cannot read ") + inPath;
        return result;
    }
    std::vector<uint8_t> data;
    uint8_t buf[1 << 16];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, in)) > 0)
        data.insert(data.end(), buf, buf + n);
    std::fclose(in);
    result = rewriteSb3(data.data(), data.size(), options);
    if (!result.ok) return result;
    FILE* o = fopenUtf8(outPath, "wb");
    if (!o) {
        result.ok = false;
        result.error = std::string("cannot write ") + outPath;
        return result;
    }
    const size_t wrote =
        std::fwrite(result.data.data(), 1, result.data.size(), o);
    const bool closeOk = std::fclose(o) == 0;
    if (wrote != result.data.size() || !closeOk) {
        result.ok = false;
        result.error = std::string("cannot write ") + outPath;
    }
    return result;
}

} // namespace xyo
