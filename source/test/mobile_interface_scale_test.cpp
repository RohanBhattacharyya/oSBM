#include "../windowing/StarMobileInterfaceScale.hpp"

#include "gtest/gtest.h"

using namespace Star;

TEST(MobileInterfaceScale, RangeFollowsCanvasShortSide) {
  // A 1080 pixel tall phone: largest shows 360 interface pixels (the tallest
  // stock panes fit), smallest shows 1000.
  auto phone = mobileInterfaceScaleRange({2340, 1080});
  EXPECT_FLOAT_EQ(3.0f, phone.largest);
  EXPECT_FLOAT_EQ(1.08f, phone.smallest);
  // Larger than the old cap of 500 interface pixels, which is now the default.
  EXPECT_GT(phone.largest, mobileInterfaceDefaultScale({2340, 1080}));
  EXPECT_FLOAT_EQ(2.16f, mobileInterfaceDefaultScale({2340, 1080}));

  // Portrait or landscape gives the same range.
  auto portrait = mobileInterfaceScaleRange({1080, 2340});
  EXPECT_FLOAT_EQ(phone.largest, portrait.largest);
  EXPECT_FLOAT_EQ(phone.smallest, portrait.smallest);

  // A tablet gets a proportionally larger range.
  auto tablet = mobileInterfaceScaleRange({2560, 1600});
  EXPECT_NEAR(4.4444f, tablet.largest, 1e-3f);
  EXPECT_FLOAT_EQ(1.6f, tablet.smallest);

  // Never below 1, so a lowered resolution narrows or collapses the range
  // rather than shrinking pixel art.
  auto low = mobileInterfaceScaleRange({832, 384});
  EXPECT_NEAR(1.0667f, low.largest, 1e-3f);
  EXPECT_FLOAT_EQ(1.0f, low.smallest);
  auto lowest = mobileInterfaceScaleRange({480, 320});
  EXPECT_FLOAT_EQ(1.0f, lowest.largest);
  EXPECT_FLOAT_EQ(1.0f, lowest.smallest);
}

TEST(MobileInterfaceScale, SliderEndsAreSmallestAndLargest) {
  Vec2U canvas{2340, 1080};
  auto range = mobileInterfaceScaleRange(canvas);
  EXPECT_FLOAT_EQ(range.smallest, mobileInterfaceScale(canvas, mobileInterfaceSizeAtStep(0)));
  EXPECT_FLOAT_EQ(range.largest, mobileInterfaceScale(canvas, mobileInterfaceSizeAtStep(MobileInterfaceSizeSteps - 1)));
  // Out of range positions clamp.
  EXPECT_FLOAT_EQ(range.smallest, mobileInterfaceScale(canvas, -1.0f));
  EXPECT_FLOAT_EQ(range.largest, mobileInterfaceScale(canvas, 2.0f));
}

TEST(MobileInterfaceScale, EveryStepIsDistinctAndGrowsByTheSameRatio) {
  // The reported failure: most slider positions drew at the same scale.
  for (auto canvas : {Vec2U(2340, 1080), Vec2U(1600, 720), Vec2U(2960, 1440), Vec2U(2732, 2048), Vec2U(1280, 1000)}) {
    float first = mobileInterfaceScale(canvas, mobileInterfaceSizeAtStep(0));
    float second = mobileInterfaceScale(canvas, mobileInterfaceSizeAtStep(1));
    float ratio = second / first;
    EXPECT_GT(ratio, 1.0f);
    float previous = first;
    for (unsigned step = 1; step < MobileInterfaceSizeSteps; ++step) {
      float scale = mobileInterfaceScale(canvas, mobileInterfaceSizeAtStep(step));
      EXPECT_GT(scale, previous) << canvas[0] << "x" << canvas[1] << " step " << step;
      EXPECT_NEAR(ratio, scale / previous, 1e-4f);
      previous = scale;
    }
    // At the largest step the canvas's short side is the fit height.
    EXPECT_NEAR(MobileInterfaceFitHeight, std::min(canvas[0], canvas[1]) / previous, 0.01f);
  }
}

TEST(MobileInterfaceScale, StepsRoundTrip) {
  for (unsigned step = 0; step < MobileInterfaceSizeSteps; ++step)
    EXPECT_EQ(step, mobileInterfaceSizeStep(mobileInterfaceSizeAtStep(step)));
  EXPECT_EQ(0u, mobileInterfaceSizeStep(-0.5f));
  EXPECT_EQ(MobileInterfaceSizeSteps - 1, mobileInterfaceSizeStep(1.5f));
}

TEST(MobileInterfaceScale, OldSettingsKeepTheirSize) {
  Vec2U canvas{2340, 1080};
  float androidAuto = mobileInterfaceDefaultScale(canvas);

  // A saved position wins over the old interfaceScale.
  EXPECT_FLOAT_EQ(0.3f, mobileInterfaceSize(canvas, 0.3f, 3.0f, androidAuto, androidAuto));

  // AUTO (0) keeps drawing at the platform's automatic scale, which is now
  // partway along the slider rather than its end.
  float autoSize = mobileInterfaceSize(canvas, {}, 0.0f, androidAuto, androidAuto);
  EXPECT_NEAR(androidAuto, mobileInterfaceScale(canvas, autoSize), 1e-4f);
  EXPECT_LT(autoSize, 1.0f);
  float iosAuto = 2.0f;
  EXPECT_NEAR(iosAuto, mobileInterfaceScale(canvas, mobileInterfaceSize(canvas, {}, 0.0f, iosAuto, 100.0f)), 1e-4f);

  // An explicit old scale maps to the position drawing at that scale. On
  // Android values past the old cap drew at the cap and still do; iOS had no
  // cap, so those only clamp to the slider's range.
  EXPECT_NEAR(1.75f, mobileInterfaceScale(canvas, mobileInterfaceSize(canvas, {}, 1.75f, androidAuto, androidAuto)), 1e-4f);
  EXPECT_NEAR(androidAuto, mobileInterfaceScale(canvas, mobileInterfaceSize(canvas, {}, 3.5f, androidAuto, androidAuto)), 1e-4f);
  EXPECT_NEAR(2.75f, mobileInterfaceScale(canvas, mobileInterfaceSize(canvas, {}, 2.75f, 2.0f, 100.0f)), 1e-4f);
  EXPECT_FLOAT_EQ(0.0f, mobileInterfaceSize(canvas, {}, 1.0f, androidAuto, androidAuto));

  // A collapsed range has one size.
  EXPECT_FLOAT_EQ(1.0f, mobileInterfaceSize({480, 320}, {}, 2.25f, 1.0f, 1.0f));
  EXPECT_FLOAT_EQ(1.0f, mobileInterfaceScale({480, 320}, 0.0f));
}
