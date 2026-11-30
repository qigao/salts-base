#ifndef SALTS_MEDIA_API_H
#define SALTS_MEDIA_API_H

#if defined(SALTS_MEDIA_TEST_STATIC)
  #define SALTS_MEDIA_API
#elif defined(_WIN32) && defined(SALTS_MEDIA_BUILD)
  #define SALTS_MEDIA_API __declspec(dllexport)
#elif defined(_WIN32)
  #define SALTS_MEDIA_API __declspec(dllimport)
#elif defined(__GNUC__) && __GNUC__ >= 4
  #define SALTS_MEDIA_API __attribute__((visibility("default")))
#else
  #define SALTS_MEDIA_API
#endif

#endif /* SALTS_MEDIA_API_H */
