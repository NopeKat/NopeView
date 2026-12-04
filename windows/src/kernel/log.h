#ifndef NOPEVIEW_KERNEL_LOG_H
#define NOPEVIEW_KERNEL_LOG_H

/*
 * Structured JSONL logger for the kernel: one JSON object per line, size based
 * rotation and an unhandled exception recorder. It is an internal module and
 * never appears in the C ABI.
 */

#include <cstdint>
#include <string>

namespace nopeview::kernel::log
{

    enum class Level
    {
        kDebug,
        kInfo,
        kWarn,
        kError,
        kFatal
    };

    struct Options
    {
        /* Directory that receives nopeview.log; created when missing. */
        std::wstring directory;
        /* A record that would push the file past this size triggers a rotation. */
        std::uint64_t max_file_bytes = 4ull * 1024 * 1024;
        /* Current file plus numbered archives: 3 keeps nopeview.log, .1 and .2. */
        unsigned max_file_count = 3;
    };

    /* Extra key/value pairs appended to a record, already escaped as JSON. */
    class Fields
    {
    public:
        Fields& String(const char* key, const char* value);
        Fields& WideString(const char* key, const wchar_t* value);
        Fields& Integer(const char* key, std::int64_t value);
        Fields& Boolean(const char* key, bool value);

        const std::string& Text() const
        {
            return text_;
        }

    private:
        std::string text_;
    };

    /* Opens the log file. Safe to call more than once; returns false when the
     * directory or file cannot be created, in which case logging stays silent. */
    bool Initialize(const Options& options);

    /* Flushes and releases the log file. */
    void Shutdown();

    void Write(Level level, const char* event);
    void Write(Level level, const char* event, const Fields& fields);

    /*
     * Installs the crash recorder: a vectored handler notes first chance access
     * violations and the unhandled exception filter writes the fatal record before
     * the process terminates. Records are written without heap allocation.
     */
    void InstallCrashRecorder();
    void UninstallCrashRecorder();

} // namespace nopeview::kernel::log

#endif /* NOPEVIEW_KERNEL_LOG_H */
