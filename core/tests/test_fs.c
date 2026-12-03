#include <tinytest.h>
#include <file/fs.h>
#include <memory/mmap.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
static int legacy_test_fs_c(void) {
  char tmp[1024] = {0}, path[1400] = {0}, name[120] = {0};
  const char body[] = "salts core fs native\n";
  fs_buf_t input = fs_buf_init((char *)body, sizeof(body) - 1u);
  fs_buf_t output = {0};
  fs_root_t *root = NULL;
  fs_root_file_t *file = NULL;
  char scratch[128] = {0};
  int bytes;
#ifdef _WIN32
  unsigned long pid = GetCurrentProcessId();
#else
  unsigned long pid = (unsigned long)getpid();
#endif
  if (fs_get_tmpdir(tmp, sizeof(tmp))) return 1;
  if (snprintf(name, sizeof(name), "core-fs-%lu", pid) < 0) return 2;
  if (fs_path_join(path, sizeof(path), tmp, name)) return 3;
  if (fs_write_file(path, &input)) return 4;
  if (fs_read_file(path, &output)) return 5;
  if (output.len != sizeof(body) - 1u ||
      memcmp(output.base, body, sizeof(body) - 1u)) return 6;
  fs_buf_free(&output);
  if (fs_root_open(tmp, &root) || !root) return 7;
  if (fs_root_file_open(root, name, SALTS_FS_O_RDONLY, 0, &file) || !file)
    return 8;
  bytes = fs_root_file_read(file, scratch, sizeof(scratch));
  if (bytes != (int)(sizeof(body) - 1u) ||
      memcmp(scratch, body, sizeof(body) - 1u)) return 9;
  if (fs_root_file_close(file)) return 10;
  file = NULL;
  if (fs_root_file_open(root, "../forbidden", SALTS_FS_O_RDONLY, 0, &file) == 0 ||
      file != NULL) return 11;
  if (fs_root_close(root)) return 12;
  if (fs_unlink(path)) return 13;

  /* UTF-8 non-ASCII path + mmap range/group close contract */
  {
    char utf8_name[160] = {0};
    char utf8_path[1400] = {0};
    fs_stat_t st = {0};
    mmap_t map;
    mmap_group_t group;
    const char *group_paths[1];

    if (snprintf(utf8_name, sizeof(utf8_name), "core-fs-\xE6\xB5\x8B\xE8\xAF\x95-%lu.bin", pid) < 0)
      return 14;
    if (fs_path_join(utf8_path, sizeof(utf8_path), tmp, utf8_name)) return 15;
    if (fs_write_file(utf8_path, &input)) return 16;
    if (fs_stat(utf8_path, &st) != 0 || st.size != sizeof(body) - 1u) {
      fs_unlink(utf8_path);
      return 17;
    }

    mmap_init(&map);
    if (mmap_open_range(&map, utf8_path, 2, 0, SALTS_MMAP_WRITE) != SALTS_MMAP_OK) {
      fs_unlink(utf8_path);
      return 18;
    }
    if (mmap_from_fd(&map, 0, 0, 0, SALTS_MMAP_READ) != SALTS_MMAP_EEXIST) {
      mmap_close(&map);
      fs_unlink(utf8_path);
      return 180;
    }
    if (map.length != sizeof(body) - 3u || memcmp(map.data, body + 2, map.length) != 0) {
      mmap_close(&map);
      fs_unlink(utf8_path);
      return 19;
    }
    if (mmap_sync(&map, false) != SALTS_MMAP_OK ||
        mmap_sync_range(&map, 1u, 3u, false) != SALTS_MMAP_OK) {
      mmap_close(&map);
      fs_unlink(utf8_path);
      return 195;
    }
    if (mmap_sync_range(&map, 1u, SIZE_MAX, false) != SALTS_MMAP_EINVAL) {
      mmap_close(&map);
      fs_unlink(utf8_path);
      return 20;
    }
    mmap_close(&map);

    {
      char dir_buf[64] = {0};
      char base_buf[64] = {0};
      if (fs_path_dirname("/a/b/", dir_buf, sizeof(dir_buf)) != 0 ||
          strcmp(dir_buf, "/a") != 0) {
        fs_unlink(utf8_path);
        return 24;
      }
      if (fs_path_basename("/a/b/", base_buf, sizeof(base_buf)) != 0 ||
          strcmp(base_buf, "b") != 0) {
        fs_unlink(utf8_path);
        return 25;
      }
      if (fs_path_dirname("", dir_buf, 1u) != -ENAMETOOLONG ||
          fs_path_basename("", base_buf, 1u) != -ENAMETOOLONG) {
        fs_unlink(utf8_path);
        return 26;
      }
#ifdef _WIN32
      if (fs_path_dirname("C:\\foo", dir_buf, sizeof(dir_buf)) != 0 ||
          strcmp(dir_buf, "C:\\") != 0) {
        fs_unlink(utf8_path);
        return 27;
      }
#endif
    }

    mmap_group_init(&group);
    group_paths[0] = utf8_path;
    if (mmap_group_open(&group, group_paths, 1u, SALTS_MMAP_READ) != SALTS_MMAP_OK) {
      fs_unlink(utf8_path);
      return 21;
    }
    if (memcmp(group.data, body, sizeof(body) - 1u) != 0) {
      mmap_group_close(&group);
      fs_unlink(utf8_path);
      return 22;
    }
    mmap_group_close(&group);

    if (fs_unlink(utf8_path)) return 23;
  }

  puts("Salts::Core root ownership and path rejection PASS");
  return 0;
}

spec("Core real FS root and path exclusion") {
  it("runs all original source assertions and preserves exit status") {
    const int result = legacy_test_fs_c();
    check(result == 0, "original native contract returned %d", result);
  }
}
