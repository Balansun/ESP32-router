#pragma once

#include <cstddef>
#include <string>

/**
 * Sidecar NVS storage for the actions JSON: its size varies with the number of actions and
 * periods and can exceed the EEPROM extension tail, which then keeps only an empty marker.
 */
bool balansun_actions_json_nvs_save(const char *json, size_t len);
bool balansun_actions_json_nvs_load(std::string &out);

/** NVS entries a blob of `len` bytes takes: 32-byte data entries, a header per page chunk, an index. */
inline size_t balansun_nvs_blob_entries(size_t len) {
  constexpr size_t kEntryBytes = 32;
  constexpr size_t kChunkDataEntries = 125;  // 126 entries per page, one of them the chunk header
  const size_t data = (len + kEntryBytes - 1) / kEntryBytes;
  const size_t chunks = data == 0 ? 1 : (data + kChunkDataEntries - 1) / kChunkDataEntries;
  return data + chunks + 1;
}

/**
 * Whether the actions blob may grow from `stored_len` to `new_len` bytes. NVS writes a blob's new
 * version before it frees the old one, so the room left after this save must still hold the largest
 * fixed config blob (`reserve_len`, the params domain) and a same-size rewrite of the actions blob;
 * else every later settings save fails. `free_entries` is nvs_get_stats().free_entries, which also
 * counts erased entries and the page NVS keeps free for compaction.
 */
inline bool balansun_actions_json_nvs_fits(size_t free_entries, size_t stored_len, size_t new_len,
                                           size_t reserve_len) {
  if (new_len <= stored_len) return true;  // not larger: no less room than now
  constexpr size_t kPageEntries = 126;
  if (free_entries < kPageEntries) return false;
  const size_t usable = free_entries - kPageEntries;
  const size_t grow =
      balansun_nvs_blob_entries(new_len) - (stored_len ? balansun_nvs_blob_entries(stored_len) : 0);
  if (usable < grow) return false;
  const size_t reserve = balansun_nvs_blob_entries(reserve_len);
  const size_t rewrite = balansun_nvs_blob_entries(new_len);
  return usable - grow >= (reserve > rewrite ? reserve : rewrite);
}
