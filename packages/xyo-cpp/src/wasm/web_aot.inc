// Included once by backend_wasm.cpp. Only compiler-produced executable
// bundles are accepted; the Web packager binds runtime/SB3/bundle with hashes.
#include "web_aot.hpp"
#include "full_aot.hpp"
#include "../load/sb3.hpp"
#include <fstream>
#include <iterator>
#include <limits>

namespace xyo::wasm {
namespace {
std::string fullScriptKey(Thread& t, Runtime& rt, const Block* top) {
    for (size_t i=0;i<rt.targets.size();++i)
        if (rt.targets[i] && t.target && rt.targets[i]->sprite == t.target->sprite)
            return std::to_string(i)+":"+top->id;
    return {};
}
bool readFullBundle(const char* path, std::string& text) {
    std::ifstream input(path,std::ios::binary);
    if (!input) return false;
    // Optional operator-selected limit. Zero/unset means no application cap;
    // physical memory, Wasm32 addressing and Lambda storage limits still apply.
    size_t maximum=std::numeric_limits<size_t>::max();
    if(const char* env=std::getenv("XYO_WEB_AOT_MAX_BUNDLE_BYTES")) {
        char* end=nullptr;
        unsigned long long value=std::strtoull(env,&end,10);
        if(end==env || *end) return false;
        if(value)maximum=size_t(std::min<unsigned long long>(value,maximum));
    }
    char chunk[16384];
    while(input.read(chunk,sizeof(chunk))||input.gcount()) {
        size_t count=size_t(input.gcount());
        if(count>maximum-text.size())return false;
        text.append(chunk,count);
    }
    return input.eof()&&!input.bad();
}
}
bool webAotMode() { return fullAotActive(); }
std::unique_ptr<CompiledScript> loadWebAot(Thread& t, Runtime& rt, const Block* top) {
    if(!top||!t.target||t.stackClick||t.updateMonitor)return {};
    const char* path=std::getenv("XYO_WEB_AOT");
    if(!path)return {};
    std::string text;
    if(!readFullBundle(path,text))return {};
    const auto bundle=jsonParse(text);
    if(bundle.get("version").asNumber()!=1 || bundle.get("mode").asString()!="full-aot")return {};
    const auto& record=bundle.get("scripts").get(fullScriptKey(t,rt,top));
    auto hot=restoreFullAot(record.get("code"));
    if(!hot)return {};
    auto compiled=std::make_unique<CompiledScript>();
    compiled->wasm=std::move(hot);
    compiled->mayYield=true;
    compiled->mainThread=true;
    compiled->shortSync=false;
    std::fprintf(stderr,"xyo-web-aot: loaded full %s\n",top->id.c_str());
    return compiled;
}
int exportWebAot(const char* project,const char* output) {
    std::ifstream input(project,std::ios::binary);
    if(!input)return 1;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
    Runtime rt;
    const auto loaded=loadSb3File(rt,bytes.data(),bytes.size());
    if(!loaded.ok){std::fprintf(stderr,"web-aot: %s\n",loaded.error.c_str());return 1;}
    // Compilation is wholly static: no greenFlag(), step(), source execution,
    // JIT warmup, or recording of a representative run.
    JsonObject scripts;
    JsonArray failures;
    int total=0;
    for(auto* target:rt.targets) {
        if(!target||!target->blocks)continue;
        for(const auto& id:target->blocks->getScripts()) {
            const auto* top=target->blocks->getBlock(id);
            // Detached stacks/reporters and prototypes are editor objects,
            // not executable event entries in the exported player. Reachable
            // procedure bodies are compiled transitively from each hat.
            if(!top||!rt.getIsHat(top->opcode))continue;
            ++total;
            std::string error;
            auto record=compileFullAot(*target->blocks,top,error);
            if(record.isNull()||!error.empty()) {
                std::fprintf(stderr,"web-aot: full AOT rejected %s: %s\n",id.c_str(),error.c_str());
                failures.emplace_back(JsonObject{{"script",id},{"error",error}});
                continue;
            }
            auto verified=restoreFullAot(record);
            if(!verified){std::fprintf(stderr,"web-aot: invalid generated module: %s\n",id.c_str());return 1;}
            Thread thread(id);
            thread.target=target;thread.blockContainer=target->blocks;
            scripts[fullScriptKey(thread,rt,top)]=JsonObject{{"code",std::move(record)},{"mayYield",true}};
        }
    }
    if(!failures.empty()) {
        std::fprintf(stderr,"web-aot: %zu script(s) not compiled; no partial/interpreter artifact emitted\n",failures.size());
        return 1;
    }
    JsonObject bundle{{"version",1},{"mode",std::string("full-aot")},
                      {"scripts",std::move(scripts)},{"totalScripts",total},{"compiledScripts",total}};
    std::ofstream out(output,std::ios::binary);
    out<<jsonStringify(bundle);
    return out.good()?0:1;
}
} // namespace xyo::wasm
