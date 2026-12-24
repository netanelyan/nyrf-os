/* shapes.c - points and rectangles, to try Code on: completions after . and
 * ->, signatures as you type a call, hovers, F12 to a definition and F2 to
 * rename. Press F5 to run it.
 *
 *   cc shapes.c && ./shapes
 */

#include <stdio.h>

/* A point on the screen, in pixels from the top left. */
typedef struct {
    int x, y;
} point_t;

/* A rectangle: where its top left corner is, and how big it is. */
typedef struct rect {
    point_t     origin;
    int         w, h;
    const char *name;
} rect_t;

/* The area of r, in square pixels. */
static int area(const rect_t *r)
{
    return r->w * r->h;
}

/* Whether p is inside r; its edges count as inside. */
static int contains(const rect_t *r, const point_t *p)
{
    return p->x >= r->origin.x && p->y >= r->origin.y && p->x <= r->origin.x + r->w && p->y <= r->origin.y + r->h;
}

/* r moved by dx and dy, in place. */
static void move_by(rect_t *r, int dx, int dy)
{
    r->origin.x += dx;
    r->origin.y += dy;
}

int main(void)
{
    rect_t  window;
    point_t click;
    window.origin.x = 10;
    window.origin.y = 20;
    window.w        = 640;
    window.h        = 480;
    window.name     = "window";
    click.x         = 100;
    click.y         = 200;
    printf("%s: %d square pixels\n", window.name, area(&window));
    printf("the click is %s\n", contains(&window, &click) ? "inside" : "outside");
    move_by(&window, 5, 5);
    printf("moved to %d,%d\n", window.origin.x, window.origin.y);
    return 0;
}
