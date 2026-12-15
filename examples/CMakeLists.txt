# The examples: two C++ modules and the workflow that connects them
# (examples/workflows/estimate-predict). The modules are built with praenora_add_module(), the way
# an external module project builds its modules, into ${PRAENORA_EXAMPLE_MODULES_DIR}/<name>/
# (the library, its manifest and its test vectors). Besides the module SDK they use nlohmann/json.
# They are compiled with -ffp-contract=off on GCC and Clang, so no multiply and add are fused into
# one rounding, which narrows the differences between platforms. With
# PRAENORA_WITH_PYTHON_ENVIRONMENT two Python modules are built the same way with
# praenora_add_python_module(): example-predictor-python (the predictor in Python; the workflow's
# variant workflow-python.yaml binds the predict step to it) and circle-biogears-python (a wrapper
# around a locally installed BioGears 8.2.0 binary).

# praenora_example_modules builds every example module; the integration tests depend on it.
add_custom_target(praenora_example_modules)

# praenora_example_install(<name> <variable>): sets <variable> to the praenora_add_module()
# arguments that install example module <name>, or to nothing in a build without install rules.
# The helper then installs the library, its manifest and its test vectors into the installation's
# module directory, ${CMAKE_INSTALL_LIBDIR}/praenora/modules/<name>, in the install component
# Examples. A default installation includes them only with PRAENORA_INSTALL_EXAMPLES; without it,
# cmake --install <build> --component Examples installs them.
function(praenora_example_install name variable)
    set(arguments "")
    if(PRAENORA_INSTALL_RULES)
        set(arguments INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/praenora/modules/${name}"
            INSTALL_COMPONENT Examples)
        if(NOT PRAENORA_INSTALL_EXAMPLES)
            list(APPEND arguments INSTALL_EXCLUDE_FROM_ALL)
        endif()
    endif()
    set(${variable} "${arguments}" PARENT_SCOPE)
endfunction()

# praenora_example_module(<target>): the settings every example module shares.
function(praenora_example_module target)
    praenora_target_warnings(${target})
    if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    add_dependencies(praenora_example_modules ${target})
endfunction()

add_subdirectory(modules/estimator)
add_subdirectory(modules/predictor)
if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
    add_subdirectory(modules/predictor-python)
    add_subdirectory(modules/biogears-python)
endif()

# The example workflow, in the install component Examples with the example modules, into
# ${CMAKE_INSTALL_DATADIR}/praenora/examples/workflows/estimate-predict/: its README, workflow.yaml
# and data/observations.csv, and workflow-python.yaml with PRAENORA_WITH_PYTHON_ENVIRONMENT, which
# builds its module. The installation's tool finds the example modules in its module directory,
# so it runs the installed workflow without a module path. The component also holds the license
# files (cmake/PraenoraInstall.cmake); the examples archive is made of it (the target
# package_examples, cmake/PraenoraPackage.cmake).
#
# The installed README is a copy that the configuration writes into the build tree, in which each
# link to the source tree's documentation, "](../../../docs/", names PRAENORA_DOCUMENTATION_BASE_URL
# instead (PRAENORA_DOCUMENTATION_URL or its default, cmake/PraenoraOptions.cmake), since an
# installation holds no docs/; its other bytes are the source's, line feeds included. A change of
# the source README configures the tree again.
if(PRAENORA_INSTALL_RULES)
    set(_praenora_workflow_source "${CMAKE_CURRENT_SOURCE_DIR}/workflows/estimate-predict")
    set(_praenora_workflow_destination
        "${CMAKE_INSTALL_DATADIR}/praenora/examples/workflows/estimate-predict")
    set(_praenora_readme_source "${_praenora_workflow_source}/README.md")
    set(_praenora_readme "${CMAKE_CURRENT_BINARY_DIR}/workflows/estimate-predict/README.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_praenora_readme_source}")
    file(READ "${_praenora_readme_source}" _praenora_readme_text)
    string(REPLACE "](../../../docs/" "](${PRAENORA_DOCUMENTATION_BASE_URL}/" _praenora_readme_text
        "${_praenora_readme_text}")
    # file(CONFIGURE) ends the file with a line feed of its own, and substitutes the variable's
    # value without reading @ or ${} in it.
    string(REGEX REPLACE "\n$" "" _praenora_readme_text "${_praenora_readme_text}")
    file(CONFIGURE OUTPUT "${_praenora_readme}" CONTENT "@_praenora_readme_text@" @ONLY
        NEWLINE_STYLE UNIX)
    set(_praenora_workflow_files workflow.yaml)
    if(PRAENORA_WITH_PYTHON_ENVIRONMENT)
        list(APPEND _praenora_workflow_files workflow-python.yaml)
    endif()
    list(TRANSFORM _praenora_workflow_files PREPEND "${_praenora_workflow_source}/")
    list(APPEND _praenora_workflow_files "${_praenora_readme}")
    set(_praenora_workflow_component COMPONENT Examples)
    if(NOT PRAENORA_INSTALL_EXAMPLES)
        list(APPEND _praenora_workflow_component EXCLUDE_FROM_ALL)
    endif()
    install(FILES ${_praenora_workflow_files}
        DESTINATION "${_praenora_workflow_destination}" ${_praenora_workflow_component})
    install(FILES "${_praenora_workflow_source}/data/observations.csv"
        DESTINATION "${_praenora_workflow_destination}/data" ${_praenora_workflow_component})
endif()
