# Regression test for runtime archive packaging, exe-relative discovery,
# CASPRIX_RUNTIME_LIB explicit override, and .casprix-sanitizers metadata
# mismatch rejection.

if(NOT DEFINED CASPRIX_EXE OR NOT DEFINED FULL_RUNTIME_LIB OR
   NOT DEFINED OUTPUT_DIR OR NOT DEFINED HOST_WINDOWS)
    message(FATAL_ERROR "missing runtime packaging test arguments")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
set(UNRELATED_CWD "${OUTPUT_DIR}/unrelated_cwd")
file(MAKE_DIRECTORY "${UNRELATED_CWD}")

if(HOST_WINDOWS)
    set(EXE_SUFFIX ".exe")
else()
    set(EXE_SUFFIX "")
endif()

set(SRC "${OUTPUT_DIR}/managed_pkg.cpx")
file(WRITE "${SRC}"
"class Box {
    mut v: int
}
func main() -> int {
    let b = new Box()
    b.v = 13
    let a = [1, 2, 3]
    return b.v + a[1]
}
")

# 1. Compile & run from an unrelated CWD with CASPRIX_RUNTIME_LIB unset.
#    Must discover libcasprix_managed_rt.a beside the running casprix executable.
set(OUT_AUTO "${OUTPUT_DIR}/pkg_auto")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=CASPRIX_RUNTIME_LIB
        "${CASPRIX_EXE}" --mir-native-direct -O0 -o "${OUT_AUTO}" "${SRC}"
    WORKING_DIRECTORY "${UNRELATED_CWD}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "exe-relative discovery compile failed (${rc}):\n${errv}\n${outv}")
endif()
execute_process(COMMAND "${OUT_AUTO}${EXE_SUFFIX}"
    WORKING_DIRECTORY "${UNRELATED_CWD}" RESULT_VARIABLE rc TIMEOUT 30)
if(NOT rc EQUAL 15)
    message(FATAL_ERROR "exe-relative discovery binary returned ${rc}, expected 15")
endif()

# 2. Verify explicit CASPRIX_RUNTIME_LIB override works.
set(OUT_OVR "${OUTPUT_DIR}/pkg_override")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        "CASPRIX_RUNTIME_LIB=${FULL_RUNTIME_LIB}"
        "${CASPRIX_EXE}" --native -O0 -o "${OUT_OVR}" "${SRC}"
    WORKING_DIRECTORY "${UNRELATED_CWD}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 120)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "CASPRIX_RUNTIME_LIB override compile failed (${rc}):\n${errv}\n${outv}")
endif()
execute_process(COMMAND "${OUT_OVR}${EXE_SUFFIX}"
    WORKING_DIRECTORY "${UNRELATED_CWD}" RESULT_VARIABLE rc TIMEOUT 30)
if(NOT rc EQUAL 15)
    message(FATAL_ERROR "CASPRIX_RUNTIME_LIB override binary returned ${rc}, expected 15")
endif()

# 3. Verify mismatched .casprix-sanitizers metadata is rejected cleanly
#    (per src/driver/pipeline.c:runtime_archive_matches_build, even when the
#    current build has no sanitizers enabled).
set(WRONG_RT "${OUTPUT_DIR}/wrong_rt.a")
file(WRITE "${WRONG_RT}" "not a real archive: metadata check must reject first\n")
file(WRITE "${WRONG_RT}.casprix-sanitizers"
    "casprix-runtime-v1\nsanitizers=deliberately-wrong\nabi=wrong-target\n")
set(OUT_BAD "${OUTPUT_DIR}/pkg_bad_meta")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        "CASPRIX_RUNTIME_LIB=${WRONG_RT}"
        "${CASPRIX_EXE}" --native -O0 -o "${OUT_BAD}" "${SRC}"
    WORKING_DIRECTORY "${UNRELATED_CWD}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
if(rc EQUAL 0)
    message(FATAL_ERROR "mismatched .casprix-sanitizers metadata was unexpectedly accepted")
endif()
if(NOT "${outv}${errv}" MATCHES "runtime compatibility error")
    message(FATAL_ERROR "mismatched metadata missing 'runtime compatibility error':\n${errv}\n${outv}")
endif()

message("runtime packaging regression passed")
