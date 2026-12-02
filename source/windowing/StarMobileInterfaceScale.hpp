#pragma once

#include "StarVector.hpp"
#include "StarMaybe.hpp"

#include <algorithm>
#include <cmath>

namespace Star {

// Interface size on touch devices (Android, iOS).
//
// The render canvas is in device pixels and its size varies widely between
// phones, tablets and lowered resolution settings, so a fixed list of scales
// does not work there: on a 1080 pixel tall phone every listed value above
// 2.16 drew identically. Instead the setting is a position from 0 (smallest)
// to 1 (largest) between two scales derived from the canvas:
//
//   largest  - the scale at which the canvas's short side is
//              MobileInterfaceFitHeight interface pixels, so the tallest
//              stock panes still fit on screen (character creation's
//              background is 346 pixels tall, the ship cockpit's 343; modded
//              panes can be taller and need a smaller size);
//   smallest - the scale at which the short side is
//              MobileInterfaceSmallestHeight interface pixels.
//
// Both are floored at 1, below which pixel art and text lose detail; on a
// very small canvas (a low resolution setting) the range can collapse to 1.
// Positions are spaced geometrically so every step changes the size by the
// same proportion.
//
// MobileInterfaceDefaultHeight is the size Android drew before the slider
// existed (and the old cap on every setting); untouched settings keep it.

constexpr float MobileInterfaceFitHeight = 360.0f;
constexpr float MobileInterfaceDefaultHeight = 500.0f;
constexpr float MobileInterfaceSmallestHeight = 1000.0f;
constexpr unsigned MobileInterfaceSizeSteps = 15;

struct MobileInterfaceScaleRange {
  float smallest;
  float largest;
};

inline MobileInterfaceScaleRange mobileInterfaceScaleRange(Vec2U canvas) {
  float shortSide = (float)std::min(canvas[0], canvas[1]);
  float largest = std::max(1.0f, shortSide / MobileInterfaceFitHeight);
  float smallest = std::max(1.0f, shortSide / MobileInterfaceSmallestHeight);
  return {smallest, largest};
}

// The scale Android's AUTO setting drew at before the size slider existed.
inline float mobileInterfaceDefaultScale(Vec2U canvas) {
  return std::max(1.0f, (float)std::min(canvas[0], canvas[1]) / MobileInterfaceDefaultHeight);
}

inline float mobileInterfaceScale(Vec2U canvas, float size) {
  auto range = mobileInterfaceScaleRange(canvas);
  size = std::clamp(size, 0.0f, 1.0f);
  return range.smallest * std::pow(range.largest / range.smallest, size);
}

// The position that gives `scale` on this canvas, clamped to the range.
inline float mobileInterfaceSizeForScale(Vec2U canvas, float scale) {
  auto range = mobileInterfaceScaleRange(canvas);
  if (!(range.largest > range.smallest))
    return 1.0f;
  scale = std::clamp(scale, range.smallest, range.largest);
  return std::clamp(std::log(scale / range.smallest) / std::log(range.largest / range.smallest), 0.0f, 1.0f);
}

// The saved position, or for configurations from before the size slider, the
// position matching their interfaceScale (0 means AUTO, which drew at
// autoScale; explicit values drew at no more than legacyMaxScale), so
// existing interfaces keep their size.
inline float mobileInterfaceSize(Vec2U canvas, Maybe<float> savedSize, float legacyInterfaceScale, float autoScale, float legacyMaxScale) {
  if (savedSize && std::isfinite(*savedSize))
    return std::clamp(*savedSize, 0.0f, 1.0f);
  float scale = legacyInterfaceScale > 0.0f ? std::min(legacyInterfaceScale, legacyMaxScale) : autoScale;
  return mobileInterfaceSizeForScale(canvas, scale);
}

inline unsigned mobileInterfaceSizeStep(float size) {
  return (unsigned)std::lround(std::clamp(size, 0.0f, 1.0f) * (float)(MobileInterfaceSizeSteps - 1));
}

inline float mobileInterfaceSizeAtStep(unsigned step) {
  return (float)std::min(step, MobileInterfaceSizeSteps - 1) / (float)(MobileInterfaceSizeSteps - 1);
}

}
