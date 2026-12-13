cmake_minimum_required(VERSION 3.20)
project(spcycle LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_path(CLANG_INCLUDE clang-c/Index.h HINTS "${LLVM_ROOT}/include" REQUIRED)
find_library(CLANG_LIBRARY NAMES clang libclang HINTS "${LLVM_ROOT}/lib" REQUIRED)
find_path(Z3_INCLUDE z3++.h HINTS "${Z3_ROOT}/include" REQUIRED)
find_library(Z3_LIBRARY NAMES z3 libz3 HINTS "${Z3_ROOT}/lib" "${Z3_ROOT}/bin")
# MinGW can link the DLL directly when a binary distribution has no import library.
if(MINGW AND NOT Z3_LIBRARY)
  find_file(Z3_LIBRARY NAMES libz3.dll HINTS "${Z3_ROOT}/lib" "${Z3_ROOT}/bin" REQUIRED)
endif()
if(NOT Z3_LIBRARY)
  message(FATAL_ERROR "Set Z3_ROOT to the Z3 development package")
endif()
add_library(spcycle_core STATIC
  src/repair/joint_repair.cpp
  src/summaries/library_summary.cpp
  src/summaries/closure_model.cpp
  src/summaries/callback_sequence.cpp
  src/summaries/callback_protocol.cpp
  src/repair/exit_reset.cpp
  src/constraints/constraint_backend.cpp
  src/summaries/container_model.cpp
  src/summaries/container_transfers.cpp
  src/summaries/protocol_cache.cpp
  src/summaries/spdlog_transfers.cpp
  src/summaries/signals2_transfers.cpp
  src/summaries/blackboard_transfers.cpp
  src/core/cursor.cpp
  src/frontend/compilation_db.cpp
  src/frontend/cfg.cpp
  src/engine/ownership_graph.cpp
  src/engine/path_state.cpp
  src/engine/executor.cpp)
target_include_directories(spcycle_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_executable(spcycle src/cli/main.cpp)
target_link_libraries(spcycle PRIVATE spcycle_core)
target_include_directories(spcycle_core PUBLIC "${Z3_INCLUDE}")
target_link_libraries(spcycle_core PUBLIC "${Z3_LIBRARY}")
if(WIN32)
  find_file(Z3_RUNTIME NAMES libz3.dll HINTS "${Z3_ROOT}/lib" "${Z3_ROOT}/bin" REQUIRED)
  add_custom_command(TARGET spcycle POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${Z3_RUNTIME}" "$<TARGET_FILE_DIR:spcycle>")
endif()
target_include_directories(spcycle_core PUBLIC "${CLANG_INCLUDE}")
target_link_libraries(spcycle_core PUBLIC "${CLANG_LIBRARY}")
if(MINGW)
  # libclang runs inside spcycle.exe, away from the Clang driver and its builtin headers.
  get_filename_component(clang_lib_dir "${CLANG_LIBRARY}" DIRECTORY)
  find_program(SPCYCLE_CLANG_DRIVER NAMES clang HINTS "${clang_lib_dir}/../bin" "${LLVM_ROOT}/bin" NO_DEFAULT_PATH)
  if(SPCYCLE_CLANG_DRIVER)
    execute_process(COMMAND "${SPCYCLE_CLANG_DRIVER}" -print-resource-dir
      OUTPUT_VARIABLE clang_resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE resource_result)
    if(resource_result EQUAL 0 AND IS_DIRECTORY "${clang_resource_dir}/include")
      file(TO_CMAKE_PATH "${clang_resource_dir}" clang_resource_dir)
      set_property(SOURCE src/frontend/compilation_db.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        "SPCYCLE_CLANG_RESOURCE_DIR=\"${clang_resource_dir}\"")
    endif()
  endif()
  target_compile_options(spcycle_core PRIVATE -Wa,-mbig-obj)
  # Leave headroom for libclang and deeply nested predicates in unoptimized builds.
  target_link_options(spcycle PRIVATE -municode -Wl,--stack,16777216)
endif()
include(CTest)
if(BUILD_TESTING)
  add_executable(core_unit tests/core_unit.cpp)
  target_link_libraries(core_unit PRIVATE spcycle_core)
  add_test(NAME core_unit COMMAND core_unit)
  add_library(symbolic_cases OBJECT examples/symbolic_cases.cpp)
  add_executable(symbolic_runtime tests/symbolic_runtime.cpp)
  add_test(NAME symbolic_runtime COMMAND symbolic_runtime)
  add_executable(cycle_example examples/cycles.cpp examples/external_owner.cpp)
  add_test(NAME runtime_lifetime COMMAND cycle_example)
  add_executable(usage_original examples/field_usage.cpp examples/external_owner.cpp)
  add_executable(usage_weakened tests/field_usage_weak.cpp examples/external_owner.cpp)
  add_test(NAME original_contracts COMMAND usage_original)
  add_test(NAME weak_contracts COMMAND usage_weakened)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME m3_callback_regression COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/m3_regression.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
  add_test(NAME improvement_regression COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/improvements.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME field_usage_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/usage_regression.py" "$<TARGET_FILE:spcycle>"
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/field_usage.cpp" "${CMAKE_BINARY_DIR}")
  add_test(NAME raw_scalar_borrow_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/raw_scalar_borrow.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME blackboard_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/blackboard_regression.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME symbolic_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbolic_experiment.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME maxsmt_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/maxsmt_regression.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
  add_test(NAME cegis_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/cegis_regression.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
  add_library(variant_cases OBJECT tests/variant_cases.cpp)
  add_test(NAME repair_verification_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/variant_regression.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
  add_library(recovery_cases OBJECT tests/recovery_cases.cpp)
  add_executable(recovery_replay tests/recovery_replay.cpp)
  add_test(NAME static_owner_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/static_owner_regression.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME recovery_contract_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/recovery_regression.py" "$<TARGET_FILE:spcycle>" "$<TARGET_FILE:recovery_replay>")
  # The pinned spdlog database describes a GNU/Linux C++11 threading target.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME subscription_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/subscription_regression.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
    set_tests_properties(subscription_regression PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME spdlog_shutdown_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/spdlog_shutdown.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
    add_test(NAME spdlog_cache_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/spdlog_caches.py" "$<TARGET_FILE:spcycle>" "${CMAKE_CXX_COMPILER}")
    add_test(NAME bt_cache_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/bt_cache_regression.py" "$<TARGET_FILE:spcycle>")
    add_test(NAME cache_history_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/cache_history.py" "$<TARGET_FILE:spcycle>")
    add_test(NAME conditional_cache_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/conditional_cache.py" "$<TARGET_FILE:spcycle>")
    add_test(NAME signals2_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/signals2_regression.py" "$<TARGET_FILE:spcycle>")
    add_test(NAME signals2_dispatch_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/signals2_dispatch.py" "$<TARGET_FILE:spcycle>")
    add_test(NAME signals2_reentrant_regression COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/signals2_reentrant.py" "$<TARGET_FILE:spcycle>")
    set_tests_properties(signals2_reentrant_regression signals2_dispatch_regression signals2_regression conditional_cache_regression cache_history_regression spdlog_shutdown_regression spdlog_cache_regression bt_cache_regression PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  add_test(NAME constructor_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/constructor_regression.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME factory_contract_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/factory_contract_regression.py" "$<TARGET_FILE:spcycle>")
  add_library(owner_group_cases OBJECT tests/owner_group_cases.cpp)
  add_executable(owner_group_replay tests/owner_group_replay.cpp)
  add_test(NAME owner_group_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/owner_group_regression.py" "$<TARGET_FILE:spcycle>" "$<TARGET_FILE:owner_group_replay>")
  add_library(ssa_cases OBJECT tests/ssa_cases.cpp)
  add_executable(ssa_replay tests/ssa_replay.cpp)
  add_test(NAME ssa_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ssa_regression.py" "$<TARGET_FILE:spcycle>" "$<TARGET_FILE:ssa_replay>")
  add_library(smt_cases OBJECT tests/smt_cases.cpp)
  add_executable(smt_replay tests/smt_replay.cpp)
  add_test(NAME smt_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/smt_regression.py" "$<TARGET_FILE:spcycle>" "$<TARGET_FILE:smt_replay>")
  add_test(NAME frontend_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/frontend_regression.py" "$<TARGET_FILE:spcycle>")
  add_test(NAME protocol_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/protocol_regression.py" "$<TARGET_FILE:spcycle>"
    "${CMAKE_CURRENT_SOURCE_DIR}/acceptance/b_cases.cpp")
  add_test(NAME analysis_regression COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/regression.py" "$<TARGET_FILE:spcycle>"
    "${CMAKE_CURRENT_SOURCE_DIR}/examples/cycles.cpp" "${CMAKE_BINARY_DIR}")
endif()




