/* snake: the arrows steer, q quits. A program drawing with the terminal's
 * escapes, reading keys as they come - and an ordinary process in every
 * other way. */
#include <nyrf.h>

#define W 40
#define H 18

static int body_x[W * H], body_y[W * H];

static void at(int x, int y, const char *s)
{
    printf("\x1b[%d;%dH%s", y + 2, x * 2 + 2, s);
}

int main(void)
{
    srand((uint32_t)uptime_ns());
    int len = 4, dx = 1, dy = 0, score = 0;
    for (int i = 0; i < len; i++) {
        body_x[i] = W / 2 - i, body_y[i] = H / 2;
    }
    int food_x = (int)(rand() % W), food_y = (int)(rand() % H);
    printf("\x1b[?1049h\x1b[?25l\x1b[2J");
    for (int y = -1; y <= H; y++) {
        for (int x = -1; x <= W; x++) {
            if (y == -1 || y == H || x == -1 || x == W) {
                at(x, y, "\x1b[38;5;240m\xe2\x96\x92\xe2\x96\x92\x1b[0m");
            }
        }
    }
    int over = 0;
    while (!over) {
        at(food_x, food_y, "\x1b[38;5;203m\xe2\x97\x8f \x1b[0m");
        at(body_x[0], body_y[0], "\x1b[38;5;114m\xe2\x96\x88\xe2\x96\x88\x1b[0m");
        printf("\x1b[%d;2H\x1b[1m score %d \x1b[0m  arrows steer, q quits", H + 3, score);
        const uint64_t frame = uptime_ns();
        int            key;
        while ((key = getkey(1)) != 0) {
            if (key == 'q') {
                over = 2;
            } else if (key == KEY_UP && dy == 0) {
                dx = 0, dy = -1;
            } else if (key == KEY_DOWN && dy == 0) {
                dx = 0, dy = 1;
            } else if (key == KEY_LEFT && dx == 0) {
                dx = -1, dy = 0;
            } else if (key == KEY_RIGHT && dx == 0) {
                dx = 1, dy = 0;
            }
        }
        const int64_t wait = 110 - (int64_t)((uptime_ns() - frame) / 1000000) - score;
        sleep_ms((uint64_t)(wait > 40 ? wait : 40));
        const int nx = body_x[0] + dx, ny = body_y[0] + dy;
        if (nx < 0 || ny < 0 || nx >= W || ny >= H) {
            over = 1;
            break;
        }
        for (int i = 0; i < len; i++) {
            if (body_x[i] == nx && body_y[i] == ny) {
                over = 1;
            }
        }
        if (nx == food_x && ny == food_y) {
            len = len < W * H - 1 ? len + 1 : len;
            score++;
            food_x = (int)(rand() % W), food_y = (int)(rand() % H);
        } else {
            at(body_x[len - 1], body_y[len - 1], "  ");
        }
        for (int i = len - 1; i > 0; i--) {
            body_x[i] = body_x[i - 1], body_y[i] = body_y[i - 1];
        }
        body_x[0] = nx, body_y[0] = ny;
    }
    printf("\x1b[?25h\x1b[?1049l");
    printf("snake: %s, score %d\n", over == 2 ? "quit" : "crashed", score);
    return 0;
}
