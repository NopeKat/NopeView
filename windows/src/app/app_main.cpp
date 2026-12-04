#include <windows.h>

#include <shellapi.h>

#include <cstdio>
#include <cwchar>
#include <iterator>

#include "nopeview/nopeview.h"
#include "ui_shell.h"

/*
 * P0 host: process entry point, minimal command line handling and lifecycle.
 * The full CLI (subcommands, argument validation) is scheduled for P3.
 */

namespace
{

    void AttachParentConsole()
    {
        if (AttachConsole(ATTACH_PARENT_PROCESS) == FALSE)
        {
            return;
        }

        FILE* stream = nullptr;
        if (freopen_s(&stream, "CONOUT$", "w", stdout) != 0)
        {
            return;
        }

        freopen_s(&stream, "CONOUT$", "w", stderr);
    }

    void PrintVersion()
    {
        nopeview_version_info_t info{};
        info.struct_size = sizeof(info);
        info.struct_version = NOPEVIEW_VERSION_INFO_STRUCT_VERSION;

        if (nopeview_get_version(&info) != NOPEVIEW_OK)
        {
            return;
        }

        std::fprintf(stdout, "NopeView %u.%u.%u.%u (abi %u)\n", info.major, info.minor, info.patch, info.tweak,
                     info.abi_version);
        std::fflush(stdout);
    }

    void PrintUsage()
    {
        std::fprintf(stdout, "NopeView %ls\n\n", NOPEVIEW_VERSION_STRING_W);
        std::fprintf(stdout, "Usage: nopeview [options]\n\n");
        std::fprintf(stdout, "Options:\n");
        std::fprintf(stdout, "  --help, -h    Show this help text.\n");
        std::fprintf(stdout, "  --version     Show the product and ABI version.\n");
        std::fprintf(stdout, "\nWithout options the main window opens.\n");
        std::fflush(stdout);
    }

    int RunMainWindow(HINSTANCE instance, int show_command)
    {
        nopeview_runtime_t runtime = nullptr;
        if (nopeview_runtime_create(&runtime) != NOPEVIEW_OK)
        {
            wchar_t message[512] = {};
            nopeview_get_error(message, std::size(message));
            MessageBoxW(nullptr, message, L"NopeView", MB_OK | MB_ICONERROR);
            return 1;
        }

        const int exit_code = nopeview_ui_run(instance, show_command);
        nopeview_runtime_destroy(runtime);
        return exit_code;
    }

    enum class LaunchMode
    {
        kMainWindow,
        kPrintVersion,
        kPrintUsage
    };

    LaunchMode ParseCommandLine()
    {
        LaunchMode mode = LaunchMode::kMainWindow;

        int argument_count = 0;
        LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
        if (arguments == nullptr)
        {
            return mode;
        }

        for (int index = 1; index < argument_count; ++index)
        {
            const wchar_t* argument = arguments[index];
            if (std::wcscmp(argument, L"--version") == 0)
            {
                mode = LaunchMode::kPrintVersion;
            }
            else if (std::wcscmp(argument, L"--help") == 0 || std::wcscmp(argument, L"-h") == 0)
            {
                mode = LaunchMode::kPrintUsage;
            }
        }

        LocalFree(arguments);
        return mode;
    }

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command)
{
    switch (ParseCommandLine())
    {
        case LaunchMode::kPrintVersion:
            AttachParentConsole();
            PrintVersion();
            return 0;
        case LaunchMode::kPrintUsage:
            AttachParentConsole();
            PrintUsage();
            return 0;
        case LaunchMode::kMainWindow:
            break;
    }

    return RunMainWindow(instance, show_command);
}
