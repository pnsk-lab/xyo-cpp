cmake_minimum_required(VERSION 3.24)
project(xyo_browser_unified LANGUAGES C CXX ASM)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT EMSCRIPTEN)
  message(FATAL_ERROR "Emscripten required for browser compiler/runtime ABI")
endif()
get_filename_component(XYO_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
option(XYO_BROWSER_BUILD_COMPILER "Compile xyo's LLVM IR generator using wasm32 LLVM" OFF)
set(XYO_JIT ON CACHE BOOL "" FORCE)
set(XYO_JIT_BACKEND "wasm" CACHE STRING "" FORCE)
set(XYO_BUILD_SHELL OFF CACHE BOOL "" FORCE)
set(XYO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(XYO_SDL2 ON CACHE BOOL "" FORCE)
add_subdirectory("${XYO_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/xyo")

# Enable the in-browser WebAssembly HotSpot backend in the xyo core.
# The LLVM browser compiler below is additive: unsupported or yielding
# scripts can still be accelerated by xyo's deeply integrated WASM JIT.
target_compile_definitions(xyo PRIVATE XYO_WASM_HOTSPOT=1)
target_include_directories(xyo PRIVATE "${XYO_SOURCE}/src/jit")

set(_exported_functions
  _malloc _free _xyo_browser_create _xyo_browser_destroy _xyo_browser_load_sb3 _xyo_browser_green_flag
  _xyo_browser_step _xyo_browser_clock _xyo_browser_work_passes _xyo_browser_seed _xyo_browser_stage_width _xyo_browser_stage_height _xyo_browser_stop _xyo_browser_snapshot _xyo_browser_key _xyo_browser_mouse _xyo_browser_wheel
  _xyo_browser_answer _xyo_browser_audio_count _xyo_browser_audio_kind _xyo_browser_audio_id _xyo_browser_audio_bytes _xyo_browser_audio_size
  _xyo_browser_audio_format _xyo_browser_audio_volume _xyo_browser_audio_pitch _xyo_browser_audio_pan _xyo_browser_audio_consume _xyo_browser_audio_complete
  _xyo_browser_exact_renderer _xyo_browser_frame_capture _xyo_browser_frame_pixels _xyo_browser_frame_width _xyo_browser_frame_height _xyo_browser_frame_serial _xyo_browser_error _xyo_browser_abi_descriptor _xyo_browser_internal_enter _xyo_browser_internal_leave _xyo_llvm_prepare
  _xyo_llvm_expect_slots _xyo_llvm_bind_slot _xyo_llvm_is_sealed _xyo_llvm_dlopen _xyo_llvm_dlsym _xyo_llvm_dlclose
  _xyo_llvm_invoke _xyo_llvm_register_script _xyo_llvm_register_coro_script _xyo_llvm_release _xyo_llvm_variable _xyo_llvm_variable_bits _xyo_wasm_h _xyo_webgpu_ready
  _xyo_proc_frame_init_root_verified _xyo_rt_capture_llvm_ssa _xyo_proc_frame_enter _xyo_proc_frame_enter_rev _xyo_proc_frame_enter_verified _xyo_proc_frame_enter_verified_rootpath
  _xyo_proc_frame_leave _xyo_proc_frame_body_started _xyo_proc_frame_statement_started _xyo_proc_frame_checkpoint _xyo_proc_frame_checkpoint_path _xyo_proc_frame_checkpoint_path_phase
  _xyo_yield _xyo_yield_fast _xyo_is_stuck _xyo_wait_should_yield _xyo_wait_yield _xyo_wait_event_yield
  _xyo_wait_event_done _xyo_loop_yield _xyo_warp_yield_due _xyo_rt_gc_soft_budget_due _xyo_empty_repeat_warp _xyo_gc_epoch
  _xyo_to_num _xyo_to_num_uncached _xyo_int_exact_ok _xyo_truthy _xyo_num _xyo_undefined _xyo_to_str
  _xyo_add _xyo_sub _xyo_mul _xyo_div _xyo_mod _xyo_lt
  _xyo_gt _xyo_eq _xyo_not _xyo_and _xyo_or _xyo_random
  _xyo_mathop _xyo_math_abs _xyo_math_floor _xyo_math_ceil _xyo_math_sqrt _xyo_math_sin
  _xyo_math_cos _xyo_math_tan _xyo_math_asin _xyo_math_acos _xyo_math_atan _xyo_math_ln
  _xyo_math_log _xyo_math_exp _xyo_math_pow10 _xyo_letter_eq _xyo_letter_eq_i _xyo_round
  _xyo_log _xyo_asin _xyo_acos _xyo_atan _xyo_exp _xyo_var_get
  _xyo_var_set _xyo_wait_notify_var_store _xyo_var_change _xyo_jitVar _xyo_varslot_init _xyo_varslot_checked
  _xyo_varslot_guard_stage _xyo_pen_up _xyo_pen_down _xyo_pen_clear _xyo_pen_stamp _xyo_pen_setcolor
  _xyo_pen_setcolor_ps _xyo_pen_changeparam _xyo_pen_setparam _xyo_pen_setsize _xyo_pen_changesize _xyo_pen_recolor
  _xyo_pen_paramnum _xyo_gpu_repeat _xyo_list_limit _xyo_list_reserve _xyo_par_slot _xyo_par_for _xyo_matpow
  _xyo_arg_get _xyo_arg_missing_string _xyo_arg_missing_boolean _xyo_rt_wait _xyo_wait_begin _xyo_wait_poll _xyo_stop_all _xyo_stop_script_begin
  _xyo_stop_all_begin _xyo_stop_others _xyo_stop_script _xyo_broadcast_v _xyo_broadcast_wait_v _xyo_broadcast_wait_lit
  _xyo_bcastwait_begin_v _xyo_bcastwait_begin_lit _xyo_bcastwait_step _xyo_timer _xyo_rt_compat _xyo_rt_aot_cached
  _xyo_rt_reporter _xyo_rt_async_reporter _xyo_rt_async_reporter_rooted _xyo_rt_nested_osr_arg_get _xyo_rt_nested_osr_arg_peek _xyo_rt_nested_osr_yield_checkpoint
  _xyo_rt_nested_osr_inner_yield_checkpoint _xyo_rt_nested_osr_triple_yield_checkpoint _xyo_rt_nested_osr_quad_yield_checkpoint _xyo_proc_push _xyo_proc_push_ex _xyo_recursion_yield_due
  _xyo_coro_push_frame _xyo_coro_top_frame _xyo_coro_pop_frame _xyo_proc_pop _xyo_rt_setarg _xyo_join
  _xyo_join_suffix _xyo_transient_begin _xyo_transient_append _xyo_transient_append_value _xyo_transient_append_packed _xyo_transient_append_repeat_packed
  _xyo_transient_append_repeat_string _xyo_transient_append_repeat_value _xyo_transient_flush _xyo_transient_finish _xyo_transient_resume _xyo_letterof
  _xyo_strlen _xyo_strcontains _xyo_list_add _xyo_mega_bench_end _xyo_list_delete _xyo_list_deleteall
  _xyo_list_insert _xyo_list_replace _xyo_list_item _xyo_list_itemnum _xyo_list_length _xyo_list_contains
  _xyo_list_contents _xyo_var_monitor _xyo_mot_movesteps _xyo_mot_gotoxy _xyo_mot_setxy_num _xyo_mot_goto
  _xyo_mot_turnright _xyo_mot_turnleft _xyo_mot_pointdir _xyo_mot_pointtowards _xyo_mot_glidexy _xyo_mot_glidebegin_xy
  _xyo_mot_glidebegin_to _xyo_mot_glidestep _xyo_looks_saybegin _xyo_looks_thinkbegin _xyo_snd_playbegin _xyo_mot_glideto
  _xyo_mot_edgebounce _xyo_mot_setrotstyle _xyo_mot_changex _xyo_mot_setx _xyo_mot_changey _xyo_mot_sety
  _xyo_mot_getx _xyo_mot_gety _xyo_mot_getdir _xyo_looks_say _xyo_looks_think _xyo_looks_saysecs
  _xyo_looks_thinksecs _xyo_looks_show _xyo_looks_hide _xyo_looks_switchcostume _xyo_looks_nextcostume _xyo_looks_switchbackdrop
  _xyo_looks_nextbackdrop _xyo_looks_switchbackdropwait _xyo_looks_backdropbegin _xyo_looks_backdropstep _xyo_looks_changeeffect _xyo_looks_seteffect
  _xyo_looks_cleareffects _xyo_looks_changesize _xyo_looks_setsize _xyo_looks_frontback _xyo_looks_fwdbacklayers _xyo_looks_size
  _xyo_looks_costumenumname _xyo_looks_backdropnumname _xyo_sns_touchingobj _xyo_sns_touchingcolor _xyo_sns_coloristouching _xyo_sns_distanceto
  _xyo_sns_mousex _xyo_sns_mousey _xyo_sns_mousedown _xyo_sns_keypressed _xyo_sns_setdragmode _xyo_sns_resettimer
  _xyo_sns_current _xyo_sns_dayssince2000 _xyo_sns_dayssince2000_f64 _xyo_sns_loudness _xyo_sns_loud _xyo_sns_answer
  _xyo_sns_askwait _xyo_sns_askbegin _xyo_sns_of _xyo_sns_username _xyo_sns_online _xyo_ctl_getcounter
  _xyo_ctl_incrcounter _xyo_ctl_clearcounter _xyo_ctl_createclone _xyo_ctl_deleteclone _xyo_ctl_deleteclone_begin _xyo_snd_play
  _xyo_snd_playwait _xyo_snd_stopall _xyo_snd_seteffect _xyo_snd_seteffect_begin _xyo_snd_changeeffect_begin _xyo_snd_setvolume_begin
  _xyo_snd_changevolume_begin _xyo_snd_changeeffect _xyo_snd_cleareffects _xyo_snd_setvolume _xyo_snd_changevolume _xyo_snd_getvolume
  _xyo_music_playnote_begin _xyo_music_playdrum_begin _xyo_music_mididrum_begin _xyo_music_rest_begin _xyo_music_playnote _xyo_music_playdrum
  _xyo_music_mididrum _xyo_music_rest _xyo_music_setinstrument _xyo_music_midiinstrument _xyo_music_settempo _xyo_music_changetempo
  _xyo_music_gettempo
)
string(REPLACE ";" "','" _exports_inner "${_exported_functions}")
set(_exports "['${_exports_inner}']")
add_executable(xyo_browser_unified browser_runtime.cpp llvm_host_abi.cpp)
target_include_directories(xyo_browser_unified PRIVATE "${XYO_SOURCE}/src")
target_link_libraries(xyo_browser_unified PRIVATE xyo)
target_link_options(xyo_browser_unified PRIVATE
  --no-entry -sMAIN_MODULE=1 -sALLOW_MEMORY_GROWTH=1 -sMODULARIZE=1
  -sIMPORTED_MEMORY=1 -sMAXIMUM_MEMORY=2147483648 -sEXPORT_ES6=1 -sALLOW_TABLE_GROWTH=1 -sSTACK_SIZE=5242880
  "-sEXPORT_NAME=createXyoBrowserUnified"
  "-sENVIRONMENT=web,worker,node"
  "-sEXPORTED_FUNCTIONS=${_exports}"
  "-sEXPORTED_RUNTIME_METHODS=['FS','HEAPU8','UTF8ToString']")
set_target_properties(xyo_browser_unified PROPERTIES SUFFIX ".mjs")
add_custom_command(TARGET xyo_browser_unified POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy
    "$<TARGET_FILE:xyo_browser_unified>"
    "${CMAKE_CURRENT_BINARY_DIR}/xyo_browser_unified.wasm"
    "${XYO_SOURCE}/web/llvm-jit/public/llvm-assets/")

if(XYO_BROWSER_BUILD_COMPILER)
  if(NOT LLVM_DIR)
    message(FATAL_ERROR "Specify LLVM_DIR from an Emscripten wasm32 LLVM build")
  endif()
  find_package(LLVM CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${LLVM_DIR}")
  target_include_directories(xyo SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
  target_sources(xyo PRIVATE "${XYO_SOURCE}/src/jit/codegen.cpp" "${XYO_SOURCE}/src/jit/parfor.cpp" browser_ir_api.cpp)
  if(LLVM_VERSION_MAJOR GREATER_EQUAL 23)
    target_compile_definitions(xyo PRIVATE XYO_LLVM_GET_OR_INSERT=1)
  endif()
  llvm_map_components_to_libnames(_llvm_libs core support analysis transformutils passes target mc codegen asmprinter webassemblycodegen webassemblydesc webassemblyinfo)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/compiler_entry.cpp" "int main() { return 0; }\n")
  add_executable(xyo_browser_ir "${CMAKE_CURRENT_BINARY_DIR}/compiler_entry.cpp")
  target_link_libraries(xyo_browser_ir PRIVATE xyo ${_llvm_libs})
  target_link_options(xyo_browser_ir PRIVATE
    --no-entry -sALLOW_MEMORY_GROWTH=1 -sMODULARIZE=1 -sEXPORT_ES6=1
    -sSTACK_SIZE=5242880 "-sEXPORT_NAME=createXyoBrowserIr"
    "-sENVIRONMENT=web,worker,node"
    "-sEXPORTED_RUNTIME_METHODS=['HEAPU8','UTF8ToString']"
    "-sEXPORTED_FUNCTIONS=['_malloc','_free','_xyo_browser_ir_set_trace','_xyo_browser_ir_compile','_xyo_browser_ir_ok','_xyo_browser_ir_text','_xyo_browser_ir_metadata','_xyo_browser_ir_error','_xyo_browser_ir_destroy']")
  set_target_properties(xyo_browser_ir PROPERTIES SUFFIX ".mjs")
  add_custom_command(TARGET xyo_browser_ir POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy
      "$<TARGET_FILE:xyo_browser_ir>"
      "${CMAKE_CURRENT_BINARY_DIR}/xyo_browser_ir.wasm"
      "${XYO_SOURCE}/web/llvm-jit/public/llvm-assets/")
endif()
