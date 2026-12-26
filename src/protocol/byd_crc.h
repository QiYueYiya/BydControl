#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// CRC-8: polynomial 0x07, initial value 0x00, no final XOR.
uint8_t byd_crc8(const uint8_t *data, size_t len);

// CRC-32: reflected polynomial 0xEDB88320, initial 0xFFFFFFFF, final XOR.
uint32_t byd_crc32(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
