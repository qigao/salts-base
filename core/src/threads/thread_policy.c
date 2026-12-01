#include <threads/threads.h>
#include <atomic/atomic.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>
#endif

static atomic_int g_single_threaded = 0;

void sync_set_single_threaded(int enabled) {
  atomic_store_explicit(&g_single_threaded, enabled, memory_order_release);
}

int sync_is_single_threaded(void) {
  return atomic_load_explicit(&g_single_threaded, memory_order_acquire);
}

int process_id(void) {
#ifdef _WIN32
  return (int)GetCurrentProcessId();
#else
  return (int)getpid();
#endif
}
