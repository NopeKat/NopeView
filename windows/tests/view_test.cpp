#include <gtest/gtest.h>

#include <cstdint>

#include "nopeview/nopeview.h"
#include "view.h"

/*
 * P1 view tests: the pure zoom and pan math, plus the handle level clamping.
 */

namespace
{

    constexpr std::uint32_t kImageWidth = 1000;
    constexpr std::uint32_t kImageHeight = 500;

} // namespace

TEST(NopeViewView, ZoomIsClampedToTheFixedRange)
{
    using nopeview::kernel::view_math::ClampZoom;

    EXPECT_DOUBLE_EQ(NOPEVIEW_MIN_ZOOM, ClampZoom(0.0001));
    EXPECT_DOUBLE_EQ(NOPEVIEW_MAX_ZOOM, ClampZoom(1000.0));
    EXPECT_DOUBLE_EQ(1.0, ClampZoom(1.0));
    EXPECT_DOUBLE_EQ(NOPEVIEW_MIN_ZOOM, ClampZoom(0.0));
    EXPECT_DOUBLE_EQ(NOPEVIEW_MIN_ZOOM, ClampZoom(-3.0));
}

TEST(NopeViewView, ZoomAtKeepsThePointUnderTheCursor)
{
    using nopeview::kernel::view_math::ZoomAt;

    double zoom = 1.0;
    double offset_x = 0.0;
    double offset_y = 0.0;

    /* Image pixel (100, 100) sits at client (100, 100) before the zoom. */
    const double cursor_x = 100.0;
    const double cursor_y = 100.0;
    const double image_x = (cursor_x - offset_x) / zoom;
    const double image_y = (cursor_y - offset_y) / zoom;

    ZoomAt(&zoom, &offset_x, &offset_y, 2.0, cursor_x, cursor_y);

    EXPECT_DOUBLE_EQ(2.0, zoom);
    EXPECT_NEAR(image_x, (cursor_x - offset_x) / zoom, 1e-9);
    EXPECT_NEAR(image_y, (cursor_y - offset_y) / zoom, 1e-9);
}

TEST(NopeViewView, ZoomAtRespectsTheUpperBound)
{
    using nopeview::kernel::view_math::ZoomAt;

    double zoom = 60.0;
    double offset_x = 0.0;
    double offset_y = 0.0;

    ZoomAt(&zoom, &offset_x, &offset_y, 10.0, 10.0, 10.0);
    EXPECT_DOUBLE_EQ(NOPEVIEW_MAX_ZOOM, zoom);
}

TEST(NopeViewView, FitCentresAndNeverUpscales)
{
    using nopeview::kernel::view_math::Fit;

    double zoom = 1.0;
    double offset_x = 0.0;
    double offset_y = 0.0;

    /* A small image in a large viewport stays at 100% and is centred. */
    Fit(&zoom, &offset_x, &offset_y, 200, 100, 800.0, 600.0);
    EXPECT_DOUBLE_EQ(1.0, zoom);
    EXPECT_DOUBLE_EQ((800.0 - 200.0) / 2.0, offset_x);
    EXPECT_DOUBLE_EQ((600.0 - 100.0) / 2.0, offset_y);

    /* A large image shrinks to the limiting axis. */
    Fit(&zoom, &offset_x, &offset_y, 2000, 1000, 800.0, 600.0);
    EXPECT_DOUBLE_EQ(0.4, zoom);
    EXPECT_DOUBLE_EQ(0.0, offset_x);
    EXPECT_DOUBLE_EQ(100.0, offset_y);
}

TEST(NopeViewView, FitLeavesStateAloneWithoutViewport)
{
    using nopeview::kernel::view_math::Fit;

    double zoom = 1.0;
    double offset_x = 5.0;
    double offset_y = 5.0;

    Fit(&zoom, &offset_x, &offset_y, kImageWidth, kImageHeight, 0.0, 0.0);
    EXPECT_DOUBLE_EQ(1.0, zoom);
    EXPECT_DOUBLE_EQ(5.0, offset_x);
    EXPECT_DOUBLE_EQ(5.0, offset_y);
}

TEST(NopeViewView, ActualSizeIsOneHundredPercentCentred)
{
    using nopeview::kernel::view_math::ActualSize;

    double zoom = 0.4;
    double offset_x = 0.0;
    double offset_y = 0.0;

    ActualSize(&zoom, &offset_x, &offset_y, kImageWidth, kImageHeight, 800.0, 600.0);
    EXPECT_DOUBLE_EQ(1.0, zoom);
    EXPECT_DOUBLE_EQ((800.0 - static_cast<double>(kImageWidth)) / 2.0, offset_x);
    EXPECT_DOUBLE_EQ((600.0 - static_cast<double>(kImageHeight)) / 2.0, offset_y);
}

TEST(NopeViewView, CreateRejectsMissingDocument)
{
    nopeview_view_t view = nullptr;

    nopeview_runtime_t runtime = nullptr;
    ASSERT_EQ(NOPEVIEW_OK, nopeview_runtime_create(&runtime));

    EXPECT_EQ(NOPEVIEW_ERR_INVALID_ARGUMENT, nopeview_view_create(nullptr, &view));
    EXPECT_EQ(nullptr, view);

    EXPECT_EQ(NOPEVIEW_OK, nopeview_runtime_destroy(runtime));
}
