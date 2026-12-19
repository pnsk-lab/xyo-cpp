// xyo-cpp: engine/blocks.js 相当の実装。
#include <cstdlib>
#include "blocks.hpp"

#include "../core/cast.hpp"
#include "../engine/runtime.hpp"
#include <cassert>

namespace xyo {

std::u16string utf8ToU16(std::string_view utf8) {
    std::u16string out;
    size_t i = 0;
    while (i < utf8.size()) {
        unsigned char c = utf8[i];
        uint32_t cp;
        size_t n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 0x6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 0xE) { cp = c & 0x0F; n = 3; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; n = 4; }
        else { cp = 0xFFFD; n = 1; }
        if (i + n <= utf8.size()) {
            for (size_t k = 1; k < n; ++k)
                cp = (cp << 6) | (utf8[i + k] & 0x3F);
        }
        i += n;
        if (cp <= 0xFFFF) {
            out.push_back(char16_t(cp));
        } else {
            cp -= 0x10000;
            out.push_back(char16_t(0xD800 + (cp >> 10)));
            out.push_back(char16_t(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

// ---------------------------------------------------------------- Mutation --

bool Mutation::warp() const {
    const std::string& w = attr("warp");
    if (w == "true") return true;
    if (w == "false" || w.empty()) return false;
    JsonValue j = jsonParse(w);
    return j.isBool() ? j.asBool() : false;
}

void Mutation::parseArgs() const {
    if (parsed) return;
    parsed = true;
    auto parseStrArr = [](const std::string& s, auto push) {
        JsonValue j = jsonParse(s);
        if (!j.isArray()) return;
        for (auto& e : j.asArray()) {
            if (e.isString()) push(e.asString());
        }
    };
    parseStrArr(attr("argumentids"), [&](const std::string& s) {
        argumentIds.push_back(s);
    });
    parseStrArr(attr("argumentnames"), [&](const std::string& s) {
        argumentNames.push_back(utf8ToU16(s));
    });
    JsonValue defs = jsonParse(attr("argumentdefaults"));
    if (defs.isArray()) {
        for (auto& e : defs.asArray()) {
            if (e.isNumber()) argumentDefaults.push_back(Value::num(e.asNumber()));
            else if (e.isBool()) argumentDefaults.push_back(Value::boolean(e.asBool()));
            else if (e.isString())
                argumentDefaults.push_back(Value::string(SStr::create(utf8ToU16(e.asString()))));
            else argumentDefaults.push_back(Value::emptyStr());
        }
    }
}

// ------------------------------------------------------------------ Blocks --

Blocks::Blocks(Runtime* rt, bool noGlow) : runtime(rt), forceNoGlow(noGlow) {}

Block* Blocks::getBlock(const std::string& id) {
    auto it = blocks_.find(id);
    return it == blocks_.end() ? nullptr : &it->second;
}
const Block* Blocks::getBlock(const std::string& id) const {
    auto it = blocks_.find(id);
    return it == blocks_.end() ? nullptr : &it->second;
}

bool Blocks::isPureWaitCondition(const Block* wait) const {
    if (!wait || wait->opcode != "control_wait_until") return false;
    const BlockInput* condition = wait->inputs.find("CONDITION");
    if (!condition) return false;
    const std::string& root = condition->block.empty()
        ? condition->shadow : condition->block;
    // An inlined literal boolean is immutable, as are explicitly connected
    // Scratch primitive literals. Reject arbitrary reporters by default.
    if (root.empty()) return true;
    static const std::unordered_set<std::string> pure = {
        "data_variable", "math_number", "math_integer",
        "math_whole_number", "math_positive_number",
        "math_angle", "math_boolean", "text", "colour_picker",
        "operator_equals", "operator_lt", "operator_gt",
        "operator_and", "operator_or", "operator_not",
        "operator_add", "operator_subtract", "operator_multiply",
        "operator_divide", "operator_mod", "operator_round",
        "operator_mathop", "operator_join", "operator_letter_of",
        "operator_length", "operator_contains",
    };
    std::vector<std::string> stack{root};
    std::unordered_set<std::string> seen;
    while (!stack.empty()) {
        std::string id = std::move(stack.back());
        stack.pop_back();
        if (!seen.insert(id).second) return false;
        if (seen.size() > 64) return false;
        const Block* b = getBlock(id);
        if (!b || !pure.count(b->opcode) || !b->next.empty()) return false;
        for (const auto& [_, in] : b->inputs.items) {
            if (!in.block.empty()) stack.push_back(in.block);
            else if (!in.shadow.empty()) stack.push_back(in.shadow);
        }
    }
    return true;
}

std::string Blocks::getNextBlock(const std::string& id) const {
    const Block* b = getBlock(id);
    return b ? b->next : std::string{};
}

std::string Blocks::getBranch(const std::string& id, int branchNum) const {
    const Block* b = getBlock(id);
    if (!b) return {};
    if (!branchNum) branchNum = 1;
    std::string inputName = "SUBSTACK";
    if (branchNum > 1) inputName += char('0' + branchNum);
    const BlockInput* in = b->inputs.find(inputName);
    return in ? in->block : std::string{};
}

std::string Blocks::getOpcode(const Block* block) const {
    return block ? block->opcode : std::string{};
}

const std::map<std::string, BlockField>* Blocks::getFields(const Block* block) const {
    return block ? &block->fields : nullptr;
}

static constexpr std::string_view kBranchPrefix = "SUBSTACK";

const InputSet* Blocks::getInputs(const Block* block) const {
    if (!block) return nullptr;
    auto it = cache_.inputs.find(block->id);
    if (it != cache_.inputs.end()) return &it->second;
    InputSet out;
    for (auto& [name, in] : block->inputs.items) {
        if (name.compare(0, kBranchPrefix.size(), kBranchPrefix) != 0) {
            out.items.emplace_back(name, in);
        }
    }
    auto [ins, ok] = cache_.inputs.emplace(block->id, std::move(out));
    return &ins->second;
}

const Mutation* Blocks::getMutation(const Block* block) const {
    return block && block->mutation ? &*block->mutation : nullptr;
}

std::string Blocks::getTopLevelScript(const std::string& id) const {
    const Block* b = getBlock(id);
    if (!b) return {};
    while (!b->parent.empty()) {
        b = getBlock(b->parent);
        if (!b) return {};
    }
    return b->id;
}

namespace {
/// procedures_definition の内側の custom_block プロトタイプを取得
const Block* customBlockInternal(Blocks& blocks, const Block* block) {
    const BlockInput* in = block->inputs.find("custom_block");
    return in ? blocks.getBlock(in->block) : nullptr;
}
} // namespace

std::string Blocks::getProcedureDefinition(const std::string& proccode) {
    auto it = cache_.procedureDefinitions.find(proccode);
    if (it != cache_.procedureDefinitions.end()) {
        return it->second;   // 空文字列 = null キャッシュ
    }
    // 同一 proccode の定義が複数ある場合、TW は「最初の出現」を選ぶ。
    // blocks_ は unordered_map でイテレーション順が実装依存（libstdc++ と
    // libc++ で異なる）なので、ロード順 seq の最小を選んで決定的にする。
    const Block* best = nullptr;
    for (auto& [id, block] : blocks_) {
        if (block.opcode != "procedures_definition") continue;
        const Block* inner = customBlockInternal(*this, &block);
        if (!inner || !inner->mutation ||
            inner->mutation->attr("proccode") != proccode)
            continue;
        if (!best || block.seq < best->seq) best = &block;
    }
    std::string result = best ? best->id : std::string{};
    cache_.procedureDefinitions[proccode] = result;
    return result;
}

bool Blocks::getProcedureParamNamesIdsAndDefaults(
    const std::string& proccode,
    std::vector<std::u16string>& names,
    std::vector<std::string>& ids,
    std::vector<Value>& defaults) {
    const Mutation* prototype = getProcedurePrototype(proccode);
    if (!prototype) return false;
    names = prototype->argumentNames;
    ids = prototype->argumentIds;
    defaults = prototype->argumentDefaults;
    return true;
}

const Mutation* Blocks::getProcedurePrototype(const std::string& proccode) {
    populateProcedureCache();
    const auto it = cache_.procedurePrototypes.find(proccode);
    return it == cache_.procedurePrototypes.end() ? nullptr
        : &*it->second->mutation;
}

void Blocks::populateProcedureCache() {
    if (cache_.proceduresPopulated) return;
    for (auto& [id, block] : blocks_) {
        if (block.opcode != "procedures_prototype" || !block.mutation) continue;
        block.mutation->parseArgs();
        const std::string& code = block.mutation->attr("proccode");
        auto [it, inserted] = cache_.procedurePrototypes.emplace(code, &block);
        if (!inserted && block.seq < it->second->seq)
            it->second = &block;
    }
    cache_.proceduresPopulated = true;
}

const std::vector<RuntimeScriptCache>&
Blocks::getRuntimeScripts(const std::string& opcode) {
    auto it = cache_.scripts.find(opcode);
    if (it != cache_.scripts.end()) return it->second;

    std::vector<RuntimeScriptCache> out;
    for (const std::string& topId : scripts_) {
        const Block* block = getBlock(topId);
        if (!block || block->opcode != opcode) continue;
        RuntimeScriptCache rsc;
        rsc.blockId = topId;
        rsc.block = block;
        auto putFields = [&](const std::map<std::string, BlockField>& fields) {
            for (auto& [k, f] : fields) {
                if (f.value.isString()) {
                    SStr* s = cast::toString(f.value);
                    rsc.fieldsOfInputs[k] =
                        Value::string(SStr::create(u16ToUpper(s->view())));
                } else {
                    rsc.fieldsOfInputs[k] = f.value;
                }
            }
        };
        if (!block->fields.empty()) {
            putFields(block->fields);
        } else {
            const InputSet* ins = getInputs(block);
            if (ins) {
                for (auto& [name, in] : ins->items) {
                    const Block* ib = getBlock(in.block);
                    if (ib) putFields(ib->fields);
                }
            }
        }
        out.push_back(std::move(rsc));
    }
    auto [ins, ok] = cache_.scripts.emplace(opcode, std::move(out));
    return ins->second;
}

// -------------------------------------------------------------- BlockCached --

BlockCached* Blocks::getCachedExecute(const std::string& blockId) {
    auto it = cache_.executeCached.find(blockId);
    if (it != cache_.executeCached.end()) return it->second.get();

    const Block* block = getBlock(blockId);
    if (!block) return nullptr;

    auto bc = std::make_unique<BlockCached>();
    BlockCached* self = bc.get();
    self->id = block->id;
    self->nextBlockId = block->next;
    self->opcode = block->opcode;
    self->nestedWasmWarpCandidate =
        self->opcode == "control_repeat" ||
        self->opcode == "control_repeat_until" ||
        self->opcode == "control_while" ||
        self->opcode == "control_for_each";
    self->nestedWasmCandidate =
        self->nestedWasmWarpCandidate ||
        self->opcode == "data_setvariableto" ||
        self->opcode == "data_changevariableby" ||
        self->opcode == "data_addtolist" ||
        self->opcode == "data_replaceitemoflist" ||
        self->opcode == "data_insertatlist" ||
        self->opcode == "data_deleteoflist" ||
        self->opcode == "data_deletealloflist" ||
        self->opcode == "control_if" ||
        self->opcode == "control_if_else";
    self->fields = block->fields;
    // Construct the filtered inputs directly instead of allocating an
    // intermediate cache entry and then copying it. The getInputs() API
    // remains lazy and unchanged for callers that explicitly need it.
    // XYO_CACHE_DIRECT_FILTER_INPUTS=0 retains the legacy importer for A/B.
    static const bool directInput = [] {
        const char* value = std::getenv("XYO_CACHE_DIRECT_FILTER_INPUTS");
        return !value || value[0] != '0';
    }();
    if (directInput) {
        for (const auto& [name, in] : block->inputs.items)
            if (name.compare(0, kBranchPrefix.size(), kBranchPrefix) != 0)
                self->inputs.items.emplace_back(name, in);
    } else {
        const InputSet* ins = getInputs(block);
        if (ins) self->inputs = *ins;
    }
    if (const Mutation* mutation = getMutation(block)) {
        self->ownedMutation = *mutation;
        self->mutation = &*self->ownedMutation;
    }
    self->argValues.mutation = self->mutation;

    self->isHat = runtime->getIsHat(self->opcode);
    self->blockFunction = runtime->getOpcodeFunction(self->opcode);
    self->primitiveContext = runtime->getOpcodeContext(self->opcode);
    self->definedBlockFunction = self->blockFunction != nullptr;

    auto flow = runtime->getFlowing(self->opcode);
    self->isConditional = flow.conditional;
    self->isLoop = flow.loop;
    if (self->opcode == "control_wait_until")
        self->eventWaitPure = isPureWaitCondition(block);

    self->isShadowBlock = !self->definedBlockFunction &&
        self->fields.size() == 1 && self->inputs.empty();
    if (self->isShadowBlock) {
        self->shadowValue = self->fields.begin()->second.value;
    }

    // 静的フィールドを argValues へ
    for (auto& [name, f] : self->fields) {
        if (name == "VARIABLE" || name == "LIST" || name == "BROADCAST_OPTION") {
            IdName ref;
            ref.id = f.id;
            SStr* s = cast::toString(f.value);
            ref.name = s->view();
            self->argValues.refs[name] = std::move(ref);
        } else {
            self->argValues.vals[name] = f.value;
        }
    }

    self->inputs.erase("custom_block");

    if (self->inputs.has("BROADCAST_INPUT")) {
        self->argValues.refs["BROADCAST_OPTION"] = IdName{};
        const BlockInput* bi = self->inputs.find("BROADCAST_INPUT");
        if (bi && bi->block == bi->shadow) {
            const Block* shadow = getBlock(bi->shadow);
            if (shadow) {
                auto fit = shadow->fields.find("BROADCAST_OPTION");
                if (fit != shadow->fields.end()) {
                    IdName ref;
                    ref.id = fit->second.id;
                    SStr* s = cast::toString(fit->second.value);
                    ref.name = s->view();
                    self->argValues.refs["BROADCAST_OPTION"] = std::move(ref);
                }
            }
            self->inputs.erase("BROADCAST_INPUT");
        }
    }

    // 入力子ブロックの _ops を順に連結
    for (auto& [inputName, input] : self->inputs.items) {
        if (input.block.empty()) continue;
        BlockCached* inputCached = getCachedExecute(input.block);
        if (!inputCached || inputCached->isHat) continue;

        self->ops.insert(self->ops.end(),
                         inputCached->ops.begin(), inputCached->ops.end());
        inputCached->parentKey = inputName;
        inputCached->parentValues = &self->argValues;
        // std::map nodes do not move on insert. Resolve once instead of
        // searching the same key after every reporter operation. Do not
        // introduce a new key for inputs with no reporter primitive.
        inputCached->parentValueSlot =
            inputCached->definedBlockFunction && inputName != "BROADCAST_INPUT"
                ? &self->argValues.ref(inputName) : nullptr;
        if (inputCached->isShadowBlock) {
            self->argValues.vals[inputName] = inputCached->shadowValue;
        }
    }

    if (self->definedBlockFunction) {
        self->ops.push_back(self);
    }

    cache_.executeCached.emplace(blockId, std::move(bc));
    return self;
}

// ------------------------------------------------------------------ mutation --

bool Blocks::setBlockPosition(const std::string& blockId,
                              double x, double y) {
    auto it = blocks_.find(blockId);
    if (it == blocks_.end()) return false;
    it->second.x = x;
    it->second.y = y;
    // Do not reset the executable cache: x/y affect editor layout only.
    return true;
}

bool Blocks::setBlockField(const std::string& blockId,
                           const std::string& fieldName, BlockField field) {
    auto it = blocks_.find(blockId);
    if (it == blocks_.end()) return false;
    it->second.fields[fieldName] = std::move(field);
    // Must be part of the same editor commit as the field write.
    // The AOT revision guard must never observe the new semantic value
    // under the old compilation stamp on the scheduler thread.
    resetCache();
    return true;
}

void Blocks::createBlock(Block block) {
    if (blocks_.count(block.id)) return;
    bool top = block.topLevel;
    std::string id = block.id;
    block.seq = ++seqCounter_;   // ロード/追加順（順序依存解決の基準）
    blocks_.emplace(id, std::move(block));
    if (top) addScript(id);
    resetCache();
}

void Blocks::deleteBlock(const std::string& blockId) {
    auto it = blocks_.find(blockId);
    if (it == blocks_.end()) return;
    Block& block = it->second;
    // 子（next チェーン・入力・シャドウ）を先に消す — blocks_ への参照が
    // 無効化されるので id を先に拾う
    std::string next = block.next;
    if (!next.empty()) deleteBlock(next);
    std::vector<std::string> kids;
    for (auto& [name, in] : block.inputs.items) {
        if (!in.block.empty()) kids.push_back(in.block);
        if (!in.shadow.empty() && in.shadow != in.block) kids.push_back(in.shadow);
    }
    for (auto& k : kids) deleteBlock(k);
    deleteScript(blockId);
    blocks_.erase(blockId);
    resetCache();
}

void Blocks::addScript(const std::string& topBlockId) {
    for (auto& s : scripts_) if (s == topBlockId) return;
    scripts_.push_back(topBlockId);
}
void Blocks::deleteScript(const std::string& topBlockId) {
    for (auto it = scripts_.begin(); it != scripts_.end(); ++it)
        if (*it == topBlockId) { scripts_.erase(it); return; }
}

void Blocks::restoreState(std::unordered_map<std::string, Block> blocks,
                          std::vector<std::string> scripts) {
    blocks_ = std::move(blocks);
    scripts_ = std::move(scripts);
    // 復元後の最大 seq より大きい値へ進める（新規追加が必ず後順になるよう）
    for (const auto& [id, b] : blocks_)
        if (b.seq > seqCounter_) seqCounter_ = b.seq;
    resetCache();
}

void Blocks::beginStructuralEdit() noexcept {
    ++structuralEditDepth_;
    // A scope may write Block* fields or graph links without invoking an
    // individual mutator. The outer commit must publish that edit too.
    structuralEditPending_ = true;
}

void Blocks::endStructuralEdit() {
    assert(structuralEditDepth_ > 0);
    if (--structuralEditDepth_ == 0 && structuralEditPending_) {
        structuralEditPending_ = false;
        resetCacheNow();
    }
}

void Blocks::resetCache() {
    if (structuralEditDepth_ != 0) {
        structuralEditPending_ = true;
        return; // no intermediate partially-edited cache generations
    }
    resetCacheNow();
}

void Blocks::resetCacheNow() {
    revision_ = nextRevision_.fetch_add(1, std::memory_order_relaxed);
    if (runtime) runtime->invalidateBroadcastIndex();
    cache_.inputs.clear();
    cache_.procedureDefinitions.clear();
    cache_.procedurePrototypes.clear();
    if (!cache_.executeCached.empty())
        cache_.retiredExecuteCached.push_back(
            std::move(cache_.executeCached));
    cache_.executeCached.clear();
    cache_.scripts.clear();
    cache_.monitored.reset();
    cache_.proceduresPopulated = false;
}

void Blocks::runAllMonitored(Runtime& rt) {
    if (!cache_.monitored) {
        std::vector<std::pair<std::string, std::string>> m;
        for (auto& [id, b] : blocks_)
            if (b.isMonitored) m.emplace_back(id, b.targetId);
        cache_.monitored = std::move(m);
    }
    for (auto& [blockId, targetId] : *cache_.monitored) {
        Target* t = targetId.empty() ? nullptr : rt.getTargetById(targetId);
        rt.addMonitorScript(blockId, t);
    }
}

} // namespace xyo
