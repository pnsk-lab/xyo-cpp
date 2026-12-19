cmake_minimum_required(VERSION 3.24)
project(xyo-cpp VERSION 1.3.7 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release) # v1.2.0 performance-oriented default
endif()

option(XYO_JIT "Enable JIT support" ON)
option(XYO_WASM_EXT "Enable native WASM extension provider (vendored wasm3)" ON)
if(EMSCRIPTEN)
  # ブラウザでは WebAssembly を JS 側で使う。wasm3 はネイティブ専用。
  set(XYO_WASM_EXT OFF)
endif()
# x86-64 System V では LLVM 非依存の native バックエンドを既定にする。
# LLVM が必要な場合だけ明示的に -DXYO_JIT_BACKEND=llvm を指定する。
set(_xyo_default_jit_backend "llvm")
if(NOT EMSCRIPTEN AND NOT WIN32 AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  set(_xyo_default_jit_backend "native")
endif()
set(XYO_JIT_BACKEND "${_xyo_default_jit_backend}" CACHE STRING "JIT backend implementation: llvm | native | wasm | none")
set_property(CACHE XYO_JIT_BACKEND PROPERTY STRINGS llvm native wasm none)
unset(_xyo_default_jit_backend)
if(NOT XYO_JIT_BACKEND STREQUAL "llvm" AND
   NOT XYO_JIT_BACKEND STREQUAL "native" AND
   NOT XYO_JIT_BACKEND STREQUAL "none" AND
   NOT XYO_JIT_BACKEND STREQUAL "wasm")
  message(FATAL_ERROR "Unsupported XYO_JIT_BACKEND=${XYO_JIT_BACKEND} (llvm|native|wasm|none)")
endif()
option(XYO_BUILD_SHELL "Build xyo CLI shell" ON)
option(XYO_BUILD_TESTS "Build tests" ON)
# 現在の作業ツリー diff にある「ビルド時 opt-in 実験」をまとめて有効化する。
# 実行時の opt-in トグルは `--opt-all` / XYO_OPT_ALL=1（src/engine/opt_flags.cpp）。
# 個別に -DXYO_...=OFF を渡した場合はそちらが優先される（下の *_default を
# option() の既定値として使うため）。プロプライエタリな SDK を要する
# XYO_NVSDK_DLSS_VK は対象外。
option(XYO_ALL_OPTS "Enable every opt-in compile-time experiment" OFF)
set(_xyo_opt_in_default OFF)
if(XYO_ALL_OPTS)
  set(_xyo_opt_in_default ON)
endif()
# asm 実験は Linux x86-64 の SysV 専用（他プラットフォームで ON にすると
# configure が FATAL_ERROR になるため、既定値の段階で落とす）。
set(_xyo_asm_default ${_xyo_opt_in_default})
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  set(_xyo_asm_default OFF)
endif()
# Optional hand-written SysV x86-64 decimal integer formatter.
# Other platforms keep std::to_chars.
option(XYO_ASM_NUM_TO_STR "Use x86-64 assembly for integer-to-string formatting" ${_xyo_asm_default})
# Experimental x86-64 conversion of shortest scientific digits to the
# ECMAScript decimal / exponent layout. The digit generation stays in C++.
option(XYO_ASM_ECMA_FORMAT "Use x86-64 assembly for ECMAScript decimal layout" ${_xyo_asm_default})
# Experimental Dragonbox adopted by V8, plus V8 SignificandToChars.
# Dragonbox is BSL-1.0; the adapted V8 helpers are BSD-3.
option(XYO_NUM_TO_STR_DRAGONBOX "Use V8 Dragonbox number-to-string conversion" ON)
# When Dragonbox is enabled, eliminate std::string and copy formatted
# ASCII straight into the GC-owned UTF-16 string. May be toggled for A/B.
option(XYO_NUM_TO_STR_DIRECT_BUFFER "Avoid intermediate std::string in Dragonbox numeric casts" ON)
option(XYO_FULL_BUILD "Require all supported native rendering and JIT features (CI/release)" OFF)

# Factorial experiment toggles for string/cons optimization. These are private
# compile-time switches so each variant has a fixed runtime and JIT path.
option(XYO_STRING_CONS_POOL "Separate cons allocations into dedicated GC slabs" ${_xyo_opt_in_default})
option(XYO_STRING_JOIN_SPECIALIZED "Lower dynamic string/string joins through a typed helper" ${_xyo_opt_in_default})
# Production binaries should not pay an instrumentation branch on every
# runtime helper call. Profile builds retain XYO_PROF=1 diagnostics; pass
# -DXYO_DISABLE_RT_PROF=OFF to explicitly profile a Release build.
set(_xyo_disable_rt_prof_default OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR XYO_ALL_OPTS)
  set(_xyo_disable_rt_prof_default ON)
endif()
option(XYO_DISABLE_RT_PROF "Compile out optional runtime profiling instrumentation"
       ${_xyo_disable_rt_prof_default})
unset(_xyo_disable_rt_prof_default)
unset(_xyo_opt_in_default)
unset(_xyo_asm_default)

# --- LLVM ---
option(XYO_STATIC_LLVM "Link LLVM statically (static archives required)" OFF)
set(XYO_LLVM_MODE "auto" CACHE STRING "LLVM の検出方法: auto | config | llvm-config")
option(XYO_STATIC "Link the executable fully static (-static)" OFF)
option(XYO_QT "Enable the Qt Quick launcher when a dynamically-linked Qt6 is found" ON)
# Opt-in Linux system allocator for the native CLI. The Scratch runtime
# creates many short-lived JSON/Block structures during SB3 loading.
# Keep OFF by default: the resulting executable depends on libjemalloc.so.
option(XYO_LINK_JEMALLOC "Link xyo CLI with jemalloc for faster SB3 startup (Linux)" OFF)
# RT-001 experimental JITLink FDE lifecycle metadata only.
# Never enables GC while a native Fiber is suspended.
option(XYO_RT001_ORC_FDE_PLUGIN
       "Build opt-in ORC/libunwind FDE lifetime diagnostic (Linux x86-64 LLVM)"
       OFF)
if(XYO_RT001_ORC_FDE_PLUGIN)
  if(NOT XYO_JIT OR NOT XYO_JIT_BACKEND STREQUAL "llvm" OR
     NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR EMSCRIPTEN OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    message(FATAL_ERROR "XYO_RT001_ORC_FDE_PLUGIN requires native Linux x86-64 LLVM JIT")
  endif()
  find_path(XYO_RT001_UNWIND_INCLUDE NAMES libunwind.h REQUIRED)
  find_library(XYO_RT001_UNWIND_LIBRARY NAMES unwind REQUIRED)
  find_library(XYO_RT001_UNWIND_X86_64_LIBRARY
               NAMES unwind-x86_64 REQUIRED)
endif()
if(XYO_LINK_JEMALLOC)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR EMSCRIPTEN OR
     XYO_STATIC OR NOT XYO_BUILD_SHELL)
    message(FATAL_ERROR "XYO_LINK_JEMALLOC requires a dynamic native Linux CLI build")
  endif()
  find_library(XYO_JEMALLOC_LIBRARY NAMES jemalloc REQUIRED)
  message(STATUS "Using native jemalloc allocator: ${XYO_JEMALLOC_LIBRARY}")
endif()
if(APPLE AND XYO_STATIC)
  message(FATAL_ERROR "macOS does not support fully static executables; use XYO_STATIC=OFF")
endif()
if(XYO_JIT AND XYO_JIT_BACKEND STREQUAL "wasm" AND NOT EMSCRIPTEN)
  message(FATAL_ERROR "XYO_JIT_BACKEND=wasm requires an Emscripten target")
endif()
if(XYO_JIT AND XYO_JIT_BACKEND STREQUAL "llvm")
  # auto: config モード（LLVMConfig.cmake）を優先する。静的アーカイブの
  #       依存関係（component → library の順序）を llvm-config より確実に解決できる。
  # config: config モードのみ / llvm-config: llvm-config のみ（--link-static を明示）
  if(XYO_LLVM_MODE STREQUAL "config")
    find_package(LLVM CONFIG QUIET)
  elseif(XYO_LLVM_MODE STREQUAL "auto")
    # 既定は従来どおり llvm-config（共有 libLLVM を優先）。
    # llvm-config が無い環境のみ config モードへフォールバックする。
    find_program(XYO_LLVM_CONFIG_PROBE llvm-config)
    if(NOT XYO_LLVM_CONFIG_PROBE)
      find_package(LLVM CONFIG QUIET)
    endif()
  endif()
  if(LLVM_FOUND)
    message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} (config mode): ${LLVM_INCLUDE_DIRS}")
    llvm_map_components_to_libnames(XYO_LLVM_LIBS core orcjit native passes)
    set(LLVM_LIBS ${XYO_LLVM_LIBS})
    # system-libs はプラットフォーム依存（Windows: psapi/shell32/...、
    # Linux: z/zstd/tinfo/xml2/m）。llvm-config があればそれに従う。
    if(NOT LLVM_SYSTEM_LIBS)
      find_program(XYO_LLVM_CONFIG_FOR_SYSLIBS llvm-config)
      if(XYO_LLVM_CONFIG_FOR_SYSLIBS)
        if(XYO_STATIC_LLVM OR XYO_STATIC)
          execute_process(COMMAND ${XYO_LLVM_CONFIG_FOR_SYSLIBS} --link-static --system-libs
                          OUTPUT_VARIABLE LLVM_SYSTEM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
        else()
          execute_process(COMMAND ${XYO_LLVM_CONFIG_FOR_SYSLIBS} --system-libs
                          OUTPUT_VARIABLE LLVM_SYSTEM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
      endif()
    endif()
    if(NOT LLVM_SYSTEM_LIBS)
      if(WIN32)
        set(LLVM_SYSTEM_LIBS "-lpsapi -lshell32 -lole32 -luuid")
      elseif(APPLE)
        set(LLVM_SYSTEM_LIBS "-lz -lzstd -lxml2 -lm")
      else()
        set(LLVM_SYSTEM_LIBS "-lz -lzstd -ltinfo -lxml2 -lm")
      endif()
    endif()
    separate_arguments(LLVM_SYSTEM_LIBS)
    set(LLVM_LDFLAGS "")
    set(XYO_LLVM_LINK_DIRS ${LLVM_LIBRARY_DIRS})
    set(XYO_LLVM_CONFIG_MODE ON)
  else()
    # 2) 従来の llvm-config（--link-static 指定で静的アーカイブ）
    find_program(LLVM_CONFIG llvm-config REQUIRED)
    execute_process(COMMAND ${LLVM_CONFIG} --version OUTPUT_VARIABLE LLVM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(COMMAND ${LLVM_CONFIG} --includedir OUTPUT_VARIABLE LLVM_INCLUDE_DIRS OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(COMMAND ${LLVM_CONFIG} --ldflags OUTPUT_VARIABLE LLVM_LDFLAGS OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(XYO_STATIC_LLVM OR XYO_STATIC)
      execute_process(COMMAND ${LLVM_CONFIG} --link-static --system-libs OUTPUT_VARIABLE LLVM_SYSTEM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
      execute_process(COMMAND ${LLVM_CONFIG} --link-static --libs core orcjit native passes OUTPUT_VARIABLE LLVM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
    else()
      execute_process(COMMAND ${LLVM_CONFIG} --system-libs OUTPUT_VARIABLE LLVM_SYSTEM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
      execute_process(COMMAND ${LLVM_CONFIG} --libs core orcjit native passes OUTPUT_VARIABLE LLVM_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
    endif()
    separate_arguments(LLVM_LIBS)
    separate_arguments(LLVM_SYSTEM_LIBS)
    separate_arguments(LLVM_LDFLAGS)
    message(STATUS "LLVM ${LLVM_VERSION} (llvm-config): ${LLVM_INCLUDE_DIRS}")
  endif()
endif()

if(WIN32)
  # GetCurrentThreadStackLimits など Win8+ API を使う（zig toolchain も同値を設定）
  add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
endif()

# --- コアライブラリ ---
file(GLOB_RECURSE XYO_CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.cpp
  src/analysis/*.cpp
  src/model/*.cpp
  src/engine/*.cpp
  src/blocks/*.cpp
  src/extensions/*.cpp
  src/load/*.cpp
  src/project/*.cpp
  src/render/*.cpp
  src/rt/*.cpp
  src/ir/*.cpp
  src/mlir/*.cpp
  src/interp/*.cpp
  src/audio/*.cpp
  src/gpu/*.cpp
  src/wasm/*.cpp
)
if(NOT XYO_NUM_TO_STR_DRAGONBOX)
  list(REMOVE_ITEM XYO_CORE_SOURCES
       "${CMAKE_CURRENT_SOURCE_DIR}/src/core/v8_decimal.cpp")
endif()
# LLVM 非依存バックエンドでは MLIR の LLVM lowering 層（frontend.cpp /
# lower_llvm.cpp）をコンパイルしない。frontend_analysis.cpp /
# scratch_build.cpp / ir.cpp / passes.cpp は LLVM フリーで残る。
if(XYO_JIT AND NOT XYO_JIT_BACKEND STREQUAL "llvm")
  list(REMOVE_ITEM XYO_CORE_SOURCES
       "${CMAKE_CURRENT_SOURCE_DIR}/src/mlir/frontend.cpp"
       "${CMAKE_CURRENT_SOURCE_DIR}/src/mlir/lower_llvm.cpp")
endif()
if(XYO_JIT)
  file(GLOB_RECURSE XYO_JIT_SOURCES CONFIGURE_DEPENDS src/jit/*.cpp)
  list(REMOVE_ITEM XYO_JIT_SOURCES
       ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/nojit_stub.cpp
       ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/saikyo_bridge.cpp
       ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/closedform.cpp)
  # closedform.cpp はインタプリタ（ctlRepeat の SAIKYO 閉形式経路）からも
  # 呼ばれるので XYO_JIT の有無に関わらずコアへ入れる。LLVM/JIT 非依存。
  list(APPEND XYO_CORE_SOURCES src/jit/closedform.cpp)
  if(XYO_JIT_BACKEND STREQUAL "llvm")
    list(REMOVE_ITEM XYO_JIT_SOURCES
         ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_none.cpp
         ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_wasm.cpp)
    list(APPEND XYO_CORE_SOURCES src/aot/aot.cpp)
    # rt_symbols.cpp のうち backend_llvm.cpp 内で定義される診断
    # シンボル（xyo_jit_guard_slow / xyo_ir001_*）のエントリを有効化。
    set_property(SOURCE src/jit/rt_symbols.cpp
                 APPEND PROPERTY COMPILE_DEFINITIONS XYO_JIT_LLVM_BACKEND=1)
  else()
    list(REMOVE_ITEM XYO_JIT_SOURCES
         ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/codegen.cpp
         ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_llvm.cpp)
    if(XYO_JIT_BACKEND STREQUAL "wasm")
      list(REMOVE_ITEM XYO_JIT_SOURCES
           ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_none.cpp)
    else()
      list(REMOVE_ITEM XYO_JIT_SOURCES
           ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_wasm.cpp)
    endif()
    if(XYO_JIT_BACKEND STREQUAL "native")
      # LLVM を一切リンクしない直接 lowering 構成（ネイティブ x86-64 /
      # Emscripten WASM）。backend_none.cpp の NullJitBackend は使わず、
      # createJitBackend は backend_native.cpp 側が提供する。
      list(REMOVE_ITEM XYO_JIT_SOURCES
           ${CMAKE_CURRENT_SOURCE_DIR}/src/jit/backend_none.cpp)
    endif()
    list(APPEND XYO_CORE_SOURCES src/aot/aot_stub.cpp)
  endif()
  list(APPEND XYO_CORE_SOURCES ${XYO_JIT_SOURCES})
else()
  # Existing interpreter-only build without JIT runtime helpers.
  list(APPEND XYO_CORE_SOURCES src/jit/nojit_stub.cpp)
endif()

# LLVM-free native x86-64 JIT backend primitives: pure machine-code encoder
# and executable-memory management. These are dependency-free and must build
# in every configuration (LLVM on/off, XYO_JIT off).
if(NOT XYO_JIT)
  list(APPEND XYO_CORE_SOURCES
       src/jit/native/x86_emit.cpp
       src/jit/native/exec_mem.cpp)
endif()

# Integer decimal formatter: SysV calling convention, ELF syntax.
if(XYO_ASM_NUM_TO_STR)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    message(FATAL_ERROR
      "XYO_ASM_NUM_TO_STR currently supports Linux x86-64 only")
  endif()
  list(APPEND XYO_CORE_SOURCES src/core/num_to_str_x86_64_sysv.S)
endif()

if(XYO_ASM_ECMA_FORMAT)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    message(FATAL_ERROR "XYO_ASM_ECMA_FORMAT currently supports Linux x86-64 only")
  endif()
  list(APPEND XYO_CORE_SOURCES src/core/ecma_format_x86_64_sysv.S)
endif()

# ファイバ切替アセンブリ
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  if(WIN32)
    list(APPEND XYO_CORE_SOURCES src/engine/fiber_x86_64_win64.S)
  elseif(APPLE)
    list(APPEND XYO_CORE_SOURCES src/engine/fiber_x86_64_macos.S)
  else()
    list(APPEND XYO_CORE_SOURCES src/engine/fiber_x86_64_sysv.S)
  endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  list(APPEND XYO_CORE_SOURCES src/engine/fiber_aarch64.S)
endif()

# Optional fast JSON reader for large Scratch SB3 project files.
# The default parser remains self-contained; system yyjson is never bundled.
option(XYO_JSON_YYJSON "Use system yyjson for native project JSON parsing" OFF)
if(XYO_WASM_EXT)
  # Vendored wasm3 core (MIT). The WASI/uvwasi adapters are not included.
  file(GLOB XYO_WASM3_SOURCES CONFIGURE_DEPENDS
       third_party/wasm3/source/*.c)
  list(APPEND XYO_CORE_SOURCES ${XYO_WASM3_SOURCES})
endif()
add_library(xyo STATIC ${XYO_CORE_SOURCES})
target_compile_definitions(xyo PUBLIC
  XYO_APP_VERSION="${PROJECT_VERSION}"
  XYO_BUILD_TYPE="$<CONFIG>")

# The GL compute executor compiles the same shader source as the Vulkan
# executor (gpu_vm.comp). Embed it as a raw C++ string at build time so the
# f64 VM/math implementation has a single source of truth.
set(XYO_GPU_VM_GL_INC ${CMAKE_CURRENT_BINARY_DIR}/gpu_vm_gl_src.inc)
add_custom_command(
  OUTPUT ${XYO_GPU_VM_GL_INC}
  COMMAND ${CMAKE_COMMAND}
          -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.comp
          -DDST=${XYO_GPU_VM_GL_INC}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.comp
          ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
  VERBATIM)
target_sources(xyo PRIVATE ${XYO_GPU_VM_GL_INC})
target_include_directories(xyo PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
if(XYO_WASM_EXT)
  target_compile_definitions(xyo PUBLIC XYO_WASM_EXT=1)
  target_include_directories(xyo PRIVATE third_party/wasm3/source)
endif()

# --- Project SAIKYO FP 解析ライブラリ（monorepo: packages/saikyo-fp）---
# ヘッダオンリーだが例外を多用するため、-fno-exceptions の xyo 本体とは別に
# -fexceptions 付きの静的ライブラリへ切り出す。呼び出しは
# src/jit/saikyo_bridge.hpp の no-exception API を通す。
option(XYO_SAIKYO "Enable Project SAIKYO FP analysis library" ON)
set(XYO_SAIKYO_FP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../saikyo-fp" CACHE PATH
    "Project SAIKYO FP library source directory")
set(XYO_SAIKYO_ENABLED OFF)
if(XYO_SAIKYO AND EXISTS "${XYO_SAIKYO_FP_DIR}/include/saikyo_api.hpp")
  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles("__int128 x = 0; int main(){return (int)x;}"
                            XYO_HAVE_INT128)
  if(XYO_HAVE_INT128)
    if(NOT EMSCRIPTEN)
      set(SAIKYO_FP_BUILD_TESTS OFF CACHE BOOL "Build SAIKYO-FP tests" FORCE)
      set(SAIKYO_FP_BUILD_CLI OFF CACHE BOOL "Build SAIKYO-FP CLI" FORCE)
      add_subdirectory("${XYO_SAIKYO_FP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/saikyo-fp")
      add_library(saikyo_bridge STATIC src/jit/saikyo_bridge.cpp)
      # ライブラリ名の衝突回避のため xyo_ 接頭辞付きで実装する。
      set_target_properties(saikyo_bridge PROPERTIES OUTPUT_NAME xyo_saikyo_bridge)
      target_include_directories(saikyo_bridge PRIVATE src)
      target_compile_features(saikyo_bridge PRIVATE cxx_std_20)
      # SAIKYO の健全性契約と同じ浮動小数点設定（上流 CMakeLists 準拠）。
      target_compile_options(saikyo_bridge PRIVATE -fexceptions -ffp-contract=off)
      if(NOT MSVC)
        target_compile_options(saikyo_bridge PRIVATE -fno-fast-math)
      endif()
      target_link_libraries(saikyo_bridge PRIVATE saikyo_fp)
      target_link_libraries(xyo PRIVATE saikyo_bridge)
      target_compile_definitions(xyo PUBLIC XYO_SAIKYO=1)
      set(XYO_SAIKYO_ENABLED ON)
      message(STATUS "saikyo: FP analysis library enabled (${XYO_SAIKYO_FP_DIR})")
    else()
      message(STATUS "saikyo: disabled under Emscripten")
    endif()
  else()
    message(STATUS "saikyo: disabled (__int128 not available)")
  endif()
else()
  message(STATUS "saikyo: disabled")
endif()
if(XYO_JSON_YYJSON)
  if(EMSCRIPTEN OR XYO_STATIC OR CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "XYO_JSON_YYJSON requires native dynamic linking")
  endif()
  find_path(XYO_YYJSON_INCLUDE_DIR NAMES yyjson.h REQUIRED)
  find_library(XYO_YYJSON_LIBRARY NAMES yyjson REQUIRED)
  target_include_directories(xyo PRIVATE "${XYO_YYJSON_INCLUDE_DIR}")
  target_compile_definitions(xyo PRIVATE XYO_HAVE_YYJSON=1)
  target_link_libraries(xyo PUBLIC "${XYO_YYJSON_LIBRARY}")
  message(STATUS "JSON: system yyjson enabled (${XYO_YYJSON_LIBRARY})")
endif()
# START-014: optional zero-copy read-only native AOT metadata cursor.
# Separate from project JSON, with a runtime opt-in XYO_AOT_FAST_META=1.
# Default builds retain the existing self-contained AOT metadata parser.
option(XYO_AOT_YYJSON "Enable experimental system yyjson AOT metadata view" OFF)
if(XYO_AOT_YYJSON)
  if(NOT XYO_JIT OR NOT XYO_JIT_BACKEND STREQUAL "llvm" OR
     EMSCRIPTEN OR XYO_STATIC OR CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "XYO_AOT_YYJSON needs a dynamic native LLVM AOT build")
  endif()
  find_path(XYO_YYJSON_INCLUDE_DIR NAMES yyjson.h REQUIRED)
  find_library(XYO_YYJSON_LIBRARY NAMES yyjson REQUIRED)
  target_include_directories(xyo PRIVATE "${XYO_YYJSON_INCLUDE_DIR}")
  target_compile_definitions(xyo PRIVATE XYO_AOT_YYJSON=1)
  target_link_libraries(xyo PUBLIC "${XYO_YYJSON_LIBRARY}")
endif()

if(XYO_ASM_NUM_TO_STR)
  target_compile_definitions(xyo PRIVATE XYO_ASM_NUM_TO_STR=1)
endif()
if(XYO_ASM_ECMA_FORMAT)
  target_compile_definitions(xyo PRIVATE XYO_ASM_ECMA_FORMAT=1)
endif()
if(XYO_NUM_TO_STR_DRAGONBOX)
  target_compile_definitions(xyo PRIVATE XYO_NUM_TO_STR_DRAGONBOX=1)
  if(XYO_NUM_TO_STR_DIRECT_BUFFER)
    target_compile_definitions(xyo PRIVATE XYO_NUM_TO_STR_DIRECT_BUFFER=1)
  endif()
endif()
target_include_directories(xyo PUBLIC src)
if(EMSCRIPTEN)
  # Embed the canonical WGSL source in the browser WebGPU executor without
  # checking in a second generated copy. Native compilation uses the stub half
  # of gpu_webgpu.cpp and never reads this include.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.wgsl")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.wgsl" XYO_GPU_WGSL_SOURCE)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gpu_vm_wgsl.inc"
       "R\"XYOWGSL(${XYO_GPU_WGSL_SOURCE})XYOWGSL\"")
  target_include_directories(xyo PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif()
target_compile_options(xyo PRIVATE -fno-exceptions $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)

# Optional in-process Binaryen (independent of XYO_JIT_BACKEND and LLVM).
# The CLI can still use wasm-opt when the shared library is not installed.
set(XYO_BINARYEN_C_API "AUTO" CACHE STRING
    "Link libbinaryen for in-process WASM optimization: AUTO | ON | OFF")
set_property(CACHE XYO_BINARYEN_C_API PROPERTY STRINGS AUTO ON OFF)
if(NOT XYO_BINARYEN_C_API MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "XYO_BINARYEN_C_API must be AUTO, ON or OFF")
endif()
if(EMSCRIPTEN AND XYO_BINARYEN_C_API STREQUAL "AUTO")
  # Do not discover a host libbinaryen.so while cross-compiling.
  set(XYO_BINARYEN_C_API "OFF")
endif()
if(NOT XYO_BINARYEN_C_API STREQUAL "OFF")
  find_path(XYO_BINARYEN_INCLUDE_DIR NAMES binaryen-c.h)
  find_library(XYO_BINARYEN_LIBRARY NAMES binaryen)
  if(XYO_BINARYEN_INCLUDE_DIR AND XYO_BINARYEN_LIBRARY)
    target_include_directories(xyo PRIVATE "${XYO_BINARYEN_INCLUDE_DIR}")
    # On Linux, libbinaryen exports a bundled LLVM C++ ABI. Avoid global ELF
    # interposition with xyo's LLVM ORC by loading the C API with dlopen.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_compile_definitions(xyo PRIVATE XYO_BINARYEN_DLOPEN=1)
      target_link_libraries(xyo PRIVATE ${CMAKE_DL_LIBS})
    else()
      target_link_libraries(xyo PRIVATE ${XYO_BINARYEN_LIBRARY})
    endif()
    target_compile_definitions(xyo PRIVATE XYO_HAVE_BINARYEN_C=1)
    set(XYO_HAVE_BINARYEN_C TRUE)
    message(STATUS "Binaryen C API: ${XYO_BINARYEN_LIBRARY}")
  elseif(XYO_BINARYEN_C_API STREQUAL "ON")
    message(FATAL_ERROR
      "XYO_BINARYEN_C_API=ON requires binaryen-c.h and libbinaryen; "
      "on Arch Linux install the binaryen package")
  else()
    message(STATUS "Binaryen C API not installed; standalone wasm-opt remains available")
  endif()
endif()
if(XYO_STRING_CONS_POOL)
  set_property(SOURCE src/core/gc.cpp src/core/string_util.cpp
               APPEND PROPERTY COMPILE_DEFINITIONS XYO_STRING_CONS_POOL=1)
endif()
if(XYO_STRING_JOIN_SPECIALIZED)
  set_property(SOURCE src/jit/codegen.cpp src/jit/jit.cpp
                      src/jit/backend_llvm.cpp src/jit/rt_blocks.cpp
               APPEND PROPERTY COMPILE_DEFINITIONS XYO_STRING_JOIN_SPECIALIZED=1)
endif()
if(XYO_DISABLE_RT_PROF)
  set_property(SOURCE src/core/gc.cpp src/jit/rt.cpp src/jit/rt_blocks.cpp
                      src/engine/sequencer.cpp src/engine/runtime.cpp
                      src/engine/thread.cpp
               APPEND PROPERTY COMPILE_DEFINITIONS XYO_DISABLE_RT_PROF=1)
endif()
if(EMSCRIPTEN)
  # Emscripten: zlib は ports（-sUSE_ZLIB=1）から供給される（zlib 1.3.x）。
  # find_package(ZLIB) は使わず、リンクフラグでポートを有効化する。
  # <zlib.h> は sysroot/include に配置され既定の system include に載る。
  target_compile_options(xyo PUBLIC -sUSE_ZLIB=1)
  target_link_options(xyo PUBLIC -sUSE_ZLIB=1)
  message(STATUS "zlib (Emscripten port) enabled")
else()
  find_package(ZLIB REQUIRED)
  if(XYO_STATIC)
    # 完全静的リンク: find_package(ZLIB) は .so を返すため .a を明示的に探す
    find_library(XYO_ZLIB_STATIC NAMES libz.a z REQUIRED)
    target_link_libraries(xyo PUBLIC ${XYO_ZLIB_STATIC})
    if(ZLIB_INCLUDE_DIRS)
      target_include_directories(xyo PUBLIC ${ZLIB_INCLUDE_DIRS})
    endif()
    message(STATUS "zlib: ${XYO_ZLIB_STATIC} (static)")
  else()
    target_link_libraries(xyo PUBLIC ZLIB::ZLIB)
  endif()
endif()
if(WIN32)
  # CommandLineToArgvW（UTF-8 引数の取り直し）
  target_link_libraries(xyo PUBLIC shell32)
endif()
if(APPLE AND XYO_JIT)
  # ORC resolves process symbols in CLI binaries and test executables alike.
  target_link_options(xyo INTERFACE -Wl,-export_dynamic)
endif()
if(XYO_JIT)
  target_compile_definitions(xyo PUBLIC XYO_JIT=1
    XYO_JIT_BACKEND_NAME="${XYO_JIT_BACKEND}")
  if(XYO_JIT_BACKEND STREQUAL "native")
    # native 構成は LLVM に一切依存しない: llvm-config を呼ばず、
    # LLVM の include/lib/link をすべてスキップする。
    target_compile_definitions(xyo PUBLIC XYO_JIT_BACKEND_NATIVE=1)
  endif()
  if(NOT XYO_JIT_BACKEND STREQUAL "llvm")
    # LLVM をリンクしない構成（native/none/wasm）では、診断系ヘッダの
    # LLVM 依存部分をコンパイルしない（libLLVM の ABI ガードシンボルが
    # リンクできないため）。
    target_compile_definitions(xyo PUBLIC XYO_JIT_NO_LLVM_HEADERS=1)
  endif()
  if(XYO_RT001_ORC_FDE_PLUGIN)
    target_compile_definitions(xyo PRIVATE
      XYO_RT001_ORC_FDE_PLUGIN=1)
    target_include_directories(xyo PRIVATE
      "${XYO_RT001_UNWIND_INCLUDE}")
    # Static libxyo must propagate libunwind to native callers only for
    # the explicit diagnostic build. Default builds add no dependency.
    target_link_libraries(xyo PUBLIC
      "${XYO_RT001_UNWIND_LIBRARY}"
      "${XYO_RT001_UNWIND_X86_64_LIBRARY}"
      ${CMAKE_DL_LIBS})
  endif()
  if(XYO_JIT_BACKEND STREQUAL "llvm")
    target_include_directories(xyo SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
    # LLVM 23 では Intrinsic::getDeclaration が getOrInsertDeclaration に
    # 改名された。18〜23 の差を吸収するため、宣言の有無をコンパイルで調べる。
    # LLVM ヘッダは ABI チェック用のシンボルを要求するので、リンクせず
    # 静的ライブラリとしてコンパイルだけを行う。
    include(CheckCXXSourceCompiles)
    set(_xyo_saved_try_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(CMAKE_REQUIRED_INCLUDES ${LLVM_INCLUDE_DIRS})
    set(CMAKE_REQUIRED_QUIET ON)
    check_cxx_source_compiles([[
      #include <llvm/ADT/ArrayRef.h>
      #include <llvm/IR/Function.h>
      #include <llvm/IR/Intrinsics.h>
      #include <llvm/IR/Module.h>
      #include <type_traits>
      #include <utility>
      int main() {
        using Fn = decltype(llvm::Intrinsic::getOrInsertDeclaration(
            std::declval<llvm::Module*>(), std::declval<llvm::Intrinsic::ID>(),
            std::declval<llvm::ArrayRef<llvm::Type*>>()));
        static_assert(std::is_same_v<Fn, llvm::Function*>);
        return 0;
      }
    ]] XYO_LLVM_HAS_GET_OR_INSERT)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_xyo_saved_try_type}")
    unset(_xyo_saved_try_type)
    if(XYO_LLVM_HAS_GET_OR_INSERT)
      target_compile_definitions(xyo PUBLIC XYO_LLVM_GET_OR_INSERT=1)
      # テスト用ターゲットは xyo をリンクしないものがあり、PUBLIC の定義が
      # 伝播しない。ヘッダ側の #if が全 TU で正しく選ばれるよう全体にも付ける。
      add_compile_definitions(XYO_LLVM_GET_OR_INSERT=1)
    endif()
    if(XYO_LLVM_LINK_DIRS)
      target_link_directories(xyo PUBLIC ${XYO_LLVM_LINK_DIRS})
    endif()
    # LLVM headers require RTTI disabled-compatible flags; keep exceptions off in our code
    target_link_libraries(xyo PUBLIC ${LLVM_LIBS} ${LLVM_SYSTEM_LIBS})
    if(XYO_STATIC_LLVM OR XYO_STATIC)
      # 静的リンクでは -rpath を落とすが、ライブラリ探索パス(-L)は必要
      # （LLVM の静的アーカイブは /usr/lib/llvm-NN/lib にある）。
      separate_arguments(XYO_LLVM_LDFLAGS_LIST NATIVE_COMMAND "${LLVM_LDFLAGS}")
      foreach(_f ${XYO_LLVM_LDFLAGS_LIST})
        if(_f MATCHES "^-L")
          target_link_options(xyo PUBLIC ${_f})
        endif()
      endforeach()
    else()
      target_link_options(xyo PUBLIC ${LLVM_LDFLAGS})
    endif()
  endif()
endif()

# --- Vulkan GPU executor（headless/Windows 用 compute dispatch）---
# loader は実行時に dlopen/LoadLibrary するため Vulkan SDK は不要 —
# 必要なのは glslc（SPIR-V 埋め込み）と vulkan.h のみ。
# ヘッダは third_party/Vulkan-Headers（include/ のみ vendored、
# v1.4.363）を既定で使い、-DXYO_VULKAN_HEADERS=... で上書きできる。
find_program(XYO_GLSLC glslc)
find_path(XYO_VULKAN_INCLUDE NAMES vulkan/vulkan.h
    HINTS ${XYO_VULKAN_HEADERS}
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/Vulkan-Headers/include
          ENV VULKAN_SDK
    PATH_SUFFIXES include Include)
if(XYO_GLSLC AND XYO_VULKAN_INCLUDE AND NOT EMSCRIPTEN)
  set(XYO_GPU_SPV_DIR ${CMAKE_CURRENT_BINARY_DIR}/gpu_spv)
  file(MAKE_DIRECTORY ${XYO_GPU_SPV_DIR})
  add_custom_command(
    OUTPUT ${XYO_GPU_SPV_DIR}/gpu_vm_spv.inc
           ${XYO_GPU_SPV_DIR}/gpu_vm_headless_spv.inc
    COMMAND ${XYO_GLSLC} -mfmt=c -o ${XYO_GPU_SPV_DIR}/gpu_vm_spv.inc
            ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.comp
    COMMAND ${XYO_GLSLC} -DXYO_GPU_NO_RECORDS=1 -mfmt=c
            -o ${XYO_GPU_SPV_DIR}/gpu_vm_headless_spv.inc
            ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.comp
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/gpu_vm.comp
    VERBATIM)
  target_sources(xyo PRIVATE ${XYO_GPU_SPV_DIR}/gpu_vm_spv.inc
                             ${XYO_GPU_SPV_DIR}/gpu_vm_headless_spv.inc)
  target_compile_definitions(xyo PUBLIC XYO_GPU_VULKAN=1)
  target_include_directories(xyo PRIVATE
    ${XYO_GPU_SPV_DIR} ${XYO_VULKAN_INCLUDE})
  target_link_libraries(xyo PRIVATE ${CMAKE_DL_LIBS})
  message(STATUS "gpu: Vulkan compute executor enabled")
else()
  message(STATUS "gpu: Vulkan compute executor disabled (glslc/headers missing)")
endif()

# --- Optional native NVIDIA NGX DLSS Super Resolution (Vulkan only) ---
# The proprietary SDK must be provided externally by the developer.
# Do not vendor NVIDIA headers, binaries or the model into xyo-cpp.
option(XYO_NVSDK_DLSS_VK "Compile the native NVIDIA NGX DLSS Vulkan adapter" OFF)
set(XYO_NVSDK_DLSS_SDK_ROOT "" CACHE PATH "NVIDIA DLSS SDK (contains include/ and lib/Linux_x86_64/)")
if(XYO_NVSDK_DLSS_VK)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "XYO_NVSDK_DLSS_VK currently supports Linux only")
  endif()
  if(NOT XYO_NVSDK_DLSS_SDK_ROOT)
    message(FATAL_ERROR "Set XYO_NVSDK_DLSS_SDK_ROOT to your licensed NVIDIA DLSS SDK")
  endif()
  if(NOT XYO_VULKAN_INCLUDE)
    message(FATAL_ERROR "Vulkan headers required for NVIDIA NGX DLSS")
  endif()
  find_path(XYO_NVSDK_DLSS_INCLUDE_DIR NAMES nvsdk_ngx_helpers_vk.h
    PATHS "${XYO_NVSDK_DLSS_SDK_ROOT}/include" NO_DEFAULT_PATH)
  find_library(XYO_NVSDK_DLSS_LIBRARY NAMES nvsdk_ngx
    PATHS "${XYO_NVSDK_DLSS_SDK_ROOT}/lib/Linux_x86_64"
          "${XYO_NVSDK_DLSS_SDK_ROOT}/lib/Linux_aarch64" NO_DEFAULT_PATH)
  if(NOT XYO_NVSDK_DLSS_INCLUDE_DIR OR NOT XYO_NVSDK_DLSS_LIBRARY)
    message(FATAL_ERROR
      "Missing NVIDIA NGX SDK Vulkan headers or libnvsdk_ngx.a in "
      "${XYO_NVSDK_DLSS_SDK_ROOT}")
  endif()
  find_library(XYO_NVSDK_VULKAN_LOADER vulkan REQUIRED)
  target_compile_definitions(xyo PUBLIC XYO_NVSDK_DLSS_VK=1)
  target_include_directories(xyo PRIVATE "${XYO_NVSDK_DLSS_INCLUDE_DIR}")
  target_include_directories(xyo PUBLIC "${XYO_VULKAN_INCLUDE}")
  target_link_libraries(xyo PRIVATE "${XYO_NVSDK_DLSS_LIBRARY}"
                        "${XYO_NVSDK_VULKAN_LOADER}" ${CMAKE_DL_LIBS})
  message(STATUS "NVIDIA NGX Vulkan DLSS adapter enabled (SDK external)")
endif()

# --- vendored deps ---
# third_party/: stb_image (PNG), stb_truetype (フォント), nanosvg (SVG)

# --- SDL2（xyo play 表示レンダラ・任意依存）---
# ヘッドレス用途（静的リンク・サーバ）では -DXYO_SDL2=OFF で完全に外せる。
option(XYO_SDL2 "Enable the SDL2 window renderer (play/gui)" ON)
# CI/リリース用のガード: SDL2 が無い環境で黙って headless ビルドになり、
# play/gui が消えた成果物が出る事故を configure 段階で止める。
option(XYO_REQUIRE_SDL2 "Fail the configure step if SDL2 is not found" OFF)
if(XYO_SDL2 AND NOT EMSCRIPTEN)
# Linux: pkg-config / Windows 等: SDL2Config.cmake（-DSDL2_DIR= か
# -DCMAKE_PREFIX_PATH= で mingw 用 SDL2 を指定すると play/gui が有効になる）。
option(XYO_RSVG "Use librsvg for SVG costumes (XYO_STATIC の完全静的ビルドでは OFF に倒す)" ON)
find_package(PkgConfig QUIET)
set(XYO_SDL2_LIB "")
# 1) config モード（Windows は SDL2::SDL2-static を取るために必須）。
if(WIN32 OR SDL2_DIR OR CMAKE_PREFIX_PATH)
  # クロスビルドではホストの SDL2 を拾わないよう、明示ヒントがあるときだけ探す。
  if(NOT CMAKE_CROSSCOMPILING OR SDL2_DIR OR CMAKE_PREFIX_PATH)
    find_package(SDL2 CONFIG QUIET)
  endif()
  if(SDL2_FOUND AND WIN32 AND TARGET SDL2::SDL2)
    # Windows 以外の SDL2 を掴んでいないことを検査する。MSYS2 の
    # SDL2Config.cmake は IMPORTED_IMPLIB を構成別（_RELEASE）にしか
    # 設定しないため、両方を見る（片方だけ見ると正当な mingw SDL2 を
    # 「Windows 用ではない」と誤判定して headless に落ちる）。
    get_target_property(_xyo_sdl2_implib SDL2::SDL2 IMPORTED_IMPLIB)
    get_target_property(_xyo_sdl2_implib_rel SDL2::SDL2 IMPORTED_IMPLIB_RELEASE)
    if(NOT _xyo_sdl2_implib AND NOT _xyo_sdl2_implib_rel)
      message(STATUS "SDL2 config is not for Windows — ignored "
                     "(pass -DSDL2_DIR=<mingw SDL2>)")
      set(SDL2_FOUND FALSE)
    endif()
  endif()
  if(SDL2_FOUND)
    if(WIN32 AND TARGET SDL2::SDL2-static)
      set(XYO_SDL2_LIB SDL2::SDL2-static)
    else()
      set(XYO_SDL2_LIB SDL2::SDL2)
    endif()
  endif()
endif()
# 2) pkg-config（Linux など）。上の config モードが失敗したときだけ使う。
#    注意: pkg_check_modules は <prefix>_FOUND を INTERNAL キャッシュへ残すので、
#    「SDL2_FOUND が既に立っている」ことをスキップ条件にしない（再 configure で
#    XYO_SDL2_LIB が未設定のままになり SDL2 の include が落ちる）。
if(NOT XYO_SDL2_LIB AND PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
  pkg_check_modules(SDL2 QUIET IMPORTED_TARGET sdl2)
  if(SDL2_FOUND)
    set(XYO_SDL2_LIB PkgConfig::SDL2)
  endif()
endif()
if(NOT XYO_SDL2_LIB)
  set(SDL2_FOUND FALSE)   # キャッシュ由来の FOUND を引きずらない
endif()
if(SDL2_FOUND)
  target_compile_definitions(xyo PUBLIC XYO_HAVE_SDL2=1 SDL_MAIN_HANDLED=1)
# PLaMo 3 Translate: optional loopback-only HTTP bridge.
# The PLaMo weights must be downloaded and started by the user, never shipped.
option(XYO_TRANSLATE_CURL "Enable local PLaMo HTTP translation extension" ON)
if(XYO_TRANSLATE_CURL AND NOT EMSCRIPTEN AND NOT CMAKE_CROSSCOMPILING)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(XYO_TRANSLATE_LIBCURL QUIET IMPORTED_TARGET libcurl)
    if(XYO_TRANSLATE_LIBCURL_FOUND)
      target_link_libraries(xyo PUBLIC PkgConfig::XYO_TRANSLATE_LIBCURL)
      target_compile_definitions(xyo PUBLIC XYO_HAVE_TRANSLATE_CURL=1)
      message(STATUS "PLaMo Translate: libcurl loopback client enabled")
    endif()
  endif()
endif()

  target_link_libraries(xyo PUBLIC ${XYO_SDL2_LIB})
  # Optional dynamically linked FluidSynth (LGPL); no bundled soundfont.
  option(XYO_MUSIC_FLUIDSYNTH "Enable optional LGPL FluidSynth SF3 backend" OFF)
  if(XYO_MUSIC_FLUIDSYNTH AND PkgConfig_FOUND AND NOT CMAKE_CROSSCOMPILING)
    pkg_check_modules(FLUIDSYNTH QUIET IMPORTED_TARGET fluidsynth)
    if(FLUIDSYNTH_FOUND)
      target_link_libraries(xyo PUBLIC PkgConfig::FLUIDSYNTH)
      target_compile_definitions(xyo PUBLIC XYO_HAVE_FLUIDSYNTH=1)
      message(STATUS "Music: system FluidSynth enabled")
    endif()
  endif()
  if(PkgConfig_FOUND AND XYO_RSVG AND NOT XYO_STATIC)
    # XYO_STATIC（完全静的・単体 exe）では共有ライブラリの librsvg スタックを
    # リンクできない（-static）＋ LGPL 静的リンクの壁があるため、明示的に
    # nanosvg フォールバックへ落とす。動的リンク版（Windows の xyo.exe 等）は
    # MSYS2 の mingw-w64-x86_64-librsvg を入れれば自動で有効になる。
    pkg_check_modules(RSVG QUIET IMPORTED_TARGET librsvg-2.0>=2.52)
  endif()
  if(RSVG_FOUND)
    target_compile_definitions(xyo PUBLIC XYO_HAVE_RSVG=1)
    target_link_libraries(xyo PUBLIC PkgConfig::RSVG)
  else()
    message(STATUS "librsvg not found: SVG costumes use the nanosvg fallback "
                   "(shapes only, no <text>)")
  endif()
  if(PkgConfig_FOUND)
    pkg_check_modules(GLPC QUIET IMPORTED_TARGET gl)
  endif()
  if(APPLE)
    find_library(XYO_OPENGL_FRAMEWORK OpenGL REQUIRED)
    target_compile_definitions(xyo PUBLIC XYO_PEN_GL=1)
    target_link_libraries(xyo PUBLIC "${XYO_OPENGL_FRAMEWORK}")
  endif()
  if(GLPC_FOUND AND NOT WIN32 AND NOT APPLE)
    # GPU ペン層（OpenGL レンダラ時のみ有効 — FBO+シェーダで
    # カプセル距離を解析評価、SDL_Renderer では表現不可）。
    # Windows の opengl32.dll は GL 1.1 のみで FBO/シェーダ API を持たないため、
    # glCreateShader 等の直接呼出しはリンクできない — Windows は CPU ラスタ。
    target_compile_definitions(xyo PUBLIC XYO_PEN_GL=1)
    target_link_libraries(xyo PUBLIC PkgConfig::GLPC)
  endif()
  message(STATUS "SDL2 found (${XYO_SDL2_LIB}): 'xyo play' window renderer enabled")
else()
  message(STATUS "SDL2 not found: building without window renderer")
  if(XYO_REQUIRE_SDL2)
    message(FATAL_ERROR
      "XYO_REQUIRE_SDL2=ON ですが SDL2 が見つかりません — play/gui 無しの "
      "バイナリが作られてしまうため停止しました。SDL2 開発パッケージを入れるか "
      "(Windows: mingw-w64-x86_64-SDL2 + -DSDL2_DIR=<...>/lib/cmake/SDL2)、"
      "意図的に headless にするなら -DXYO_SDL2=OFF を明示してください。")
  endif()
endif()

elseif(XYO_SDL2 AND EMSCRIPTEN)
  # Emscripten: SDL2 は ports（-sUSE_SDL=2、SDL 2.32.x）から供給される。
  # find_package では無いため明示的に有効化する。librsvg/Cairo/Pango は
  # 存在しないので SVG コスチュームはビットマップのみ（既存フォールバック）。
  # SDL2 ヘッダは ports 展開後 sysroot/include/SDL2 へ入る。
  set(SDL2_FOUND TRUE)
  target_compile_definitions(xyo PUBLIC XYO_HAVE_SDL2=1 SDL_MAIN_HANDLED=1)
  target_compile_options(xyo PUBLIC -sUSE_SDL=2)
  target_link_options(xyo PUBLIC -sUSE_SDL=2)
  target_include_directories(xyo PUBLIC ${EMSCRIPTEN_SYSROOT}/include/SDL2)
  message(STATUS "SDL2 (Emscripten port): 'xyo play' canvas renderer enabled")

else()
  message(STATUS "SDL2 disabled (XYO_SDL2=OFF): building headless")
endif()

# --- 同梱フォント（Scratch の Arial 系メトリクス: Liberation Sans, OFL）---
# TTF を C++ 配列へ埋め込む（XYO_FONT 未指定時に使う既定フォント）。
# 埋め込みは cmake/embed_binary.cmake が行う（python 不要 — MSYS2 の python3 は
# POSIX パスを解釈するため、ビルド時のパス変換に依存しない）。
set(XYO_EMBED_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary.cmake)
set(XYO_FONT_INC_DIR ${CMAKE_CURRENT_BINARY_DIR}/font_data)
file(MAKE_DIRECTORY ${XYO_FONT_INC_DIR})
set(XYO_FONT_REGULAR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/LiberationSans-Regular.ttf)
set(XYO_FONT_BOLD ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/LiberationSans-Bold.ttf)
if(SDL2_FOUND AND EXISTS ${XYO_FONT_REGULAR} AND EXISTS ${XYO_FONT_BOLD})
  add_custom_command(
    OUTPUT ${XYO_FONT_INC_DIR}/xyo_fonts.inc
    COMMAND ${CMAKE_COMMAND}
            "-DXYO_EMBED_OUT=${XYO_FONT_INC_DIR}/xyo_fonts.inc"
            "-DXYO_EMBED_ARGS=xyoFontRegular;${XYO_FONT_REGULAR};xyoFontBold;${XYO_FONT_BOLD}"
            -P ${XYO_EMBED_SCRIPT}
    DEPENDS ${XYO_FONT_REGULAR} ${XYO_FONT_BOLD} ${XYO_EMBED_SCRIPT}
    VERBATIM)
  target_sources(xyo PRIVATE ${XYO_FONT_INC_DIR}/xyo_fonts.inc)
  target_include_directories(xyo PRIVATE ${XYO_FONT_INC_DIR})
  target_compile_definitions(xyo PRIVATE XYO_HAVE_EMBEDDED_FONT=1)
  message(STATUS "font: bundled Liberation Sans (OFL) embedded")
elseif(NOT SDL2_FOUND)
  message(STATUS "font: text rendering disabled (no SDL2) — fonts not embedded")
else()
  message(STATUS "font: bundled fonts missing — using system fonts")
endif()

# --- シェル ---
if(XYO_BUILD_SHELL)
  # Qt Quick ランチャー: Qt6 が見つかれば gui_qt.cpp（QML UI）を使う。
  # 無ければ `xyo gui` は「Qt6 未導入」のスタブを返す。
  # Qt は LGPL なので動的リンク（.dll/.so/.dylib）必須: XYO_STATIC の
  # 完全静的ビルドでは探さず、共有ライブラリの Qt だけを使う。
  set(XYO_QT_GUI OFF)
  if(XYO_QT AND NOT EMSCRIPTEN AND NOT XYO_STATIC)
    find_package(Qt6 QUIET COMPONENTS Quick Qml Gui)
    if(Qt6_FOUND)
      get_target_property(_xyo_qt_type Qt6::Core TYPE)
      if(_xyo_qt_type STREQUAL "SHARED_LIBRARY")
        set(XYO_QT_GUI ON)
        message(STATUS "Qt6 Quick found (${Qt6_VERSION}): Qt Quick launcher enabled")
      else()
        message(STATUS "Qt6 found but ${_xyo_qt_type} (LGPL requires dynamic linking): 'xyo gui' launcher disabled")
      endif()
    else()
      message(STATUS "Qt6 Quick not found: 'xyo gui' launcher disabled")
    endif()
  elseif(XYO_STATIC)
    message(STATUS "XYO_STATIC: Qt Quick launcher disabled (LGPL requires dynamic linking)")
  endif()
  add_executable(xyo-cli src/shell/main.cpp src/shell/gui_qt.cpp
                 src/shell/launcher_core.cpp src/shell/build_info.cpp
                 src/shell/launcher.qrc
                 src/shell/wasm_command.cpp)
  target_link_libraries(xyo-cli PRIVATE xyo)
  if(XYO_QT_GUI)
    # gui_qt.cpp 内の Q_OBJECT クラスと qml/Launcher.qml リソース用。
    set_target_properties(xyo-cli PROPERTIES AUTOMOC ON AUTORCC ON)
    target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_QT=1)
    target_link_libraries(xyo-cli PRIVATE Qt6::Quick Qt6::Qml Qt6::Gui)
  endif()
  if(XYO_LINK_JEMALLOC)
    # Keep the allocator in DT_NEEDED even when the executable has no direct
    # unresolved malloc symbol (the core library may hide libc references).
    # Flag ordering is significant: restore as-needed immediately afterward.
    target_link_libraries(xyo-cli PRIVATE
      "-Wl,--push-state,--no-as-needed"
      "${XYO_JEMALLOC_LIBRARY}"
      "-Wl,--pop-state")
  endif()
  # Native batched UI: no external UI framework, reuse SDL2 and stb.
  if(SDL2_FOUND AND NOT EMSCRIPTEN)
    target_sources(xyo-cli PRIVATE src/ui/draw.cpp src/ui/font.cpp)
    if(EXISTS "${XYO_FONT_REGULAR}" AND EXISTS "${XYO_FONT_BOLD}")
      target_sources(xyo-cli PRIVATE ${XYO_FONT_INC_DIR}/xyo_fonts.inc)
      target_include_directories(xyo-cli PRIVATE ${XYO_FONT_INC_DIR})
      target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_EMBEDDED_FONT=1)
      add_dependencies(xyo-cli xyo)   # xyo_fonts.inc は xyo ビルドが生成
    endif()
    # --- デフォルトプロジェクト（File→New。scratch-gui の default-project と同一）---
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/default.sb3)
      set(XYO_DEFPROJ_INC ${CMAKE_CURRENT_BINARY_DIR}/font_data/xyo_default_project.inc)
      add_custom_command(
        OUTPUT ${XYO_DEFPROJ_INC}
        COMMAND ${CMAKE_COMMAND}
                "-DXYO_EMBED_OUT=${XYO_DEFPROJ_INC}"
                "-DXYO_EMBED_ARGS=xyoDefaultProject;${CMAKE_CURRENT_SOURCE_DIR}/assets/default.sb3"
                -P ${XYO_EMBED_SCRIPT}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/default.sb3 ${XYO_EMBED_SCRIPT}
        VERBATIM)
      target_sources(xyo-cli PRIVATE ${XYO_DEFPROJ_INC})
      target_include_directories(xyo-cli PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/font_data)
      target_compile_definitions(xyo-cli PRIVATE XYO_HAVE_DEFAULT_PROJECT=1)
    endif()
    endif()
  set_target_properties(xyo-cli PROPERTIES OUTPUT_NAME xyo)
  if(EMSCRIPTEN)
    # WASM は 32bit 直線メモリ。大規模プロジェクト用にヒープ成長 +
    # 深い再帰/JSON パース用にスタックを増量する。
    target_link_options(xyo-cli PRIVATE
      -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=5242880)
    # XYO_WASM_ASYNCIFY: sleep/poll をサスペンド点にする（ブラウザの
    #   'xyo play' メインループ用）。Node 実行でも有効化して検証できる。
    # XYO_WASM_BROWSER: HTML シェル + MEMFS のブラウザ出力にする
    #   （OFF = Node の headless CLI: NODERAWFS + EXIT_RUNTIME）。
    option(XYO_WASM_ASYNCIFY "Emscripten: enable Asyncify (browser play)" OFF)
    option(XYO_WASM_BROWSER "Emscripten: emit the browser HTML shell (play)" OFF)
    option(XYO_WASM_ASSERTIONS "Emscripten: enable runtime assertions in browser shell" OFF)
    # wasm SIMD128 is used by the host runtime's vectorized list scan and
    # by generated modules' direct list scan. Disable for old engines.
    option(XYO_WASM_SIMD128 "Emscripten: enable wasm SIMD128 runtime kernels" ON)
    if(XYO_WASM_SIMD128)
      target_compile_options(xyo PRIVATE -msimd128)
    endif()
    # XYO_WASM_JIT: 実行時 wasm 生成 JIT（Phase C）のブリッジを有効化する。
    #   -sIMPORTED_MEMORY で JS 提供の WebAssembly.Memory を共有し、
    #   -sMODULARIZE で createXyo(options) 形式にし、生成モジュールへ
    #   memory とヘルパ（_xyo_wasm_h）を渡せるようにする。
    option(XYO_WASM_JIT "Emscripten: enable the runtime wasm-module JIT bridge" OFF)
    if(XYO_JIT AND (XYO_JIT_BACKEND STREQUAL "wasm" OR
                    XYO_JIT_BACKEND STREQUAL "native"))
      # wasm backend は専用 AST lowering、native backend は xyo dialect
      # lowering を使うが、実行時に必要な動的 module bridge は共通。
      set(XYO_WASM_JIT ON CACHE BOOL "Enable browser WASM module bridge" FORCE)
      target_compile_definitions(xyo PRIVATE XYO_WASM_HOTSPOT=1)
    endif()
    if(XYO_WASM_JIT)
      target_link_options(xyo-cli PRIVATE
        -sIMPORTED_MEMORY=1
        -sMODULARIZE=1
        -sEXPORT_NAME=createXyo
        -sMAXIMUM_MEMORY=2147483648
        -sEXPORTED_FUNCTIONS=_main,_xyo_wasm_h,_xyo_wasm_now,_xyo_wasm_mod,_xyo_wasm_mathop,_xyo_wasm_selftest,_xyo_full_aot_g,_xyo_webgpu_warmup)
    endif()
    if(XYO_WASM_ASYNCIFY)
      target_link_options(xyo-cli PRIVATE -sASYNCIFY)
    endif()
    if(XYO_WASM_ASSERTIONS)
      target_link_options(xyo-cli PRIVATE -sASSERTIONS=1)
    endif()
    if(XYO_WASM_BROWSER)
      target_link_options(xyo-cli PRIVATE
        -sENVIRONMENT=web
        -sFORCE_FILESYSTEM=1
        -sINVOKE_RUN=0
        -sEXPORTED_RUNTIME_METHODS=callMain,FS,ENV
        --shell-file ${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html)
      set_target_properties(xyo-cli PROPERTIES SUFFIX ".html")
      # シェル変更で再リンクされるように依存を明示（emcc は追跡しない）
      set_property(TARGET xyo-cli APPEND PROPERTY
        LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html)
    else()
      # headless CLI（Node）: NODERAWFS で実ファイルを読み、main 復帰で終了。
      target_link_options(xyo-cli PRIVATE
        -sEXIT_RUNTIME=1
        -sNODERAWFS=1
        -sENVIRONMENT=node)
    endif()
  endif()
endif()

# Local end-to-end WASM HotSpot validation: available with tests=OFF.
# The real Emscripten output is run under Node, using the interpreter as oracle.
if(EMSCRIPTEN AND XYO_JIT AND XYO_JIT_BACKEND STREQUAL "wasm" AND
   TARGET xyo-cli AND NOT XYO_WASM_BROWSER)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  find_program(XYO_WASM_HOT_NODE node)
  if(Python3_Interpreter_FOUND AND XYO_WASM_HOT_NODE)
    add_custom_target(check-wasm-hotspot
      COMMAND "${Python3_EXECUTABLE}"
              "${CMAKE_CURRENT_SOURCE_DIR}/tests/differential/wasm_hotspot_integration.py"
              "$<TARGET_FILE:xyo-cli>" --out "${CMAKE_CURRENT_BINARY_DIR}"
              --node "${XYO_WASM_HOT_NODE}"
      COMMAND "${Python3_EXECUTABLE}"
              "${CMAKE_CURRENT_SOURCE_DIR}/tests/differential/wasm_compat_fuzz.py"
              "$<TARGET_FILE:xyo-cli>" --out "${CMAKE_CURRENT_BINARY_DIR}"
              --cases 32
      DEPENDS xyo-cli
      USES_TERMINAL
      VERBATIM)
    # Cross-backend LLVM<->WASM compatibility sweep. Needs a native LLVM
    # build of the same source tree to compare against:
    #   cmake -DXYO_NATIVE_LLVM_XYO=/path/to/native/xyo ...
    #   cmake --build <build> --target check-wasm-compat
    # The Binaryen addon is optional; without it Binaryen-only suites SKIP.
    set(XYO_NATIVE_LLVM_XYO "" CACHE FILEPATH
        "Native LLVM xyo binary used by check-wasm-compat")
    add_custom_target(check-wasm-compat
      COMMAND "${Python3_EXECUTABLE}"
              "${CMAKE_CURRENT_SOURCE_DIR}/tests/differential/llvm_wasm_compat_sweep.py"
              "$<TARGET_FILE:xyo-cli>"
              --llvm "${XYO_NATIVE_LLVM_XYO}"
              --addon "${CMAKE_CURRENT_BINARY_DIR}/binaryen-host.node"
              --out "${CMAKE_CURRENT_BINARY_DIR}/compat-sweep"
      DEPENDS xyo-cli
      USES_TERMINAL
      VERBATIM)
  endif()
endif()

# --- 静的リンク ---
if(XYO_JIT)
  if(XYO_STATIC)
    target_link_options(xyo PUBLIC -static -static-libstdc++ -static-libgcc)
    message(STATUS "link: fully static")
  elseif(XYO_STATIC_LLVM)
    if(APPLE)
      # macOS uses libc++/compiler-rt, not GCC's libstdc++/libgcc.
      message(STATUS "link: static LLVM (macOS system libc++)")
    else()
      target_link_options(xyo PUBLIC -static-libstdc++ -static-libgcc)
      message(STATUS "link: static LLVM + static libstdc++/libgcc")
    endif()
  endif()
endif()

# --- フルビルドの機能保証（CI/リリース） ---
# 各機能は普段は任意依存だが、成果物を full と名乗る場合は
# 依存の検出失敗を黙ってヘッドレスに落とさない。
if(XYO_FULL_BUILD)
  if(EMSCRIPTEN)
    message(FATAL_ERROR "XYO_FULL_BUILD is for native targets (WASM uses a separate profile)")
  endif()
  if(NOT XYO_JIT OR NOT XYO_JIT_BACKEND STREQUAL "llvm" OR NOT XYO_BUILD_SHELL)
    message(FATAL_ERROR "XYO_FULL_BUILD requires XYO_JIT=ON and XYO_BUILD_SHELL=ON")
  endif()
  if(NOT XYO_SDL2 OR NOT SDL2_FOUND)
    message(FATAL_ERROR "XYO_FULL_BUILD requires SDL2 (play/gui/editor)")
  endif()
  if(NOT EXISTS "${XYO_FONT_REGULAR}" OR NOT EXISTS "${XYO_FONT_BOLD}")
    message(FATAL_ERROR "XYO_FULL_BUILD requires bundled Liberation Sans fonts")
  endif()
  if(UNIX AND NOT APPLE)
    if(NOT XYO_RSVG OR NOT RSVG_FOUND)
      message(FATAL_ERROR "XYO_FULL_BUILD requires librsvg on Linux")
    endif()
    if(NOT GLPC_FOUND)
      message(FATAL_ERROR "XYO_FULL_BUILD requires OpenGL (pkg-config gl) on Linux")
    endif()
    if(NOT XYO_GLSLC OR NOT XYO_VULKAN_INCLUDE)
      message(FATAL_ERROR "XYO_FULL_BUILD requires glslc and Vulkan headers on Linux")
    endif()
  endif()
  message(STATUS "xyo full build: native feature requirements satisfied")
endif()

# --- テスト ---
if(XYO_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
  if(SDL2_FOUND AND NOT EMSCRIPTEN)
    add_subdirectory(tests/ui)
  endif()
endif()