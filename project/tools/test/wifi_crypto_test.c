/* WPA2's cryptography against the published test vectors, on the host.
 *
 * The kernel's SHA-1, HMAC and AES (kernel/lib/crypto.c) and Wi-Fi's own
 * (kernel/net/wifi/wpa_crypto.c) compiled as they are, and
 * wpa_crypto_selftest() run: FIPS 180-4 and RFC 2202 for SHA-1 and HMAC,
 * FIPS 197 for AES both ways, 802.11's own vectors for the passphrase's
 * PSK, the PRF and CCMP, RFC 3394 for the key wrap and RFC 3610 for CCM.
 * The kernel runs the same function when a radio first attaches.
 *
 *   cc -O1 -Wall -Wextra -I include -o build/wifi_crypto_test tools/test/wifi_crypto_test.c && build/wifi_crypto_test
 *
 * from project/, with GCC or clang on Linux, or MSYS2's clang on Windows
 * (make check-wifi does that). */

#define CRYPTO_HOST_TEST
#include "../../kernel/lib/crypto.c"
#include "../../kernel/net/wifi/wpa_crypto.c"

#include <stdio.h>
#include <time.h>

static void say(const char *what, int ok)
{
    printf("  %-52s %s\n", what, ok ? "ok" : "FAILED");
}

int main(void)
{
    printf("wifi crypto: the test vectors\n");
    const int bad = wpa_crypto_selftest(say);

    /* What a passphrase costs: PBKDF2 is 8192 HMACs by design. */
    const clock_t t0 = clock();
    uint8_t       psk[32];
    for (int i = 0; i < 10; i++) {
        wpa_psk("correct horse battery", 21, (const uint8_t *)"nyrf-home", 9, psk);
    }
    printf("  one passphrase to its PSK: %.1f ms\n", (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC / 10);
    printf("wifi crypto: %s\n", bad == 0 ? "all passed" : "FAILED");
    return bad == 0 ? 0 : 1;
}
