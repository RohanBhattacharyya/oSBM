#include "StarImage.hpp"
#include "StarImageScaling.hpp"

#include "gtest/gtest.h"

using namespace Star;

namespace {

Image stripes(unsigned width, unsigned height) {
  Image image(width, height, PixelFormat::RGBA32);
  for (unsigned y = 0; y < height; ++y) {
    for (unsigned x = 0; x < width; ++x)
      image.set(x, y, Vec4B((uint8_t)x, (uint8_t)y, 0, 255));
  }
  return image;
}

}

TEST(ImageScalingTest, NearestIntegerUpscaleGivesEachPixelEqualBlocks) {
  Image source = stripes(18, 18);
  Image scaled = scaleNearest(source, Vec2F(2, 2));
  ASSERT_EQ(scaled.size(), Vec2U(36, 36));
  for (unsigned y = 0; y < 36; ++y) {
    for (unsigned x = 0; x < 36; ++x)
      EXPECT_EQ(scaled.get(x, y), source.get(x / 2, y / 2)) << x << "," << y;
  }

  Image tripled = scaleNearest(source, Vec2F(3, 3));
  for (unsigned x = 0; x < 54; ++x)
    EXPECT_EQ(tripled.get(x, 0), source.get(x / 3, 0)) << x;
}

TEST(ImageScalingTest, NearestFractionalUpscaleKeepsEdgesBalanced) {
  // 1.25x: four source pixels become five. The edge pixels must not be
  // shortened or stretched relative to each other.
  Image source = stripes(8, 1);
  Image scaled = scaleNearest(source, Vec2F(1.25f, 1));
  ASSERT_EQ(scaled.width(), 10u);
  unsigned firstRun = 0, lastRun = 0;
  for (unsigned x = 0; x < 10; ++x) {
    firstRun += scaled.get(x, 0)[0] == 0;
    lastRun += scaled.get(x, 0)[0] == 7;
  }
  EXPECT_EQ(firstRun, lastRun);
}

TEST(ImageScalingTest, NearestDownscaleIsUnchanged) {
  Image source = stripes(8, 8);
  Image half = scaleNearest(source, Vec2F(0.5f, 0.5f));
  ASSERT_EQ(half.size(), Vec2U(4, 4));
  for (unsigned x = 0; x < 4; ++x)
    EXPECT_EQ(half.get(x, 0)[0], x * 2);
}
