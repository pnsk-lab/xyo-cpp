// Versioned Web AOT bundles; only load bundles built with this exact runtime.
#pragma once
#include <memory>
namespace xyo {
struct Runtime;
class Thread;
struct Block;
struct CompiledScript;
namespace wasm {
bool webAotMode();
std::unique_ptr<CompiledScript> loadWebAot(Thread&, Runtime&, const Block*);
int exportWebAot(const char* project, const char* output);
}
}
