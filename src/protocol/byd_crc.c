#include "byd_crc.h"

uint8_t byd_crc8(const uint8_t *data, size_t len)
{
  uint8_t crc = 0;
  while (len--) {
    crc ^= *data++;
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (uint8_t)((crc << 1) ^ ((crc & 0x80) ? 0x07 : 0));
    }
  }
  return crc;
}

uint32_t byd_crc32(const uint8_t *data, size_t len)
{
  uint32_t crc = UINT32_MAX;
  while (len--) {
    crc ^= *data++;
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
  }
  return crc ^ UINT32_MAX;
}
