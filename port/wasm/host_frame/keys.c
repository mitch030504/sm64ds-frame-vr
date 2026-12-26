/* port/wasm/host_frame/keys.c -- the keyboard's keys and its picture; xr.c shows it and points at it.
   Test: cc -DTEST keys.c -o /var/tmp/keys && /var/tmp/keys [OUT.ppm] */
#include <string.h>
#include "keys.h"

typedef struct { const char *low, *high; int16_t vk; uint8_t row, at, wide; } Key;      /* at, wide: in sixteenths of the width */
#define K1(r, a, s, v) {s, s, v, r, a, 1}
#define K2(r, a, s, t, v) {s, t, v, r, a, 1}
char keys_say[4][16];
static const Key g_key[] = {
    {"Photo", 0, 'P', 0, 0, 2}, {"HUD", 0, 0x70, 0, 2, 1}, {"Camera", 0, 'V', 0, 3, 2}, {"Map", 0, 'M', 0, 5, 1},
    {"Chat", 0, 'T', 0, 6, 2}, {"Party", 0, 'O', 0, 8, 2}, {"Stats", 0, 0x72, 0, 10, 2}, {"Report", 0, 0x75, 0, 12, 2}, {"Close", 0, KEYS_CLOSE, 0, 14, 2},
    {"Hero", 0, 0x73, 1, 0, 2}, {"Save", 0, 0x77, 1, 2, 2}, {"Load", 0, 0x78, 1, 4, 2}, {"Debug", 0, 0x74, 1, 6, 2},
    {"List", 0, 9, 1, 8, 2}, {"Esc", 0, 0x1B, 1, 10, 2}, {"<", "<", 0x25, 1, 12, 1}, {">", ">", 0x27, 1, 13, 1}, {"^", "^", 0x26, 1, 14, 1}, {"v", "v", 0x28, 1, 15, 1},
    K2(2, 0, "1", "!", '1'), K2(2, 1, "2", "@", '2'), K2(2, 2, "3", "#", '3'), K2(2, 3, "4", "$", '4'), K2(2, 4, "5", "%", '5'), K2(2, 5, "6", "^", '6'),
    K2(2, 6, "7", "&", '7'), K2(2, 7, "8", "*", '8'), K2(2, 8, "9", "(", '9'), K2(2, 9, "0", ")", '0'), K2(2, 10, "-", "_", 0xBD), K2(2, 11, "=", "+", 0xBB), {"Back", 0, 8, 2, 12, 4},
    K2(3, 0, "q", "Q", 'Q'), K2(3, 1, "w", "W", 'W'), K2(3, 2, "e", "E", 'E'), K2(3, 3, "r", "R", 'R'), K2(3, 4, "t", "T", 'T'), K2(3, 5, "y", "Y", 'Y'),
    K2(3, 6, "u", "U", 'U'), K2(3, 7, "i", "I", 'I'), K2(3, 8, "o", "O", 'O'), K2(3, 9, "p", "P", 'P'), K2(3, 10, "[", "{", 0xDB), K2(3, 11, "]", "}", 0xDD), {"Enter", 0, 13, 3, 12, 4},
    {"Shift", 0, KEYS_SHIFT, 4, 0, 2}, K2(4, 2, "a", "A", 'A'), K2(4, 3, "s", "S", 'S'), K2(4, 4, "d", "D", 'D'), K2(4, 5, "f", "F", 'F'), K2(4, 6, "g", "G", 'G'),
    K2(4, 7, "h", "H", 'H'), K2(4, 8, "j", "J", 'J'), K2(4, 9, "k", "K", 'K'), K2(4, 10, "l", "L", 'L'), K2(4, 11, ";", ":", 0xBA), K2(4, 12, "'", "\"", 0xDE), K2(4, 13, "\\", "|", 0xDC), {"Del", 0, 0x2E, 4, 14, 2},
    K2(5, 0, "z", "Z", 'Z'), K2(5, 1, "x", "X", 'X'), K2(5, 2, "c", "C", 'C'), K2(5, 3, "v", "V", 'V'), K2(5, 4, "b", "B", 'B'), K2(5, 5, "n", "N", 'N'), K2(5, 6, "m", "M", 'M'),
    K2(5, 7, ",", "<", 0xBC), K2(5, 8, ".", ">", 0xBE), K2(5, 9, "/", "?", 0xBF), {"Paste", 0, KEYS_CTRL | 'V', 5, 10, 2}, {"Space", 0, 32, 5, 12, 4},
    {keys_say[0], 0, KEYS_VIEW, 6, 0, 4}, {keys_say[1], 0, KEYS_VIEW + 1, 6, 4, 4}, {keys_say[2], 0, KEYS_VIEW + 2, 6, 8, 4}, {keys_say[3], 0, KEYS_VIEW + 3, 6, 12, 4}};
enum { N = sizeof g_key / sizeof *g_key, ROWS = 7, UNIT = KEYS_W / 16, TALL = (KEYS_H - 16) / ROWS };

/* 5 x 7 points a letter, from the left, the lowest bit on top: ' ' to '~' */
static const uint8_t g_font[95][5] = {
    {0,0,0,0,0},{0,0,95,0,0},{0,7,0,7,0},{20,127,20,127,20},{36,42,127,42,18},{35,19,8,100,98},{54,73,86,32,80},{0,8,7,3,0},{0,28,34,65,0},{0,65,34,28,0},{42,28,127,28,42},{8,8,62,8,8},{0,128,112,48,0},{8,8,8,8,8},{0,0,96,96,0},{32,16,8,4,2},
    {62,81,73,69,62},{0,66,127,64,0},{114,73,73,73,70},{33,65,73,77,51},{24,20,18,127,16},{39,69,69,69,57},{60,74,73,73,49},{65,33,17,9,7},{54,73,73,73,54},{70,73,73,41,30},{0,0,20,0,0},{0,64,52,0,0},{0,8,20,34,65},{20,20,20,20,20},{0,65,34,20,8},{2,1,89,9,6},
    {62,65,93,89,78},{124,18,17,18,124},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,65,62},{127,73,73,73,65},{127,9,9,9,1},{62,65,65,81,115},{127,8,8,8,127},{0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},{127,2,28,2,127},{127,4,8,16,127},{62,65,65,65,62},
    {127,9,9,9,6},{62,65,81,33,94},{127,9,25,41,70},{38,73,73,73,50},{3,1,127,1,3},{63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},{3,4,120,4,3},{97,89,73,77,67},{0,127,65,65,65},{2,4,8,16,32},{0,65,65,65,127},{4,2,1,2,4},{64,64,64,64,64},
    {0,3,7,8,0},{32,84,84,120,64},{127,40,68,68,56},{56,68,68,68,40},{56,68,68,40,127},{56,84,84,84,24},{0,8,126,9,2},{24,164,164,156,120},{127,8,4,4,120},{0,68,125,64,0},{32,64,64,61,0},{127,16,40,68,0},{0,65,127,64,0},{124,4,120,4,120},{124,8,4,4,120},{56,68,68,68,56},
    {252,24,36,36,24},{24,36,36,24,252},{124,8,4,4,8},{72,84,84,84,36},{4,4,63,68,36},{60,64,64,32,124},{28,32,64,32,28},{60,64,48,64,60},{68,40,16,40,68},{76,144,144,144,124},{68,100,84,76,68},{0,8,54,65,0},{0,0,119,0,0},{0,65,54,8,0},{2,1,2,4,2}};

static void box(uint32_t *px, int x0, int y0, int x1, int y1, uint32_t c) { for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) px[y * KEYS_W + x] = c; }
void keys_text(uint32_t *px, int wide, int x, int y, int dot, const char *s, uint32_t colour)
{
    for (; *s; ++s, x += 6 * dot) {
        const uint8_t *l = g_font[*s >= 32 && *s < 127 ? *s - 32 : '?' - 32];
        for (int c = 0; c < 5 * dot; ++c) for (int b = 0; b < 8 * dot; ++b) if (l[c / dot] >> b / dot & 1) px[(y + b) * wide + x + c] = colour;
    }
}
static void place(const Key *k, int r[4]) { r[0] = k->at * UNIT + 4; r[1] = 8 + k->row * TALL + 4; r[2] = (k->at + k->wide) * UNIT - 4; r[3] = 8 + (k->row + 1) * TALL - 4; }

void keys_draw(uint32_t *px, int shift, int down)
{
    box(px, 0, 0, KEYS_W, KEYS_H, 0xF0181C28u);
    for (int i = 0; i < N; ++i) {
        const Key *k = &g_key[i];
        const char *s = shift && k->high ? k->high : k->low;
        const int n = (int)strlen(s), dot = n > 1 ? 3 : 4;
        int r[4];
        place(k, r);
        box(px, r[0], r[1], r[2], r[3], i == down ? 0xFFF0B020u : k->vk == KEYS_SHIFT && shift ? 0xFFB07818u : k->row < 2 ? 0xFF2C4A78u : k->row == 6 ? 0xFF3C6040u : 0xFF3A4054u);
        keys_text(px, KEYS_W, (r[0] + r[2] - (6 * n - 1) * dot) / 2, (r[1] + r[3] - 7 * dot) / 2, dot, s, 0xFFFFFFFFu);
    }
}

int keys_at(int x, int y)
{
    for (int i = 0, r[4]; i < N; ++i) { place(&g_key[i], r); if (x >= r[0] - 4 && x < r[2] + 4 && y >= r[1] - 4 && y < r[3] + 4) return i; }
    return -1;
}
int keys_vk(int key) { return key >= 0 && key < N ? g_key[key].vk : 0; }
int keys_named(const char *name) { for (int i = N; i--;) if (!(g_key[i].row == 6 ? strncmp(g_key[i].low, name, strlen(name)) : strcmp(g_key[i].low, name))) return i; return -1; }

#ifdef TEST
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v)
{
    uint32_t *px = malloc(4 * KEYS_W * KEYS_H);
    for (int i = 0; i < 4; ++i) strcpy(keys_say[i], (const char *[]){"View: Mario", "Turn: smooth", "Edges: darker", "World: 150%"}[i]);
    for (int i = 0, r[4]; i < N; ++i) {                      /* every key is found by its own middle, and all fit */
        place(&g_key[i], r);
        assert(r[0] >= 0 && r[1] >= 0 && r[2] <= KEYS_W && r[3] <= KEYS_H && keys_at((r[0] + r[2]) / 2, (r[1] + r[3]) / 2) == i);
        assert((6 * (int)strlen(g_key[i].low) - 1) * (strlen(g_key[i].low) > 1 ? 3 : 4) < r[2] - r[0]);
    }
    for (int row = 0; row < ROWS; ++row) { int n = 0; for (int i = 0; i < N; ++i) n += g_key[i].row == row ? g_key[i].wide : 0; assert(n == 16); }
    assert(keys_at(-1, 5) == -1 && keys_at(5, KEYS_H) == -1 && keys_vk(keys_named("q")) == 'Q' && keys_vk(keys_named("Enter")) == 13 && keys_named("nothing") == -1);
    keys_draw(px, 1, keys_named("Enter"));
    if (c > 1) { FILE *f = fopen(v[1], "wb"); fprintf(f, "P6 %d %d 255\n", KEYS_W, KEYS_H); for (int i = 0; i < KEYS_W * KEYS_H; ++i) { fputc(px[i] >> 16 & 255, f); fputc(px[i] >> 8 & 255, f); fputc(px[i] & 255, f); } fclose(f); }
    puts("keys: ok");
}
#endif
