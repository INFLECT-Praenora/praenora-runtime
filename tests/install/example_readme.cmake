# What the install tests share about the installed README of the example workflow
# (examples/CMakeLists.txt): the configuration writes it from the source README with each link to
# the source tree's documentation, "](../../../docs/", naming PRAENORA_DOCUMENTATION_BASE_URL
# instead (PRAENORA_DOCUMENTATION_URL or its default), since an installation holds no docs/.
# Included by run_install_test.cmake and check_examples_package.cmake. It fetches nothing: a link
# is checked against the source tree.

# praenora_test_check_example_readme(<step> <installed> <source dir> <url>): fails, naming <step>,
# unless the file <installed> is <source dir>/examples/workflows/estimate-predict/README.md with
# every "](../../../docs/" replaced by "](<url>/" (<url> without its trailing slashes) and nothing
# else changed, byte for byte; unless it holds no link "](../" any more; and unless each link to
# <url> names a file of <source dir>/docs/ (the part before any #), as many links as the source
# has to its documentation, at least one.
function(praenora_test_check_example_readme step installed source_dir url)
    string(REGEX REPLACE "/+$" "" url "${url}")
    if(url STREQUAL "")
        message(FATAL_ERROR
            "${step}: no documentation URL (PRAENORA_DOCUMENTATION_BASE_URL) was given")
    endif()
    set(source "${source_dir}/examples/workflows/estimate-predict/README.md")
    if(NOT EXISTS "${installed}" OR IS_DIRECTORY "${installed}")
        message(FATAL_ERROR "${step}: the example workflow's README.md is missing: ${installed}")
    endif()
    file(READ "${source}" source_text)
    string(REPLACE "](../../../docs/" "](${url}/" expected "${source_text}")
    file(READ "${installed}" found)
    if(NOT found STREQUAL expected)
        message(FATAL_ERROR "${step}: ${installed} is not ${source} with each \"](../../../docs/\" "
            "replaced by \"](${url}/\"")
    endif()
    string(FIND "${found}" "](../" relative)
    if(NOT relative EQUAL -1)
        message(FATAL_ERROR "${step}: ${installed} still holds a relative link \"](../\"")
    endif()
    # The matches begin at the link's "(", not at its "]": a "]" in an element would make CMake's
    # list functions join it with the next one.
    string(REGEX MATCHALL "\\(\\.\\./\\.\\./\\.\\./docs/" source_links "${source_text}")
    list(LENGTH source_links expected_count)
    string(REGEX REPLACE "([][+.*()^$?|\\\\])" "\\\\\\1" url_pattern "${url}")
    string(REGEX MATCHALL "\\(${url_pattern}/[^)#]*" links "${found}")
    list(LENGTH links count)
    if(count EQUAL 0 OR NOT count EQUAL expected_count)
        message(FATAL_ERROR "${step}: ${installed} holds ${count} links to ${url}, expected "
            "${expected_count}, as many as ${source} has to ../../../docs/, and at least one")
    endif()
    string(LENGTH "(${url}/" prefix_length)
    set(names "")
    foreach(link IN LISTS links)
        string(SUBSTRING "${link}" ${prefix_length} -1 name)
        if(name STREQUAL "" OR NOT EXISTS "${source_dir}/docs/${name}"
           OR IS_DIRECTORY "${source_dir}/docs/${name}")
            message(FATAL_ERROR "${step}: ${installed} links to ${url}/${name}, but "
                "${source_dir}/docs/ has no file '${name}'")
        endif()
        list(APPEND names "${name}")
    endforeach()
    list(REMOVE_DUPLICATES names)
    list(JOIN names ", " names)
    message(STATUS "${step}: the installed README.md is the source's with its ${count} links to "
        "the documentation naming ${url}/ (${names}, each a file of the source tree's docs/)")
endfunction()
