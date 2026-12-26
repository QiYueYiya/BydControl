#include "byd_port.h"

#include <string.h>

static byd_port_crypto_t crypto_ops;
static byd_port_time_t time_ops;
static byd_port_random_t random_ops;

void byd_port_set_crypto(const byd_port_crypto_t *crypto)
{
  if (crypto) {
    crypto_ops = *crypto;
  } else {
    memset(&crypto_ops, 0, sizeof(crypto_ops));
  }
}

const byd_port_crypto_t *byd_port_crypto(void)
{
  return &crypto_ops;
}

void byd_port_set_time(const byd_port_time_t *time)
{
  if (time) {
    time_ops = *time;
  } else {
    memset(&time_ops, 0, sizeof(time_ops));
  }
}

int64_t byd_port_now_ms(void)
{
  return time_ops.now_ms ? time_ops.now_ms(time_ops.ctx) : 0;
}

void byd_port_set_random(const byd_port_random_t *random)
{
  if (random) {
    random_ops = *random;
  } else {
    memset(&random_ops, 0, sizeof(random_ops));
  }
}

bool byd_port_random(uint8_t *out, size_t len)
{
  if (!out || !len) return false;
  return random_ops.random_bytes ? random_ops.random_bytes(random_ops.ctx, out, len) : false;
}

void byd_zeroize(void *data, size_t len)
{
  if (!data || !len) return;
  volatile uint8_t *p = (volatile uint8_t *)data;
  while (len--) *p++ = 0;
}
