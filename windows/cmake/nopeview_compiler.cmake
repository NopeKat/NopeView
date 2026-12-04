# Compiler settings for NopeView-owned code only.
#
# Third-party sources and headers must never inherit these flags: vendored
# libraries are compiled by their own build and consumed through SYSTEM includes.

include_guard(GLOBAL)

# Applies the project warning level to one of our own targets.
function(nopeview_apply_own_warnings target)
    if(NOT MSVC)
        return()
    endif()

    target_compile_options(${target} PRIVATE
        /W4
        /permissive-
        /Zc:__cplusplus
        /utf-8
    )

    if(NOPEVIEW_WARNINGS_AS_ERRORS)
        target_compile_options(${target} PRIVATE /WX)
    endif()

    # Static CRT: Debug links /MTd, everything else /MT, so the portable build needs
    # no VC redistributable and the vendored third-party archives match.
    # The property form is used instead of raw /MT flags: adding them next to the
    # /MD that CMake emits by default produces warning D9025, which /WX rejects.
    set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endfunction()

# Marks the include directories of third-party targets as external, so /W4 /WX
# never fires on vendored headers.
function(nopeview_isolate_third_party_headers target)
    foreach(dependency IN LISTS ARGN)
        if(NOT TARGET ${dependency})
            continue()
        endif()

        get_target_property(includes ${dependency} INTERFACE_INCLUDE_DIRECTORIES)
        if(includes)
            target_include_directories(${target} SYSTEM PRIVATE ${includes})
        endif()
    endforeach()
endfunction()
