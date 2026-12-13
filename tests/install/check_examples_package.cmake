# Makes the examples archive with cpack and checks it: the driver of the test
# install.examples_package (tests/install/CMakeLists.txt). Script mode, cmake -P, with these
# variables:
#
#   BUILD_DIR, SOURCE_DIR   the build tree to package and its source tree
#   WORK_DIR                scratch directory, emptied first
#   CPACK                   the cpack program that came with this build's CMake
#   CONFIG                  the configuration under test, which cpack -C names
#   VERSION                 the runtime package's version (PROJECT_VERSION)
#   LIBDIR, DATADIR         the build's GNUInstallDirs directories
#   EXCLUDED_MODULES        the example modules that the archive must not hold
#   PYTHON_ENVIRONMENT      true in a build with PRAENORA_WITH_PYTHON_ENVIRONMENT, which builds the
#                           example Python modules
#   MULTI_CONFIG            true for a multi-configuration generator
#   DOCUMENTATION_URL       PRAENORA_DOCUMENTATION_BASE_URL, which the installed README links to
#
# Steps, in order; the first failure ends the test, showing what ran and what it printed:
#   1. cpack --config <BUILD_DIR>/cmake/CPackExamplesConfig.cmake -C <CONFIG> -B <WORK_DIR>. When
#      CONFIG is not Release or Debug (in any case), cpack must stop instead, saying that an
#      archive holds one configuration, Release or Debug, and write no archive; and so must the
#      target package_examples (step 7's command); the test ends there.
#   2. <WORK_DIR> holds one archive, <name>.zip on a Windows host and <name>.tar.xz elsewhere,
#      <name> being praenora-examples-<VERSION>-<os>-<arch>-<compiler>-<config> (os linux, macos
#      or windows; arch x86_64 or arm64; compiler appleclang, clang, gcc or msvc and a number;
#      config CONFIG in lower case), and <archive>.sha256 beside it, which holds exactly
#      "<SHA-256>  <archive>\n".
#   3. Unpacked, the archive holds one directory, named as the runtime's archive of the same tree
#      and configuration: <name> with praenora-runtime- in place of praenora-examples-.
#   4. Its files are those of cmake --install <BUILD_DIR> --config <CONFIG> --component Examples
#      (into <WORK_DIR>/e) without the directories <LIBDIR>/praenora/modules/<module> of
#      EXCLUDED_MODULES, byte for byte, symbolic links as links to the same targets; among them
#      the manifests of example-estimator and example-predictor (and of example-predictor-python
#      with PYTHON_ENVIRONMENT), and the example workflow in
#      <DATADIR>/praenora/examples/workflows/estimate-predict/: README.md, workflow.yaml and
#      data/observations.csv (and workflow-python.yaml with PYTHON_ENVIRONMENT, without it not),
#      each the source tree's file, byte for byte, but README.md, whose links to the source tree's
#      docs/ name DOCUMENTATION_URL (example_readme.cmake).
#   5. No module of EXCLUDED_MODULES is in the archive; with PYTHON_ENVIRONMENT, the installation
#      of step 4 holds circle-biogears-python, which the archive leaves out.
#   6. cmake --install <BUILD_DIR> --config <CONFIG> (a default installation, into <WORK_DIR>/i):
#      the archive's license files, below <DATADIR>/praenora/licenses/, are that installation's
#      but python-environment/, at the same paths, byte for byte (this project's LICENSE and that
#      of the ode-uq-spec schemas among them); and every other file of the archive that the
#      installation holds at the same path has the same bytes, so unpacking the archive beside the
#      runtime's changes no file of that.
#   7. The target package_examples, built as CI builds it: cmake --build <BUILD_DIR> --target
#      package_examples, with --config <CONFIG> for a multi-configuration generator. It must write
#      the archive of step 2's name and its .sha256 file into <BUILD_DIR>/package-examples/ (both
#      are removed first, so they are the target's), the .sha256 file as in step 2, and the
#      archive, unpacked into <WORK_DIR>/t, must hold the files of step 2's archive at the same
#      paths, byte for byte, symbolic links as links, below the same one directory.
# Building the target from a test: when nothing changed since the tree was built, the build finds
# the example modules up to date and runs only the target's cpack, which writes only
# <BUILD_DIR>/package-examples/ and install_manifest_Examples.txt. When something did, it does
# more: a changed source of an example module makes it rebuild that module, and a changed CMake file
# or example README (a configure dependency, examples/CMakeLists.txt) makes it configure the tree
# again, with Ninja and with Visual Studio's ZERO_CHECK alike, which rewrites files that other tests
# read. So the test is registered RUN_SERIAL (tests/install/CMakeLists.txt): no other test runs
# beside it, and no other test builds the tree. Ninja and MSBuild run as processes of their own;
# CTest holds no file of the build tree open while a test runs.
# It runs no installed program. When every step passed, the installations (<WORK_DIR>/e,
# <WORK_DIR>/i), the unpacked archives (<WORK_DIR>/u, <WORK_DIR>/t) and cpack's staging
# (<WORK_DIR>/_CPack_Packages), which with the Python environment hold about a gigabyte, are
# removed; the archive and its .sha256 file are kept, and so is the target's in
# <BUILD_DIR>/package-examples/. A failing run keeps everything, for inspection, until the next run
# empties WORK_DIR.
cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/../support/run_command.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/example_readme.cmake")

foreach(variable IN ITEMS BUILD_DIR SOURCE_DIR WORK_DIR CPACK VERSION LIBDIR DATADIR
                          EXCLUDED_MODULES DOCUMENTATION_URL)
    if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
        message(FATAL_ERROR "check_examples_package.cmake: ${variable} is required")
    endif()
endforeach()
foreach(variable IN ITEMS CONFIG PYTHON_ENVIRONMENT MULTI_CONFIG)
    if(NOT DEFINED ${variable})
        set(${variable} "")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# _install(<step> <prefix> <arguments>...): cmake --install <BUILD_DIR> --config <CONFIG> --prefix
# <prefix> <arguments>, which must succeed.
function(_install step prefix)
    set(command "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}"
        --prefix "${prefix}" ${ARGN})
    praenora_test_run(install "${step}: cmake --install" "${command}")
    if(NOT install_EXIT STREQUAL "0")
        praenora_test_fail("${step}: cmake --install" "exit code ${install_EXIT}, expected 0"
            "${command}" "${install_EXIT}" "${install_OUT}" "${install_ERR}")
    endif()
endfunction()

# _files(<dir> <out>): the files and links below <dir>, relative to it and sorted.
function(_files dir out)
    file(GLOB_RECURSE files LIST_DIRECTORIES false RELATIVE "${dir}" "${dir}/*")
    list(SORT files)
    set(${out} "${files}" PARENT_SCOPE)
endfunction()

# _same(<step> <what> <expected> <found>): fails unless <found> is what <expected> is: a symbolic
# link to the same target, or a file with the same bytes.
function(_same step what expected found)
    if(IS_SYMLINK "${expected}")
        file(READ_SYMLINK "${expected}" expected_target)
        set(found_target "")
        if(IS_SYMLINK "${found}")
            file(READ_SYMLINK "${found}" found_target)
        endif()
        if(NOT found_target STREQUAL expected_target)
            message(FATAL_ERROR "${step}: the archive's ${what} is not a symbolic link to "
                "${expected_target}, as ${expected} is")
        endif()
        return()
    endif()
    if(IS_SYMLINK "${found}" OR NOT EXISTS "${found}")
        message(FATAL_ERROR "${step}: the archive's ${what} is not a file, as ${expected} is")
    endif()
    file(SHA256 "${expected}" expected_hash)
    file(SHA256 "${found}" found_hash)
    if(NOT found_hash STREQUAL expected_hash)
        message(FATAL_ERROR "${step}: the archive's ${what} differs from ${expected}")
    endif()
endfunction()

# The command of step 7: the target package_examples, as CI builds it.
set(target_command "${CMAKE_COMMAND}" --build "${BUILD_DIR}" --target package_examples)
if(MULTI_CONFIG)
    list(APPEND target_command --config "${CONFIG}")
endif()

# Step 1.
set(command "${CPACK}" --config "${BUILD_DIR}/cmake/CPackExamplesConfig.cmake" -C "${CONFIG}"
    -B "${WORK_DIR}")
string(TOLOWER "${CONFIG}" label)
if(NOT label MATCHES "^(release|debug)$")
    set(refusal "an archive holds one configuration, Release or Debug")
    praenora_test_run(cpack "step 1: cpack" "${command}")
    string(REGEX REPLACE "[ \n]+" " " output "${cpack_OUT} ${cpack_ERR}")
    if(cpack_EXIT STREQUAL "0" OR NOT output MATCHES "${refusal}")
        praenora_test_fail("step 1: cpack" "expected a failure that says '${refusal}'"
            "${command}" "${cpack_EXIT}" "${cpack_OUT}" "${cpack_ERR}")
    endif()
    file(GLOB archives LIST_DIRECTORIES false "${WORK_DIR}/*.zip" "${WORK_DIR}/*.tar.xz")
    if(archives)
        message(FATAL_ERROR "step 1: cpack stopped, but wrote ${archives}")
    endif()
    message(STATUS "step 1: cpack -C '${CONFIG}' stops, writing no archive: ${refusal}")
    praenora_test_run(target "step 1: the target package_examples" "${target_command}")
    string(REGEX REPLACE "[ \n]+" " " output "${target_OUT} ${target_ERR}")
    if(target_EXIT STREQUAL "0" OR NOT output MATCHES "${refusal}")
        praenora_test_fail("step 1: the target package_examples"
            "expected a failure that says '${refusal}'" "${target_command}" "${target_EXIT}"
            "${target_OUT}" "${target_ERR}")
    endif()
    message(STATUS "step 1: the target package_examples stops too")
    return()
endif()
praenora_test_run(cpack "step 1: cpack" "${command}")
if(NOT cpack_EXIT STREQUAL "0")
    praenora_test_fail("step 1: cpack" "exit code ${cpack_EXIT}, expected 0" "${command}"
        "${cpack_EXIT}" "${cpack_OUT}" "${cpack_ERR}")
endif()
message(STATUS "step 1: cpack -C ${CONFIG} made the examples archive")

# Step 2.
if(CMAKE_HOST_WIN32)
    set(extension ".zip")
else()
    set(extension ".tar.xz")
endif()
file(GLOB archives LIST_DIRECTORIES false RELATIVE "${WORK_DIR}"
    "${WORK_DIR}/*.zip" "${WORK_DIR}/*.tar.xz")
list(LENGTH archives count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "step 2: ${WORK_DIR} holds ${count} archives (${archives}), expected one")
endif()
string(REPLACE "." "\\." pattern "^praenora-examples-${VERSION}-(linux|macos|windows)-")
string(REPLACE "." "\\." escaped_extension "${extension}")
string(APPEND pattern
    "(x86_64|arm64)-(appleclang|clang|gcc|msvc)[0-9]+-${label}${escaped_extension}$")
if(NOT archives MATCHES "${pattern}")
    message(FATAL_ERROR "step 2: the archive is named '${archives}', which does not match "
        "'${pattern}'")
endif()
string(LENGTH "${extension}" extension_length)
string(LENGTH "${archives}" archive_length)
math(EXPR name_length "${archive_length} - ${extension_length}")
string(SUBSTRING "${archives}" 0 ${name_length} name)
set(archive "${WORK_DIR}/${archives}")
if(NOT EXISTS "${archive}.sha256")
    message(FATAL_ERROR "step 2: ${archive}.sha256 is missing")
endif()
file(SHA256 "${archive}" hash)
file(READ "${archive}.sha256" checksum)
if(NOT checksum STREQUAL "${hash}  ${archives}\n")
    message(FATAL_ERROR "step 2: ${archive}.sha256 holds '${checksum}', expected "
        "'${hash}  ${archives}' and a line feed")
endif()
message(STATUS "step 2: ${archives}, and its .sha256 file: ${hash}")

# Step 3.
string(REGEX REPLACE "^praenora-examples-" "praenora-runtime-" top_name "${name}")
set(unpacked "${WORK_DIR}/u")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${unpacked}")
file(GLOB top LIST_DIRECTORIES true RELATIVE "${unpacked}" "${unpacked}/*")
if(NOT top STREQUAL top_name OR NOT IS_DIRECTORY "${unpacked}/${top_name}")
    message(FATAL_ERROR "step 3: the archive holds '${top}', expected the directory "
        "'${top_name}', the name of the runtime's archive")
endif()
set(root "${unpacked}/${top_name}")
message(STATUS "step 3: the archive holds one directory, ${top_name}, the name of the runtime's "
    "archive")

# Step 4.
set(examples "${WORK_DIR}/e")
_install("step 4" "${examples}" --component Examples)
_files("${examples}" expected)
set(excluded_paths "")
foreach(module IN LISTS EXCLUDED_MODULES)
    set(path "${LIBDIR}/praenora/modules/${module}")
    list(APPEND excluded_paths "${path}")
    string(REGEX REPLACE "([][+.*()^$?|])" "\\\\\\1" path_pattern "${path}")
    list(FILTER expected EXCLUDE REGEX "^${path_pattern}/")
endforeach()
_files("${root}" found)
if(NOT found STREQUAL expected)
    string(REPLACE ";" "\n  " found_lines "${found}")
    string(REPLACE ";" "\n  " expected_lines "${expected}")
    message(FATAL_ERROR "step 4: the archive's files differ from those of the component Examples."
        "\ninstalled (without ${excluded_paths}):\n  ${expected_lines}\narchived:\n  "
        "${found_lines}\n")
endif()
set(links 0)
foreach(file IN LISTS expected)
    _same("step 4" "${file}" "${examples}/${file}" "${root}/${file}")
    if(IS_SYMLINK "${examples}/${file}")
        math(EXPR links "${links} + 1")
    endif()
endforeach()
set(modules example-estimator example-predictor)
set(workflow_files README.md workflow.yaml data/observations.csv)
if(PYTHON_ENVIRONMENT)
    list(APPEND modules example-predictor-python)
    list(APPEND workflow_files workflow-python.yaml)
endif()
foreach(module IN LISTS modules)
    set(manifest "${LIBDIR}/praenora/modules/${module}/${module}.pmm.json")
    if(NOT manifest IN_LIST found)
        message(FATAL_ERROR "step 4: the archive holds no ${manifest}")
    endif()
endforeach()
set(workflow "${DATADIR}/praenora/examples/workflows/estimate-predict")
foreach(file IN LISTS workflow_files)
    if(NOT "${workflow}/${file}" IN_LIST found)
        message(FATAL_ERROR "step 4: the archive holds no ${workflow}/${file}")
    endif()
    if(file STREQUAL "README.md")
        praenora_test_check_example_readme("step 4" "${root}/${workflow}/${file}" "${SOURCE_DIR}"
            "${DOCUMENTATION_URL}")
        continue()
    endif()
    _same("step 4" "${workflow}/${file}"
        "${SOURCE_DIR}/examples/workflows/estimate-predict/${file}" "${root}/${workflow}/${file}")
endforeach()
if(NOT PYTHON_ENVIRONMENT AND "${workflow}/workflow-python.yaml" IN_LIST found)
    message(FATAL_ERROR "step 4: the archive holds ${workflow}/workflow-python.yaml, whose module "
        "a build without the Python environment does not build")
endif()
list(LENGTH found file_count)
list(JOIN modules ", " listed_modules)
message(STATUS "step 4: the archive holds the ${file_count} files of the component Examples, "
    "without ${excluded_paths}, byte for byte (${links} of them symbolic links): the modules "
    "${listed_modules}, and the example workflow in ${workflow}")

# Step 5.
foreach(path IN LISTS excluded_paths)
    if(EXISTS "${root}/${path}")
        message(FATAL_ERROR "step 5: the archive holds ${path}, which it must leave out")
    endif()
endforeach()
if(PYTHON_ENVIRONMENT)
    set(excluded_module "${LIBDIR}/praenora/modules/circle-biogears-python")
    if(NOT EXISTS "${examples}/${excluded_module}/circle-biogears-python.pmm.json")
        message(FATAL_ERROR "step 5: the component Examples holds no ${excluded_module}, which a "
            "build with the Python environment installs")
    endif()
    message(STATUS "step 5: the archive leaves out ${excluded_paths}; the component Examples "
        "holds circle-biogears-python")
else()
    message(STATUS "step 5: the archive leaves out ${excluded_paths}")
endif()

# Step 6.
set(prefix "${WORK_DIR}/i")
_install("step 6" "${prefix}")
set(licenses "${DATADIR}/praenora/licenses")
string(REGEX REPLACE "([][+.*()^$?|])" "\\\\\\1" licenses_pattern "${licenses}")
_files("${prefix}" installed)
set(installed_licenses ${installed})
list(FILTER installed_licenses INCLUDE REGEX "^${licenses_pattern}/")
list(FILTER installed_licenses EXCLUDE REGEX "^${licenses_pattern}/python-environment/")
set(archived_licenses ${found})
list(FILTER archived_licenses INCLUDE REGEX "^${licenses_pattern}/")
if(NOT archived_licenses STREQUAL installed_licenses)
    string(REPLACE ";" "\n  " installed_lines "${installed_licenses}")
    string(REPLACE ";" "\n  " archived_lines "${archived_licenses}")
    message(FATAL_ERROR "step 6: the archive's license files differ from a default "
        "installation's (without ${licenses}/python-environment/).\ninstalled:\n  "
        "${installed_lines}\narchived:\n  ${archived_lines}\n")
endif()
foreach(pair IN ITEMS "praenora-runtime/LICENSE|LICENSE" "ode-uq-spec/LICENSE|spec/ode-uq/LICENSE")
    string(REPLACE "|" ";" pair "${pair}")
    list(GET pair 0 archived)
    list(GET pair 1 source)
    if(NOT "${licenses}/${archived}" IN_LIST archived_licenses)
        message(FATAL_ERROR "step 6: the archive holds no ${licenses}/${archived}")
    endif()
    _same("step 6" "${licenses}/${archived}" "${SOURCE_DIR}/${source}"
        "${root}/${licenses}/${archived}")
endforeach()
set(shared 0)
foreach(file IN LISTS found)
    if(EXISTS "${prefix}/${file}" OR IS_SYMLINK "${prefix}/${file}")
        _same("step 6" "${file}" "${prefix}/${file}" "${root}/${file}")
        math(EXPR shared "${shared} + 1")
    endif()
endforeach()
list(LENGTH archived_licenses license_count)
message(STATUS "step 6: the archive's ${license_count} license files are a default "
    "installation's, and each of the ${shared} files it shares with that installation has its "
    "bytes")

# Step 7.
set(target_dir "${BUILD_DIR}/package-examples")
file(REMOVE "${target_dir}/${archives}" "${target_dir}/${archives}.sha256")
praenora_test_run(target "step 7: the target package_examples" "${target_command}")
if(NOT target_EXIT STREQUAL "0")
    praenora_test_fail("step 7: the target package_examples" "exit code ${target_EXIT}, expected 0"
        "${target_command}" "${target_EXIT}" "${target_OUT}" "${target_ERR}")
endif()
set(target_archive "${target_dir}/${archives}")
if(NOT EXISTS "${target_archive}" OR NOT EXISTS "${target_archive}.sha256")
    file(GLOB written LIST_DIRECTORIES false RELATIVE "${target_dir}" "${target_dir}/*")
    message(FATAL_ERROR "step 7: the target package_examples wrote no ${archives} with its "
        ".sha256 file into ${target_dir}, which holds: ${written}")
endif()
file(SHA256 "${target_archive}" target_hash)
file(READ "${target_archive}.sha256" target_checksum)
if(NOT target_checksum STREQUAL "${target_hash}  ${archives}\n")
    message(FATAL_ERROR "step 7: ${target_archive}.sha256 holds '${target_checksum}', expected "
        "'${target_hash}  ${archives}' and a line feed")
endif()
set(target_unpacked "${WORK_DIR}/t")
file(ARCHIVE_EXTRACT INPUT "${target_archive}" DESTINATION "${target_unpacked}")
file(GLOB target_top LIST_DIRECTORIES true RELATIVE "${target_unpacked}" "${target_unpacked}/*")
if(NOT target_top STREQUAL top_name)
    message(FATAL_ERROR "step 7: the target's archive holds '${target_top}', expected the "
        "directory '${top_name}'")
endif()
_files("${target_unpacked}/${top_name}" target_found)
if(NOT target_found STREQUAL found)
    string(REPLACE ";" "\n  " target_lines "${target_found}")
    string(REPLACE ";" "\n  " found_lines "${found}")
    message(FATAL_ERROR "step 7: the target's archive holds other files than step 2's.\n"
        "step 2:\n  ${found_lines}\ntarget:\n  ${target_lines}\n")
endif()
foreach(file IN LISTS found)
    _same("step 7" "${file}" "${root}/${file}" "${target_unpacked}/${top_name}/${file}")
endforeach()
message(STATUS "step 7: the target package_examples wrote ${target_archive} and its .sha256 file "
    "(${target_hash}), with the ${file_count} files of step 2's archive, byte for byte")

foreach(scratch IN ITEMS e i u t _CPack_Packages)
    file(REMOVE_RECURSE "${WORK_DIR}/${scratch}")
endforeach()
message(STATUS "the test passed: the installations, the unpacked archives and cpack's staging are "
    "removed from ${WORK_DIR}; ${archives} and its .sha256 file are kept, and so is the target's "
    "in ${target_dir} (a failing run keeps everything)")
