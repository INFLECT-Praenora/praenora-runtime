# circle-biogears-python: capability circle.physiology-simulate@0.1.0, a Python module wrapping a
# locally installed official BioGears 8.2.0 binary (no BioGears C++ engine code is bundled here).
# Built with praenora_add_python_module(), only with PRAENORA_WITH_PYTHON_ENVIRONMENT, which builds
# the provider python that runs it (examples/CMakeLists.txt); installed with the component Examples,
# as the other example modules are. The unit tests of its class and runner, test_biogears_python.py
# (praenora.sdk's test kit, no runtime and no BioGears installation required), are not among its
# sources: the test python.example_biogears runs them (tests/python_sdk/CMakeLists.txt).
praenora_example_install(circle-biogears-python _praenora_install)
praenora_add_python_module(circle_biogears_python
    NAME circle-biogears-python
    VERSION 0.1.0
    CAPABILITIES circle.physiology-simulate@0.1.0
    CLASS praenora_biogears.module:BioGearsSimulator
    PYTHON_SOURCES praenora_biogears
    MANIFEST_TEMPLATE circle-biogears-python.pmm.json.in
    SELF_TEST
    OUTPUT_DIRECTORY "${PRAENORA_EXAMPLE_MODULES_DIR}/circle-biogears-python"
    ${_praenora_install})
praenora_example_module(circle_biogears_python)
