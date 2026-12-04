# GoogleTest acquisition for the NopeView test suite.
#
# The suite links the prebuilt drop vendored under third_party/google_test, as
# decided for every third-party library: headers, x64 archives for both
# configurations, license and version. Configuration never touches the network.

include_guard(GLOBAL)

set(NOPEVIEW_GTEST_ROOT "${NOPEVIEW_ROOT}/third_party/google_test")
set(NOPEVIEW_GTEST_VERSION "1.17.0")

function(nopeview_acquire_gtest)
    if(TARGET nopeview::gtest_main)
        return()
    endif()

    set(include_dir "${NOPEVIEW_GTEST_ROOT}/include")
    set(debug_dir "${NOPEVIEW_GTEST_ROOT}/lib/x64/debug")
    set(release_dir "${NOPEVIEW_GTEST_ROOT}/lib/x64/release")

    foreach(required IN ITEMS
        "${include_dir}/gtest/gtest.h"
        "${debug_dir}/gtest.lib"
        "${debug_dir}/gtest_main.lib"
        "${release_dir}/gtest.lib"
        "${release_dir}/gtest_main.lib")
        if(NOT EXISTS "${required}")
            message(FATAL_ERROR
                "Vendored GoogleTest ${NOPEVIEW_GTEST_VERSION} is incomplete, missing: ${required}")
        endif()
    endforeach()

    add_library(nopeview_google_test STATIC IMPORTED GLOBAL)
    set_target_properties(nopeview_google_test PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${debug_dir}/gtest.lib"
        IMPORTED_LOCATION_RELEASE "${release_dir}/gtest.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${include_dir}"
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${include_dir}"
    )

    add_library(nopeview_google_test_main STATIC IMPORTED GLOBAL)
    set_target_properties(nopeview_google_test_main PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${debug_dir}/gtest_main.lib"
        IMPORTED_LOCATION_RELEASE "${release_dir}/gtest_main.lib"
        INTERFACE_LINK_LIBRARIES nopeview_google_test
    )

    add_library(nopeview::gtest ALIAS nopeview_google_test)
    add_library(nopeview::gtest_main ALIAS nopeview_google_test_main)

    message(STATUS "GoogleTest: vendored ${NOPEVIEW_GTEST_VERSION} at ${NOPEVIEW_GTEST_ROOT}")
endfunction()
