#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspaudio.h>
#include <psppower.h>
#include <pspiofilemgr.h>
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("LumenDrift", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);

#define WW 1100.0f
#define WH 700.0f
#define TAU 6.2831853f
#define MAXE 128
#define NL 15
#define MAXSEG 24
#define RGBA(r,g,b,a) ((unsigned)(r)|((unsigned)(g)<<8)|((unsigned)(b)<<16)|((unsigned)(a)<<24))

static volatile int running = 1;
static unsigned __attribute__((aligned(16))) list[262144];

/* ---------- HOME ---------- */
static int exit_cb(int a, int b, void *c) { running = 0; return 0; }
static int cb_thread(SceSize n, void *p) {
    int id = sceKernelCreateCallback("exit", exit_cb, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}

/* ---------- звук ---------- */
static short sine[1024];
static volatile int snd_vol = 70, snd_layer = 0, chime_req = 0, chime_note = 0;
#define STEP(f) ((unsigned)((f) * 97391.55f)) /* 2^32 / 44100 */

static int audio_thread(SceSize n, void *p) {
    static short __attribute__((aligned(64))) buf[2048];
    static const float pent[5] = {1.0f,1.125f,1.25f,1.5f,1.6667f};
    unsigned ph[3] = {0}, lfo = 0, cph[4] = {0}, cst[4] = {0};
    int env[4] = {0}, done = 0, next = 0, i, v;
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, 1024, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0) return 0;
    while (running) {
        float f = 130.8f * powf(2.0f, -snd_layer / (float)(NL - 1));
        unsigned st[3] = { STEP(f), STEP(f * 1.498f), STEP(f * 2.006f) };
        if (done != chime_req) {
            done = chime_req;
            cst[next] = STEP(f * 4.0f * pent[chime_note % 5]);
            env[next] = 7000; next = (next + 1) & 3;
        }
        for (i = 0; i < 1024; i++) {
            int l, r, s = 0;
            lfo += STEP(0.09f);
            int m = 24000 + (sine[lfo >> 22] >> 2);
            for (v = 0; v < 3; v++) { ph[v] += st[v]; s += sine[ph[v] >> 22] >> 4; }
            s = (s * m) >> 15;
            l = r = s;
            for (v = 0; v < 4; v++) if (env[v]) {
                cph[v] += cst[v];
                int c = (sine[cph[v] >> 22] * env[v]) >> 15;
                if (v & 1) { l += c; r += c >> 1; } else { r += c; l += c >> 1; }
                if ((i & 7) == 0) env[v] -= 1 + (env[v] >> 9);
                if (env[v] < 0) env[v] = 0;
            }
            buf[i*2] = l; buf[i*2+1] = r;
        }
        int vol = snd_vol * PSP_AUDIO_VOLUME_MAX / 100;
        sceAudioOutputPannedBlocking(ch, vol, vol, buf);
    }
    sceAudioChRelease(ch);
    return 0;
}

/* ---------- батч-рендер ---------- */
typedef struct { unsigned c; float x, y, z; } Vtx;
static Vtx batch[3072];
static int nv = 0, additive = 0, glow_set = 80;

static void flush(void) {
    if (!nv) return;
    Vtx *m = sceGuGetMemory(nv * sizeof(Vtx));
    memcpy(m, batch, nv * sizeof(Vtx));
    sceGuDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, nv, 0, m);
    nv = 0;
}
static void blend(int add) {
    if (add == additive) return;
    flush(); additive = add;
    if (add) sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFFFF);
    else sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
}
static void vtx(float x, float y, unsigned c) { Vtx *v = &batch[nv++]; v->c = c; v->x = x; v->y = y; v->z = 0; }
static void tri(float x1, float y1, unsigned c1, float x2, float y2, unsigned c2, float x3, float y3, unsigned c3) {
    if (nv > 3069) flush();
    vtx(x1,y1,c1); vtx(x2,y2,c2); vtx(x3,y3,c3);
}
static unsigned alpha(unsigned c, float a) {
    if (a < 0) a = 0;
    if (a > 1) a = 1;
    return (c & 0xFFFFFF) | ((unsigned)(a * 255) << 24);
}
static void rect(float x, float y, float w, float h, unsigned top, unsigned bot) {
    tri(x,y,top, x+w,y,top, x,y+h,bot);
    tri(x+w,y,top, x+w,y+h,bot, x,y+h,bot);
}
static void glow(float x, float y, float r, unsigned col, float a) {
    int i; float px = x + r, py = y;
    if (x < -r || y < -r || x > 480 + r || y > 272 + r) return;
    blend(1);
    unsigned in = alpha(col, a * (0.3f + glow_set * 0.009f)), out = col & 0xFFFFFF;
    for (i = 1; i <= 10; i++) {
        float nx = x + cosf(i * TAU / 10) * r, ny = y + sinf(i * TAU / 10) * r;
        tri(x,y,in, px,py,out, nx,ny,out);
        px = nx; py = ny;
    }
}
static void diamond(float x, float y, float ang, float len, float wid, unsigned col, float a) {
    float c = cosf(ang), s = sinf(ang);
    unsigned e = alpha(col, a * 0.35f), m = alpha(col, a);
    float fx = x + c*len, fy = y + s*len, bx = x - c*len, by = y - s*len;
    blend(1);
    tri(x,y,m, fx,fy,e, x - s*wid, y + c*wid, e);
    tri(x,y,m, x - s*wid, y + c*wid, e, bx,by,e);
    tri(x,y,m, bx,by,e, x + s*wid, y - c*wid, e);
    tri(x,y,m, x + s*wid, y - c*wid, e, fx,fy,e);
}
static void line(float x1, float y1, float x2, float y2, float w, unsigned c1, unsigned c2) {
    float dx = x2-x1, dy = y2-y1, d = sqrtf(dx*dx+dy*dy) + 0.001f;
    float px = -dy/d*w, py = dx/d*w;
    blend(1);
    tri(x1+px,y1+py,c1, x1-px,y1-py,c1, x2,y2,c2);
}
static void arc(float x, float y, float r, float from, float span, unsigned col, float w) {
    int i; blend(1);
    for (i = 0; i < 24; i++) {
        float a = from + span * i / 24, b = from + span * (i+1) / 24;
        float c1 = cosf(a), s1 = sinf(a), c2 = cosf(b), s2 = sinf(b);
        tri(x+c1*r,y+s1*r,col, x+c1*(r+w),y+s1*(r+w),col, x+c2*r,y+s2*r,col);
        tri(x+c2*r,y+s2*r,col, x+c1*(r+w),y+s1*(r+w),col, x+c2*(r+w),y+s2*(r+w),col);
    }
}

/* ---------- шрифт 5x7 ---------- */
static const unsigned char LAT[26][5] = {
{126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},{127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},
{127,8,8,8,127},{0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},{127,2,12,2,127},{127,4,8,16,127},
{62,65,65,65,62},{127,9,9,9,6},{62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},{63,64,64,64,63},
{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},{7,8,112,8,7},{97,81,73,69,67}};
static const unsigned char CYR[32][5] = {
{126,17,17,17,126},{127,73,73,73,49},{127,73,73,73,54},{127,1,1,1,1},{96,62,33,63,96},{127,73,73,73,65},{119,8,127,8,119},{34,65,73,73,54},
{127,16,8,4,127},{124,33,18,9,124},{127,8,20,34,65},{64,62,1,1,127},{127,2,12,2,127},{127,8,8,8,127},{62,65,65,65,62},{127,1,1,1,127},
{127,9,9,9,6},{62,65,65,65,34},{1,1,127,1,1},{39,72,72,72,63},{14,17,127,17,14},{99,20,8,20,99},{63,32,32,63,96},{7,8,8,8,127},
{127,64,127,64,127},{63,32,63,32,127},{1,127,72,72,48},{127,72,48,0,127},{127,72,72,72,48},{34,65,73,73,62},{127,8,62,65,62},{70,41,25,9,127}};
static const unsigned char DIG[10][5] = {
{62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},{24,20,18,127,16},
{39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},{54,73,73,73,54},{6,73,73,41,30}};

static int utf8(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    if (p[0] < 128) { *s += 1; return p[0]; }
    *s += 2; return ((p[0] & 31) << 6) | (p[1] & 63);
}
static const unsigned char *glyph(int c) {
    static const unsigned char pc[5]={35,19,8,100,98}, co[5]={0,54,54,0,0}, mi[5]={8,8,8,8,8},
        yo[5]={124,85,84,85,68}, lt[5]={8,20,34,65,0}, gt[5]={0,65,34,20,8};
    if (c >= 'A' && c <= 'Z') return LAT[c-'A'];
    if (c >= '0' && c <= '9') return DIG[c-'0'];
    if (c >= 0x410 && c <= 0x42F) return CYR[c-0x410];
    if (c == 0x401) return yo;
    if (c == '%') return pc;
    if (c == ':') return co;
    if (c == '-') return mi;
    if (c == '<') return lt;
    if (c == '/') { static const unsigned char sl[5]={32,16,8,4,2}; return sl; }
    if (c == '>') return gt;
    return NULL;
}
static void text(float cx, float y, float sc, unsigned col, const char *str) {
    const char *s = str; int n = 0, i, j;
    while (*s) { utf8(&s); n++; }
    float x = cx - n * 3 * sc;
    for (s = str; *s; x += 6 * sc) {
        const unsigned char *g = glyph(utf8(&s));
        if (!g) continue;
        for (i = 0; i < 5; i++) for (j = 0; j < 7; j++)
            if (g[i] & (1 << j)) rect(x + i*sc, y + j*sc, sc, sc, col, col);
    }
}

/* ---------- мир ---------- */
enum { SPARK, BELL, SPINDLE, LANTERN };
typedef struct { int type, alive, cores, angry; float x, y, vx, vy, a, t, cd; } Ent;
typedef struct { float x, y, r, life; unsigned c; } Ring;
typedef struct { unsigned top, bot, a, b; } Pal;
static const Pal pal[NL] = {
#define P(r,g,b) RGBA(r,g,b,255)
 {P(22,128,122),P(6,66,62), P(120,255,210),P(190,255,140)}, /* бирюза-изумруд */
 {P(14,112,128),P(4,54,70), P(110,250,230),P(160,255,180)},
 {P(10,90,135), P(4,40,78), P(100,220,255),P(150,255,225)},
 {P(14,64,142), P(5,26,80), P(90,170,255), P(120,240,255)}, /* сапфир */
 {P(18,48,125), P(7,18,68), P(110,150,255),P(100,225,255)},
 {P(32,34,112), P(12,12,55),P(140,130,255),P(120,200,255)}, /* индиго */
 {P(48,30,110), P(18,10,52),P(165,125,255),P(220,160,255)},
 {P(72,28,112), P(28,8,52), P(200,120,255),P(255,150,230)}, /* аметист */
 {P(82,18,90),  P(32,5,40), P(235,105,240),P(255,140,200)},
 {P(98,12,52),  P(38,3,22), P(255,90,150), P(255,160,170)}, /* рубин */
 {P(80,8,30),   P(28,2,12), P(255,80,110), P(255,145,110)}, /* бордо */
 {P(72,36,10),  P(28,13,2), P(255,170,60), P(255,120,70)},  /* янтарь */
 {P(54,28,14),  P(18,8,5),  P(255,190,80), P(255,150,90)},
 {P(16,22,105), P(4,5,45),  P(80,120,255), P(255,200,90)},  /* ультрамарин */
 {P(10,16,120), P(3,3,38),  P(70,110,255), P(255,215,80)}}; /* и золото */
#undef P

static Ent E[MAXE];
static Ring R[24];
static float sx[MAXSEG], sy[MAXSEG], sa[MAXSEG], pvx, pvy, energy = 1, aggr = 0, camx, camy, T = 0, fade = 0, hurt = 0;
static float portx[2], porty[2];
static int layer = 0, points = 0, entry_points = 0, nseg = 6, hold = 99;

/* ---------- сохранение ---------- */
#define SAVE_PATH "ms0:/PSP/GAME/LumenDrift/save.bin"
#define SAVE_MAGIC 0x4C445231u
#define SAVE_VERSION 2u /* v1: 6 слоёв, та же структура */

typedef struct {
    unsigned magic, version;
    int max_layer, last_layer;        /* 1..15 */
    int volume, glow, show_fps;
    int segments, points;             /* длина и очки роста */
    unsigned checksum;                /* всегда последнее поле */
} Save;

static int max_layer = 0, show_fps = 0;

static unsigned checksum(const Save *d) { /* FNV-1a */
    const unsigned char *p = (const unsigned char *)d;
    unsigned h = 2166136261u, i;
    for (i = 0; i < offsetof(Save, checksum); i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static int segments_for(int pts) {
    int n = 6 + pts / 8;
    return n > MAXSEG ? MAXSEG : n;
}
static void save_game(void) {
    Save d;
    if (layer > max_layer) max_layer = layer;
    d.magic = SAVE_MAGIC; d.version = SAVE_VERSION;
    d.max_layer = max_layer + 1; d.last_layer = layer + 1;
    d.volume = snd_vol; d.glow = glow_set; d.show_fps = show_fps;
    d.segments = segments_for(points); d.points = points;
    d.checksum = checksum(&d);
    SceUID f = sceIoOpen(SAVE_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (f < 0) return; /* нет карты или папки: играем без сохранения */
    sceIoWrite(f, &d, sizeof(d));
    sceIoClose(f);
}
static void load_game(void) {
    Save d;
    SceUID f = sceIoOpen(SAVE_PATH, PSP_O_RDONLY, 0777);
    if (f < 0) return;
    int got = sceIoRead(f, &d, sizeof(d));
    sceIoClose(f);
    if (got != (int)sizeof(d) || d.magic != SAVE_MAGIC || (d.version != 1u && d.version != SAVE_VERSION)
        || d.checksum != checksum(&d)) return;
    int top = d.version == 1u ? 6 : NL;
    if (d.max_layer < 1) d.max_layer = 1;
    if (d.max_layer > top) d.max_layer = top;
    if (d.last_layer < 1) d.last_layer = 1;
    if (d.last_layer > top) d.last_layer = top;
    if (d.volume < 0 || d.volume > 100 || d.glow < 0 || d.glow > 100
        || d.segments < 6 || d.segments > MAXSEG || d.points < 0 || d.points > 1000000) return;
    max_layer = d.max_layer - 1; layer = d.last_layer - 1;
    snd_vol = d.volume; glow_set = d.glow; show_fps = d.show_fps != 0;
    points = d.points; nseg = d.segments;
}

static float zs(void) { return 1.0f + layer * 0.035f; } /* размер */
static float ss(void) { return 1.0f + layer * 0.04f; }  /* скорость */
static int want(int type) {
    if (type == SPARK) return 32 + layer - (int)(aggr * 10);
    if (type == BELL) return 2 + layer / 3 + (int)(aggr * 2);
    if (type == SPINDLE) return (layer ? 4 * (1 + layer / 5) : 0) + (int)(aggr * 6);
    return (layer >= 2 ? 1 + (layer - 2) / 3 : 0) + (layer ? (int)(aggr * 2) : 0);
}
static float rnd(float a, float b) { return a + (b - a) * (rand() % 10000) / 10000.0f; }
static float wrapa(float a) { while (a > 3.14159f) a -= TAU; while (a < -3.14159f) a += TAU; return a; }
static void ring(float x, float y, unsigned c) {
    int i; for (i = 0; i < 24; i++) if (R[i].life <= 0) { R[i] = (Ring){x, y, 4, 1, c}; return; }
}
static void spawn(int type, float x, float y) {
    int i;
    for (i = 0; i < MAXE; i++) if (!E[i].alive) {
        Ent *e = &E[i];
        memset(e, 0, sizeof(*e));
        e->type = type; e->alive = 1; e->x = x; e->y = y;
        e->a = rnd(-3.14f, 3.14f); e->t = rnd(0, TAU);
        e->cores = type == BELL ? 3 : type == LANTERN ? 3 : 1;
        return;
    }
}
static void spawn_far(int type) {
    float x, y; int k = 0;
    do { x = rnd(40, WW-40); y = rnd(40, WH-40); } while (hypotf(x-sx[0], y-sy[0]) < 280 && ++k < 30);
    if (type == SPINDLE) { int i; for (i = 0; i < 4; i++) spawn(type, x + rnd(-30,30), y + rnd(-30,30)); }
    else spawn(type, x, y);
}
static void start_layer(int l) {
    int i;
    layer = snd_layer = l; entry_points = points;
    memset(E, 0, sizeof(E)); memset(R, 0, sizeof(R));
    for (i = 0; i < MAXSEG; i++) { sx[i] = WW/2 - i*7; sy[i] = WH/2; sa[i] = 0; }
    pvx = pvy = 0; energy = 1; aggr = 0; fade = 1; hold = 99;
    portx[0] = WW - 160; porty[0] = WH - 150; portx[1] = 160; porty[1] = 150;
    for (i = 0; i < want(SPARK); i++) spawn_far(SPARK);
    for (i = 0; i < want(BELL); i++) spawn_far(BELL);
    for (i = 0; i < want(SPINDLE); i += 4) spawn_far(SPINDLE);
    for (i = 0; i < want(LANTERN); i++) spawn_far(LANTERN);
    camx = sx[0] - 240; camy = sy[0] - 136;
}
static void eat(float x, float y, int gain, int demo) {
    ring(x, y, pal[layer].b);
    if (demo) return;
    points += gain; chime_note += 1 + (gain > 1); chime_req++;
}

static void update(float ix, float iy, int cross, int demo) {
    int i, n[4] = {0};
    float dt = 1.0f/60, mag = hypotf(ix, iy);
    int boost = 0;
    T += dt;
    if (cross) { hold++; boost = hold > 10 && energy > 0; }
    else {
        if (hold > 0 && hold <= 10 && energy >= 0.25f) {
            pvx += cosf(sa[0]) * 8.5f; pvy += sinf(sa[0]) * 8.5f;
            energy -= 0.25f; aggr += 0.08f; ring(sx[0], sy[0], pal[layer].a);
        }
        hold = 0;
    }
    if (boost) {
        energy -= dt * 0.35f; aggr += dt * 0.06f;
        if (((int)(T*60)) % 14 == 0) ring(sx[0], sy[0], pal[layer].a);
    } else energy += dt * (mag > 0.1f ? 0.2f : 0.55f);
    energy = energy < 0 ? 0 : energy > 1 ? 1 : energy;
    aggr -= dt * 0.025f; aggr = aggr < 0 ? 0 : aggr > 1 ? 1 : aggr;

    if (mag > 0.01f) sa[0] = wrapa(sa[0] + wrapa(atan2f(iy, ix) - sa[0]) * 0.15f);
    float thrust = mag * 0.39f + (boost ? 0.55f : 0);
    pvx = (pvx + cosf(sa[0]) * thrust) * 0.88f; pvy = (pvy + sinf(sa[0]) * thrust) * 0.88f;
    float v = hypotf(pvx, pvy);
    if (v > 11) { pvx *= 11 / v; pvy *= 11 / v; v = 11; }
    sx[0] += pvx; sy[0] += pvy;
    if (sx[0] < 15) { sx[0] = 15; pvx = fabsf(pvx); }
    if (sx[0] > WW-15) { sx[0] = WW-15; pvx = -fabsf(pvx); }
    if (sy[0] < 15) { sy[0] = 15; pvy = fabsf(pvy); }
    if (sy[0] > WH-15) { sy[0] = WH-15; pvy = -fabsf(pvy); }

    nseg = segments_for(points);
    static float space = 7;
    space += ((boost ? 9.0f : 7.0f) - space) * 0.1f;
    for (i = 1; i < MAXSEG; i++) {
        float a = atan2f(sy[i-1]-sy[i], sx[i-1]-sx[i]), d = wrapa(a - sa[i-1]);
        if (d > 0.4f) a = sa[i-1] + 0.4f;
        if (d < -0.4f) a = sa[i-1] - 0.4f;
        sa[i] = wrapa(a);
        sx[i] += (sx[i-1] - cosf(a)*space - sx[i]) * 0.65f;
        sy[i] += (sy[i-1] - sinf(a)*space - sy[i]) * 0.65f;
        float ex = sx[i] - sx[i-1], ey = sy[i] - sy[i-1], ed = hypotf(ex, ey);
        if (ed > space * 1.25f) {
            sx[i] = sx[i-1] + ex * space * 1.25f / ed;
            sy[i] = sy[i-1] + ey * space * 1.25f / ed;
        }
    }

    int attacking = boost || v > 3.6f;
    float z = zs(), q = ss();
    for (i = 0; i < MAXE; i++) {
        Ent *e = &E[i];
        if (!e->alive) continue;
        n[e->type]++;
        float dx = sx[0] - e->x, dy = sy[0] - e->y, d = hypotf(dx, dy) + 0.01f;
        e->t += dt; if (e->cd > 0) e->cd -= dt;
        if (e->type == SPARK) {
            e->a += sinf(e->t * 1.7f + i) * 0.05f;
            e->vx += cosf(e->a) * 0.02f * q; e->vy += sinf(e->a) * 0.02f * q;
            if (boost && d < 120) { e->vx += dx/d * 0.5f; e->vy += dy/d * 0.5f; }
            e->vx *= 0.96f; e->vy *= 0.96f;
            if (d < 11 + v*0.8f) { e->alive = 0; eat(e->x, e->y, 1, demo); }
        } else if (e->type == BELL) {
            if (sinf(e->t * 2.2f) > 0.96f) { e->vx += cosf(e->a)*0.22f*q; e->vy += sinf(e->a)*0.22f*q; }
            e->a += sinf(e->t * 0.4f + i) * 0.008f;
            e->vx *= 0.97f; e->vy *= 0.97f;
            if (d < 20*z + v*0.5f && e->cd <= 0) {
                e->cd = 0.5f; e->cores--; eat(e->x, e->y, 3, demo);
                if (!e->cores) e->alive = 0;
            }
        } else if (e->type == SPINDLE) {
            float sp = 0.07f;
            if (d < (attacking ? 130 + layer*4 : 55)) { e->a = atan2f(-dy, -dx) + sinf(e->t*5)*0.4f; sp = attacking ? 0.24f : 0.12f; }
            else {
                int j;
                for (j = 0; j < MAXE; j++) if (j != i && E[j].alive && E[j].type == SPINDLE) {
                    float gx = E[j].x - e->x, gy = E[j].y - e->y, g = hypotf(gx, gy);
                    if (g > 30 && g < 200) { e->a += wrapa(atan2f(gy, gx) - e->a) * 0.02f; break; }
                }
            }
            e->vx = (e->vx + cosf(e->a)*sp*q) * 0.94f; e->vy = (e->vy + sinf(e->a)*sp*q) * 0.94f;
            if (d < 13*z + v*0.8f) { e->alive = 0; eat(e->x, e->y, 8, demo); }
        } else {
            float c = cosf(e->a), s = sinf(e->a); int k;
            for (k = 0; k < e->cores; k++) {
                float nx = e->x + c*(14 - k*16)*z, ny = e->y + s*(14 - k*16)*z;
                if (attacking && e->cd <= 0 && hypotf(sx[0]-nx, sy[0]-ny) < 14*z + v*0.5f) {
                    e->cores--; e->cd = 0.9f; e->angry = 1; eat(nx, ny, 10, demo);
                    break;
                }
            }
            if (!e->cores) { e->alive = 0; continue; }
            if (e->angry && e->cd <= 0) {
                /* короткий выпад */
                e->a = atan2f(dy, dx); e->angry = 0; e->cd = 2.0f - layer*0.07f;
                float lv = (3.0f + aggr * 3.0f) * q;
                e->vx = cosf(e->a)*lv; e->vy = sinf(e->a)*lv; ring(e->x, e->y, pal[layer].b);
            }
            /* в глубине сами нападают на активного охотника */
            if (layer >= 7 && aggr > 0.4f && e->cd <= 0 && d < 60 + layer*6) { e->angry = 1; e->cd = 0.8f; }
            if (e->angry) e->a += wrapa(atan2f(dy, dx) - e->a) * 0.05f;
            e->vx = e->vx*0.95f + cosf(e->a)*0.012f*q; e->vy = e->vy*0.95f + sinf(e->a)*0.012f*q;
            if (!demo && d < 26*z && hurt <= 0 && hypotf(e->vx, e->vy) > 1.5f) {
                hurt = 1.5f; int lost = 6 + layer/2; points = points > lost ? points - lost : 0;
                pvx = dx/d*5; pvy = dy/d*5;
            }
        }
        e->x += e->vx; e->y += e->vy;
        if (e->x < 20 || e->x > WW-20) { e->vx = -e->vx; e->a = 3.14159f - e->a; e->x = e->x < 20 ? 20 : WW-20; }
        if (e->y < 20 || e->y > WH-20) { e->vy = -e->vy; e->a = -e->a; e->y = e->y < 20 ? 20 : WH-20; }
    }
    /* мягкое пополнение под темп игрока */
    if (((int)(T*60)) % (90 - layer*3) == 0) {
        for (i = SPARK; i <= LANTERN; i++)
            if (n[i] < want(i)) { spawn_far(i); break; }
    }
    for (i = 0; i < 24; i++) if (R[i].life > 0) { R[i].r += 1.3f; R[i].life -= 0.025f; }
    for (i = 0; i < 2; i++) {
        portx[i] += cosf(T*0.3f + i*3)*0.15f; porty[i] += sinf(T*0.4f + i*3)*0.15f;
        int to = layer + (i ? -1 : 1);
        if (!demo && to >= 0 && to < NL && hypotf(sx[0]-portx[i], sy[0]-porty[i]) < 20) { start_layer(to); save_game(); break; }
    }
    if (hurt > 0) hurt -= dt;
    camx += (sx[0] - 240 - camx) * 0.11f; camy += (sy[0] - 136 - camy) * 0.11f;
    camx = camx < 0 ? 0 : camx > WW-480 ? WW-480 : camx;
    camy = camy < 0 ? 0 : camy > WH-272 ? WH-272 : camy;
}

static void draw_world(void) {
    const Pal *p = &pal[layer]; int i, k;
    blend(0); rect(0, 0, 480, 272, p->top, p->bot);
    for (i = 0; i < 120; i++) { /* планктон с параллаксом */
        float z = 0.2f + (i % 3) * 0.3f;
        float x = fmodf(i*137.0f - camx*z + T*4*z + 4800, 490) - 5;
        float y = fmodf(i*89.0f - camy*z + sinf(T + i)*6 + 2800, 280) - 4;
        blend(1); rect(x, y, 1 + z, 1 + z, alpha(p->a, z*0.5f), alpha(p->a, z*0.5f));
    }
    for (i = 0; i < 2; i++) {
        int to = layer + (i ? -1 : 1);
        if (to < 0 || to >= NL) continue;
        float x = portx[i] - camx, y = porty[i] - camy;
        unsigned c = i ? RGBA(200,230,90,255) : RGBA(100,80,255,255);
        glow(x, y, 46, c, 0.45f);
        if (i) { arc(x, y, 20 + sinf(T*3)*2, 0, TAU, alpha(c, 0.8f), 3); arc(x, y, 27, T, 4, alpha(c, 0.4f), 1.5f); }
        else for (k = 0; k < 4; k++) arc(x, y, 7 + k*6, -T*(3 - k*0.5f) + k, 3.6f, alpha(c, 0.8f - k*0.13f), 2);
    }
    for (i = 0; i < MAXE; i++) {
        Ent *e = &E[i];
        float x = e->x - camx, y = e->y - camy, c = cosf(e->a), s = sinf(e->a);
        if (!e->alive || x < -90 || y < -90 || x > 570 || y > 362) continue;
        if (e->type == SPARK) {
            glow(x, y, 7 + sinf(e->t*4), p->b, 0.6f); glow(x, y, 2.5f, 0xFFFFFFFF, 0.8f);
        } else if (e->type == BELL) {
            float q = sinf(e->t*2.2f), r = (17 - q*3) * zs();
            glow(x, y, r*1.8f, p->a, 0.2f);
            for (k = 0; k < 8; k++) { /* купол */
                float a = e->a - 1.7f + k*0.425f, b = a + 0.425f;
                blend(1);
                tri(x,y,alpha(p->a,0.05f), x+cosf(a)*r,y+sinf(a)*r,alpha(p->a,0.5f), x+cosf(b)*r,y+sinf(b)*r,alpha(p->a,0.5f));
            }
            for (k = 0; k < 4; k++) {
                float o = (k - 1.5f)*8, w = sinf(e->t*5 + k)*6;
                float mx = x - c*16 - s*(o+w), my = y - s*16 + c*(o+w);
                line(x - s*o, y + c*o, mx, my, 1.5f, alpha(p->a,0.6f), alpha(p->a,0.3f));
                line(mx, my, mx - c*16 + s*w, my - s*16 - c*w, 1, alpha(p->a,0.3f), alpha(p->a,0));
            }
            for (k = 0; k < e->cores; k++) glow(x + cosf(k*2.1f+e->t)*6, y + sinf(k*2.1f+e->t)*6, 6, p->b, 0.9f);
        } else if (e->type == SPINDLE) {
            diamond(x, y, e->a, 14*zs(), 3*zs(), p->b, 0.9f); glow(x + c*7, y + s*7, 6, p->b, 0.6f);
            line(x - c*12, y - s*12, x - c*28, y - s*28, 2, alpha(p->b,0.4f), alpha(p->b,0));
        } else {
            glow(x, y, 55*zs(), p->a, e->angry ? 0.35f : 0.15f);
            for (k = 3; k >= 0; k--) diamond(x + c*(14-k*16)*zs(), y + s*(14-k*16)*zs(), e->a, 13*zs(), (18 - k*3)*zs(), p->a, 0.55f);
            for (k = 0; k < e->cores; k++) {
                float nx = x + c*(14-k*16)*zs(), ny = y + s*(14-k*16)*zs();
                glow(nx, ny, 9 + sinf(T*5+k)*2, p->b, 0.9f); glow(nx, ny, 3, 0xFFFFFFFF, 0.8f);
            }
        }
    }
    /* Люминофор */
    float grow = (nseg - 6) / 18.0f;
    unsigned col = RGBA(110 + (int)(140*grow), 250 - (int)(90*grow), 235, 255);
    float flick = (hurt > 0 && ((int)(T*12) & 1)) ? 0.3f : 1.0f;
    for (i = nseg-1; i >= 0; i--) {
        float x = sx[i] - camx, y = sy[i] - camy, f = 1.0f - (float)i / (nseg + 3);
        float w = sa[i] + 1.5708f, beat = sinf(T*6 - i*0.6f);
        glow(x, y, 8 + 10*f, col, 0.22f*f*flick);
        diamond(x, y, sa[i], 7 + 2*f, 3 + 5*f + beat, col, 0.85f*flick);
        if (i < 6) for (k = -1; k <= 1; k += 2) /* реснички */
            line(x, y, x + cosf(w)*k*(11 + beat*3) - cosf(sa[i])*5, y + sinf(w)*k*(11 + beat*3) - sinf(sa[i])*5, 1, alpha(col,0.6f), alpha(col,0));
        if ((i == 4 && nseg >= 10) || (i == 10 && nseg >= 16)) for (k = -1; k <= 1; k += 2) { /* плавники-лучи */
            int m; for (m = 0; m < 3; m++) {
                float a = sa[i] + k*(1.4f + m*0.4f) + beat*0.15f;
                line(x, y, x + cosf(a)*(28 - m*5), y + sinf(a)*(28 - m*5), 2.5f, alpha(col,0.6f), alpha(col,0));
            }
        }
    }
    glow(sx[0]-camx, sy[0]-camy, 10 + sinf(T*4)*2, 0xFFFFFFFF, 0.8f*flick);
    for (i = 0; i < 24; i++) if (R[i].life > 0)
        arc(R[i].x - camx, R[i].y - camy, R[i].r, 0, TAU, alpha(R[i].c, R[i].life*0.6f), 1.5f);
}

/* ---------- меню и цикл ---------- */
enum { TITLE, LAYERS, SETTINGS, PLAY, PAUSE };
static int item(int i, int sel, float y, const char *s) {
    unsigned c = i == sel ? 0xFFFFFFFF : RGBA(160,200,210,170);
    if (i == sel) glow(240, y + 7, 90, pal[layer].a, 0.25f);
    text(240, y, 2, c, s);
    return 0;
}

int main(void) {
    int state = TITLE, sel = 0, back = TITLE, frames = 0, fps = 60, i;
    unsigned old = 0, last;
    SceCtrlData pad;
    scePowerSetClockFrequency(333, 333, 166);
    sceKernelStartThread(sceKernelCreateThread("cb", cb_thread, 0x11, 0x1000, 0, 0), 0, 0);
    for (i = 0; i < 1024; i++) sine[i] = (short)(sinf(i * TAU / 1024) * 32000);
    load_game();
    int au = sceKernelCreateThread("audio", audio_thread, 0x12, 0x4000, PSP_THREAD_ATTR_USER, 0);
    sceKernelStartThread(au, 0, 0);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, 512);
    sceGuDispBuffer(480, 272, (void *)0x88000, 512);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuEnable(GU_BLEND);
    sceGuShadeModel(GU_SMOOTH);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);

    srand(sceKernelGetSystemTimeLow());
    start_layer(layer);
    last = sceKernelGetSystemTimeLow();

    while (running) {
        sceCtrlPeekBufferPositive(&pad, 1);
        unsigned press = pad.Buttons & ~old; old = pad.Buttons;
        float ix = (pad.Lx - 128) / 127.0f, iy = (pad.Ly - 128) / 127.0f, m = hypotf(ix, iy);
        if (m < 0.19f) ix = iy = 0;
        else { float k = ((m > 1 ? 1 : m) - 0.19f) / 0.81f / m; ix *= k; iy *= k; }

        int count = state == TITLE || state == PAUSE ? 4 : state == LAYERS ? NL : 3;
        if (state != PLAY) {
            if (press & PSP_CTRL_UP) sel = (sel + count - 1) % count;
            if (press & PSP_CTRL_DOWN) sel = (sel + 1) % count;
        }
        if (state == LAYERS) { /* крестовина по сетке */
            if (press & PSP_CTRL_UP) sel = (sel + NL - 4) % NL; /* итого -5 */
            if (press & PSP_CTRL_DOWN) sel = (sel + 4) % NL;    /* итого +5 */
            if (press & PSP_CTRL_LEFT) sel = (sel + NL - 1) % NL;
            if (press & PSP_CTRL_RIGHT) sel = (sel + 1) % NL;
        }
        int ok = press & PSP_CTRL_CROSS, no = press & PSP_CTRL_CIRCLE, go = 0;
        if (state == TITLE) {
            if ((press & PSP_CTRL_START) || (ok && sel == 0)) go = 1;
            else if (ok && sel == 1) { state = LAYERS; sel = layer; }
            else if (ok && sel == 2) { back = TITLE; state = SETTINGS; sel = 0; }
            else if (ok) running = 0;
        } else if (state == LAYERS) {
            if (ok) { start_layer(sel); save_game(); go = 1; }
            else if (no) { state = TITLE; sel = 1; }
        } else if (state == SETTINGS) {
            int d = (press & PSP_CTRL_RIGHT) || ok ? 1 : (press & PSP_CTRL_LEFT) ? -1 : 0;
            if (d && sel == 0) snd_vol = (snd_vol + d*10 + 110) % 110;
            if (d && sel == 1) glow_set = (glow_set + d*10 + 110) % 110;
            if (d && sel == 2) show_fps = !show_fps;
            if (no) { save_game(); state = back; sel = 2; }
        } else if (state == PLAY) {
            if (press & PSP_CTRL_START) { state = PAUSE; sel = 0; }
            else update(ix, iy, pad.Buttons & PSP_CTRL_CROSS, 0);
        } else {
            if ((press & PSP_CTRL_START) || no || (ok && sel == 0)) go = 1;
            else if (ok && sel == 1) { points = entry_points; start_layer(layer); save_game(); go = 1; }
            else if (ok && sel == 2) { back = PAUSE; state = SETTINGS; sel = 0; }
            else if (ok) { state = TITLE; sel = 0; }
        }
        if (go) { state = PLAY; hold = 99; }
        /* живой фон меню: Люминофор плывёт сам */
        if (state == TITLE || state == LAYERS || (state == SETTINGS && back == TITLE))
            update(cosf(T*0.5f)*0.5f, sinf(T*0.8f)*0.5f, 0, 1);

        sceGuStart(GU_DIRECT, list);
        additive = -1; blend(0);
        draw_world();
        if (state == PLAY) {
            char num[16];
            sprintf(num, "%d/%d", layer + 1, NL);
            blend(0); text(450, 256, 1.5f, RGBA(220,240,255,90), num);
            if (hold > 0 || energy < 0.99f)
                arc(sx[0]-camx, sy[0]-camy, 18, -1.5708f, TAU*energy, alpha(pal[layer].a, 0.6f), 1.5f);
        } else {
            static const char *tm[4] = {"ИГРАТЬ","СЛОИ","НАСТРОЙКИ","ВЫХОД"};
            static const char *pm[4] = {"ПРОДОЛЖИТЬ","ПЕРЕЗАПУСТИТЬ СЛОЙ","НАСТРОЙКИ","В ГЛАВНОЕ МЕНЮ"};
            blend(0); rect(0, 0, 480, 272, RGBA(0,5,15,110), RGBA(0,0,8,160));
            if (state == TITLE) {
                glow(240, 62, 150, pal[layer].a, 0.3f);
                blend(1);
                text(238, 48, 5, alpha(pal[layer].a, 0.35f), "LUMEN DRIFT");
                text(242, 52, 5, alpha(pal[layer].b, 0.35f), "LUMEN DRIFT");
                text(240, 50, 5, 0xFFFFFFFF, "LUMEN DRIFT");
                for (i = 0; i < 4; i++) item(i, sel, 124 + i*30, tm[i]);
            } else if (state == PAUSE) {
                text(240, 45, 3, 0xFFFFFFFF, "ПАУЗА");
                for (i = 0; i < 4; i++) item(i, sel, 110 + i*30, pm[i]);
            } else if (state == LAYERS) {
                text(240, 18, 3, 0xFFFFFFFF, "СЛОИ");
                for (i = 0; i < NL; i++) {
                    char b[8];
                    float x = 19 + (i % 5) * 90, y = 54 + (i / 5) * 68;
                    blend(0);
                    if (i == sel) rect(x-3, y-3, 88, 64, 0xFFFFFFFF, 0xFFFFFFFF);
                    rect(x, y, 82, 58, pal[i].top, pal[i].bot);
                    rect(x+22, y+40, 16, 10, pal[i].a, pal[i].a);
                    rect(x+44, y+40, 16, 10, pal[i].b, pal[i].b);
                    sprintf(b, "%d", i + 1);
                    text(x+41, y+12, 3, 0xFFFFFFFF, b);
                    if (i <= max_layer) glow(x+73, y+9, 8, pal[i].b, 0.9f);
                }
            } else {
                char b[40];
                text(240, 45, 3, 0xFFFFFFFF, "НАСТРОЙКИ");
                sprintf(b, "ГРОМКОСТЬ < %d%% >", snd_vol); item(0, sel, 115, b);
                sprintf(b, "СВЕЧЕНИЕ < %d%% >", glow_set); item(1, sel, 150, b);
                sprintf(b, "СЧЁТЧИК FPS: %s", show_fps ? "ДА" : "НЕТ"); item(2, sel, 185, b);
            }
        }
        if (fade > 0) { blend(0); rect(0, 0, 480, 272, alpha(pal[layer].bot, fade), alpha(pal[layer].bot, fade)); fade -= 0.025f; }
        frames++;
        if (sceKernelGetSystemTimeLow() - last >= 1000000) { fps = frames; frames = 0; last += 1000000; }
        if (show_fps) { char b[16]; sprintf(b, "FPS: %d", fps); blend(0); text(36, 6, 1, 0xFFFFFFFF, b); }
        flush();
        sceGuFinish();
        sceGuSync(0, 0);
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }
    save_game();
    sceKernelWaitThreadEnd(au, NULL);
    sceGuTerm();
    sceKernelExitGame();
    return 0;
}
