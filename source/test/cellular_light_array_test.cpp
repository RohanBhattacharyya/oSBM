#include "StarCellularLightArray.hpp"
#include "StarRandom.hpp"

#include "gtest/gtest.h"

using namespace Star;

namespace {

// The pre-optimization spread loop, kept verbatim as the reference for the
// colored fast path in CellularLightArray::calculateLightSpread.
void referenceSpread(List<ColoredCellularLightArray::Cell>& cells, size_t width, size_t height,
    unsigned passes, float spreadMaxAir, float spreadMaxObstacle) {
  auto at = [&](size_t x, size_t y) -> ColoredCellularLightArray::Cell& { return cells[x * height + y]; };
  float dropoffAir = 1.0f / spreadMaxAir;
  float dropoffObstacle = 1.0f / spreadMaxObstacle;
  float dropoffAirDiag = 1.0f / spreadMaxAir * Constants::sqrt2;
  float dropoffObstacleDiag = 1.0f / spreadMaxObstacle * Constants::sqrt2;
  size_t xMin = 0, yMin = 0, xMax = width, yMax = height;
  for (unsigned p = 0; p < passes; ++p) {
    for (size_t x = xMin + 1; x < xMax - 1; ++x) {
      for (size_t y = yMin + 1; y < yMax - 1; ++y) {
        auto cell = at(x, y);
        float s = cell.obstacle ? dropoffObstacle : dropoffAir;
        float d = cell.obstacle ? dropoffObstacleDiag : dropoffAirDiag;
        at(x + 1, y).light = ColoredLightTraits::spread(cell.light, at(x + 1, y).light, s);
        at(x, y + 1).light = ColoredLightTraits::spread(cell.light, at(x, y + 1).light, s);
        at(x + 1, y + 1).light = ColoredLightTraits::spread(cell.light, at(x + 1, y + 1).light, d);
        at(x + 1, y - 1).light = ColoredLightTraits::spread(cell.light, at(x + 1, y - 1).light, d);
      }
    }
    for (size_t x = xMax - 2; x > xMin; --x) {
      for (size_t y = yMax - 2; y > yMin; --y) {
        auto cell = at(x, y);
        float s = cell.obstacle ? dropoffObstacle : dropoffAir;
        float d = cell.obstacle ? dropoffObstacleDiag : dropoffAirDiag;
        at(x - 1, y).light = ColoredLightTraits::spread(cell.light, at(x - 1, y).light, s);
        at(x, y - 1).light = ColoredLightTraits::spread(cell.light, at(x, y - 1).light, s);
        at(x - 1, y + 1).light = ColoredLightTraits::spread(cell.light, at(x - 1, y + 1).light, d);
        at(x - 1, y - 1).light = ColoredLightTraits::spread(cell.light, at(x - 1, y - 1).light, d);
      }
    }
  }
}

}

TEST(CellularLightArrayTest, ColoredSpreadMatchesReference) {
  RandomSource random(1234);
  size_t const width = 61, height = 47;
  unsigned const passes = 3;
  float const spreadMaxAir = 8.0f, spreadMaxObstacle = 3.0f;

  ColoredCellularLightArray array;
  array.setParameters(passes, spreadMaxAir, spreadMaxObstacle, 1.0f, 1.0f, 0.0f, false);
  array.begin(width, height);
  List<ColoredCellularLightArray::Cell> reference(width * height, ColoredCellularLightArray::Cell{Vec3F(), false});

  for (size_t x = 0; x < width; ++x) {
    for (size_t y = 0; y < height; ++y) {
      bool obstacle = random.randf() < 0.35f;
      Vec3F light;
      // Mostly dark (the case the fast path skips), some lit cells including
      // single-channel and HDR (> 1) values.
      if (random.randf() < 0.08f)
        light = Vec3F(random.randf() * 1.6f, random.randf(), random.randf() < 0.5f ? 0.0f : random.randf() * 2.0f);
      array.setObstacle(x, y, obstacle);
      array.setLight(x, y, light);
      reference[x * height + y] = {light, obstacle};
    }
  }

  // calculate() over the whole array (minus the spread border) also runs the
  // point-light pass, which has no lights here.
  array.calculate(0, 0, width, height);
  referenceSpread(reference, width, height, passes, spreadMaxAir, spreadMaxObstacle);

  for (size_t x = 0; x < width; ++x) {
    for (size_t y = 0; y < height; ++y) {
      Vec3F got = array.getLight(x, y);
      Vec3F want = reference[x * height + y].light;
      for (size_t c = 0; c < 3; ++c)
        ASSERT_NEAR(want[c], got[c], 1e-6f * std::max(1.0f, std::fabs(want[c]))) << "cell " << x << "," << y << " channel " << c;
    }
  }
}
