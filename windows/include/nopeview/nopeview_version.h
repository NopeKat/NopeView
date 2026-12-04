#ifndef NOPEVIEW_NOPEVIEW_VERSION_H
#define NOPEVIEW_NOPEVIEW_VERSION_H

/*
 * Version macros for the NopeView ABI surface.
 *
 * NOPEVIEW_VERSION_* is the product version and starts at 0.0.0.0.
 * NOPEVIEW_ABI_VERSION is the coarse interface version: it changes only when the
 * exported functions, handles or structures break compatibility.
 *
 * Keep the four numeric macros in sync with project() in windows/CMakeLists.txt.
 * The string form is written out literally because a preprocessor built one does
 * not survive the formatter; abi_smoke_test.cpp fails when it drifts.
 */

#define NOPEVIEW_VERSION_MAJOR 0
#define NOPEVIEW_VERSION_MINOR 0
#define NOPEVIEW_VERSION_PATCH 0
#define NOPEVIEW_VERSION_TWEAK 0

#define NOPEVIEW_ABI_VERSION 0

/* Structure layout version carried by nopeview_version_info_t::struct_version. */
#define NOPEVIEW_VERSION_INFO_STRUCT_VERSION 1u

#define NOPEVIEW_VERSION_STRING "0.0.0.0"
#define NOPEVIEW_VERSION_STRING_W L"0.0.0.0"

#endif /* NOPEVIEW_NOPEVIEW_VERSION_H */
