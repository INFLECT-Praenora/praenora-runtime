# Test cmake.package_version: the version file of the installed CMake package
# (cmake/PraenoraConfigVersion.cmake.in, which cmake/PraenoraInstall.cmake installs beside the two
# files it reads). A request for one version accepts the build's major and minor alone, at that
# version or later; a request for a version range accepts every version in the range, also across
# minors and majors; a request for no version accepts any version; and each refuses another
# pointer size in a consumer that has enabled C or C++ (the project, which enables neither, sets
# CMAKE_SIZEOF_VOID_P itself). No request makes the version files read an uninitialized variable:
# the project is configured with uninitialized variables reported, also in files outside its
# trees, and a warning that names a file of the package fails the test. The version files are
# copied from the build tree (PACKAGE_DIR) into <work dir>/package, beside a PraenoraConfig.cmake
# that defines nothing, and the tiny project package-version makes the requests, configured with
# the build's generator. Run as
#   cmake -DPRAENORA_SOURCE_DIR=<repo> -DPRAENORA_WORK_DIR=<dir> -DPACKAGE_DIR=<build>/cmake
#         -DVERSION=<version> -DSIZEOF_VOID_P=<bytes> -DGENERATOR=<generator>
#         [-DGENERATOR_PLATFORM=<p>] [-DGENERATOR_TOOLSET=<t>] [-DMAKE_PROGRAM=<program>]
#         -P check_package_version.cmake

foreach(variable IN ITEMS PRAENORA_SOURCE_DIR PRAENORA_WORK_DIR PACKAGE_DIR VERSION SIZEOF_VOID_P
                          GENERATOR)
    if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
        message(FATAL_ERROR "give -D${variable}")
    endif()
endforeach()

set(generator_args -G "${GENERATOR}")
if(DEFINED GENERATOR_PLATFORM AND NOT GENERATOR_PLATFORM STREQUAL "")
    list(APPEND generator_args -A "${GENERATOR_PLATFORM}")
endif()
if(DEFINED GENERATOR_TOOLSET AND NOT GENERATOR_TOOLSET STREQUAL "")
    list(APPEND generator_args -T "${GENERATOR_TOOLSET}")
endif()
if(DEFINED MAKE_PROGRAM AND NOT MAKE_PROGRAM STREQUAL "")
    list(APPEND generator_args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
endif()

file(REMOVE_RECURSE "${PRAENORA_WORK_DIR}")
set(package "${PRAENORA_WORK_DIR}/package")
file(MAKE_DIRECTORY "${package}")
foreach(file IN ITEMS PraenoraConfigVersion.cmake PraenoraConfigVersionSameMinor.cmake
                      PraenoraConfigVersionRange.cmake)
    if(NOT EXISTS "${PACKAGE_DIR}/${file}")
        message(FATAL_ERROR "the build tree has no ${PACKAGE_DIR}/${file}")
    endif()
    file(COPY_FILE "${PACKAGE_DIR}/${file}" "${package}/${file}")
endforeach()
file(WRITE "${package}/PraenoraConfig.cmake"
    "# Defines nothing: only the version files are under test.\n")

# Uninitialized variables are reported for files outside the project's own trees, such as the
# package's, only with --check-system-vars. CMake 4.4 renamed --warn-uninitialized to
# -Wuninitialized.
set(uninitialized_args -Wuninitialized --check-system-vars)
if(CMAKE_VERSION VERSION_LESS 4.4)
    set(uninitialized_args --warn-uninitialized --check-system-vars)
endif()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${PRAENORA_SOURCE_DIR}/tests/cmake/package-version"
        -B "${PRAENORA_WORK_DIR}/build" ${generator_args} ${uninitialized_args}
        "-DPACKAGE_DIR=${package}" "-DVERSION=${VERSION}" "-DSIZEOF_VOID_P=${SIZEOF_VOID_P}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    ENCODING UTF-8)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "configuring package-version failed (${result}):\n${out}${err}")
endif()
# A warning names its file as "at <file>:<line> (<command>):" or "in <file>:".
string(REGEX MATCHALL "CMake Warning \\([a-z]+\\) (at|in) [^\n]*\n +uninitialized variable"
    uninitialized "${out}${err}")
foreach(warning IN LISTS uninitialized)
    string(FIND "${warning}" "${package}/" position)
    if(NOT position EQUAL -1)
        message(FATAL_ERROR "a version file reads an uninitialized variable:\n${warning}\n"
            "(the whole output:)\n${out}${err}")
    endif()
endforeach()
message(STATUS "${out}")
