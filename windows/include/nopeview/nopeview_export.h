#ifndef NOPEVIEW_NOPEVIEW_EXPORT_H
#define NOPEVIEW_NOPEVIEW_EXPORT_H

/*
 * Export and linkage macros shared by every public NopeView header.
 *
 * NOPEVIEW_API expands to dllexport while a NopeView DLL is being built and to
 * dllimport for every consumer, so callers must not define NOPEVIEW_BUILD_SHARED
 * themselves.
 */

#if defined(_WIN32)
#if defined(NOPEVIEW_BUILD_SHARED)
#define NOPEVIEW_API __declspec(dllexport)
#else
#define NOPEVIEW_API __declspec(dllimport)
#endif
/* Calling convention frozen at __stdcall (ignored on x64, kept for 32-bit). */
#define NOPEVIEW_CALL __stdcall
#else
#define NOPEVIEW_API
#define NOPEVIEW_CALL
#endif

#ifdef __cplusplus
#define NOPEVIEW_EXTERN_C_BEGIN                                                                                        \
    extern "C"                                                                                                         \
    {
#define NOPEVIEW_EXTERN_C_END }
#else
#define NOPEVIEW_EXTERN_C_BEGIN
#define NOPEVIEW_EXTERN_C_END
#endif

#endif /* NOPEVIEW_NOPEVIEW_EXPORT_H */
