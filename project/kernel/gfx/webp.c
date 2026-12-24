/* WebP: to come. */
#include <kernel/image.h>

surface_t *webp_decode(const uint8_t *data, size_t len, const char **why)
{
    (void)data, (void)len;
    *why = "WebP is not decoded yet";
    return NULL;
}
