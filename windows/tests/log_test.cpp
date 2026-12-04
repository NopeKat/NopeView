#include <gtest/gtest.h>

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "log.h"

namespace fs = std::filesystem;

namespace
{

    using nopeview::kernel::log::Fields;
    using nopeview::kernel::log::Level;

    /* Triggers a deliberate access violation and absorbs it, so the vectored handler
     * can be observed without terminating the test process. */
    bool TriggerAccessViolation()
    {
        __try
        {
            volatile int* pointer = nullptr;
            *pointer = 1;
            return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return true;
        }
    }

    std::size_t CountOccurrences(const std::string& text, const std::string& needle)
    {
        std::size_t count = 0;
        for (std::size_t position = text.find(needle); position != std::string::npos;
             position = text.find(needle, position + needle.size()))
        {
            ++count;
        }
        return count;
    }

    std::uint64_t SequenceOf(const std::string& line)
    {
        const std::string needle = "\"seq\":";
        const std::size_t position = line.find(needle);
        if (position == std::string::npos)
        {
            return 0;
        }

        return std::stoull(line.substr(position + needle.size()));
    }

    class LogTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
            directory_ =
                fs::temp_directory_path() / (std::string("nopeview-log-") + info->name() + "-" +
                                             std::to_string(static_cast<unsigned long>(GetCurrentProcessId())));
            std::error_code ignored;
            fs::remove_all(directory_, ignored);
        }

        void TearDown() override
        {
            nopeview::kernel::log::Shutdown();
            std::error_code ignored;
            fs::remove_all(directory_, ignored);
        }

        nopeview::kernel::log::Options MakeOptions(std::uint64_t max_file_bytes = 4ull * 1024 * 1024,
                                                   unsigned max_file_count = 3) const
        {
            nopeview::kernel::log::Options options;
            options.directory = directory_.wstring();
            options.max_file_bytes = max_file_bytes;
            options.max_file_count = max_file_count;
            return options;
        }

        std::string ReadAll(const fs::path& file) const
        {
            std::ifstream stream(file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }

        std::vector<std::string> ReadLines(const fs::path& file) const
        {
            std::vector<std::string> lines;
            std::ifstream stream(file, std::ios::binary);
            std::string line;
            while (std::getline(stream, line))
            {
                lines.push_back(line);
            }
            return lines;
        }

        fs::path directory_;
    };

    TEST_F(LogTest, WritesOneJsonObjectPerLine)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        Fields fields;
        fields.String("path", "C:\\pics\\a.png").Integer("bytes", 42).Boolean("animated", false);
        nopeview::kernel::log::Write(Level::kInfo, "document.open", fields);
        nopeview::kernel::log::Write(Level::kError, "decode.failed");
        nopeview::kernel::log::Shutdown();

        const std::vector<std::string> lines = ReadLines(directory_ / L"nopeview.log");
        ASSERT_EQ(2u, lines.size());

        EXPECT_NE(std::string::npos, lines[0].find("\"level\":\"info\""));
        EXPECT_NE(std::string::npos, lines[0].find("\"event\":\"document.open\""));
        EXPECT_NE(std::string::npos, lines[0].find("\"path\":\"C:\\\\pics\\\\a.png\""));
        EXPECT_NE(std::string::npos, lines[0].find("\"bytes\":42"));
        EXPECT_NE(std::string::npos, lines[0].find("\"animated\":false"));
        EXPECT_EQ('{', lines[0].front());
        EXPECT_EQ('}', lines[0].back());

        EXPECT_NE(std::string::npos, lines[1].find("\"level\":\"error\""));
        EXPECT_NE(std::string::npos, lines[1].find("\"event\":\"decode.failed\""));
    }

    TEST_F(LogTest, RotatesBySizeAndKeepsConfiguredArchives)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions(600, 3)));

        for (int index = 0; index < 40; ++index)
        {
            Fields fields;
            fields.Integer("index", index);
            nopeview::kernel::log::Write(Level::kInfo, "rotate.tick", fields);
        }
        nopeview::kernel::log::Shutdown();

        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log"));
        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log.1"));
        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log.2"));
        EXPECT_FALSE(fs::exists(directory_ / L"nopeview.log.3"));
    }

    TEST_F(LogTest, CreatesMissingDirectoryChain)
    {
        nopeview::kernel::log::Options options;
        options.directory = (directory_ / "nested" / "logs").wstring();

        ASSERT_TRUE(nopeview::kernel::log::Initialize(options));
        nopeview::kernel::log::Write(Level::kInfo, "directory.created");
        nopeview::kernel::log::Shutdown();

        EXPECT_TRUE(fs::exists(directory_ / "nested" / "logs" / "nopeview.log"));
    }

    TEST_F(LogTest, EscapesQuotesAndControlCharacters)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        Fields fields;
        fields.String("text", "line1\n\"quoted\"\tend");
        nopeview::kernel::log::Write(Level::kWarn, "escape.check", fields);
        nopeview::kernel::log::Shutdown();

        const std::string content = ReadAll(directory_ / L"nopeview.log");
        EXPECT_NE(std::string::npos, content.find("line1\\n\\\"quoted\\\"\\tend"));
        EXPECT_EQ(1u, ReadLines(directory_ / L"nopeview.log").size());
    }

    TEST_F(LogTest, SilentWhenNotInitialized)
    {
        Fields fields;
        fields.String("path", "ignored");
        EXPECT_NO_FATAL_FAILURE(nopeview::kernel::log::Write(Level::kInfo, "noop", fields));
        EXPECT_FALSE(fs::exists(directory_ / L"nopeview.log"));
    }

    TEST_F(LogTest, CrashRecorderLogsFirstChanceAccessViolation)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));
        nopeview::kernel::log::InstallCrashRecorder();

        EXPECT_TRUE(TriggerAccessViolation());

        nopeview::kernel::log::UninstallCrashRecorder();
        nopeview::kernel::log::Shutdown();

        const std::string content = ReadAll(directory_ / L"nopeview.log");
        EXPECT_NE(std::string::npos, content.find("first_chance_access_violation"));
        EXPECT_NE(std::string::npos, content.find("\"exception_code\":\"0xC0000005\""));
    }

    TEST_F(LogTest, NullStringFieldIsWrittenAsJsonNull)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        Fields fields;
        fields.String("value", nullptr);
        nopeview::kernel::log::Write(Level::kInfo, "null.field", fields);
        nopeview::kernel::log::Shutdown();

        const std::string content = ReadAll(directory_ / L"nopeview.log");
        EXPECT_NE(std::string::npos, content.find("\"value\":null"));
    }

    TEST_F(LogTest, WideStringFieldIsEncodedAsUtf8)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        Fields fields;
        fields.WideString("label", L"\x4E2D\x6587");
        nopeview::kernel::log::Write(Level::kInfo, "utf8.field", fields);
        nopeview::kernel::log::Shutdown();

        const std::string content = ReadAll(directory_ / L"nopeview.log");
        /* U+4E2D U+6587 encoded as UTF-8: E4 B8 AD E6 96 87. */
        EXPECT_NE(std::string::npos, content.find("\"label\":\"\xE4\xB8\xAD\xE6\x96\x87\""));
    }

    TEST_F(LogTest, RecordCarriesTimestampProcessThreadAndSequence)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        nopeview::kernel::log::Write(Level::kInfo, "first");
        nopeview::kernel::log::Write(Level::kInfo, "second");
        nopeview::kernel::log::Shutdown();

        const std::vector<std::string> lines = ReadLines(directory_ / L"nopeview.log");
        ASSERT_EQ(2u, lines.size());
        EXPECT_NE(std::string::npos, lines[0].find("\"ts\":\""));
        EXPECT_NE(std::string::npos, lines[0].find("\"pid\":"));
        EXPECT_NE(std::string::npos, lines[0].find("\"tid\":"));

        /* The counter is process wide, so only the increment between records is stable. */
        const std::uint64_t first = SequenceOf(lines[0]);
        const std::uint64_t second = SequenceOf(lines[1]);
        EXPECT_NE(0u, first);
        EXPECT_EQ(first + 1, second);
    }

    TEST_F(LogTest, EveryLevelHasAStableName)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));

        nopeview::kernel::log::Write(Level::kDebug, "level.debug");
        nopeview::kernel::log::Write(Level::kInfo, "level.info");
        nopeview::kernel::log::Write(Level::kWarn, "level.warn");
        nopeview::kernel::log::Write(Level::kError, "level.error");
        nopeview::kernel::log::Write(Level::kFatal, "level.fatal");
        nopeview::kernel::log::Shutdown();

        const std::vector<std::string> lines = ReadLines(directory_ / L"nopeview.log");
        ASSERT_EQ(5u, lines.size());
        EXPECT_NE(std::string::npos, lines[0].find("\"level\":\"debug\""));
        EXPECT_NE(std::string::npos, lines[1].find("\"level\":\"info\""));
        EXPECT_NE(std::string::npos, lines[2].find("\"level\":\"warn\""));
        EXPECT_NE(std::string::npos, lines[3].find("\"level\":\"error\""));
        EXPECT_NE(std::string::npos, lines[4].find("\"level\":\"fatal\""));
    }

    TEST_F(LogTest, ZeroSizeLimitDisablesRotation)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions(0, 3)));

        for (int index = 0; index < 20; ++index)
        {
            Fields fields;
            fields.Integer("index", index);
            nopeview::kernel::log::Write(Level::kInfo, "no.rotation", fields);
        }
        nopeview::kernel::log::Shutdown();

        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log"));
        EXPECT_FALSE(fs::exists(directory_ / L"nopeview.log.1"));
    }

    TEST_F(LogTest, FileCountBelowTwoIsClampedToTwo)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions(120, 1)));

        for (int index = 0; index < 40; ++index)
        {
            Fields fields;
            fields.Integer("index", index);
            nopeview::kernel::log::Write(Level::kInfo, "clamp.rotate", fields);
        }
        nopeview::kernel::log::Shutdown();

        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log"));
        EXPECT_TRUE(fs::exists(directory_ / L"nopeview.log.1"));
        EXPECT_FALSE(fs::exists(directory_ / L"nopeview.log.2"));
    }

    TEST_F(LogTest, InitializeTwiceKeepsTheFirstDestination)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));
        nopeview::kernel::log::Write(Level::kInfo, "before.second.init");

        nopeview::kernel::log::Options second = MakeOptions();
        second.directory = (directory_ / L"ignored").wstring();
        EXPECT_TRUE(nopeview::kernel::log::Initialize(second));

        nopeview::kernel::log::Write(Level::kInfo, "after.second.init");
        nopeview::kernel::log::Shutdown();

        const std::vector<std::string> lines = ReadLines(directory_ / L"nopeview.log");
        EXPECT_EQ(2u, lines.size());
        EXPECT_FALSE(fs::exists(directory_ / L"ignored"));
    }

    TEST_F(LogTest, CrashRecorderRecordsOncePerThreadAndStopsAfterUninstall)
    {
        ASSERT_TRUE(nopeview::kernel::log::Initialize(MakeOptions()));
        nopeview::kernel::log::InstallCrashRecorder();

        std::thread recording(
            []
            {
                EXPECT_TRUE(TriggerAccessViolation());
                EXPECT_TRUE(TriggerAccessViolation());
            });
        recording.join();

        nopeview::kernel::log::UninstallCrashRecorder();

        std::thread after_uninstall(
            []
            {
                EXPECT_TRUE(TriggerAccessViolation());
            });
        after_uninstall.join();

        nopeview::kernel::log::Shutdown();

        const std::string content = ReadAll(directory_ / L"nopeview.log");
        EXPECT_EQ(1u, CountOccurrences(content, "\"event\":\"crash.recorded\""));
    }

} // namespace
