# SPDX-License-Identifier: Apache-2.0
# Loaded only by scripts/coverage.py via CMAKE_PROJECT_Choralim_INCLUDE.
# Instrument test translation units too, so inline product headers used by
# tests contribute counts. Leave JUCE modules and generated code alone.
function(choralim_instrument_sources dir)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        get_target_property(sources "${target}" SOURCES)
        foreach(src IN LISTS sources)
            if(src MATCHES "\\.(c|cc|cpp|cxx|m|mm)$")
                cmake_path(ABSOLUTE_PATH src BASE_DIRECTORY "${dir}" NORMALIZE)
                file(RELATIVE_PATH path "${PROJECT_SOURCE_DIR}" "${src}")
                if(path MATCHES "^(app|core|plugin|host|tests)/")
                    set_property(SOURCE "${src}" DIRECTORY "${dir}" APPEND PROPERTY
                        COMPILE_OPTIONS -O1 -fprofile-instr-generate -fcoverage-mapping)
                endif()
            endif()
        endforeach()
    endforeach()

    get_property(children DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(child IN LISTS children)
        file(RELATIVE_PATH path "${PROJECT_SOURCE_DIR}" "${child}")
        if(path MATCHES "^(app|core|plugin|host|tests)(/|$)")
            choralim_instrument_sources("${child}")
        endif()
    endforeach()
endfunction()

add_link_options(-fprofile-instr-generate)
cmake_language(DEFER CALL choralim_instrument_sources "${PROJECT_SOURCE_DIR}")
