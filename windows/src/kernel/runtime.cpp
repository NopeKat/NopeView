#include "kernel_internal.h"
#include "log.h"

#include <windows.h>

#include <new>
#include <string>

namespace
{

    /* The public handle type, defined in kernel_internal.h. */
    using RuntimeHandle = nopeview_runtime;

    /* %APPDATA%\NopeView\logs, empty when the environment provides no APPDATA. */
    std::wstring DefaultLogDirectory()
    {
        constexpr DWORD kBufferLength = 1024;
        wchar_t buffer[kBufferLength] = {};
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, kBufferLength);
        if (length == 0 || length >= kBufferLength)
        {
            return {};
        }

        return std::wstring(buffer, length) + L"\\NopeView\\logs";
    }

    /* Returns true when the handle points at a live runtime created by this module. */
    bool IsLiveRuntime(const nopeview_runtime_t runtime)
    {
        return runtime != nullptr && runtime->magic == nopeview::kernel::kRuntimeMagic;
    }

    nopeview_result_t RejectRuntime(const wchar_t* function)
    {
        nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT, function);
        return NOPEVIEW_ERR_INVALID_ARGUMENT;
    }

} // namespace

extern "C"
{
    nopeview_result_t NOPEVIEW_CALL nopeview_runtime_create(nopeview_runtime_t* out_runtime)
    {
        if (out_runtime == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_runtime_create: out_runtime is null");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_runtime = nullptr;

        RuntimeHandle* runtime = new (std::nothrow) RuntimeHandle();
        if (runtime == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_OUT_OF_MEMORY, L"nopeview_runtime_create: allocation failed");
            return NOPEVIEW_ERR_OUT_OF_MEMORY;
        }

        nopeview::kernel::log::Options log_options;
        log_options.directory = DefaultLogDirectory();
        if (nopeview::kernel::log::Initialize(log_options))
        {
            nopeview::kernel::log::InstallCrashRecorder();
            nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "runtime.create");
        }

        *out_runtime = runtime;
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_runtime_destroy(nopeview_runtime_t runtime)
    {
        if (runtime == nullptr)
        {
            return NOPEVIEW_OK;
        }

        if (!IsLiveRuntime(runtime))
        {
            return RejectRuntime(L"nopeview_runtime_destroy: handle is not a live runtime");
        }

        runtime->magic = 0;
        delete runtime;

        nopeview::kernel::log::Write(nopeview::kernel::log::Level::kInfo, "runtime.destroy");
        nopeview::kernel::log::UninstallCrashRecorder();
        nopeview::kernel::log::Shutdown();

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_get_version(nopeview_version_info_t* out_version)
    {
        if (out_version == nullptr || out_version->struct_size < sizeof(nopeview_version_info_t))
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_get_version: out_version is null or struct_size is too small");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        out_version->struct_size = sizeof(nopeview_version_info_t);
        out_version->struct_version = NOPEVIEW_VERSION_INFO_STRUCT_VERSION;
        out_version->major = static_cast<uint32_t>(NOPEVIEW_VERSION_MAJOR);
        out_version->minor = static_cast<uint32_t>(NOPEVIEW_VERSION_MINOR);
        out_version->patch = static_cast<uint32_t>(NOPEVIEW_VERSION_PATCH);
        out_version->tweak = static_cast<uint32_t>(NOPEVIEW_VERSION_TWEAK);
        out_version->abi_version = static_cast<uint32_t>(NOPEVIEW_ABI_VERSION);
        out_version->reserved0 = 0;

        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_get_abi_version(uint32_t* out_abi_version)
    {
        if (out_abi_version == nullptr)
        {
            nopeview::kernel::RecordError(NOPEVIEW_ERR_INVALID_ARGUMENT,
                                          L"nopeview_get_abi_version: out_abi_version is null");
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        *out_abi_version = static_cast<uint32_t>(NOPEVIEW_ABI_VERSION);
        nopeview::kernel::ResetError();
        return NOPEVIEW_OK;
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_get_error(wchar_t* buffer, size_t capacity)
    {
        return nopeview::kernel::CopyLastError(buffer, capacity);
    }

    nopeview_result_t NOPEVIEW_CALL nopeview_get_last_error_code(void)
    {
        return nopeview::kernel::LastErrorCode();
    }

} // extern "C"
