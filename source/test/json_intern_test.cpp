#include "StarJson.hpp"
#include "StarJsonIntern.hpp"
#include "StarFormat.hpp"
#include "StarTime.hpp"

#include "gtest/gtest.h"

using namespace Star;

namespace {

struct InternEnabled {
  InternEnabled() : previous(jsonInternEnabled()) {
    jsonInternSetEnabled(true);
    jsonInternClear();
  }
  ~InternEnabled() {
    jsonInternClear();
    jsonInternSetEnabled(previous);
  }
  bool previous;
};

}

TEST(JsonInternTest, MergesEqualValues) {
  InternEnabled intern;
  Json a = Json::parse("{\"pos\" : [1, 2.5, true, null, \"x\"], \"name\" : \"lamp\"}");
  Json b = Json::parse("{\"name\" : \"lamp\", \"pos\" : [1, 2.5, true, null, \"x\"]}");
  EXPECT_EQ(a, b);
  EXPECT_EQ(a.payloadPointer(), b.payloadPointer());
  EXPECT_EQ(a.get("pos").payloadPointer(), b.get("pos").payloadPointer());
}

TEST(JsonInternTest, KeepsDifferentScalarsApart) {
  InternEnabled intern;
  Json a = Json::parse("[1, 2]");
  Json b = Json::parse("[3, 4]");
  Json c = Json::parse("[1, 2.0]");
  Json d = Json::parse("[true, null]");
  Json e = Json::parse("[false, null]");
  EXPECT_EQ(a, Json::parse("[1, 2]"));
  EXPECT_EQ(b, Json::parse("[3, 4]"));
  EXPECT_NE(a.payloadPointer(), b.payloadPointer());
  EXPECT_NE(a.payloadPointer(), c.payloadPointer());
  EXPECT_EQ(c.get(1).type(), Json::Type::Float);
  EXPECT_NE(d.payloadPointer(), e.payloadPointer());
  EXPECT_EQ(e.get(0), Json(false));

  Json x = Json::parse("{\"x\" : 1}");
  Json y = Json::parse("{\"x\" : 2}");
  EXPECT_NE(x.payloadPointer(), y.payloadPointer());
  EXPECT_EQ(y.getInt("x"), 2);
}

// Numeric arrays of one length all hashed alike once, so every insert walked
// the whole collision chain. Large mods have tens of thousands of them.
TEST(JsonInternTest, DistinctNumericArraysStayFast) {
  InternEnabled intern;
  size_t const count = 20000;
  size_t before = jsonInternSize();
  double start = Time::monotonicTime();
  for (size_t i = 0; i < count; ++i) {
    Json v = Json::parse(strf("[{}, {}, {}]", i, i * 7, (double)i + 0.5));
    ASSERT_EQ(v.getInt(0), (int64_t)i);
  }
  double elapsed = Time::monotonicTime() - start;
  EXPECT_GE(jsonInternSize() - before, count);
  // Seconds with a degenerate hash, milliseconds without. Loose enough for
  // slow CI machines.
  EXPECT_LT(elapsed, 2.0);
}
