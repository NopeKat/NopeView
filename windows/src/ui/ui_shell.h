#ifndef NOPEVIEW_UI_SHELL_H
#define NOPEVIEW_UI_SHELL_H

/*
 * Private entry point of nopeview_ui.dll, used only by nopeview.exe.
 * This is not part of the public C ABI.
 */

#if defined(_WIN32)
#if defined(NOPEVIEW_UI_BUILD_SHARED)
#define NOPEVIEW_UI_API __declspec(dllexport)
#else
#define NOPEVIEW_UI_API __declspec(dllimport)
#endif
#else
#define NOPEVIEW_UI_API
#endif

#ifdef __cplusplus
#define NOPEVIEW_UI_EXTERN_C_BEGIN                                                                                     \
    extern "C"                                                                                                         \
    {
#define NOPEVIEW_UI_EXTERN_C_END }
#else
#define NOPEVIEW_UI_EXTERN_C_BEGIN
#define NOPEVIEW_UI_EXTERN_C_END
#endif

NOPEVIEW_UI_EXTERN_C_BEGIN

/*
 * Creates the main window and runs the message loop until the window closes.
 * Blocks the calling thread and returns the process exit code.
 * instance is the HINSTANCE of the executable, show_command is the nCmdShow value.
 */
NOPEVIEW_UI_API int nopeview_ui_run(void* instance, int show_command);

NOPEVIEW_UI_EXTERN_C_END

#endif /* NOPEVIEW_UI_SHELL_H */
