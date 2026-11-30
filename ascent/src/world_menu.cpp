// Ascent on the title menu: the world list's difficulty cards, and the world-creation screen's Difficulty row.
//
// The game builds the world list as one panel per world (ui.world_list_built). Each saved world's card gets:
//   - the card's edge in the difficulty's colour: the edge node gets its own copy of the panel mesh with tinted strokes;
//   - a widget of the mod's between the panel's parts and the preview, which draws a glow, a light sweep, drifting pixel
//     particles, and the pennant with its icon and the difficulty's name.
// The creation screen gets the Difficulty row, and the scene behind it takes the difficulty's look.
// When Create World has added the world, the row's choice is stored for it (the world option `difficulty`) and is reset.
#include <windows.h>

#include <d3d9.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>

#include "difficulty.hpp"
#include "kyubu.hpp"
#include "world_menu.hpp"

namespace {

kyubu::Mod* g_mod = nullptr;

// ---- the game's offsets for the card's edge (2013-07-20 build) ------------------------------------------------------
constexpr uint32_t kNodeShape = 0x34;                       // plasma::Node.shape
constexpr uint32_t kShapeType = 0x48;
constexpr uint32_t kMeshSize = 0xC34;                       // plasma::SmoothMeshShape, as its clone allocates it
constexpr int kKeyableChanged = 1, kShapeClone = 13;        // virtuals: attributesChanged(reason), clone()
// a plasma::Attribute, from its name (an MSVC std::string): its `changed` flag and its values follow at fixed distances
constexpr uint32_t kAttrNameToChanged = 0x24, kAttrNameToValues = 0x28;

using SetShapeFn = void(__attribute__((thiscall)) *)(void* node, void* shape);
using CloneFn = void*(__attribute__((thiscall)) *)(void* self);
using ChangedFn = void(__attribute__((thiscall)) *)(void* self, int reason);

SetShapeFn g_set_shape = nullptr;

template <typename T>
T at(uintptr_t base, uint32_t off) {
    return *reinterpret_cast<T*>(base + off);
}

// ---- the three difficulties' looks -------------------------------------------------------------------------------------
struct Rgb {
    float r, g, b;
};
struct Stop {
    float t;   // fraction of the gradient's radius
    float r, g, b, a;
};
struct Tier {
    const char* name;
    Rgb c;
    Rgb text;
    bool outline;
    // the glow: centre (fractions of the card), an ellipse sized to the farthest corner, its stops; its pulse (period s, low alpha)
    float gx, gy;
    Stop glow[3];
    int glow_stops;
    float pulse_period, pulse_low;
    Rgb particle[4];
    int particle_colours;
    int particles;
};
const Tier kTiers[3] = {
    {"Normal", {0.788f, 0.816f, 0.847f}, {0.114f, 0.157f, 0.200f}, false,
     0.85f, 1.00f, {{0.0f, 0.788f, 0.816f, 0.847f, 0.16f}, {0.55f, 0.788f, 0.816f, 0.847f, 0.0f}}, 2, 0.0f, 1.0f,
     {{1, 1, 1}, {0.875f, 0.902f, 0.933f}}, 2, 9},
    {"Hard", {0.933f, 0.141f, 0.188f}, {1, 1, 1}, true,
     0.80f, 1.12f, {{0.0f, 1.0f, 0.353f, 0.157f, 0.42f}, {0.40f, 0.933f, 0.141f, 0.188f, 0.14f}, {0.68f, 0.933f, 0.141f, 0.188f, 0.0f}}, 3, 2.6f, 0.8f,
     {{1.0f, 0.353f, 0.165f}, {1.0f, 0.690f, 0.180f}, {0.933f, 0.141f, 0.188f}, {1.0f, 0.827f, 0.420f}}, 4, 16},
    {"Treacherous", {0.651f, 0.298f, 0.706f}, {1, 1, 1}, true,
     0.82f, 1.08f, {{0.0f, 0.745f, 0.392f, 0.843f, 0.38f}, {0.42f, 0.471f, 0.196f, 0.627f, 0.14f}, {0.70f, 0.471f, 0.196f, 0.627f, 0.0f}}, 3, 4.2f, 0.55f,
     {{0.773f, 0.416f, 0.847f}, {0.541f, 0.247f, 0.690f}, {0.886f, 0.690f, 0.941f}}, 3, 13},
};
constexpr float kSheenAlpha = 0.12f;      // the light sweep's peak
constexpr float kSheenPeriod = 7.0f;      // seconds; it crosses in the last 30 %
constexpr float kSheenWidth = 70.0f, kSheenSkew = 0.4040f;   // px; tan(22 deg)
constexpr float kEdge = 3.0f;             // the panel's edge, px: the flair is clipped inside it
constexpr float kDesignH = 190.0f;        // the card height the particles' travel is given for: it is scaled to the real one

// 8 x 8 pixel icons
const char* const kIcons[3][8] = {
    {"........", "...##...", "..####.#", "..#####.", ".#######", ".#######", "########", "########"},   // a peak
    {"....#...", "...##...", "...###.#", "..#####.", ".######.", ".##.###.", ".##..##.", "..####.."},   // a flame
    {"..####..", ".######.", "##.##.##", "##.##.##", ".######.", "..####..", "..#.#.#.", "..#.#.#."},   // a skull
};

// ---- drawing ----------------------------------------------------------------------------------------------------------
struct Vertex {
    float x, y, z, rhw;
    DWORD colour;
};
constexpr DWORD kFvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

DWORD argb(float r, float g, float b, float a) {
    auto q = [](float x) { return static_cast<DWORD>(std::fmin(std::fmax(x, 0.0f), 1.0f) * 255.0f + 0.5f); };
    return (q(a) << 24) | (q(r) << 16) | (q(g) << 8) | q(b);
}

struct Batch {
    static constexpr int kMax = 12288;
    Vertex v[kMax];
    int n = 0;
    const float* m = nullptr;   // the engine's transform: the card's frame
    void put(float lx, float ly, DWORD c) {
        if (n >= kMax) return;
        v[n++] = {lx * m[0] + ly * m[4] + m[12], lx * m[1] + ly * m[5] + m[13], 0.0f, 1.0f, c};
    }
    void quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, DWORD c0, DWORD c1, DWORD c2, DWORD c3) {
        put(x0, y0, c0), put(x1, y1, c1), put(x3, y3, c3);
        put(x1, y1, c1), put(x2, y2, c2), put(x3, y3, c3);
    }
    void rect(float x0, float y0, float x1, float y1, DWORD top, DWORD bottom) { quad(x0, y0, x1, y0, x1, y1, x0, y1, top, top, bottom, bottom); }
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, DWORD c) { put(x0, y0, c), put(x1, y1, c), put(x2, y2, c); }
    // a radial gradient: rings between the stops, the last one fully transparent, so it never ends in an edge
    void ellipse(float cx, float cy, float rx, float ry, const Stop* s, int count, float alpha) {
        constexpr int kSegments = 64;
        for (int k = 0; k < kSegments; ++k) {
            const float a0 = 6.2831853f * k / kSegments, a1 = 6.2831853f * (k + 1) / kSegments;
            const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
            for (int i = 0; i + 1 < count; ++i) {
                const Stop &in = s[i], &out = s[i + 1];
                const DWORD ci = argb(in.r, in.g, in.b, in.a * alpha), co = argb(out.r, out.g, out.b, out.a * alpha);
                const float ri = in.t, ro = out.t;
                if (ri <= 0.0f) {
                    tri(cx, cy, cx + c1 * rx * ro, cy + s1 * ry * ro, cx + c0 * rx * ro, cy + s0 * ry * ro, ci);
                    // the fan's outer vertices take the outer colour
                    v[n - 2].colour = co, v[n - 1].colour = co;
                } else {
                    quad(cx + c0 * rx * ri, cy + s0 * ry * ri, cx + c1 * rx * ri, cy + s1 * ry * ri, cx + c1 * rx * ro, cy + s1 * ry * ro,
                         cx + c0 * rx * ro, cy + s0 * ry * ro, ci, ci, co, co);
                }
            }
        }
    }
};
Batch g_batch;

// The device state this draw changes; put back after it, so the game's own drawing that follows is as it would be.
struct SavedState {
    static constexpr D3DRENDERSTATETYPE kRs[14] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_CULLMODE,
                                                   D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP,
                                                   D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_STENCILENABLE,
                                                   D3DRS_FOGENABLE, D3DRS_COLORWRITEENABLE, D3DRS_MULTISAMPLEANTIALIAS};
    static constexpr D3DTEXTURESTAGESTATETYPE kTs[4] = {D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1};
    IDirect3DDevice9* d;
    DWORD rs[14];
    DWORD ts[5];
    RECT scissor;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    IDirect3DVertexDeclaration9* decl = nullptr;
    DWORD fvf = 0;
    explicit SavedState(IDirect3DDevice9* dev) : d(dev) {
        for (int i = 0; i < 14; ++i) d->GetRenderState(kRs[i], &rs[i]);
        for (int i = 0; i < 4; ++i) d->GetTextureStageState(0, kTs[i], &ts[i]);
        d->GetTextureStageState(1, D3DTSS_COLOROP, &ts[4]);
        d->GetScissorRect(&scissor);
        d->GetVertexShader(&vs);
        d->GetPixelShader(&ps);
        d->GetVertexDeclaration(&decl);
        d->GetFVF(&fvf);
    }
    bool scissor_on() const { return rs[9] != FALSE; }
    ~SavedState() {
        for (int i = 0; i < 14; ++i) d->SetRenderState(kRs[i], rs[i]);
        for (int i = 0; i < 4; ++i) d->SetTextureStageState(0, kTs[i], ts[i]);
        d->SetTextureStageState(1, D3DTSS_COLOROP, ts[4]);
        d->SetScissorRect(&scissor);
        d->SetVertexShader(vs);
        d->SetPixelShader(ps);
        if (decl) d->SetVertexDeclaration(decl);
        else d->SetFVF(fvf);
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (decl) decl->Release();
    }
};
constexpr D3DRENDERSTATETYPE SavedState::kRs[14];
constexpr D3DTEXTURESTAGESTATETYPE SavedState::kTs[4];

// mulberry32: a stable layout per world
struct Rng {
    uint32_t a;
    float operator()() {
        a += 0x6D2B79F5u;
        uint32_t t = a;
        t = (t ^ (t >> 15)) * (t | 1u);
        t ^= t + (t ^ (t >> 7)) * (t | 61u);
        return static_cast<float>(t ^ (t >> 14)) / 4294967296.0f;
    }
};

// n steps inside one keyframe interval, each taken at its end
float stepped(float u, int n) { return std::floor(u * n) / n; }
// keyframes of one property: value at phase p, each interval eased by steps(n)
float keyed(const float* at_t, const float* val, int count, float p, int steps) {
    for (int i = 0; i + 1 < count; ++i)
        if (p <= at_t[i + 1]) {
            const float u = stepped((p - at_t[i]) / (at_t[i + 1] - at_t[i]), steps);
            return val[i] + (val[i + 1] - val[i]) * u;
        }
    return val[count - 1];
}
float ease_in_out(float u) { return u * u * (3.0f - 2.0f * u); }

void build_flair(Batch& b, const Tier& tier, int ti, int32_t seed, float w, float h, float t) {
    const Rgb c = tier.c;
    Rng rng{static_cast<uint32_t>(seed)};
    const float sheen_delay = rng() * kSheenPeriod;

    // the glow: an ellipse centred below the card's lower right, sized to reach the farthest corner
    {
        const float cx = tier.gx * w, cy = tier.gy * h;
        const float rx = std::max(cx, w - cx) * 1.41421356f, ry = std::max(cy, h - cy) * 1.41421356f;
        float alpha = 1.0f;
        if (tier.pulse_period > 0.0f) {
            const float p = std::fmod(t / tier.pulse_period, 1.0f);
            const float u = ease_in_out(p < 0.5f ? p * 2.0f : 2.0f - p * 2.0f);
            alpha = tier.pulse_low + (1.0f - tier.pulse_low) * u;
        }
        b.ellipse(cx, cy, rx, ry, tier.glow, tier.glow_stops, alpha);
    }
    // the plate behind the thumbnail (the model's centre is 100, 110 in the card)
    {
        const Stop plate[2] = {{0.0f, c.r, c.g, c.b, 0.34f}, {0.65f, c.r, c.g, c.b, 0.0f}};
        b.ellipse(100.0f, 122.0f, 160.0f, 153.0f, plate, 2, 1.0f);
    }
    // the light sweep: still for 70 % of the period, then across the card (ease-in-out), skewed 22 degrees
    {
        const float p = std::fmod(t / kSheenPeriod + sheen_delay / kSheenPeriod, 1.0f);
        if (p > 0.7f) {
            const float u = ease_in_out((p - 0.7f) / 0.3f);
            const float left = -120.0f + (w * 1.125f + 120.0f) * u;
            const float y0 = -0.2f * h, y1 = 1.2f * h, yc = 0.5f * h;
            const float top = -kSheenSkew * (y0 - yc), bottom = -kSheenSkew * (y1 - yc);   // skewX(-22deg) about the centre
            const DWORD clear = argb(1, 1, 1, 0), lit = argb(1, 1, 1, kSheenAlpha);
            const float xm = left + kSheenWidth * 0.5f, xr = left + kSheenWidth;
            b.quad(left + top, y0, xm + top, y0, xm + bottom, y1, left + bottom, y1, clear, lit, lit, clear);
            b.quad(xm + top, y0, xr + top, y0, xr + bottom, y1, xm + bottom, y1, lit, clear, clear, lit);
        }
    }
    // particles: embers rise (Hard), motes drift (Treacherous), twinkles (Normal), on stepped keyframes
    const float rise = h / kDesignH;
    for (int i = 0; i < tier.particles; ++i) {
        const float x = std::round(w * 0.42f + rng() * w * 0.56f);
        const Rgb pc = tier.particle[static_cast<int>(rng() * tier.particle_colours) % tier.particle_colours];
        const float d = ti == 2 ? 4.5f + rng() * 3.0f : ti == 1 ? 1.8f + rng() * 1.8f : 2.5f + rng() * 3.0f;
        const float delay = rng() * 8.0f;
        const float s = ti == 0 ? 2.0f + std::floor(rng() * 2.0f) : 2.0f + std::floor(rng() * 3.0f);
        const float dx = std::round((rng() - 0.5f) * (ti == 2 ? 46.0f : 26.0f));
        const float top = ti == 0 ? std::round(10.0f + rng() * 160.0f) * rise : 0.0f;
        const float p = std::fmod((t + delay) / d, 1.0f);
        float px = x, py, a;
        if (ti == 1) {   // ember: steps(14)
            const float tt[2] = {0, 1}, ox[2] = {0, dx}, oy[2] = {0, -170.0f * rise};
            const float at_o[4] = {0, 0.12f, 0.70f, 1}, op[4] = {0, 0.95f, 0.7f, 0};
            px += keyed(tt, ox, 2, p, 14);
            py = h + 6.0f - s + keyed(tt, oy, 2, p, 14);
            a = keyed(at_o, op, 4, p, 14);
        } else if (ti == 2) {   // mote: steps(18)
            const float tt[3] = {0, 0.5f, 1}, ox[3] = {0, dx, -0.6f * dx}, oy[3] = {0, -80.0f * rise, -172.0f * rise};
            const float at_o[4] = {0, 0.15f, 0.85f, 1}, op[4] = {0, 0.9f, 0.5f, 0};
            px += keyed(tt, ox, 3, p, 18);
            py = h + 6.0f - s + keyed(tt, oy, 3, p, 18);
            a = keyed(at_o, op, 4, p, 18);
        } else {   // twinkle: steps(4)
            const float at_o[4] = {0, 0.45f, 0.55f, 1}, op[4] = {0, 0.9f, 0.9f, 0};
            py = top;
            a = keyed(at_o, op, 4, p, 4);
        }
        if (a <= 0.0f) continue;
        if (ti == 2) {   // the mote's glow, 6 px around it
            const DWORD halo = argb(pc.r, pc.g, pc.b, a * 0.22f), outer = argb(pc.r, pc.g, pc.b, a * 0.08f);
            b.rect(px - 6.0f, py - 6.0f, px + s + 6.0f, py + s + 6.0f, outer, outer);
            b.rect(px - 3.0f, py - 3.0f, px + s + 3.0f, py + s + 3.0f, halo, halo);
        }
        const DWORD col = argb(pc.r, pc.g, pc.b, a);
        b.rect(px, py, px + s, py + s, col, col);
    }
}

// The pennant: 112 wide, 94 tall with an 85 % notch, hanging from the card's top 66 px from its right edge; a top
// highlight (white 0.26 fading out by 45 %) and the pixel icon with its shadow.
void build_pennant(Batch& b, const Tier& tier, int ti, float w, float& label_x) {
    const Rgb c = tier.c;
    const float x1 = w - 66.0f, x0 = x1 - 112.0f, xm = (x0 + x1) * 0.5f, h = 94.0f, notch = h * 0.85f, hi = h * 0.45f;
    const DWORD top = argb(c.r + (1 - c.r) * 0.26f, c.g + (1 - c.g) * 0.26f, c.b + (1 - c.b) * 0.26f, 1), base = argb(c.r, c.g, c.b, 1);
    b.rect(x0, 0, x1, hi, top, base);
    b.rect(x0, hi, x1, notch, base, base);
    b.tri(x0, notch, xm, notch, x0, h, base);
    b.tri(xm, notch, x1, notch, x1, h, base);
    const float cell = 3.5f, ix = xm - 4 * cell, iy = 14.0f;
    for (int pass = 0; pass < 2; ++pass) {
        const DWORD ic = pass == 0 ? (ti == 0 ? argb(1, 1, 1, 0.55f) : argb(0, 0, 0, 0.5f)) : argb(tier.text.r, tier.text.g, tier.text.b, 1);
        const float off = pass == 0 ? (ti == 0 ? 1.0f : 2.0f) : 0.0f;
        for (int yy = 0; yy < 8; ++yy)
            for (int xx = 0; xx < 8; ++xx)
                if (kIcons[ti][yy][xx] == '#')
                    b.rect(ix + xx * cell + off, iy + yy * cell + off, ix + (xx + 1) * cell + off, iy + (yy + 1) * cell + off, ic, ic);
    }
    label_x = xm;
}

RECT clip_rect(const float* m, float x0, float y0, float x1, float y1, const SavedState& s) {
    RECT r{static_cast<LONG>(std::ceil(x0 * m[0] + m[12])), static_cast<LONG>(std::ceil(y0 * m[5] + m[13])),
           static_cast<LONG>(std::floor(x1 * m[0] + m[12])), static_cast<LONG>(std::floor(y1 * m[5] + m[13]))};
    if (s.scissor_on()) {   // inside whatever the engine already clips to
        r.left = std::max(r.left, s.scissor.left), r.top = std::max(r.top, s.scissor.top);
        r.right = std::min(r.right, s.scissor.right), r.bottom = std::min(r.bottom, s.scissor.bottom);
    }
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    return r;
}

void submit(IDirect3DDevice9* d, Batch& b, const RECT& clip) {
    if (b.n < 3) return;
    d->SetScissorRect(&clip);
    d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(b.n / 3), b.v, sizeof(Vertex));
    b.n = 0;
}

// ---- the interface ----------------------------------------------------------------------------------------------------
bool game_node(const char* key, KyubuUiNode& out) {
    out = {};
    out.size = sizeof out;
    return g_mod->api()->ui_node_game(g_mod->handle(), key, &out) == KY_OK;
}

bool child_node(uintptr_t node, uint32_t index, KyubuUiNode& out) {
    out = {};
    out.size = sizeof out;
    return g_mod->api()->ui_node_child(g_mod->handle(), node, index, &out) == KY_OK;
}

// The first node of that name under `node`, depth first; 0 when there is none.
uintptr_t find_under(uintptr_t node, const char* name, int depth = 0) {
    KyubuUiNode c;
    for (uint32_t i = 0; depth < 8 && child_node(node, i, c); ++i) {
        if (std::strcmp(c.name, name) == 0) return c.node;
        if (const uintptr_t found = find_under(c.node, name, depth + 1)) return found;
    }
    return 0;
}

bool transform_of(uintptr_t node, KyubuUiTransform& out) {
    out = {};
    out.size = sizeof out;
    return g_mod->api()->ui_node_transform_get(g_mod->handle(), node, &out) == KY_OK;
}

// A widget's top-left corner and, when w is above 0, its size, in its parent widget's frame.
void place_widget(uintptr_t node, float x, float y, float w = 0.0f, float h = 0.0f) {
    KyubuUiTransform t{};
    t.size = sizeof t;
    t.fields = w > 0.0f ? KY_UI_CORNER | KY_UI_SIZE : KY_UI_CORNER;
    t.left = x;
    t.top = y;
    t.width = w;
    t.height = h;
    g_mod->api()->ui_node_transform_set(g_mod->handle(), node, &t);
}

// A node's anchor, written only when it differs.
void place_anchor(const char* key, float x, float y) {
    KyubuUiNode n;
    KyubuUiTransform t;
    if (!game_node(key, n) || !transform_of(n.node, t) || (t.x == x && t.y == y)) return;
    t.fields = KY_UI_ANCHOR;
    t.x = x;
    t.y = y;
    g_mod->api()->ui_node_transform_set(g_mod->handle(), n.node, &t);
}

uint32_t rgba(const Rgb& c) {
    auto q = [](float x) { return static_cast<uint32_t>(std::fmin(std::fmax(x, 0.0f), 1.0f) * 255.0f + 0.5f); };
    return (q(c.r) << 24) | (q(c.g) << 16) | (q(c.b) << 8) | 0xFFu;
}

// A line in the game's font, in window pixels.
void text(const char* line, float x, float y, float size, float outline, uint32_t flags, const Rgb& colour) {
    KyubuUiText t{};
    t.size = sizeof t;
    t.flags = flags;
    t.text = line;
    t.x = x;
    t.y = y;
    t.text_size = size;
    t.outline = outline;
    t.rgba = rgba(colour);
    g_mod->api()->ui_text_draw(g_mod->handle(), &t);
}

// ---- the card's widget ------------------------------------------------------------------------------------------------
struct Flair {
    int tier;        // the world's stored difficulty
    uint32_t seed;   // the layout of its particles, stable per world
    float w, h;      // the card's size
};
std::deque<Flair> g_flairs;   // the widgets' data, until the next list is built (which frees the cards and their widgets)
uint32_t g_built = 0, g_list_builds = 0;

// Drawn with the card's frame as the transform: 0, 0 is the card's top left corner.
void KYUBU_CALL flair_draw(const KyubuUiDraw* d, void* user) {
    if (!d->device || !user) return;
    const Flair& f = *static_cast<const Flair*>(user);
    static bool first = true;
    if (first) {
        first = false;
        g_mod->info("ascent: first card drawn");
    }
    const int ti = f.tier;
    const Tier& tier = kTiers[ti];
    const float t = static_cast<float>(GetTickCount() % 3600000u) * 0.001f;
    float m[16] = {};
    m[0] = d->transform[0], m[1] = d->transform[1];
    m[4] = d->transform[2], m[5] = d->transform[3];
    m[12] = d->transform[4], m[13] = d->transform[5];

    IDirect3DDevice9* device = static_cast<IDirect3DDevice9*>(d->device);
    Batch& b = g_batch;
    b.n = 0;
    b.m = m;
    float label_x = 0.0f;
    {
        SavedState saved(device);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        device->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, FALSE);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetFVF(kFvf);
        // the flair, clipped inside the edge; then the pennant, which hangs over the top edge, clipped to the card
        build_flair(b, tier, ti, static_cast<int32_t>(f.seed), f.w, f.h, t);
        submit(device, b, clip_rect(b.m, kEdge, kEdge, f.w - kEdge, f.h - kEdge, saved));
        build_pennant(b, tier, ti, f.w, label_x);
        submit(device, b, clip_rect(b.m, 0, 0, f.w, f.h, saved));
    }
    // the tier name on the pennant (11 units high, its baseline 62 down), with the game's font
    const float scale = std::sqrt(std::fabs(m[0] * m[5] - m[1] * m[4]));
    const float x = label_x * m[0] + 62.0f * m[4] + m[12], y = label_x * m[1] + 62.0f * m[5] + m[13];
    text(tier.name, x, y, 11.0f * scale, tier.outline ? 3.0f * scale : 0.0f, KY_UI_CENTRE_X, tier.text);
}

// ---- the world's difficulty -------------------------------------------------------------------------------------------
// The value stored for a world by name: Normal when it stores none.
ascent::Difficulty stored_difficulty(const char* world) {
    char value[16] = {};
    if (g_mod->api()->world_option_read(g_mod->handle(), world, "ascent", "difficulty", value, sizeof value) != KY_OK)
        return ascent::Difficulty::Normal;
    return ascent::parse_difficulty(value);
}

// ---- building ---------------------------------------------------------------------------------------------------------
// The card's edge. The card is two meshes: its own (106 px in the template) is the black outline, and its child `Shape` (100 px)
// is the panel: a dark fill with a light stroke, the edge that shows. The child shares its mesh with the template and every other
// panel, so it gets its own copy first (the way updateWorldList gives the card its own Display), whose stroke colours are then
// multiplied by the tier's: the game draws its own stepped edge, symmetric, in the tier's colour, and the fill stays as it is.
uintptr_t find_attribute(uintptr_t object, uint32_t size, const char* name) {
    const size_t len = std::strlen(name);   // < 16: the string is inline
    for (uint32_t off = 4; off + 0x18 <= size; off += 4)
        if (at<uint32_t>(object, off + 0x10) == len && at<uint32_t>(object, off + 0x14) < 16 &&
            std::memcmp(reinterpret_cast<const void*>(object + off), name, len) == 0)
            return object + off;
    return 0;
}
void tint_edge(uintptr_t card, const Tier& tier) {
    if (!g_set_shape) return;
    uintptr_t node = 0;
    KyubuUiNode c;
    for (uint32_t i = 0; !node && child_node(card, i, c); ++i)
        if (std::strcmp(c.name, "Shape") == 0) node = c.node;
    const uintptr_t shape = node ? at<uintptr_t>(node, kNodeShape) : 0;
    if (!shape || at<int32_t>(shape, kShapeType) != 2) return;
    void** vtable = at<void**>(shape, 0);
    void* copy = reinterpret_cast<CloneFn>(vtable[kShapeClone])(reinterpret_cast<void*>(shape));
    if (!copy) return;
    g_set_shape(reinterpret_cast<void*>(node), copy);   // the template's mesh keeps its other nodes; the copy is freed with the card
    const uintptr_t name = find_attribute(reinterpret_cast<uintptr_t>(copy), kMeshSize, "strokeColors");
    if (!name) return;
    // the values: one array of RGBA per key (std::vector<std::vector<float[4]>*>)
    const uintptr_t* keys = reinterpret_cast<const uintptr_t*>(name + kAttrNameToValues);   // begin, end
    for (const uintptr_t* k = reinterpret_cast<const uintptr_t*>(keys[0]); k && k != reinterpret_cast<const uintptr_t*>(keys[1]); ++k) {
        float* const* arr = reinterpret_cast<float* const*>(*k);   // the key's std::vector: begin, end
        if (!arr) continue;
        for (float* col = arr[0]; col && col + 4 <= arr[1]; col += 4) col[0] *= tier.c.r, col[1] *= tier.c.g, col[2] *= tier.c.b;
    }
    *reinterpret_cast<uint8_t*>(name + kAttrNameToChanged) = 1;
    reinterpret_cast<ChangedFn>(at<void**>(reinterpret_cast<uintptr_t>(copy), 0)[kKeyableChanged])(copy, 1);   // ATTRIBUTES_CHANGED_ALL
}

void decorate(uintptr_t card, const char* world) {
    const KyubuApi* api = g_mod->api();
    KyubuUiNode info{}, preview;
    info.size = sizeof info;
    if (api->ui_node_get(g_mod->handle(), card, &info) != KY_OK || !info.children) return;
    // updateWorldList appends the card's preview (the model, name, explored area and seed) last
    if (!child_node(card, info.children - 1, preview)) return;
    float w = 600.0f, h = 220.0f;
    KyubuUiTransform t;
    if (transform_of(card, t) && (t.fields & KY_UI_SIZE)) w = t.width, h = t.height;
    uint32_t seed = 2166136261u;   // FNV-1a of the name
    for (const char* p = world; *p; ++p) seed = (seed ^ static_cast<uint8_t>(*p)) * 16777619u;
    const int tier = static_cast<int>(stored_difficulty(world));
    g_flairs.push_back({tier, seed, w, h});
    uintptr_t node = 0;
    KyubuId id = 0;
    if (api->ui_widget_create(g_mod->handle(), card, &flair_draw, &g_flairs.back(), &node, &id) != KY_OK) return;
    place_widget(node, 0.0f, 0.0f, w, h);
    // the preview goes back to the end, so the flair is drawn after the panel and before the thumbnail and the text
    api->ui_node_set_parent(g_mod->handle(), preview.node, card);
    ++g_built;
    tint_edge(card, kTiers[tier]);
}

void world_list_built(KyubuEvent& ev) {
    const KyubuWorldListData* list = kyubu::Mod::data<KyubuWorldListData>(ev);
    if (!list) return;
    ++g_list_builds;
    g_flairs.clear();
    const uint32_t before = g_built;
    for (uint32_t i = 0; i < list->count; ++i)
        if (list->cards[i].node && list->cards[i].world) decorate(list->cards[i].node, list->cards[i].world);   // not "New world"
    g_mod->info("ascent: world list built (%u), %u cards decorated", static_cast<unsigned>(g_list_builds),
                static_cast<unsigned>(g_built - before));
}

// ---- the difficulty row on the world-creation screen ------------------------------------------------------------------
// Under the Name field: a "Difficulty" caption, the options screen's arrow buttons (clones of `leftbutton` and `rightbutton`
// found under options_panel) and the tier's name between them, drawn by a widget of ours under the screen. Seed and Name move up
// to make room, and the whole block sits 40 px higher than the game's. The scene behind the screen takes the tier's look: the sky
// colours, the front and back light and the fog are blended toward the tier's palette over 0.8 s (Normal keeps the game's own),
// and for Treacherous the frame is drawn at 05:25 (the game's daylight 0.49: its own stars show). Only the menu's look changes; the
// worlds are generated as in the base game.
constexpr float kBlockLift = 40.0f;                         // the whole block (Seed, Name, Difficulty) above the game's place
constexpr float kRowLift = 56.0f;                           // Seed and Name go up one row more (the game puts them at H-100, H-50)
constexpr float kArrowW = 19.0f, kFaceW = 170.0f, kGap = 4.0f;           // the face fits "Treacherous" at 16
constexpr float kCaptionDy = 12.0f, kArrowDy = 26.0f, kFaceDy = 36.5f;   // below the row's top (H-50-kBlockLift)
constexpr float kCaptionSize = 16.0f, kFaceSize = 16.0f;
constexpr DWORD kLookBlendMs = 800;
constexpr int32_t kNightTime = 19500000;                    // 05:25: daylight 0.49, just under the 0.5 where the stars show

struct Look {
    Rgb sky[3];   // the sky's body, its top, the horizon
    Rgb front, back;   // the lights (the game's by day: front 1.1 1.1 0.9, back 0.5 0.6 0.8)
    Rgb fog;
};
// Normal is the game's own look; Hard a late afternoon in dust; Treacherous a blood-red night, lit red but not dark
const Look kLooks[3] = {
    {{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}},
    {{{0.85f, 0.50f, 0.35f}, {0.30f, 0.22f, 0.55f}, {1.00f, 0.58f, 0.28f}}, {1.01f, 0.81f, 0.50f}, {0.46f, 0.44f, 0.44f}, {0.95f, 0.62f, 0.40f}},
    {{{0.55f, 0.08f, 0.06f}, {0.20f, 0.02f, 0.04f}, {0.85f, 0.25f, 0.12f}}, {1.15f, 0.62f, 0.50f}, {0.80f, 0.28f, 0.26f}, {0.50f, 0.12f, 0.09f}},
};
const Rgb kFaceColours[3] = {{0.95f, 0.95f, 0.95f}, {0.933f, 0.141f, 0.188f}, {0.75f, 0.40f, 0.82f}};

int g_tier = 0;                                  // the tier picked on the screen (kept while the game runs)
float g_weight[3] = {1, 0, 0};                   // the look now: how much of each tier's palette
float g_weight_from[3] = {1, 0, 0};
int g_look_target = 0;
DWORD g_look_start = 0;
uintptr_t g_arrow[2] = {0, 0};                   // our clones: left, right
bool g_row_made = false, g_row_failed = false, g_was_shown = false;

// the look moves toward a tier over kLookBlendMs, from wherever it is
void set_look_target(int tier) {
    if (tier == g_look_target) return;
    std::memcpy(g_weight_from, g_weight, sizeof g_weight);
    g_look_target = tier;
    g_look_start = GetTickCount();
}
void step_look() {
    float u = static_cast<float>(GetTickCount() - g_look_start) / static_cast<float>(kLookBlendMs);
    u = u >= 1.0f ? 1.0f : ease_in_out(u);
    for (int i = 0; i < 3; ++i) g_weight[i] = g_weight_from[i] + ((i == g_look_target ? 1.0f : 0.0f) - g_weight_from[i]) * u;
}

// cube::World::lighting (its one caller is the draw) gives the sky colours and the fog and leaves the two lights for its caller
// to draw with: all are blended here, after it. The night of Treacherous is World.time set round the whole of
// cube::GameController::render. render.lighting has no lights, and its time_ms reaches only the rest of the frame.
using LightingFn = void(__attribute__((thiscall)) *)(void* world, const void* position, float* sky0, float* sky1, float* sky2,
                                                     float* front, float* back, float* fog);
using RenderFn = void(__attribute__((thiscall)) *)(void* gc);
constexpr uint32_t kGcWorld = 0x2E4, kWorldTime = 0x80015C; // cube::GameController.world (embedded), cube::World.time (ms)
LightingFn g_lighting_next = nullptr;
RenderFn g_render_next = nullptr;

void __attribute__((thiscall)) lighting_hook(void* world, const void* position, float* sky0, float* sky1, float* sky2, float* front,
                                             float* back, float* fog) {
    g_lighting_next(world, position, sky0, sky1, sky2, front, back, fog);
    const float keep = g_weight[0];
    if (keep >= 0.999f) return;
    float* sky[3] = {sky0, sky1, sky2};
    for (int s = 0; s < 3; ++s) {
        float* c = sky[s];
        const Rgb a = kLooks[1].sky[s], b = kLooks[2].sky[s];
        c[0] = c[0] * keep + a.r * g_weight[1] + b.r * g_weight[2];
        c[1] = c[1] * keep + a.g * g_weight[1] + b.g * g_weight[2];
        c[2] = c[2] * keep + a.b * g_weight[1] + b.b * g_weight[2];
    }
    auto blend = [&](float* c, Rgb Look::*field) {
        const Rgb a = kLooks[1].*field, b = kLooks[2].*field;
        c[0] = c[0] * keep + a.r * g_weight[1] + b.r * g_weight[2];
        c[1] = c[1] * keep + a.g * g_weight[1] + b.g * g_weight[2];
        c[2] = c[2] * keep + a.b * g_weight[1] + b.b * g_weight[2];
    };
    blend(front, &Look::front);
    blend(back, &Look::back);
    blend(fog, &Look::fog);
}

// the frame is drawn at night while the look is mostly Treacherous: the game's own stars; the world's time is put back after
void __attribute__((thiscall)) render_hook(void* gc) {
    if (g_weight[2] <= 0.5f) return g_render_next(gc);
    int32_t* time = reinterpret_cast<int32_t*>(reinterpret_cast<uintptr_t>(gc) + kGcWorld + kWorldTime);
    const int32_t saved = *time;
    *time = kNightTime;
    g_render_next(gc);
    *time = saved;
}

// the label's draw: the caption and the tier's name
void KYUBU_CALL label_draw(const KyubuUiDraw* d, void*) {
    const float cx = static_cast<float>(d->screen_width / 2);
    const float top = static_cast<float>(d->screen_height) - 50.0f - kBlockLift;
    constexpr uint32_t kCentred = KY_UI_CENTRE_X | KY_UI_CENTRE_Y;
    text("Difficulty", cx, top + kCaptionDy, kCaptionSize, 3.0f, kCentred, {1, 1, 1});
    text(kTiers[g_tier].name, cx, top + kFaceDy, kFaceSize, 3.0f, kCentred, kFaceColours[g_tier]);
}

void KYUBU_CALL arrow_clicked(uintptr_t, void* user) {
    g_tier = (g_tier + (user ? 1 : -1) + 3) % 3;
    set_look_target(g_tier);
}

void make_row(uintptr_t screen) {
    KyubuUiNode options;
    if (!game_node("options_panel", options)) return;   // not made yet
    const char* names[2] = {"leftbutton", "rightbutton"};
    uintptr_t templ[2];
    for (int i = 0; i < 2; ++i) {
        templ[i] = find_under(options.node, names[i]);
        if (!templ[i]) {
            g_row_failed = true;
            g_mod->warn("ascent: no %s under options_panel: no difficulty row", names[i]);
            return;
        }
    }
    const KyubuApi* api = g_mod->api();
    uintptr_t label = 0;
    KyubuId id = 0;
    if (api->ui_widget_create(g_mod->handle(), screen, &label_draw, nullptr, &label, &id) != KY_OK) {
        g_row_failed = true;
        return;
    }
    int connections = 0;
    for (int i = 0; i < 2; ++i) {
        if (api->ui_node_clone(g_mod->handle(), templ[i], screen, &g_arrow[i]) != KY_OK) continue;
        api->ui_node_set_visible(g_mod->handle(), g_arrow[i], 1);
        if (api->ui_node_on_click(g_mod->handle(), g_arrow[i], &arrow_clicked, reinterpret_cast<void*>(static_cast<uintptr_t>(i)), &id) == KY_OK)
            ++connections;
    }
    g_row_made = true;
    g_mod->info("ascent: difficulty row made (%d connections)", connections);
}

void create_frame() {
    KyubuUiNode screen;
    if (!game_node("world_create", screen)) return;
    if (!g_row_made && !g_row_failed) make_row(screen.node);
    const bool shown = (screen.flags & KY_UI_NODE_VISIBLE) != 0;
    if (shown != g_was_shown) set_look_target(shown ? g_tier : 0);   // the look follows the screen; the pick is kept
    g_was_shown = shown;
    step_look();
    KyubuRenderData render{};
    if (!shown || !g_row_made || g_mod->api()->render_get(g_mod->handle(), &render) != KY_OK) return;
    const float h = static_cast<float>(render.height);
    const float cx = static_cast<float>(render.width / 2);
    place_anchor("world_seed", cx, h - 100.0f - kRowLift - kBlockLift);
    place_anchor("world_name", cx, h - 50.0f - kRowLift - kBlockLift);
    const float y = h - 50.0f - kBlockLift + kArrowDy;
    const float xs[2] = {cx - kFaceW * 0.5f - kGap - kArrowW, cx + kFaceW * 0.5f + kGap};
    for (int i = 0; i < 2; ++i)
        if (g_arrow[i]) place_widget(g_arrow[i], xs[i], y);
}

// ---- the new world's difficulty ----------------------------------------------------------------------------------------
// lifecycle.world_created: the world has no save yet, so what is stored here is what it starts with.
void world_created(KyubuEvent& ev) {
    const KyubuWorldData* w = kyubu::Mod::data<KyubuWorldData>(ev);
    if (!w || !w->world) return;
    const char* difficulty = ascent::difficulty_name(static_cast<ascent::Difficulty>(g_tier));
    const KyubuResult r = g_mod->api()->world_option_store(g_mod->handle(), w->world, "ascent", "difficulty", difficulty);
    if (r != KY_OK)
        g_mod->warn("ascent: could not store the difficulty of the new world %s (result %d)", w->world, static_cast<int>(r));
    else
        g_mod->info("ascent: new world %s stored: difficulty %s", w->world, difficulty);
    g_tier = 0;   // the next world starts from Normal
}

// ---- the game's Delete World bug -------------------------------------------------------------------------------------
// After removing a world, the game writes every remaining one to worlds.db, but passes selected_world as the entry's key
// where the loop's index belongs: one entry takes the last world and the rest stay where they were. The file's order then
// differs from the list's, and the next save of a played world overwrites another one's entry (one world listed twice,
// the other gone). The instruction `push [edi + selected_world]` becomes `push esi`, the loop's index, and five nops.
void fix_world_delete(kyubu::Mod& m) {
    const uintptr_t site = m.symbol("ascent:world_delete_key_site");
    const uint8_t push_index[6] = {0x56, 0x90, 0x90, 0x90, 0x90, 0x90};
    KyubuId id = 0;
    if (!site || m.api()->patch_bytes(m.handle(), site, push_index, sizeof push_index, &id) != KY_OK)
        m.warn("ascent: could not fix Delete World: after deleting a world, the list can lose one and show another twice");
    else
        m.info("ascent: Delete World saves the remaining worlds in their own order");
}

}  // namespace

namespace ascent_menu {

void install(kyubu::Mod& m) {
    g_mod = &m;
    fix_world_delete(m);   // first: it needs nothing else of the menu's
    g_set_shape = reinterpret_cast<SetShapeFn>(m.symbol("plasma::Node::setShape"));
    // the first list is built before the game is ready, so the subscription is made here
    if (!m.on("ui.world_list_built", &world_list_built)) m.warn("ascent: no ui.world_list_built event: the cards stay vanilla");
    // the creation screen: without the choice being stored at creation it would be lost, so the screen stays vanilla then
    if (!m.on("lifecycle.world_created", &world_created)) {
        m.warn("ascent: no world creation event: the creation screen stays vanilla");
        return;
    }
    KyubuId id = 0;
    if (m.api()->hook_symbol(m.handle(), "cube::World::lighting", reinterpret_cast<void*>(&lighting_hook), 0,
                             reinterpret_cast<void**>(&g_lighting_next), &id) != KY_OK || !g_lighting_next) {
        m.warn("ascent: could not hook cube::World::lighting: no difficulty row");
        return;
    }
    if (m.api()->hook_symbol(m.handle(), "cube::GameController::render", reinterpret_cast<void*>(&render_hook), 0,
                             reinterpret_cast<void**>(&g_render_next), &id) != KY_OK || !g_render_next) {
        g_render_next = nullptr;
        m.warn("ascent: could not hook cube::GameController::render: Treacherous shows no stars");
    }
    m.on("frame.begin", [](KyubuEvent&) { create_frame(); });
}

}  // namespace ascent_menu
