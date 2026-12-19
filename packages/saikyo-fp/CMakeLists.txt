cmake_minimum_required(VERSION 3.16)
project(saikyo_fp VERSION 0.1.0 LANGUAGES CXX)

# Header-only, analysis-only subset of Project SAIKYO focused on IEEE-754
# binary64 equivalence proofs, loop invariant discovery, and optimization
# certificates.
add_library(saikyo_fp INTERFACE)
add_library(saikyo::fp ALIAS saikyo_fp)
target_include_directories(saikyo_fp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(saikyo_fp INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # The certificates and runtime guards assume IEEE-754 binary64 rounding.
    target_compile_options(saikyo_fp INTERFACE -fno-fast-math -ffp-contract=off)
endif()

option(SAIKYO_FP_BUILD_TESTS "Build SAIKYO-FP tests" ON)
option(SAIKYO_FP_BUILD_CLI "Build the saikyo-fp CLI" ON)

if(SAIKYO_FP_BUILD_CLI)
    add_executable(saikyo-fp
        tools/saikyo-fp/main.cpp
        tools/saikyo-fp/cli.cpp
        tools/saikyo-fp/commands_expr.cpp
        tools/saikyo-fp/commands_program.cpp
        tools/saikyo-fp/commands_loop.cpp)
    target_link_libraries(saikyo-fp PRIVATE saikyo_fp)
    target_compile_features(saikyo-fp PRIVATE cxx_std_20)
    target_compile_definitions(saikyo-fp PRIVATE
        SAIKYO_FP_VERSION="${PROJECT_VERSION}")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(saikyo-fp PRIVATE -Wall -Wextra)
    endif()
endif()

if(SAIKYO_FP_BUILD_TESTS)
    enable_testing()

    function(saikyo_fp_add_test name source)
        add_executable(${name} ${source})
        target_link_libraries(${name} PRIVATE saikyo_fp)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${name} PRIVATE -Wall -Wextra)
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    saikyo_fp_add_test(core_test tests/test.cpp)
    saikyo_fp_add_test(fp_algebra_test tests/fp_algebra_test.cpp)
    saikyo_fp_add_test(fp_symbolic_test tests/fp_symbolic_test.cpp)
    saikyo_fp_add_test(flow_test tests/flow_test.cpp)
    saikyo_fp_add_test(hybrid_test tests/hybrid_test.cpp)
    saikyo_fp_add_test(recurrence_test tests/recurrence_test.cpp)
    saikyo_fp_add_test(closed_test tests/closed_test.cpp)
    saikyo_fp_add_test(analysis_test tests/analysis_test.cpp)
    saikyo_fp_add_test(invariants_test tests/invariants_test.cpp)
    saikyo_fp_add_test(piecewise_test tests/piecewise_test.cpp)
    saikyo_fp_add_test(saturation_test tests/saturation_test.cpp)

    # generated_test checks generated code after runtime guards.
    add_executable(generated_test tests/generated_test.cpp)
    target_link_libraries(generated_test PRIVATE saikyo_fp)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(generated_test PRIVATE -UNDEBUG -Wno-unused-parameter)
    endif()
    add_test(NAME generated_test COMMAND generated_test)

    if(TARGET saikyo-fp)
        add_test(NAME cli_smoke
            COMMAND ${CMAKE_COMMAND}
                -DCLI=$<TARGET_FILE:saikyo-fp>
                -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                -DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.cmake)
    endif()
endif()

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(TARGET saikyo-fp)
    install(TARGETS saikyo-fp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
