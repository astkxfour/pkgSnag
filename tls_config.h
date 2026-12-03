/* Extra mbedTLS settings, applied on top of the default config.
 * We supply our own randomness (tls_entropy in main.c) because the PS5's
 * FreeBSD-11-based libc may not expose the usual sources. */
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
