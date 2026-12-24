/* SVG: to come. */
#include <kernel/image.h>

int svg_size(const char *svg, size_t len, int *w, int *h)
{
    (void)svg, (void)len;
    *w = *h = 0;
    return 0;
}

surface_t *svg_render(const char *svg, size_t len, int w, int h, const char **why)
{
    (void)svg, (void)len, (void)w, (void)h;
    *why = "SVG is not drawn yet";
    return NULL;
}
