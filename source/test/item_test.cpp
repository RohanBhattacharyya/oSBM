#include "StarItemDatabase.hpp"
#include "StarRoot.hpp"
#include "StarAssets.hpp"
#include "StarPlayerInventory.hpp"
#include "StarThread.hpp"

#include <list>

#include "gtest/gtest.h"

using namespace Star;

TEST(ItemTest, BlankInventoryIsPerThread) {
  auto inventory = &PlayerInventory::blankInventory();
  EXPECT_EQ(inventory, &PlayerInventory::blankInventory());
  auto worker = Thread::invoke("BlankInventoryTest", [] {
    auto value = &PlayerInventory::blankInventory();
    EXPECT_EQ(value, &PlayerInventory::blankInventory());
    return (uintptr_t)value;
  });
  EXPECT_NE((uintptr_t)inventory, worker.finish());
}

TEST(ItemTest, ItemDescriptorConstruction) {
  ItemDescriptor testItemDescriptor;

  testItemDescriptor = ItemDescriptor();

  testItemDescriptor = ItemDescriptor(Json());

  String nameOnly = "perfectlygenericitem";
  testItemDescriptor = ItemDescriptor(nameOnly);

  List<JsonArray> arrayFormats = List<JsonArray>{
      JsonArray{"perfectlygenericitem"},
      JsonArray{"perfectlygenericitem", 1},
      JsonArray{"perfectlygenericitem", 1, JsonObject()},
      JsonArray{"perfectlygenericitem", 1, JsonObject{{"testParameter", "testValue"}}}
    };

  for (auto arrayFormat : arrayFormats)
    testItemDescriptor = ItemDescriptor(arrayFormat);

  List<JsonObject> objectFormats = List<JsonObject>{
      JsonObject{{"name", "perfectlygenericitem"}},
      JsonObject{{"item", "perfectlygenericitem"}},
      JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}},
      JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}, {"parameters", JsonObject()}},
      JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}, {"parameters", JsonObject{{"testParameter", "testValue"}}}}
    };

  for (auto objectFormat : objectFormats)
    testItemDescriptor = ItemDescriptor(objectFormat);

  testItemDescriptor = ItemDescriptor("perfectlygenericitem", 1);
  testItemDescriptor = ItemDescriptor("perfectlygenericitem", 1, JsonObject{{"testParameter", "testValue"}});
}

TEST(ItemTest, ItemComparison) {
  auto itemDatabase = Root::singleton().itemDatabase();
  ItemPtr testItem = itemDatabase->item(ItemDescriptor("perfectlygenericitem", 1));
  ItemPtr testItemParams = itemDatabase->item(ItemDescriptor("perfectlygenericitem", 1, JsonObject{{"testParameter", "testValue"}}));

  List<ItemDescriptor> testItemDescriptors = List<ItemDescriptor>{
    ItemDescriptor("perfectlygenericitem", 1),
    ItemDescriptor(JsonArray{"perfectlygenericitem"}),
    ItemDescriptor(JsonArray{"perfectlygenericitem", 1}),
    ItemDescriptor(JsonArray{"perfectlygenericitem", 1, JsonObject()}),
    ItemDescriptor(JsonObject{{"name", "perfectlygenericitem"}}),
    ItemDescriptor(JsonObject{{"item", "perfectlygenericitem"}}),
    ItemDescriptor(JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}}),
    ItemDescriptor(JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}, {"parameters", JsonObject()}})
  };

  List<ItemDescriptor> testItemDescriptorsParams = List<ItemDescriptor>{
    ItemDescriptor(JsonArray{"perfectlygenericitem", 1, JsonObject{{"testParameter", "testValue"}}}),
    ItemDescriptor(JsonObject{{"name", "perfectlygenericitem"}, {"count", 1}, {"parameters", JsonObject{{"testParameter", "testValue"}}}})
  };

  // comparisons WITHOUT exactMatch
  for (ItemDescriptor const& id : testItemDescriptors) {
    EXPECT_TRUE(testItem->matches(id));
    EXPECT_TRUE(testItemParams->matches(id));
    EXPECT_TRUE(id.matches(testItem));
    EXPECT_TRUE(id.matches(testItemParams));
    for (ItemDescriptor const& id2 : testItemDescriptors)
      EXPECT_TRUE(id.matches(id2));
    for (ItemDescriptor const& id2 : testItemDescriptorsParams)
      EXPECT_TRUE(id.matches(id2));
  }
  for (ItemDescriptor const& id : testItemDescriptorsParams) {
    EXPECT_TRUE(testItem->matches(id));
    EXPECT_TRUE(testItemParams->matches(id));
    EXPECT_TRUE(id.matches(testItem));
    EXPECT_TRUE(id.matches(testItemParams));
    for (ItemDescriptor const& id2 : testItemDescriptors)
      EXPECT_TRUE(id.matches(id2));
    for (ItemDescriptor const& id2 : testItemDescriptorsParams)
      EXPECT_TRUE(id.matches(id2));
  }
  EXPECT_TRUE(testItem->matches(testItemParams));
  EXPECT_TRUE(testItemParams->matches(testItem));

  // comparisons WITH exactMatch
  for (ItemDescriptor const& id : testItemDescriptors) {
    EXPECT_FALSE(testItem->matches(id, true));
    EXPECT_FALSE(testItemParams->matches(id, true));
    EXPECT_FALSE(id.matches(testItem, true));
    EXPECT_FALSE(id.matches(testItemParams, true));
    for (ItemDescriptor const& id2 : testItemDescriptors)
      EXPECT_TRUE(id.matches(id2, true));
    for (ItemDescriptor const& id2 : testItemDescriptorsParams)
      EXPECT_FALSE(id.matches(id2, true));
  }
  for (ItemDescriptor const& id : testItemDescriptorsParams) {
    EXPECT_FALSE(testItem->matches(id, true));
    EXPECT_FALSE(testItemParams->matches(id, true));
    EXPECT_FALSE(id.matches(testItem, true));
    EXPECT_FALSE(id.matches(testItemParams, true));
    for (ItemDescriptor const& id2 : testItemDescriptors)
      EXPECT_FALSE(id.matches(id2, true));
    for (ItemDescriptor const& id2 : testItemDescriptorsParams)
      EXPECT_TRUE(id.matches(id2, true));
  }
  EXPECT_FALSE(testItem->matches(testItemParams, true));
  EXPECT_FALSE(testItemParams->matches(testItem, true));
  // Object items add an empty scriptStorage parameter on creation.
  EXPECT_TRUE(testItem->matches(testItem->descriptor(), true));
  EXPECT_TRUE(testItemParams->matches(testItemParams->descriptor(), true));
  EXPECT_TRUE(testItem->descriptor().matches(testItem, true));
  EXPECT_TRUE(testItemParams->descriptor().matches(testItemParams, true));
}

TEST(ItemTest, ConstructItems) {
  auto itemDatabase = Root::singleton().itemDatabase();

  for (auto itemName : itemDatabase->allItems())
    ItemPtr item = itemDatabase->item(ItemDescriptor(itemName, 1));
}

TEST(ItemTest, BuilderContextReuseIsOrderIndependent) {
  // Item builder scripts run in one reused Lua context per script. A build
  // must not observe state left by earlier builds: building every builder
  // item forwards and then in reverse must give identical configs. Builders
  // that draw from the engine-wide RNG (procedural weapon names, some mods)
  // differ even when built twice in a row with fresh contexts; those are
  // inherently nondeterministic and skipped.
  auto itemDatabase = Root::singleton().itemDatabase();
  List<String> builderItems;
  for (auto const& name : itemDatabase->allItems()) {
    auto config = itemDatabase->itemConfig(name, JsonObject(), {}, 1234);
    if (config.config.contains("builder"))
      builderItems.append(name);
  }
  ASSERT_FALSE(builderItems.empty());

  auto build = [&](String const& name) {
    auto config = itemDatabase->itemConfig(name, JsonObject(), 3.0f, 99);
    return make_pair(config.config, config.parameters);
  };

  StringMap<pair<Json, Json>> forward;
  StringSet nondeterministic;
  for (auto const& name : builderItems) {
    auto first = build(name);
    for (int i = 0; i < 8 && !nondeterministic.contains(name); ++i) {
      if (build(name) != first)
        nondeterministic.add(name);
    }
    forward[name] = first;
  }
  size_t compared = 0;
  for (auto it = builderItems.rbegin(); it != builderItems.rend(); ++it) {
    if (nondeterministic.contains(*it))
      continue;
    SCOPED_TRACE(it->utf8());
    EXPECT_EQ(forward[*it], build(*it));
    ++compared;
  }
  EXPECT_GT(compared, builderItems.size() / 2);
}
