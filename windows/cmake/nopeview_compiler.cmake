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
