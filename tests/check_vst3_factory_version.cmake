# Checks that a built VST3 binary carries the plugin VERSION string, which the
# VST3 factory reports to hosts through PULP_PLUGIN_VERSION.
# Usage: cmake -DBINARY=<vst3 executable> -DEXPECTED=<version> -P check_vst3_factory_version.cmake
if(NOT BINARY OR NOT EXPECTED)
    message(FATAL_ERROR "BINARY and EXPECTED are required")
endif()
if(NOT EXISTS "${BINARY}")
    message(FATAL_ERROR "VST3 binary not found: ${BINARY}")
endif()
string(REPLACE "." "\\." _expected_re "${EXPECTED}")
file(STRINGS "${BINARY}" _found REGEX "^${_expected_re}$")
if(NOT _found)
    file(STRINGS "${BINARY}" _versions REGEX "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    list(REMOVE_DUPLICATES _versions)
    message(FATAL_ERROR
        "${BINARY} does not carry version ${EXPECTED}; "
        "version-like strings present: ${_versions}")
endif()
message(STATUS "${BINARY} carries version ${EXPECTED}")
