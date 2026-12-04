#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "nopeview/nopeview.h"

/*
 * P0 ABI smoke tests. They pin the frozen-in-place parts of the header and keep
 * the kernel DLL loadable from the test executable.
 */

namespace
{

    TEST(NopeViewAbi, VersionMacrosMatchInitialRelease)
    {
        EXPECT_EQ(0, NOPEVIEW_VERSION_MAJOR);
        EXPECT_EQ(0, NOPEVIEW_VERSION_MINOR);
        EXPECT_EQ(0, NOPEVIEW_VERSION_PATCH);
        EXPECT_EQ(0, NOPEVIEW_VERSION_TWEAK);
        EXPECT_EQ(0, NOPEVIEW_ABI_VERSION);
    }

    TEST(NopeViewAbi, ResultEnumKeepsOkAtZero)
    {
        EXPECT_EQ(0, NOPEVIEW_OK);
        EXPECT_NE(NOPEVIEW_OK, NOPEVIEW_ERR_INVALID_ARGUMENT);
    }

    TEST(NopeViewAbi, VersionStringMatchesNumericMacros)
    {
        std::wstringstream stream(NOPEVIEW_VERSION_STRING_W);
        std::vector<std::uint32_t> parts;

        std::wstring part;
        while (std::getline(stream, part, L'.'))
        {
            parts.push_back(static_cast<std::uint32_t>(std::stoul(part)));
        }

        ASSERT_EQ(4u, parts.size());
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_MAJOR), parts[0]);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_MINOR), parts[1]);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_PATCH), parts[2]);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_TWEAK), parts[3]);
    }

    TEST(NopeViewAbi, StructureStartsWithSizeAndVersion)
    {
        EXPECT_EQ(0u, offsetof(nopeview_version_info_t, struct_size));
        EXPECT_EQ(sizeof(std::uint32_t), offsetof(nopeview_version_info_t, struct_version));
    }

    TEST(NopeViewAbi, VersionQueryFillsCallerStructure)
    {
        nopeview_version_info_t info{};
        info.struct_size = sizeof(info);
        info.struct_version = NOPEVIEW_VERSION_INFO_STRUCT_VERSION;

        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_version(&info));
        EXPECT_EQ(sizeof(info), info.struct_size);
        EXPECT_EQ(NOPEVIEW_VERSION_INFO_STRUCT_VERSION, info.struct_version);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_MAJOR), info.major);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_VERSION_MINOR), info.minor);
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_ABI_VERSION), info.abi_version);
    }

    TEST(NopeViewAbi, VersionQueryRejectsNullPointer)
    {
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_version(nullptr));
    }

    TEST(NopeViewAbi, VersionQueryRejectsUndersizedStructure)
    {
        nopeview_version_info_t info{};
        info.struct_size = sizeof(std::uint32_t);
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_version(&info));
    }

    TEST(NopeViewAbi, AbiVersionQueryReportsHeaderValue)
    {
        std::uint32_t abi_version = 99;
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_abi_version(&abi_version));
        EXPECT_EQ(static_cast<std::uint32_t>(NOPEVIEW_ABI_VERSION), abi_version);
    }

    TEST(NopeViewAbi, RuntimeHandleCanBeCreatedAndDestroyed)
    {
        nopeview_runtime_t runtime = nullptr;
        ASSERT_EQ(NOPEVIEW_OK, nopeview_runtime_create(&runtime));
        ASSERT_NE(nullptr, runtime);
        EXPECT_EQ(NOPEVIEW_OK, nopeview_runtime_destroy(runtime));
    }

    TEST(NopeViewAbi, EmptyErrorBufferIsRejected)
    {
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_error(nullptr, 0));
    }

    TEST(NopeViewAbi, ErrorBufferReportsTruncation)
    {
        ASSERT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_runtime_create(nullptr));

        wchar_t tiny[4] = {};
        EXPECT_EQ(NOPEVIEW_ERR_BUFFER_TOO_SMALL, nopeview_get_error(tiny, std::size(tiny)));
        EXPECT_EQ(L'\0', tiny[0]);
    }

    TEST(NopeViewAbi, VersionQueryRejectsOneByteShortStructure)
    {
        nopeview_version_info_t info{};
        info.struct_size = static_cast<std::uint32_t>(sizeof(info)) - 1u;
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_version(&info));
    }

    TEST(NopeViewAbi, VersionQueryAcceptsLargerStructureAndLeavesTailAlone)
    {
        /* Forward compatibility: a larger caller structure is accepted, but only
         * the known prefix is written and struct_size reports that prefix. */
        struct PaddedVersionInfo
        {
            nopeview_version_info_t info;
            std::uint64_t tail[2];
        };

        PaddedVersionInfo padded{};
        padded.info.struct_size = static_cast<std::uint32_t>(sizeof(PaddedVersionInfo));
        padded.info.struct_version = 99;
        padded.tail[0] = 0xAAAAAAAAull;
        padded.tail[1] = 0xBBBBBBBBull;

        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_version(&padded.info));
        EXPECT_EQ(sizeof(nopeview_version_info_t), padded.info.struct_size);
        EXPECT_EQ(NOPEVIEW_VERSION_INFO_STRUCT_VERSION, padded.info.struct_version);
        EXPECT_EQ(0xAAAAAAAAull, padded.tail[0]);
        EXPECT_EQ(0xBBBBBBBBull, padded.tail[1]);
    }

    TEST(NopeViewAbi, AbiVersionQueryRejectsNullPointer)
    {
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_abi_version(nullptr));
    }

    TEST(NopeViewAbi, ErrorBufferRejectsNullBufferWithNonZeroCapacity)
    {
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_error(nullptr, 64));
    }

    TEST(NopeViewAbi, ErrorBufferCopiesMessageAndResetsAfterSuccess)
    {
        ASSERT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_abi_version(nullptr));
        EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_last_error_code());

        wchar_t buffer[256] = {};
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_error(buffer, std::size(buffer)));
        EXPECT_LT(0u, std::wcslen(buffer));

        std::uint32_t abi_version = 0;
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_abi_version(&abi_version));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_get_last_error_code());

        wchar_t cleared[8] = {L'x', L'x', L'x', L'x', L'x', L'x', L'x', L'x'};
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_error(cleared, std::size(cleared)));
        EXPECT_EQ(L'\0', cleared[0]);
    }

    TEST(NopeViewAbi, ErrorBufferAcceptsExactMessageLength)
    {
        ASSERT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_get_abi_version(nullptr));

        wchar_t probe[256] = {};
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_error(probe, std::size(probe)));
        const std::size_t required = std::wcslen(probe) + 1;
        ASSERT_GT(required, 1u);

        std::vector<wchar_t> exact(required, L'x');
        ASSERT_EQ(NOPEVIEW_OK, nopeview_get_error(exact.data(), exact.size()));
        EXPECT_EQ(0, std::wcscmp(probe, exact.data()));

        std::vector<wchar_t> one_short(required, L'x');
        EXPECT_EQ(NOPEVIEW_ERR_BUFFER_TOO_SMALL, nopeview_get_error(one_short.data(), one_short.size() - 1));
        EXPECT_EQ(L'\0', one_short[0]);
    }

    TEST(NopeViewAbi, NullHandlesOfEveryFamilyAreNoOps)
    {
        EXPECT_EQ(NOPEVIEW_OK, nopeview_runtime_destroy(nullptr));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_document_close(nullptr));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_view_destroy(nullptr));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_event_queue_destroy(nullptr));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_task_pool_destroy(nullptr));
        EXPECT_EQ(NOPEVIEW_OK, nopeview_cancel_token_destroy(nullptr));
    }

} // namespace
