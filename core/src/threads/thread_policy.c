#include <threads/threads.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>
#endif

int process_id(void) {
#ifdef _WIN32
  return (int)GetCurrentProcessId();
#else
  return (int)getpid();
#endif
}
