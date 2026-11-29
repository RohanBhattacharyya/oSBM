// Standalone Linux regression for the vendored allocator's diagnostics.
// Include the implementation to exercise the cache lock without adding a
// test-only API to rpmalloc. Build with scripts/ci/test-rpmalloc-occupancy.sh.
#include "rpmalloc.c"
#include <pthread.h>
#include <stdio.h>
#include <time.h>

static atomic32_t reporter_started;
static atomic32_t reporter_finished;

static void* report(void* unused) {
  (void)unused;
  char buffer[512];
  atomic_store32_release(&reporter_started, 1);
  rpmalloc_occupancy_report(buffer, sizeof(buffer));
  atomic_store32_release(&reporter_finished, 1);
  return NULL;
}

int main(void) {
  if (rpmalloc_initialize() != 0)
    return 1;

  // Model a cache mutation in progress: the writer owns the cache lock and
  // has temporarily detached/unmapped an overflow entry. An unlocked reader
  // must not dereference this inaccessible span.
  global_cache_t* cache = &_memory_span_cache[0];
  void* guard = mmap(NULL, _memory_page_size, PROT_NONE,
      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (guard == MAP_FAILED)
    return 2;
  while (!atomic_cas32_acquire(&cache->lock, 1, 0))
    _rpmalloc_spin();
  cache->overflow = (span_t*)guard;

  pthread_t thread;
  if (pthread_create(&thread, NULL, report, NULL) != 0)
    return 3;
  while (!atomic_load32(&reporter_started))
    _rpmalloc_spin();
  struct timespec delay = {0, 100000000};
  nanosleep(&delay, NULL);
  int finished_while_locked = atomic_load32(&reporter_finished);

  cache->overflow = NULL;
  atomic_store32_release(&cache->lock, 0);
  pthread_join(thread, NULL);
  munmap(guard, _memory_page_size);
  if (finished_while_locked || !atomic_load32(&reporter_finished))
    return 4;

  // Small buffers must be safely truncated, not used as an offset beyond
  // their capacity (snprintf returns the required length).
  char short_buffer[1];
  rpmalloc_occupancy_report(short_buffer, sizeof(short_buffer));
  if (short_buffer[0] != '\0')
    return 5;
  rpmalloc_finalize();
  puts("rpmalloc occupancy regression passed");
  return 0;
}
