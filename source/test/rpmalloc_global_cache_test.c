// Standalone regression for the vendored allocator's global span cache with
// the Android cache caps. Build with scripts/ci/test-rpmalloc-occupancy.sh.
// Includes the implementation so the cache can be driven directly.
#include "rpmalloc.c"
#include <stdio.h>

int main(void) {
  if (rpmalloc_initialize() != 0)
    return 1;

  // Fill the 2-span class exactly to its limit. Before the cache was sized
  // for the large-span limit, the last insert landed on the overflow head.
  size_t const spanCount = 2;
  size_t const limit = GLOBAL_CACHE_MULTIPLIER * THREAD_SPAN_LARGE_CACHE_LIMIT(spanCount);
  global_cache_t* cache = &_memory_span_cache[spanCount - 1];

  // The spans are never dereferenced while the count stays within the limit.
  span_t* spans[256];
  if (limit > sizeof(spans) / sizeof(spans[0]))
    return 2;
  for (size_t i = 0; i < limit; ++i)
    spans[i] = (span_t*)(uintptr_t)(0x1000 * (i + 1));
  cache->count = 0;
  cache->overflow = NULL;
  _rpmalloc_global_cache_insert_spans(spans, spanCount, limit);

  int result = 0;
  if (cache->overflow != NULL)
    result = 3;
  else if (cache->count != limit)
    result = 4;

  // Drop the fake spans so finalize does not unmap them.
  cache->count = 0;
  cache->overflow = NULL;
  rpmalloc_finalize();
  if (result == 0)
    puts("rpmalloc global cache regression passed");
  return result;
}
