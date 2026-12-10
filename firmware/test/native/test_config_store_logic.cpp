#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "balansun_actions_json_nvs.h"
#include "balansun_config_store_logic.h"
#include "storage_eeprom_layout.h"

TEST(ConfigStoreLogic, DomainsTileImageWithoutGaps) {
  const ConfigDomain *d = balansun_config_domains();
  // First domain starts at 0, each domain is contiguous, last ends at kEepromSize.
  EXPECT_EQ(d[0].start, 0);
  int expected = 0;
  int total = 0;
  for (int i = 0; i < kBalansunConfigDomainCount; i++) {
    EXPECT_EQ(d[i].start, expected) << "domain " << i << " not contiguous";
    EXPECT_GT(d[i].len, 0);
    expected = d[i].start + d[i].len;
    total += d[i].len;
  }
  EXPECT_EQ(expected, kEepromSize);
  EXPECT_EQ(total, kEepromSize);
}

TEST(ConfigStoreLogic, Crc32KnownVector) {
  const char *s = "123456789";
  EXPECT_EQ(balansun_config_crc32(reinterpret_cast<const uint8_t *>(s), 9), 0xCBF43926u);
}

TEST(ConfigStoreLogic, Crc32EmptyAndStable) {
  uint8_t buf[16] = {0};
  const uint32_t a = balansun_config_crc32(buf, 16);
  const uint32_t b = balansun_config_crc32(buf, 16);
  EXPECT_EQ(a, b);
}

TEST(ConfigStoreLogic, OnlyTouchedDomainChangesCrc) {
  std::vector<uint8_t> img(static_cast<size_t>(kEepromSize), 0);
  const ConfigDomain *d = balansun_config_domains();

  uint32_t before[kBalansunConfigDomainCount];
  for (int i = 0; i < kBalansunConfigDomainCount; i++) {
    before[i] = balansun_config_crc32(img.data() + d[i].start, d[i].len);
  }

  // Mutate one byte inside the "params" domain (index 2).
  img[d[2].start + 5] ^= 0xAA;

  for (int i = 0; i < kBalansunConfigDomainCount; i++) {
    const uint32_t after = balansun_config_crc32(img.data() + d[i].start, d[i].len);
    if (i == 2) {
      EXPECT_NE(after, before[i]) << "params domain CRC should change";
    } else {
      EXPECT_EQ(after, before[i]) << "untouched domain " << i << " CRC should be stable";
    }
  }
}

TEST(ActionsJsonNvs, BlobEntriesCountHeadersAndIndex) {
  EXPECT_EQ(balansun_nvs_blob_entries(1), 3u);  // 1 data entry + chunk header + blob index
  EXPECT_EQ(balansun_nvs_blob_entries(32), 3u);
  EXPECT_EQ(balansun_nvs_blob_entries(33), 4u);
  EXPECT_EQ(balansun_nvs_blob_entries(125 * 32), 127u);
  EXPECT_EQ(balansun_nvs_blob_entries(125 * 32 + 1), 129u);  // spills into a second chunk
}

TEST(ActionsJsonNvs, GrowthMustLeaveRoomForTheNextSaves) {
  const size_t params = static_cast<size_t>(kEepromSize - kEepromAdrParaActions);
  const size_t reserve = balansun_nvs_blob_entries(params);
  constexpr size_t kPage = 126;  // kept free by NVS for compaction
  // Not larger than the stored blob: always allowed.
  EXPECT_TRUE(balansun_actions_json_nvs_fits(0, 2000, 2000, params));
  EXPECT_TRUE(balansun_actions_json_nvs_fits(0, 2000, 1500, params));
  // A first 1 KB save must leave room for the params rewrite after it.
  const size_t a1k = balansun_nvs_blob_entries(1024);
  EXPECT_TRUE(balansun_actions_json_nvs_fits(kPage + a1k + reserve, 0, 1024, params));
  EXPECT_FALSE(balansun_actions_json_nvs_fits(kPage + a1k + reserve - 1, 0, 1024, params));
  // An 8 KB set: fitting once is not enough, its own same-size rewrite must fit afterwards too.
  const size_t a8k = balansun_nvs_blob_entries(8192);
  EXPECT_FALSE(balansun_actions_json_nvs_fits(kPage + a8k + reserve, 0, 8192, params));
  EXPECT_TRUE(balansun_actions_json_nvs_fits(kPage + 2 * a8k, 0, 8192, params));
  // Growing an existing blob only needs its extra entries on top of the reserve.
  const size_t extra = balansun_nvs_blob_entries(1100) - balansun_nvs_blob_entries(1000);
  EXPECT_TRUE(balansun_actions_json_nvs_fits(kPage + reserve + extra, 1000, 1100, params));
  EXPECT_FALSE(balansun_actions_json_nvs_fits(kPage + reserve + extra - 1, 1000, 1100, params));
  EXPECT_FALSE(balansun_actions_json_nvs_fits(kPage - 1, 0, 64, params));
}
