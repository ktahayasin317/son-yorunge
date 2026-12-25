// ============================================================================
//  SON YORUNGE (Last Orbit) - procedural animated short film, pure C++17
//  SDF raymarching + log-space terrain march + analytic dusk atmosphere.
//  No external dependencies. Multithreaded. ACES grade, grain, titles.
//
//  Build (MSVC):
//    cl /nologo /O2 /Oi /GS- /arch:AVX2 /std:c++17 film.cpp /Fe:film.exe
//  One test frame:
//    film.exe --png frames --from 0 --to 1
//  Whole film piped into ffmpeg:
//    film.exe --pipe --from 0 --to 359 | ffmpeg -f rawvideo -pix_fmt rgb24 \
//        -s 960x400 -r 24 -i - -c:v libx264 -crf 18 -pix_fmt yuv420p film.mp4
// ============================================================================

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>

#if defined(_WIN32)
#include <io.h>
#include <fcntl.h>
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) (void)0
#endif

// ---------------------------------------------------------------- config ----
static const int   IMG_W     = 960;      // 2.40:1 scope
static const int   IMG_H     = 400;
static const int   FPS       = 24;
static const int   TOTAL_FRM = 360;      // 15.0 s
static const float FILM_LEN  = 15.0f;

// ------------------------------------------------------------------ math ----
static const float PI = 3.14159265358979323846f;
static const float INFV = 1e30f;

struct V {
    float x, y, z;
    V() : x(0), y(0), z(0) {}
    V(float a) : x(a), y(a), z(a) {}
    V(float a, float b, float c) : x(a), y(b), z(c) {}
};
inline V operator + (V a, V b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
inline V operator - (V a, V b) { return V(a.x - b.x, a.y - b.y, a.z - b.z); }
inline V operator * (V a, V b) { return V(a.x * b.x, a.y * b.y, a.z * b.z); }
inline V operator / (V a, V b) { return V(a.x / b.x, a.y / b.y, a.z / b.z); }
inline V operator * (V a, float s) { return V(a.x * s, a.y * s, a.z * s); }
inline V operator + (V a, float s) { return V(a.x + s, a.y + s, a.z + s); }
inline V operator - (V a, float s) { return V(a.x - s, a.y - s, a.z - s); }
inline V& operator += (V& a, V b) { a.x += b.x; a.y += b.y; a.z += b.z; return a; }
inline V& operator *= (V& a, float s) { a.x *= s; a.y *= s; a.z *= s; return a; }
inline V operator - (V a) { return V(-a.x, -a.y, -a.z); }

inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float len(V a) { return std::sqrt(dot(a, a)); }
inline V norm(V a) { float l = len(a); return l > 1e-20f ? a * (1.0f / l) : V(0, 1, 0); }
inline V cross(V a, V b) {
    return V(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline V reflect(V i, V n) { return i - n * (2.0f * dot(i, n)); }
inline float zclamp(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline V clamp01(V a) { return V(zclamp(a.x), zclamp(a.y), zclamp(a.z)); }
inline int clampi(int v, int a, int b) { return v < a ? a : (v > b ? b : v); }
inline V mix(V a, V b, float t) { return a + (b - a) * t; }
inline V maxc(V a, V b) { return V(a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z); }
inline float fminf(float a, float b) { return a < b ? a : b; }
inline float fmaxf(float a, float b) { return a > b ? a : b; }
inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float sat(float v) { return clampf(v, 0.0f, 1.0f); }
inline float smoothstep(float a, float b, float x) {
    float t = clampf((x - a) / (b - a + 1e-9f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float smin(float a, float b, float k) {
    float h = clampf(0.5f + 0.5f * (b - a) / (k + 1e-9f), 0.0f, 1.0f);
    return b * (1.0f - h) + a * h - k * h * (1.0f - h);
}
inline float smax(float a, float b, float k) { return -smin(-a, -b, k); }
inline float ease2(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

// ------------------------------------------------------------- random -------
inline uint32_t hashU(uint32_t x, uint32_t y, uint32_t z) {
    uint32_t n = x * 374761393u + y * 668265263u + z * 2246822519u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return n ^ (n >> 16);
}
inline float hashF(uint32_t x, uint32_t y, uint32_t z) {
    return (hashU(x, y, z) & 0xFFFFFFu) * (1.0f / 16777216.0f);
}
inline float hash11(float p) {
    uint32_t q = (uint32_t)(p * 7919.0f) + 13u;
    q = (q ^ (q >> 13)) * 1274126177u;
    q = q ^ (q >> 16);
    return (q & 0xFFFFFFu) * (1.0f / 16777216.0f);
}
inline float noise3(V p) {
    float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    V f = p - V(fx, fy, fz);
    V u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    uint32_t X = (uint32_t)(int)fx, Y = (uint32_t)(int)fy, Z = (uint32_t)(int)fz;
    float a = hashF(X, Y, Z), b = hashF(X + 1, Y, Z);
    float c = hashF(X, Y + 1, Z), d = hashF(X + 1, Y + 1, Z);
    float e = hashF(X, Y, Z + 1), g = hashF(X + 1, Y, Z + 1);
    float h = hashF(X, Y + 1, Z + 1), k = hashF(X + 1, Y + 1, Z + 1);
    float x0 = a + (b - a) * u.x, x1 = c + (d - c) * u.x;
    float x2 = e + (g - e) * u.x, x3 = h + (k - h) * u.x;
    float y0 = x0 + (x1 - x0) * u.y, y1 = x2 + (x3 - x2) * u.y;
    return y0 + (y1 - y0) * u.z;
}
inline V rotY(V p, float a) { float c = std::cos(a), s = std::sin(a); return V(c * p.x + s * p.z, p.y, -s * p.x + c * p.z); }
inline V rotX(V p, float a) { float c = std::cos(a), s = std::sin(a); return V(p.x, c * p.y - s * p.z, s * p.y + c * p.z); }

// ------------------------------------------------------------- terrain ------
static inline float terrainH(float x, float z) {
    float d = std::sqrt(x * x + z * z);
    float n1 = noise3(V(x * 0.055f, 0.0f, z * 0.055f)) * 2.0f - 1.0f;
    float n2 = noise3(V(x * 0.114f, 0.0f, z * 0.114f)) * 2.0f - 1.0f;
    float dunes = (0.62f * n1 + 0.30f * n2) * (1.25f + 0.95f * smoothstep(5.0f, 60.0f, d));
    float ridge = 1.0f - std::fabs(noise3(V(x * 0.030f + 11.0f, 0.0f, z * 0.030f - 3.0f)) * 2.0f - 1.0f);
    dunes += (ridge - 0.42f) * 1.75f * smoothstep(9.0f, 75.0f, d);
    float rx = x * 0.0075f + 4.0f, rz = z * 0.0075f - 2.5f;
    float r = 1.0f - std::fabs(noise3(V(rx * 2.1f + 9.0f, 1.7f, rz * 2.1f)) * 2.0f - 1.0f);
    float mountains = r * r * 62.0f * smoothstep(35.0f, 320.0f, d);
    return dunes + mountains;
}

// ---------------------------------------------------------------- SDFs ------
inline float sdSphere(V p, float r) { return len(p) - r; }
inline float sdCapsule(V p, V a, V b, float r) {
    V pa = p - a, ba = b - a;
    float h = clampf(dot(pa, ba) / (dot(ba, ba) + 1e-9f), 0.0f, 1.0f);
    return len(pa - ba * h) - r;
}
inline float sdBox(V p, V b) {
    V c = V(std::fabs(p.x) - b.x, std::fabs(p.y) - b.y, std::fabs(p.z) - b.z);
    V w = maxc(c, V(0.0f));
    return fminf(fmaxf(c.x, fmaxf(c.y, c.z)), 0.0f) + len(w);
}
inline float sdRBox(V p, V b, float r) { return sdBox(p, b) - r; }

struct Hit { float d; int mat; };
inline Hit opMin(Hit a, Hit b) { return a.d < b.d ? a : b; }
inline Hit opBlend(Hit a, Hit b, float k) {
    float h = clampf(0.5f + 0.5f * (b.d - a.d) / (k + 1e-9f), 0.0f, 1.0f);
    return Hit{ b.d * (1.0f - h) + a.d * h - k * h * (1.0f - h), h < 0.5f ? a.mat : b.mat };
}

// ---- per-sample state: thread_local so each sample can sit at its own shutter
// ---- offset (motion blur) without racing. Props and titles stay frame-global.
static thread_local V     g_camPos = V(0.0f, 1.6f, 6.0f);
static thread_local V     g_sun = V(0.9f, 0.15f, -0.4f);
static thread_local V     g_sunCol = V(1.3f, 0.7f, 0.36f);
static thread_local float g_tod = 0.0f;
static thread_local V     g_fwd = V(0, 0, 1), g_rgt = V(1, 0, 0), g_up = V(0, 1, 0);
static thread_local float g_hw = 1.0f, g_hh = 1.0f;
static float g_flareX = -1e4f, g_flareY = 0.0f, g_flareVis = 0.0f;

static thread_local V     g_charPos(0.0f, 0.0f, 0.0f);
static thread_local float g_charYaw = 0.0f;
static thread_local float g_armLift = 0.0f;
static thread_local float g_headTilt = 0.0f;
static float g_rockX[14], g_rockY[14], g_rockZ[14], g_rockS[14], g_rockA[14];

// mat: 1 suit | 2 visor (gold/emissive) | 3 pack & trims | 4 rock
static Hit mapChars(V wp) {
    V p = rotY(wp - g_charPos, -g_charYaw);

    float legs = sdCapsule(p, V(0.11f, 0.92f, 0.00f), V(0.13f, 0.06f, 0.02f), 0.105f);
    legs = fminf(legs, sdCapsule(p, V(-0.11f, 0.92f, 0.0f), V(-0.13f, 0.06f, -0.02f), 0.105f));
    legs = fminf(legs, sdRBox(p - V(0.135f, 0.06f, 0.05f), V(0.10f, 0.055f, 0.14f), 0.03f));
    legs = fminf(legs, sdRBox(p - V(-0.135f, 0.06f, 0.05f), V(0.10f, 0.055f, 0.14f), 0.03f));

    V tp = rotX(p - V(0.0f, 1.30f, 0.0f), -0.05f - 0.10f * g_headTilt);
    float torso = sdRBox(tp, V(0.235f, 0.34f, 0.175f), 0.10f);
    float pack = sdRBox(tp - V(0.0f, 0.06f, -0.28f), V(0.185f, 0.26f, 0.10f), 0.06f);

    float lift = g_armLift;
    float larm = sdCapsule(p, V(-0.28f, 1.53f, 0.0f), V(-0.345f, 1.06f, 0.05f), 0.075f);
    V a(0.29f, 1.52f, 0.02f);
    V elbow(0.40f, 1.24f - 0.10f * lift, 0.10f + 0.16f * lift);
    V hand = mix(V(0.40f, 0.98f, 0.10f), V(0.20f, 1.79f, 0.30f), lift);
    float rarm = fminf(sdCapsule(p, a, elbow, 0.075f), sdCapsule(p, elbow, hand, 0.068f));

    V hp = rotX(p - V(0.0f, 1.90f + 0.02f * g_headTilt, 0.01f), -g_headTilt);
    float helm = sdSphere(hp, 0.235f);
    float visor = sdSphere(hp - V(0.0f, 0.005f, 0.075f), 0.182f);
    visor = smax(visor, -(hp.y + 0.035f), 0.05f);
    visor = smax(visor, -(hp.z + 0.030f), 0.02f);
    float ant = sdCapsule(hp, V(0.17f, 0.13f, -0.05f), V(0.28f, 0.42f, -0.10f), 0.013f);

    float body = smin(legs, torso, 0.10f);
    body = smin(body, fminf(larm, rarm), 0.09f);

    Hit r{ body, 1 };
    r = opBlend(r, Hit{ pack, 3 }, 0.05f);
    r = opBlend(r, Hit{ helm, 1 }, 0.04f);
    r = opMin(r, Hit{ ant, 3 });
    r.d = smax(r.d, -(visor - 0.014f), 0.02f);
    r = opBlend(r, Hit{ visor - 0.014f, 2 }, 0.006f);
    return r;
}
static Hit mapRocks(V wp) {
    float best = INFV;
    for (int i = 0; i < 14; ++i) {
        V q = rotY(wp - V(g_rockX[i], g_rockY[i], g_rockZ[i]), g_rockA[i]);
        float s = g_rockS[i];
        // conservative ellipsoid (squashed) then low-gradient lumping
        float d = (len(V(q.x / s, q.y / (0.70f * s), q.z / s)) - 1.0f) * 0.70f * s;
        d -= 0.085f * s * noise3(q * (2.0f / s) + V(3.0f));
        d = smin(d, sdRBox(rotY(q, 0.7f) - V(s * 0.45f, -s * 0.22f, 0.0f),
                           V(s * 0.5f, s * 0.34f, s * 0.42f), s * 0.22f), s * 0.45f);
        d = smin(d, sdRBox(rotY(q, -0.55f) - V(-s * 0.52f, -s * 0.06f, s * 0.30f),
                           V(s * 0.42f, s * 0.26f, s * 0.30f), s * 0.16f), s * 0.35f);
        if (d < best) best = d;
    }
    return Hit{ best, 4 };
}
static inline Hit mapObjects(V wp) {
    float bs = len(wp - V(0.0f, 1.2f, 0.0f)) - 21.0f;
    if (bs > 1.0f) return Hit{ bs, 0 };
    return opMin(mapChars(wp), mapRocks(wp));
}

// --------------------------------------------------------------- camera -----
struct Cam { V pos, tgt; float fov; float roll; };
static const float SHOT_T[7] = { 0.00f, 2.20f, 5.20f, 8.60f, 11.60f, 13.40f, 15.01f };

static Cam cameraAt(float t) {
    Cam c;
    if (t < SHOT_T[1]) {                                       // 0 deep space
        float k = ease2(t / SHOT_T[1]);
        c.pos = V(-8.0f + 3.0f * k, 3.4f - 0.7f * k, -26.0f + 5.0f * k);
        c.tgt = V(0.0f, 1.2f, 6.0f);
        c.fov = 0.86f - 0.10f * k;
        c.roll = 0.05f * std::sin(t * 0.7f);
    } else if (t < SHOT_T[2]) {                                // 1 descending
        float k = ease2((t - SHOT_T[1]) / (SHOT_T[2] - SHOT_T[1]));
        c.pos = V(-5.0f + 6.2f * k, 3.0f - 1.2f * k, -21.0f + 13.5f * k);
        c.pos.y += terrainH(c.pos.x, c.pos.z) * 0.55f * k;
        c.tgt = V(0.6f * k, 1.05f, 2.0f);
        c.fov = 0.76f + 0.10f * k;
        c.roll = 0.04f * std::sin(t * 1.1f) - 0.03f * k;
    } else if (t < SHOT_T[3]) {                                // 2 skim the plain
        float k = ease2((t - SHOT_T[2]) / (SHOT_T[3] - SHOT_T[2]));
        float px = 1.5f - 2.6f * k, pz = -7.6f + 4.7f * k;
        c.pos = V(px, terrainH(px, pz) + 1.62f - 0.30f * k, pz);
        c.tgt = V(0.0f, 1.15f + 0.20f * k, 0.5f);
        c.fov = 0.70f - 0.07f * k;
        c.roll = 0.022f * std::sin(t * 2.3f);
    } else if (t < SHOT_T[4]) {                                // 3 orbit the figure
        float k = (t - SHOT_T[3]) / (SHOT_T[4] - SHOT_T[3]);
        float a = -0.55f + 1.85f * ease2(k);
        float r = 3.6f - 1.15f * ease2(k);
        float px = g_charPos.x + std::sin(a) * r, pz = g_charPos.z + std::cos(a) * r;
        c.pos = V(px, terrainH(px, pz) + 1.55f + 0.40f * std::sin(PI * k), pz);
        c.tgt = V(g_charPos.x, 1.42f, g_charPos.z);
        c.fov = 0.62f + 0.05f * k;
        c.roll = 0.030f * std::sin(a * 2.0f);
    } else if (t < SHOT_T[5]) {                                // 4 close on visor
        float k = ease2((t - SHOT_T[4]) / (SHOT_T[5] - SHOT_T[4]));
        float a = 1.28f + 0.32f * k;
        float r = 2.45f - 1.30f * k;
        c.pos = V(g_charPos.x + std::sin(a) * r, g_charPos.y + 1.88f + 0.05f * k,
                  g_charPos.z + std::cos(a) * r);
        c.tgt = V(g_charPos.x + 0.02f, g_charPos.y + 1.885f + 0.02f * k, g_charPos.z + 0.06f);
        c.fov = 0.42f - 0.07f * k;
        c.roll = 0.020f * std::sin(t * 1.7f);
    } else {                                                   // 5 pull away
        float k = ease2((t - SHOT_T[5]) / (SHOT_T[6] - SHOT_T[5]));
        c.pos = V(1.1f + 9.0f * k, 2.1f + 13.0f * k, 1.5f + 10.0f * k);
        V a = V(g_charPos.x, g_charPos.y + 1.30f, g_charPos.z);
        V b = V(34.0f, 19.0f, 240.0f);
        c.tgt = mix(a, b, ease2(clampf((t - SHOT_T[5] - 0.8f) / 3.0f, 0.0f, 1.0f)));
        c.fov = 0.60f + 0.34f * k;
        c.roll = 0.018f * std::sin(t * 0.5f);
    }
    float f = std::floor(t * FPS);                              // handheld shake
    float s1 = hash11(f * 0.137f), s2 = hash11(f * 0.311f + 5.0f), s3 = hash11(f * 0.717f + 9.0f);
    c.pos += V((s1 - 0.5f) * 0.012f, (s2 - 0.5f) * 0.009f, (s3 - 0.5f) * 0.012f);
    c.tgt += V((s1 - 0.5f) * 0.005f, (s2 - 0.5f) * 0.004f, 0.0f);
    c.roll += (s3 - 0.5f) * 0.004f;
    return c;
}

// ------------------------------------------------------- celestial ----------
static V sunDirAt(float t) {
    float a = 0.150f + 0.070f * (t / FILM_LEN);
    float b = -2.30f + 0.22f * (t / FILM_LEN);
    return norm(V(std::cos(a) * std::cos(b), std::sin(a), std::cos(a) * std::sin(b)));
}
static V sunColAt(float t) {
    return mix(V(1.35f, 0.78f, 0.40f), V(1.60f, 0.50f, 0.22f), sat(t / FILM_LEN));
}
static const V g_planetC = V(34.0f, 19.0f, 240.0f);
static const float g_planetR = 28.0f;

static inline bool sphIntersect(V ro, V rd, V ce, float ra, float& t) {
    V oc = ro - ce;
    float b = dot(oc, rd), c = dot(oc, oc) - ra * ra, h = b * b - c;
    if (h < 0.0f) return false;
    h = std::sqrt(h);
    t = -b - h;
    if (t < 0.0f) t = -b + h;
    return t > 0.0f;
}
static inline bool sphRange(V ro, V rd, V ce, float ra, float& t0, float& t1) {
    V oc = ro - ce;
    float b = dot(oc, rd), c = dot(oc, oc) - ra * ra, h = b * b - c;
    if (h < 0.0f) return false;
    h = std::sqrt(h);
    t0 = -b - h; t1 = -b + h;
    if (t0 < 0.0f) t0 = 0.0f;
    return t1 > 0.0f;
}

static V starfield(V rd, float t, float atten) {
    if (atten <= 0.001f) return V(0.0f);
    V col(0.0f);
    for (int layer = 0; layer < 3; ++layer) {
        float scale = 34.0f + layer * 46.0f;
        V p = rd * scale;
        float px = std::floor(p.x), py = std::floor(p.y), pz = std::floor(p.z);
        uint32_t X = (uint32_t)(int)px, Y = (uint32_t)(int)py, Z = (uint32_t)(int)pz;
        float rnd = hashF(X, Y, Z + layer * 977u);
        if (rnd > 0.925f - layer * 0.014f) {
            V jit(hashF(X, Y + 3u, Z), hashF(X + 7u, Y, Z), hashF(X, Y, Z + 5u));
            V c(px + 0.30f + 0.40f * jit.x, py + 0.30f + 0.40f * jit.y, pz + 0.30f + 0.40f * jit.z);
            float d = len(p - c);
            float size = 0.026f + 0.040f * hashF(X + 1u, Y + 1u, Z + 1u);
            float b = std::exp(-(d * d) / (size * size * 4.0f));
            float mag = 0.35f + 1.25f * hashF(X + 2u, Y, Z + 2u);
            float tint = hashF(X, Y + 9u, Z + 9u);
            float tw = 0.84f + 0.16f * std::sin(t * (1.4f + 3.0f * mag) + rnd * 40.0f);
            col += mix(V(0.72f, 0.82f, 1.0f), V(1.0f, 0.86f, 0.70f), tint) * (b * mag * tw);
        }
    }
    return col * atten;
}
static V nebula(V rd) {
    float b0 = (rd.y * 1.6f + 0.34f) * 2.5f;
    float band = std::exp(-b0 * b0);
    float f = 0.55f * noise3(rd * 1.7f + V(3.1f, 1.7f, 8.2f)) +
              0.27f * noise3(rd * 3.6f + V(1.0f, 4.5f, 2.2f)) +
              0.13f * noise3(rd * 7.4f + V(6.0f, 0.5f, 3.9f));
    f = smoothstep(0.44f, 0.92f, f);
    return mix(V(0.050f, 0.095f, 0.195f), V(0.205f, 0.070f, 0.150f), sat(rd.x * 0.5f + 0.5f)) * f * band * 1.10f;
}
static V planetColor(V rd, V sun) {
    float tt;
    if (!sphIntersect(V(0, 0, 0), rd, g_planetC, g_planetR, tt)) return V(-1, -1, -1);
    V q = norm(rd * tt - g_planetC);
    float lam = std::atan2(q.z, q.x);
    float phi = std::asin(clampf(q.y, -1.0f, 1.0f));
    float f = 0.5f * noise3(V(lam * 2.4f, phi * 2.4f, 1.3f)) + 0.25f * noise3(V(lam * 4.8f, phi * 4.8f, 2.1f));
    float land = smoothstep(0.44f, 0.60f, f);
    V base = mix(V(0.032f, 0.075f, 0.165f), V(0.085f, 0.115f, 0.082f), land);
    float ndl = dot(q, sun);
    float cl = 0.55f * noise3(V(lam * 4.0f + 2.0f, phi * 4.0f, 4.0f)) + 0.27f * noise3(V(lam * 8.6f, phi * 8.6f, 5.5f));
    cl = smoothstep(0.50f, 0.80f, cl);
    V surf = mix(base, V(0.86f, 0.88f, 0.92f), cl * 0.85f);
    V lit = surf * (sat(ndl * 1.7f + 0.06f) * 1.05f) * V(1.0f, 0.92f, 0.85f);
    float cells = (float)(hashU((uint32_t)(lam * 260.0f + 300.0f), (uint32_t)(phi * 260.0f + 300.0f), 7u) & 255u);
    float city = (cells > 250u ? 1.0f : 0.0f) * land * (1.0f - cl);
    V nightSide = surf * 0.030f + V(1.0f, 0.66f, 0.30f) * city * 1.1f;
    V col = mix(nightSide, lit, smoothstep(-0.03f, 0.12f, ndl));
    col *= 0.55f + 0.45f * (1.0f - sat(dot(-rd, q) * 4.0f));
    float limb = std::pow(1.0f - sat(dot(-rd, q)), 3.2f);
    col += V(0.30f, 0.52f, 0.95f) * (limb * (0.35f + 1.65f * sat(ndl * 2.0f)));
    float ocean = 1.0f - land;
    col += g_sunCol * (std::pow(sat(dot(reflect(rd, q), sun)), 40.0f) * ocean * sat(ndl) * 0.9f);
    return col;
}

// ---------------------------------------------------------- atmosphere ------
static V skyColor(V rd, V ro, V sun) {
    float mu = dot(rd, sun);
    float ph = 0.055f + 0.30f * mu * mu + 0.30f * std::pow(sat(mu), 12.0f);

    V sunDisk(0.0f), glow(0.0f);
    float dSun = std::acos(clampf(dot(rd, sun), -1.0f, 1.0f));
    sunDisk += g_sunCol * std::exp(-(dSun * dSun) / (0.050f * 0.050f)) * 20.0f;
    glow += g_sunCol * std::exp(-(dSun * dSun) / (0.32f * 0.32f)) * 0.50f;

    if (rd.y < -0.0008f) return sunDisk * 0.10f + glow * 0.08f;

    const float H = 12.0f, RHO = 0.055f;
    float sunMu = fmaxf(mu, 0.055f);
    float pathMax = fminf(2.2f / fmaxf(rd.y, 0.0010f), 1200.0f);
    float trans = 1.0f;
    V acc(0.0f);
    for (int i = 0; i < 16; ++i) {
        float s = (i + 0.5f) * pathMax / 16.0f;
        V p = ro + rd * s;
        float dens = RHO * std::exp(-fmaxf(p.y, -6.0f) / H);
        float tau = dens * H / sunMu;
        float tr = std::exp(-fminf(tau, 12.0f));
        float dT = dens * pathMax / 16.0f;
        trans *= std::exp(-dT * 1.15f);
        acc += g_sunCol * (ph * tr * 3.2f) * dT;
        acc += V(0.46f, 0.24f, 0.14f) * (0.60f * dT) * std::exp(-fmaxf(p.y, 0.0f) / 9.0f);
    }
    V zenith = mix(V(0.018f, 0.036f, 0.082f), V(0.036f, 0.060f, 0.122f), sat(rd.y));
    float sunSide = smoothstep(-0.62f, 0.42f, mu);
    V horizon = mix(V(0.115f, 0.082f, 0.110f), V(0.92f, 0.415f, 0.175f), sunSide);
    V grad = mix(horizon, zenith, std::pow(sat(rd.y), 0.42f));
    grad += V(0.40f, 0.185f, 0.100f) * std::exp(-rd.y * 15.0f) * (0.30f + 0.70f * sunSide);
    V sky = grad * (0.42f + 0.60f * sat(mu + 0.32f)) + acc * 0.58f;
    sky += g_sunCol * std::exp(-std::fabs(rd.y) * 9.0f) * ph * 0.22f;
    return sky * trans + sunDisk + glow + nebula(rd) * (1.0f - sat(ph * 0.6f)) * 0.85f;
}

// --------------------------------------------------------- ground march -----
struct GroundHit { bool hit; float t; };

static GroundHit groundMarch(V ro, V rd, float tmax) {
    GroundHit g{ false, 0.0f };
    if (rd.y > -0.0004f) return g;
    float t = 0.22f;
    if (ro.y - terrainH(ro.x, ro.z) < 0.0f) { g.hit = true; g.t = 0.0f; return g; }
    for (int i = 0; i < 44; ++i) {
        if (t > tmax) break;
        V q = ro + rd * t;
        if (q.y - terrainH(q.x, q.z) < 0.0f) {
            float a = t / 1.30f, b = t;
            for (int k = 0; k < 7; ++k) {
                float m = 0.5f * (a + b);
                V pm = ro + rd * m;
                if (pm.y - terrainH(pm.x, pm.z) < 0.0f) b = m; else a = m;
            }
            g.hit = true; g.t = 0.5f * (a + b);
            return g;
        }
        t *= 1.30f;
    }
    return g;
}
static V terrainNormal(V p) {
    float e = fmaxf(0.05f, len(p - V(g_charPos.x, 0.0f, g_charPos.z)) * 0.004f);
    float h = terrainH(p.x, p.z);
    return norm(V(h - terrainH(p.x + e, p.z), e, h - terrainH(p.x, p.z + e)));
}
static float softShadow(V ro, V rd) {
    float res = 1.0f, t = 0.30f;
    for (int i = 0; i < 26 && t < 120.0f; ++i) {
        V p = ro + rd * t;
        res = fminf(res, 8.0f * (p.y - terrainH(p.x, p.z)) / t);
        if (res < 0.006f) break;
        t += fmaxf(0.30f, 0.40f * t);
    }
    return clampf(res, 0.0f, 1.0f);
}

// -------------------------------------------------------- object march ------
static const V g_boundC = V(0.0f, 1.2f, 0.0f);
static const float g_boundR = 20.5f;

static Hit marchObjects(V ro, V rd, float tmax) {
    float t0, t1;
    if (!sphRange(ro, rd, g_boundC, g_boundR, t0, t1)) return Hit{ INFV, 0 };
    float t = fmaxf(t0, 0.015f), tend = fminf(t1, tmax);
    if (t > tend) return Hit{ INFV, 0 };
    for (int i = 0; i < 110; ++i) {
        Hit h = mapObjects(ro + rd * t);
        if (h.d < 0.0009f * t) return Hit{ t, h.mat };
        t += h.d * 0.68f;
        if (t > tend) break;
    }
    return Hit{ INFV, 0 };
}
static V objNormal(V p) {
    float e = 0.0013f;
    float d0 = mapObjects(p).d;
    return norm(V(d0 - mapObjects(p - V(e, 0, 0)).d,
                  d0 - mapObjects(p - V(0, e, 0)).d,
                  d0 - mapObjects(p - V(0, 0, e)).d));
}
static float objAO(V p, V n) {
    float occ = 0.0f, sc = 1.0f;
    for (int i = 0; i < 5; ++i) {
        float h = 0.02f + 0.13f * (float)i;
        occ += (h - mapObjects(p + n * h).d) * sc;
        sc *= 0.72f;
    }
    return clampf(1.0f - 2.0f * occ, 0.0f, 1.0f);
}

// --------------------------------------------------------------- texture ----
static V albedoFor(int mat, V p) {
    if (mat == 2) return V(0.05f, 0.12f, 0.15f);
    if (mat == 1) {
        V suit = mix(V(0.800f, 0.780f, 0.740f), V(0.690f, 0.670f, 0.630f), noise3(p * 1.35f));
        float st = smoothstep(0.90f, 0.97f, std::fabs(std::sin(p.y * 16.0f)));
        suit = mix(suit, V(0.82f, 0.26f, 0.11f), st * 0.50f);
        float dirt = smoothstep(0.42f, 0.92f, noise3(p * 7.0f + V(4.0f)));
        return mix(suit, V(0.46f, 0.34f, 0.25f), dirt * 0.24f);
    }
    if (mat == 3) return mix(V(0.26f, 0.27f, 0.29f), V(0.15f, 0.16f, 0.18f), noise3(p * 6.0f));
    float f = noise3(p * 1.6f) * 0.6f + noise3(p * 5.0f) * 0.4f;
    return mix(V(0.165f, 0.130f, 0.118f), V(0.300f, 0.232f, 0.196f), f);
}
static V groundAlbedo(V p) {
    float f = noise3(p * 0.55f) * 0.55f + noise3(p * 2.1f) * 0.30f + noise3(p * 7.0f) * 0.15f;
    V dry = mix(V(0.288f, 0.180f, 0.128f), V(0.470f, 0.322f, 0.222f), f);
    float crack = smoothstep(0.05f, 0.14f, std::fabs(noise3(p * 2.6f) * 2.0f - 1.0f));
    return mix(dry * 0.74f, dry, crack);
}

// --------------------------------------------------------------- shading ----
static V shadeObj(V p, V n, V rd, int mat, float t) {
    V sun = g_sun;
    if (mat == 2) {
        float fres = std::pow(1.0f - sat(dot(n, -rd)), 3.0f);
        V refl = reflect(rd, n);
        V env = skyColor(refl, p, sun);
        V gold(1.00f, 0.66f, 0.24f);
        V spec = gold * std::pow(sat(dot(refl, sun)), 120.0f) * 22.0f;
        float hud = smoothstep(0.45f, 0.98f, noise3(p * 16.0f + V(t * 1.1f, 0.0f, 0.0f)));
        V inner = V(0.05f, 0.30f, 0.36f) * (0.20f + 0.80f * hud);
        return env * gold * (0.50f + 0.85f * fres) + spec + inner * 0.12f;
    }
    V alb = albedoFor(mat, p);
    float s = 0.03f, res = 1.0f;
    for (int i = 0; i < 18; ++i) {
        float d = mapObjects(p + n * 0.02f + sun * s).d;
        res = fminf(res, 7.5f * d / s);
        if (res < 0.01f) break;
        s += fmaxf(0.03f, d);
        if (s > 12.0f) break;
    }
    float sh = clampf(res, 0.0f, 1.0f);
    float ao = objAO(p, n);
    float ndl = sat(dot(n, sun));
    V diff = alb * g_sunCol * ndl * sh * 2.20f;
    V amb = alb * (skyColor(n, p, sun) * 0.62f + V(0.055f, 0.030f, 0.020f)) * ao;
    float spec = std::pow(sat(dot(reflect(rd, n), sun)), mat == 1 ? 22.0f : 70.0f) * sh * (mat == 1 ? 0.16f : 0.50f);
    V rim = g_sunCol * std::pow(1.0f - sat(dot(n, -rd)), 4.0f) * 0.95f * sat(dot(n, sun) + 0.45f);
    return diff + amb + g_sunCol * spec * 1.7f + rim * ao;
}
static V shadeGround(V p, V n, V rd, float dist) {
    V sun = g_sun;
    V alb = groundAlbedo(p);
    float sh = softShadow(p + n * 0.02f, sun);
    float ndl = sat(dot(n, sun));
    float fog = 1.0f - std::exp(-dist * dist * 4.0e-6f);
    V key = g_sunCol * ndl * sh * 2.40f;
    V fill = mix(V(0.090f, 0.130f, 0.220f), V(0.285f, 0.170f, 0.120f), sat(n.y * 0.5f + 0.5f));
    float back = std::pow(sat(dot(-rd, sun)), 5.0f) * (1.0f - ndl);
    V col = alb * (key + fill) + g_sunCol * back * 0.32f +
            g_sunCol * (std::pow(sat(dot(reflect(rd, n), sun)), 18.0f) * sh * 0.28f);
    return mix(col, skyColor(rd, p, sun), fog);
}

// --------------------------------------------------------------- titles -----
struct Seg { float ax, ay, bx, by; };
struct Glyph { Seg s[8]; int n; float w; };

static Glyph glyphFor(int cp) {
    Glyph g{};
    auto add = [&](float ax, float ay, float bx, float by) { if (g.n < 8) g.s[g.n++] = Seg{ ax, ay, bx, by }; };
    switch (cp) {
    case 'A': add(0,0,.36f,1); add(.36f,1,.72f,0); add(.12f,.45f,.60f,.45f); g.w=.76f; break;
    case 'B': add(0,0,0,1); add(0,1,.50f,1); add(.50f,1,.62f,.74f); add(.62f,.74f,.50f,.50f); add(.50f,.50f,0,.50f);
              add(0,0,.52f,0); add(.52f,0,.65f,.24f); add(.65f,.24f,.52f,.50f); g.w=.70f; break;
    case 'C': add(.68f,.88f,.30f,1); add(.30f,1,0,.70f); add(0,.70f,0,.30f); add(0,.30f,.30f,0); add(.30f,0,.68f,.14f); break;
    case 'D': add(0,0,0,1); add(0,1,.44f,1); add(.44f,1,.68f,.5f); add(.68f,.5f,.44f,0); add(.44f,0,0,0); break;
    case 'E': add(.68f,1,0,1); add(0,1,0,0); add(0,0,.68f,0); add(0,.50f,.50f,.50f); break;
    case 'F': add(.68f,1,0,1); add(0,1,0,0); add(0,.52f,.46f,.52f); break;
    case 'G': add(.68f,.86f,.28f,1); add(.28f,1,0,.68f); add(0,.68f,0,.32f); add(0,.32f,.30f,0);
              add(.30f,0,.68f,.18f); add(.68f,.18f,.68f,.46f); add(.68f,.46f,.42f,.46f); break;
    case 'H': add(0,0,0,1); add(.68f,0,.68f,1); add(0,.50f,.68f,.50f); break;
    case 'I': add(.10f,1,.58f,1); add(.34f,1,.34f,0); add(.10f,0,.58f,0); g.w=.60f; break;
    case 'K': add(0,0,0,1); add(.66f,1,0,.44f); add(.26f,.62f,.68f,0); break;
    case 'L': add(0,1,0,0); add(0,0,.66f,0); break;
    case 'M': add(0,0,0,1); add(0,1,.34f,.46f); add(.34f,.46f,.68f,1); add(.68f,1,.68f,0); g.w=.76f; break;
    case 'N': add(0,0,0,1); add(0,1,.66f,0); add(.66f,0,.66f,1); break;
    case 'O': add(.18f,1,.50f,1); add(.50f,1,.68f,.72f); add(.68f,.72f,.68f,.28f); add(.68f,.28f,.50f,0);
              add(.50f,0,.18f,0); add(.18f,0,0,.28f); add(0,.28f,0,.72f); add(0,.72f,.18f,1); g.w=.70f; break;
    case 'P': add(0,0,0,1); add(0,1,.50f,1); add(.50f,1,.66f,.74f); add(.66f,.74f,.50f,.48f); add(.50f,.48f,0,.48f); break;
    case 'R': add(0,0,0,1); add(0,1,.50f,1); add(.50f,1,.66f,.74f); add(.66f,.74f,.50f,.50f);
              add(.50f,.50f,0,.50f); add(.30f,.50f,.68f,0); break;
    case 'S': add(.66f,.90f,.34f,1); add(.34f,1,.10f,.84f); add(.10f,.84f,.34f,.52f); add(.34f,.52f,.60f,.30f);
              add(.60f,.30f,.36f,0); add(.36f,0,.06f,.14f); break;
    case 'T': add(0,1,.68f,1); add(.34f,1,.34f,0); break;
    case 'U': add(0,1,0,.26f); add(0,.26f,.18f,0); add(.18f,0,.50f,0); add(.50f,0,.68f,.26f); add(.68f,.26f,.68f,1); break;
    case 'V': add(0,1,.34f,0); add(.34f,0,.68f,1); break;
    case 'X': add(0,0,.68f,1); add(.68f,0,0,1); break;
    case 'Y': add(0,1,.34f,.48f); add(.68f,1,.34f,.48f); add(.34f,.48f,.34f,0); break;
    case '.': add(.28f,.04f,.40f,.04f); g.w=.42f; break;
    case '-': add(.08f,.52f,.60f,.52f); g.w=.56f; break;
    case '1': add(.14f,.82f,.34f,1); add(.34f,1,.34f,0); add(.12f,0,.58f,0); g.w=.54f; break;
    case '0': add(.16f,1,.44f,1); add(.44f,1,.60f,.70f); add(.60f,.70f,.60f,.30f); add(.60f,.30f,.44f,0);
              add(.44f,0,.16f,0); add(.16f,0,0,.30f); add(0,.30f,0,.70f); add(0,.70f,.16f,1); g.w=.60f; break;
    case '+': add(.06f,.45f,.54f,.45f); add(.30f,.20f,.30f,.70f); g.w=.48f; break;
    case '/': add(.06f,.02f,.54f,.98f); g.w=.48f; break;
    case ' ': g.w = .42f; break;
    default: g.w = .46f; break;
    }
    if (cp == 0xD6) {                                       // O with diaeresis
        g.n = 0; g.w = .70f;
        add(.18f,1,.50f,1); add(.50f,1,.68f,.72f); add(.68f,.72f,.68f,.28f); add(.68f,.28f,.50f,0);
        add(.50f,0,.18f,0); add(.18f,0,0,.28f); add(0,.28f,0,.72f); add(0,.72f,.18f,1);
        add(.22f,1.20f,.30f,1.30f); add(.46f,1.20f,.54f,1.30f);
    } else if (cp == 0xDC) {                                // U with diaeresis
        g.n = 0;
        add(0,1,0,.26f); add(0,.26f,.18f,0); add(.18f,0,.50f,0); add(.50f,0,.68f,.26f); add(.68f,.26f,.68f,1);
        add(.20f,1.20f,.28f,1.30f); add(.44f,1.20f,.52f,1.30f);
    }
    return g;
}
static inline int nextCP(const char* s, size_t n, size_t& i) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { i += 1; return c; }
    if ((c & 0xE0) == 0xC0 && i + 1 < n) {
        int r = ((c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F); i += 2; return r;
    }
    if ((c & 0xF0) == 0xE0 && i + 2 < n) {
        int r = ((c & 0x0F) << 12) | (((unsigned char)s[i + 1] & 0x3F) << 6) | ((unsigned char)s[i + 2] & 0x3F);
        i += 3; return r;
    }
    i += 1; return ' ';
}
static float segDist(float px, float py, const Seg& s) {
    float vx = s.bx - s.ax, vy = s.by - s.ay;
    float wx = px - s.ax, wy = py - s.ay;
    float t = clampf((wx * vx + wy * vy) / (vx * vx + vy * vy + 1e-9f), 0.0f, 1.0f);
    float dx = wx - vx * t, dy = wy - vy * t;
    return std::sqrt(dx * dx + dy * dy);
}
static float textWidth(const char* txt, float capH, float tracking) {
    size_t n = std::strlen(txt), i = 0;
    float cell = capH / 7.0f, total = 0.0f;
    int nc = 0;
    while (i < n) { nextCP(txt, n, i); total += 6.0f * cell + tracking * capH; ++nc; }
    return nc ? total - tracking * capH : 0.0f;
}
static const char* bitmapGlyph(int cp);
static inline int bitAt(const char* g, int col, int row) {
    if (col < 0 || col > 4 || row < 0 || row > 6) return 0;
    return g[row * 5 + col] == '#';
}
static inline float bmpSample(const char* g, float fx, float fy) {
    float cx = fx - 0.5f, cy = fy - 0.5f;
    float fx0 = std::floor(cx), fy0 = std::floor(cy);
    int x0 = (int)fx0, y0 = (int)fy0;
    float tx = cx - fx0, ty = cy - fy0;
    float a = (float)bitAt(g, x0, y0), b = (float)bitAt(g, x0 + 1, y0);
    float c = (float)bitAt(g, x0, y0 + 1), d = (float)bitAt(g, x0 + 1, y0 + 1);
    float ab = a + (b - a) * tx, cd = c + (d - c) * tx;
    return ab + (cd - ab) * ty;
}
static float textMask(float sx, float sy, const char* txt, float cx, float cy, float capH, float tracking) {
    size_t n = std::strlen(txt), i = 0;
    int cps[96], nc = 0;
    float cell = capH / 7.0f, adv = 6.0f * cell + tracking * capH, total = 0.0f;
    while (i < n && nc < 96) { cps[nc++] = nextCP(txt, n, i); total += adv; }
    if (!nc) return 0.0f;
    total -= tracking * capH;
    float x0 = cx - total * 0.5f, top = cy + capH;
    float fy = (top - sy) / cell;
    if (fy < -0.6f || fy > 7.6f) return 0.0f;
    float acc = 0.0f;
    for (int j = 0; j < nc; ++j) {
        float gx = x0 + (float)j * adv;
        float fx = (sx - gx) / cell;
        if (fx < -1.2f) break;
        if (fx > 6.2f) continue;
        const char* g = bitmapGlyph(cps[j]);
        if (!g) continue;
        acc = fmaxf(acc, bmpSample(g, fx, fy));
    }
    return acc;
}
// 5x7 bitmap font, row 0 = top row, '#' = ink
static const char* bitmapGlyph(int cp) {
    switch (cp) {
    case 'A': return ".###.#...##...########...##...##...#";
    case 'B': return "####.#...##...#######...##...#######.";
    case 'C': return ".###." "#...#" "#...." "#...." "#...." "#...#" ".###.";
    case 'D': return "####." "#...#" "#...#" "#...#" "#...#" "#...#" "####.";
    case 'E': return "#####" "#...." "#...." "####." "#...." "#...." "#####";
    case 'F': return "#####" "#...." "#...." "####." "#...." "#...." "#....";
    case 'G': return ".###." "#...#" "#...." "#.###" "#...#" "#...#" ".###.";
    case 'H': return "#...#" "#...#" "#...#" "#####" "#...#" "#...#" "#...#";
    case 'I': return "#####" "..#.." "..#.." "..#.." "..#.." "..#.." "#####";
    case 'J': return "..###" "...#." "...#." "...#." "...#." "#..#." ".##..";
    case 'K': return "#...#" "#..#." "#.#.." "##..." "#.#.." "#..#." "#...#";
    case 'L': return "#...." "#...." "#...." "#...." "#...." "#...." "#####";
    case 'M': return "#...#" "##.##" "#.#.#" "#...#" "#...#" "#...#" "#...#";
    case 'N': return "#...#" "##..#" "#.#.#" "#..##" "#...#" "#...#" "#...#";
    case 'O': return ".###." "#...#" "#...#" "#...#" "#...#" "#...#" ".###.";
    case 'P': return "####." "#...#" "#...#" "####." "#...." "#...." "#....";
    case 'Q': return ".###." "#...#" "#...#" "#...#" "#.#.#" "#..#." ".##.#";
    case 'R': return "####." "#...#" "#...#" "####." "#.#.." "#..#." "#...#";
    case 'S': return ".####" "#...." "#...." ".###." "....#" "....#" "####.";
    case 'T': return "#####" "..#.." "..#.." "..#.." "..#.." "..#.." "..#..";
    case 'U': return "#...#" "#...#" "#...#" "#...#" "#...#" "#...#" ".###.";
    case 'V': return "#...#" "#...#" "#...#" "#...#" "#...#" ".#.#." "..#..";
    case 'W': return "#...#" "#...#" "#...#" "#.#.#" "#.#.#" "##.##" "#...#";
    case 'X': return "#...#" "#...#" ".#.#." "..#.." ".#.#." "#...#" "#...#";
    case 'Y': return "#...#" "#...#" ".#.#." "..#.." "..#.." "..#.." "..#..";
    case 'Z': return "#####" "....#" "...#." "..#.." ".#..." "#...." "#####";
    case 0xD6: return ".#.#." "....." ".###." "#...#" "#...#" "#...#" ".###.";
    case 0xDC: return ".#.#." "....." "#...#" "#...#" "#...#" "#...#" ".###.";
    case '0': return ".###." "#...#" "#..##" "#.#.#" "##..#" "#...#" ".###.";
    case '1': return "..#.." ".##.." "..#.." "..#.." "..#.." "..#.." ".###.";
    case '2': return ".###." "#...#" "....#" "...#." "..#.." ".#..." "#####";
    case '3': return "####." "....#" "....#" ".###." "....#" "....#" "####.";
    case '4': return "...#." "..##." ".#.#." "#..#." "#####" "...#." "...#.";
    case '5': return "#####" "#...." "####." "....#" "....#" "#...#" ".###.";
    case '6': return "..##." ".#..." "#...." "####." "#...#" "#...#" ".###.";
    case '7': return "#####" "....#" "...#." "..#.." ".#..." ".#..." ".#...";
    case '8': return ".###." "#...#" "#...#" ".###." "#...#" "#...#" ".###.";
    case '9': return ".###." "#...#" "#...#" ".####" "....#" "...#." ".##..";
    case '.': return "....." "....." "....." "....." ".##.." ".##.." ".....";
    case ':': return "....." ".##.." ".##.." "....." ".##.." ".##.." ".....";
    case '-': return "....." "....." "....." ".###." "....." "....." ".....";
    case '+': return "..#.." "..#.." "#####" "..#.." "..#.." "....." ".....";
    case '/': return "....#" "....#" "...#." "..#.." ".#..." "#...." "#....";
    case '\'': return ".#..." ".#..." "....." "....." "....." "....." ".....";
    case '!': return "..#.." "..#.." "..#.." "..#.." "..#.." "....." "..#..";
    default:  return nullptr;
    }
}

// one title slot: precomputed geometry, per-pixel bbox reject
struct Title {
    const char* txt; float cx, baseY, capH, track, alpha; V col;
    float x0, x1, y0, y1;
};
static void titleBox(Title& t) {
    float w = textWidth(t.txt, t.capH, t.track);
    t.x0 = t.cx - w * 0.5f - t.capH * 0.35f;
    t.x1 = t.cx + w * 0.5f + t.capH * 0.50f;
    // glyphs occupy top-origin rows [baseY - capH, baseY]; margins keep the AA skirt
    t.y0 = t.baseY - t.capH * 1.30f;
    t.y1 = t.baseY + t.capH * 0.40f;
}
static Title g_titles[4];
static int g_ntitle = 0;

static void buildTitles() {
    float W = (float)IMG_W, H = (float)IMG_H, t = g_tod;
    g_ntitle = 0;
    auto push = [&](const char* txt, float cx, float baseY, float capH, float track, float alpha, V col) {
        if (alpha <= 0.001f || g_ntitle >= 4) return;
        Title& T = g_titles[g_ntitle++];
        T.txt = txt; T.cx = cx; T.baseY = baseY; T.capH = capH; T.track = track; T.alpha = alpha; T.col = col;
        titleBox(T);
    };
    V warm(1.00f, 0.87f, 0.67f), dim(0.90f, 0.80f, 0.66f);
    if (t < 2.45f) {
        float a = smoothstep(0.55f, 1.30f, t) * (1.0f - smoothstep(2.00f, 2.45f, t));
        push("SON Y\xC3" "\x96" "R\xC3" "\x9C" "NGE", W * 0.5f, H * 0.44f, H * 0.115f, 0.32f, a, warm);
        push("LAST ORBIT", W * 0.5f, H * 0.300f, H * 0.042f, 0.46f, a * 0.85f, dim);
    }
    if (t > 3.30f && t < 4.90f) {
        float a = smoothstep(3.30f, 3.90f, t) * (1.0f - smoothstep(4.30f, 4.90f, t));
        push("SOL SISTEMI . KURAK BIR DUNYA", W * 0.5f, H * 0.150f, H * 0.036f, 0.40f, a * 0.75f, dim);
    }
    if (t > 13.60f) {
        float a = smoothstep(13.60f, 14.20f, t) * (1.0f - smoothstep(14.70f, 14.99f, t));
        push("SON", W * 0.5f, H * 0.40f, H * 0.150f, 0.36f, a, warm);
        push("C++ / SDF RAYMARCH", W * 0.5f, H * 0.270f, H * 0.036f, 0.44f, a * 0.80f, dim);
    }
}

// --------------------------------------------------------------- render -----
static void camBasis(const Cam& c) {
    g_fwd = norm(c.tgt - c.pos);
    g_rgt = norm(cross(g_fwd, V(0, 1, 0)));
    g_up = cross(g_rgt, g_fwd);
    if (c.roll != 0.0f) {
        float co = std::cos(c.roll), si = std::sin(c.roll);
        V r2 = g_rgt * co + g_up * si, u2 = g_rgt * (-si) + g_up * co;
        g_rgt = r2; g_up = u2;
    }
    g_hh = std::tan(c.fov * 0.5f);
    g_hw = g_hh * ((float)IMG_W / (float)IMG_H);
}

static V renderSample(float u, float v) {
    float t = g_tod;
    V dir = norm(g_fwd + g_rgt * (u * g_hw) + g_up * (v * g_hh));
    float tmax = 2200.0f;

    Hit oh = marchObjects(g_camPos, dir, tmax);
    GroundHit gh = groundMarch(g_camPos, dir, oh.d < INFV ? oh.d : tmax);

    V col(0.0f);
    float hitT = 1e9f;
    if (oh.d < INFV && (!gh.hit || oh.d <= gh.t)) {
        V p = g_camPos + dir * oh.d;
        col = shadeObj(p, objNormal(p), dir, oh.mat, t);
        hitT = oh.d;
    } else if (gh.hit) {
        V p = g_camPos + dir * gh.t;
        col = shadeGround(p, terrainNormal(p), dir, gh.t);
        hitT = gh.t;
    } else {
        col = skyColor(dir, g_camPos, g_sun);
        V pc = planetColor(dir, g_sun);
        if (pc.x >= 0.0f) {
            float a = std::acos(clampf(dot(dir, g_sun), -1.0f, 1.0f));
            V halo = g_sunCol * 0.05f * std::exp(-((a - 0.18f) / 0.35f) * ((a - 0.18f) / 0.35f));
            float haze = 0.14f + 0.52f * std::exp(-std::fabs(dir.y) * 11.0f);
            col = mix(pc + halo, skyColor(dir, g_camPos, g_sun), haze);
        }
        col += starfield(dir, t, sat(1.0f - dot(col, V(0.33f)) * 2.3f) * sat(v * 0.6f + 0.55f));
    }
    if (hitT < 1e8f) {
        float fog = 1.0f - std::exp(-hitT * hitT * 4.2e-6f);
        float hAng = std::exp(-std::fabs(dir.y) * 7.0f);
        V fogCol = mix(V(0.30f, 0.165f, 0.118f), V(0.72f, 0.36f, 0.20f), hAng * 0.8f + 0.2f * sat(dot(dir, g_sun)));
        col = mix(col, mix(fogCol, skyColor(dir, g_camPos, g_sun), 0.55f), fog);
    }
    return col;
}

static V grade(V c) {
    float t = g_tod;
    float ex = 1.34f;
    if (t < SHOT_T[1]) ex = 0.32f + 1.90f * smoothstep(0.08f, 0.90f, t / SHOT_T[1]);
    else if (t > SHOT_T[5]) ex = 1.34f - 1.26f * smoothstep(0.55f, 1.0f, (t - SHOT_T[5]) / (SHOT_T[6] - SHOT_T[5]));
    c *= ex;
    float lum = dot(c, V(0.2126f, 0.7152f, 0.0722f));
    c = mix(c * mix(V(1, 1, 1), V(0.42f, 0.52f, 0.68f), 0.24f), c * V(1.10f, 0.88f, 0.68f), smoothstep(0.14f, 0.92f, lum));
    auto aces = [](float x) {
        return clampf((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f), 0.0f, 1.0f);
    };
    c = V(aces(c.x), aces(c.y), aces(c.z));
    return V(std::pow(c.x, 0.4545f), std::pow(c.y, 0.4545f), std::pow(c.z, 0.4545f));
}

static V overlays(V c, int px, int py, int frame) {
    float W = (float)IMG_W, H = (float)IMG_H;
    float x = px + 0.5f, y = py + 0.5f;
    float nx = (x / W - 0.5f) * 2.0f, ny = (y / H - 0.5f) * 2.0f;
    c *= 1.0f - 0.60f * std::pow(sat(nx * nx * 0.28f + ny * ny * 0.70f), 1.30f);

    if (g_flareVis > 0.001f) {                       // anamorphic horizontal streak
        float dx = x - g_flareX, dy = y - g_flareY;
        float streak = std::exp(-std::fabs(dy) / 3.2f) * std::exp(-(dx * dx) / (0.28f * 0.25f * W * W));
        c += mix(V(0.35f, 0.62f, 1.00f), V(1.00f, 0.78f, 0.45f), 0.35f) * (streak * 0.30f * g_flareVis);
        float core = std::exp(-(dx * dx + dy * dy) / 676.0f);
        c += V(1.0f, 0.85f, 0.62f) * (core * 0.35f * g_flareVis);
    }
    float g = hash11(px * 1.919f + py * 7.233f + frame * 43.71f) - 0.5f;
    c += g * (0.030f + 0.028f * (1.0f - dot(c, V(0.2126f, 0.7152f, 0.0722f))));

    for (int i = 0; i < g_ntitle; ++i) {
        const Title& T = g_titles[i];
        if (x < T.x0 || x > T.x1 || y < T.y0 || y > T.y1) continue;
        float m = textMask(x, H - y, T.txt, T.cx, H - T.baseY, T.capH, T.track);
        if (m > 0.001f) c = mix(c, T.col, m * T.alpha);
    }
    return clamp01(c);
}

// ------------------------------------------------------------ PNG writer ----
static uint32_t g_crc[256];
static void crcInit() {
    for (uint32_t n = 0; n < 256; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc[n] = c;
    }
}
static uint32_t crcUpd(uint32_t c, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) c = g_crc[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c;
}
static void addChunk(std::string& out, const char* type, const uint8_t* data, size_t n) {
    uint8_t ln[4] = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n };
    out.append((char*)ln, 4);
    out.append(type, 4);
    if (n) out.append((const char*)data, n);
    uint32_t crc = crcUpd(0xFFFFFFFFu, (const uint8_t*)type, 4);
    if (n) crc = crcUpd(crc, data, n);
    crc ^= 0xFFFFFFFFu;
    uint8_t cb[4] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc };
    out.append((char*)cb, 4);
}
static bool writePNG(const char* path, const uint8_t* rgb, int w, int h) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t)h * (1 + (size_t)w * 3));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb + (size_t)y * w * 3, rgb + (size_t)(y + 1) * w * 3);
    }
    std::vector<uint8_t> zs;
    zs.push_back(0x78); zs.push_back(0x01);
    size_t pos = 0, BLK = 60000;
    while (pos < raw.size()) {
        size_t n = (raw.size() - pos < BLK) ? raw.size() - pos : BLK;
        zs.push_back((pos + n >= raw.size()) ? 1 : 0);
        zs.push_back((uint8_t)(n & 0xFF)); zs.push_back((uint8_t)(n >> 8));
        uint16_t inv = (uint16_t)~(uint16_t)n;
        zs.push_back((uint8_t)(inv & 0xFF)); zs.push_back((uint8_t)(inv >> 8));
        zs.insert(zs.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    uint32_t s1 = 1, s2 = 0;          // adler32 starts at A=1, B=0
    for (size_t i = 0; i < raw.size(); ++i) { s1 = (s1 + raw[i]) % 65521u; s2 = (s2 + s1) % 65521u; }
    uint32_t ad = (s2 << 16) | s1;
    uint8_t ab[4] = { (uint8_t)(ad >> 24), (uint8_t)(ad >> 16), (uint8_t)(ad >> 8), (uint8_t)ad };
    zs.insert(zs.end(), ab, ab + 4);

    std::string png;
    const char sig[8] = { (char)0x89,'P','N','G','\r','\n',0x1a,'\n' };
    png.append(sig, 8);
    uint8_t ihdr[13];
    uint32_t W = (uint32_t)w, H = (uint32_t)h;
    ihdr[0] = (uint8_t)(W >> 24); ihdr[1] = (uint8_t)(W >> 16); ihdr[2] = (uint8_t)(W >> 8); ihdr[3] = (uint8_t)W;
    ihdr[4] = (uint8_t)(H >> 24); ihdr[5] = (uint8_t)(H >> 16); ihdr[6] = (uint8_t)(H >> 8); ihdr[7] = (uint8_t)H;
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    addChunk(png, "IHDR", ihdr, 13);
    addChunk(png, "IDAT", zs.data(), zs.size());
    addChunk(png, "IEND", nullptr, 0);

    FILE* f = nullptr;
#if defined(_WIN32)
    fopen_s(&f, path, "wb");
#else
    f = fopen(path, "wb");
#endif
    if (!f) return false;
    fwrite(png.data(), 1, png.size(), f);
    fclose(f);
    return true;
}

// pose + camera at one instant; each worker thread sets its own per shutter sample
static void setTemporalState(float t) {
    g_tod = t;
    g_sun = sunDirAt(t);
    g_sunCol = sunColAt(t);
    g_charPos = V(0.0f, terrainH(0.0f, 0.0f) + 0.02f, 0.0f);
    g_charYaw = -0.55f + 1.75f * ease2(clampf((t - 4.8f) / 3.2f, 0.0f, 1.0f)) + 0.10f * std::sin(t * 0.45f);
    g_armLift = ease2(clampf((t - 9.0f) / 2.1f, 0.0f, 1.0f)) *
                (1.0f - ease2(clampf((t - 13.1f) / 1.2f, 0.0f, 1.0f)));
    g_headTilt = 0.17f * ease2(clampf((t - 5.4f) / 2.4f, 0.0f, 1.0f)) * (0.85f + 0.15f * std::sin(t * 0.8f));
    Cam c = cameraAt(t);
    camBasis(c);
    g_camPos = c.pos;
}

// frame-statics: props, lens flare, titles. Main thread, once per frame.
static void setupFrame(int frame) {
    float t = (frame + 0.5f) / (float)FPS;
    setTemporalState(t);

    for (int i = 0; i < 14; ++i) {
        float a = hash11((float)i * 3.1f) * 2.0f * PI + (i % 3) * 1.9f;
        float r = 4.6f + std::pow(hash11((float)i * 7.7f + 2.0f), 0.65f) * 11.5f;
        g_rockX[i] = std::cos(a) * r;
        g_rockZ[i] = std::sin(a) * r;
        g_rockY[i] = terrainH(g_rockX[i], g_rockZ[i]) - 0.22f;
        g_rockS[i] = 0.38f + std::pow(hash11((float)i * 13.3f + 5.0f), 1.7f) * 2.15f;
        g_rockA[i] = hash11((float)i * 17.1f + 9.0f) * 6.28f;
    }

    float f = dot(g_fwd, g_sun);
    if (f > 0.08f) {                                   // sun screen position -> flare
        float su = dot(g_rgt, g_sun) / f, sv = dot(g_up, g_sun) / f;
        g_flareX = (su / g_hw * 0.5f + 0.5f) * (float)IMG_W;
        g_flareY = (1.0f - (sv / g_hh * 0.5f + 0.5f)) * (float)IMG_H;
        g_flareVis = smoothstep(0.08f, 0.30f, f);
    } else { g_flareX = -1e4f; g_flareVis = 0.0f; }

    buildTitles();
}

static void renderFrame(int frame, std::vector<uint8_t>& outRGB) {
    setupFrame(frame);
    outRGB.assign((size_t)IMG_W * IMG_H * 3, 0);
    std::atomic<int> nextRow(0);
    // stratified jitter over the pixel and over a 180-degree shutter window
    const float JX[4] = { -0.213f, 0.213f, -0.037f, 0.376f };
    const float JY[4] = {  0.237f, 0.113f, -0.263f, -0.137f };
    const float JT[4] = { -0.21f, -0.06f,  0.12f,  0.24f };
    const float tbase = (frame + 0.5f) / (float)FPS;
    const int rot = (frame * 3) & 3;

    unsigned nthr = std::thread::hardware_concurrency();
    nthr = clampi((int)nthr, 1, 24);

    auto worker = [&]() {
        for (;;) {
            int y = nextRow.fetch_add(1);
            if (y >= IMG_H) break;
            for (int x = 0; x < IMG_W; ++x) {
                V acc(0.0f);
                int b = (x + 2 * y + rot) & 3;
                for (int k = 0; k < 4; ++k) {
                    int j = (b + k) & 3;
                    float u = ((float)x + 0.5f + JX[j]) / (float)IMG_W * 2.0f - 1.0f;
                    float v = 1.0f - ((float)y + 0.5f + JY[j]) / (float)IMG_H * 2.0f;
                    setTemporalState(tbase + JT[j] / (float)FPS);
                    acc += renderSample(u, v);
                }
                setTemporalState(tbase);              // deterministic t for grade/titles
                V c = overlays(grade(acc * 0.25f), x, y, frame);
                size_t i = ((size_t)y * IMG_W + x) * 3;
                outRGB[i + 0] = (uint8_t)(sat(c.x) * 255.0f + 0.5f);
                outRGB[i + 1] = (uint8_t)(sat(c.y) * 255.0f + 0.5f);
                outRGB[i + 2] = (uint8_t)(sat(c.z) * 255.0f + 0.5f);
            }
        }
    };
    std::vector<std::thread> th;
    th.reserve(nthr);
    for (unsigned i = 0; i < nthr; ++i) th.emplace_back(worker);
    for (auto& w : th) w.join();
}

// ----------------------------------------------------------------- main -----
int main(int argc, char** argv) {
    crcInit();
    std::string mode = "png", outdir = "frames";
    int from = 0, to = 1;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--pipe") mode = "pipe";
        else if (a == "--png") { mode = "png"; if (i + 1 < argc && argv[i + 1][0] != '-') outdir = argv[++i]; }
        else if (a == "--from" && i + 1 < argc) from = atoi(argv[++i]);
        else if (a == "--to" && i + 1 < argc) to = atoi(argv[++i]);
    }
    from = clampi(from, 0, TOTAL_FRM - 1);
    to = clampi(to, from + 1, TOTAL_FRM);

    if (mode == "pipe") {
#if defined(_WIN32)
        _setmode(_fileno(stdout), _O_BINARY);
#endif
    } else {
        MKDIR(outdir.c_str());
    }

    double total = 0.0;
    for (int f = from; f < to; ++f) {
        std::vector<uint8_t> rgb;
        auto t0 = std::chrono::steady_clock::now();
        renderFrame(f, rgb);
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        total += dt;
        if (mode == "pipe") {
            fwrite(rgb.data(), 1, rgb.size(), stdout);
            fflush(stdout);
        } else {
            char path[512];
            snprintf(path, sizeof(path), "%s/f%04d.png", outdir.c_str(), f);
            if (!writePNG(path, rgb.data(), IMG_W, IMG_H)) { fprintf(stderr, "PNG write failed %s\n", path); return 2; }
        }
        double avg = total / (double)(f - from + 1);
        fprintf(stderr, "frame %4d/%4d  %5.2fs  avg %5.2fs  eta %6.0fs\n",
                f + 1, TOTAL_FRM, dt, avg, avg * (double)(to - f - 1));
    }
    fprintf(stderr, "done: %d frames in %.1fs\n", to - from, total);
    return 0;
}
