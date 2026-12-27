#include <stdint.h>
#include <stdlib.h>

/* Lightweight, ISR-safe, zero-heap PRNG overriding newlib's rand()/srand()
 * (which otherwise call malloc(24) -> _sbrk() on first invocation!). */
static uint32_t g_olearia_rng_state = 0x12345678u;

void srand(unsigned int seed)
{
    g_olearia_rng_state = (seed == 0u) ? 0x12345678u : seed;
}

int rand(void)
{
    uint32_t x = g_olearia_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_olearia_rng_state = x;
    return (int)(x & (uint32_t)RAND_MAX);
}
