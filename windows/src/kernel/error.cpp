#include "kernel_internal.h"
#include "log.h"

#include <cwchar>
#include <utility>

namespace nopeview::kernel
{
    namespace
    {

        thread_local nopeview_result_t g_last_error_code = NOPEVIEW_OK;
        thread_local std::wstring g_last_error_message;

    } // namespace

    void RecordError(nopeview_result_t code, const wchar_t* message)
    {
        g_last_error_code = code;
        g_last_error_message = (message != nullptr) ? message : L"";

        log::Fields fields;
        fields.Integer("result", static_cast<std::int64_t>(code));
        fields.WideString("message", g_last_error_message.c_str());
        log::Write(log::Level::kError, "error.record", fields);
    }

    void RecordError(nopeview_result_t code, std::wstring message)
    {
        g_last_error_code = code;
        g_last_error_message = std::move(message);

        log::Fields fields;
        fields.Integer("result", static_cast<std::int64_t>(code));
        fields.WideString("message", g_last_error_message.c_str());
        log::Write(log::Level::kError, "error.record", fields);
    }

    void ResetError()
    {
        g_last_error_code = NOPEVIEW_OK;
        g_last_error_message.clear();
    }

    nopeview_result_t LastErrorCode()
    {
        return g_last_error_code;
    }

    const std::wstring& LastErrorMessage()
    {
        return g_last_error_message;
    }

    nopeview_result_t CopyLastError(wchar_t* buffer, std::size_t capacity)
    {
        if (buffer == nullptr || capacity == 0)
        {
            return NOPEVIEW_ERR_INVALID_ARGUMENT;
        }

        if (g_last_error_message.size() + 1 > capacity)
        {
            buffer[0] = L'\0';
            return NOPEVIEW_ERR_BUFFER_TOO_SMALL;
        }

        std::wmemcpy(buffer, g_last_error_message.c_str(), g_last_error_message.size() + 1);
        return NOPEVIEW_OK;
    }

} // namespace nopeview::kernel
