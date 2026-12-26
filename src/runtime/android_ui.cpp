#include "runtime/android_ui.h"

#if defined(__ANDROID__)
#include "launcher/disc.h"
#include "net/coopnet.h"
#include "runtime/android_bridge.h"
#include "runtime/coop.h"
#include "runtime/runtime.h"

#include <aurora/aurora.h>
#include <dolphin/gx.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include "window.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

extern "C" ImTextureID aurora_imgui_add_texture(uint32_t width, uint32_t height, const void* rgba8);

namespace rt::android_ui {

namespace {

struct LabelImage {
    const char* id;
    int w, h;
    const unsigned char* rle;
    unsigned size;
};
#include "launcher/labels.inc"

constexpr float kW = 1280.f, kH = 720.f;

struct Rect {
    float x, y, w, h;
};

struct Color {
    float r, g, b, a;
};

ImU32 colU32(Color c) {
    return IM_COL32(int(std::clamp(c.r, 0.f, 1.f) * 255.f + 0.5f),
                    int(std::clamp(c.g, 0.f, 1.f) * 255.f + 0.5f),
                    int(std::clamp(c.b, 0.f, 1.f) * 255.f + 0.5f),
                    int(std::clamp(c.a, 0.f, 1.f) * 255.f + 0.5f));
}

struct Tex {
    ImTextureID id = 0;
    float w = 0, h = 0;
    explicit operator bool() const { return id != 0; }
};

Tex makeTex(const launcher::Image& img) {
    Tex out;
    if (img.w <= 0 || img.h <= 0 || img.rgba.empty()) return out;
    out.id = aurora_imgui_add_texture(uint32_t(img.w), uint32_t(img.h), img.rgba.data());
    out.w = float(img.w);
    out.h = float(img.h);
    return out;
}

// Viewport mapping from 1280x720 layout space to actual display pixels.
struct Xform {
    float dispW = 1280.f, dispH = 720.f;
    float scale = 1.f, ox = 0.f, oy = 0.f;

    static Xform current() {
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        Xform xf;
        xf.dispW = ds.x > 0 ? ds.x : 1280.f;
        xf.dispH = ds.y > 0 ? ds.y : 720.f;
        xf.scale = std::min(xf.dispW / kW, xf.dispH / kH);
        xf.ox = (xf.dispW - kW * xf.scale) * 0.5f;
        xf.oy = (xf.dispH - kH * xf.scale) * 0.5f;
        return xf;
    }
    ImVec2 p(float x, float y) const { return ImVec2(ox + x * scale, oy + y * scale); }
    ImVec2 pr(float x, float y) const { return ImVec2(x, y); }
};

void drawSubTex(ImDrawList* dl, const Xform& xf, const Tex& t, Rect src, Rect dst, Color col = {1, 1, 1, 1}) {
    if (!t) return;
    const ImVec2 uv0(src.x / t.w, src.y / t.h);
    const ImVec2 uv1((src.x + src.w) / t.w, (src.y + src.h) / t.h);
    dl->AddImage(t.id, xf.p(dst.x, dst.y), xf.p(dst.x + dst.w, dst.y + dst.h), uv0, uv1, colU32(col));
}

void drawTex(ImDrawList* dl, const Xform& xf, const Tex& t, Rect dst, Color col = {1, 1, 1, 1}) {
    drawSubTex(dl, xf, t, {0, 0, t.w, t.h}, dst, col);
}

void fillRect(ImDrawList* dl, const Xform& xf, Rect r, Color c) {
    dl->AddRectFilled(xf.p(r.x, r.y), xf.p(r.x + r.w, r.y + r.h), colU32(c));
}

void gradRect(ImDrawList* dl, const Xform& xf, Rect r, Color tl, Color tr, Color br, Color bl) {
    dl->AddRectFilledMultiColor(xf.p(r.x, r.y), xf.p(r.x + r.w, r.y + r.h), colU32(tl), colU32(tr), colU32(br), colU32(bl));
}

// Upstream label builder: top-to-bottom light gradient, dark outline, drop shadow.
launcher::Image buildLabel(const std::vector<uint8_t>& mask, int w, int h, int outline, int shadow) {
    const int pad = outline + shadow + 2;
    launcher::Image img;
    img.w = w + 2 * pad;
    img.h = h + 2 * pad;
    std::vector<float> m(size_t(img.w) * img.h, 0.f), dil(m.size(), 0.f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) m[size_t(y + pad) * img.w + x + pad] = mask[size_t(y) * w + x] / 255.f;
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            float v = 0;
            for (int dy = -outline; dy <= outline; dy++)
                for (int dx = -outline; dx <= outline; dx++) {
                    if (dx * dx + dy * dy > outline * outline + outline) continue;
                    const int sx = x + dx, sy = y + dy;
                    if (sx >= 0 && sy >= 0 && sx < img.w && sy < img.h) v = std::max(v, m[size_t(sy) * img.w + sx]);
                }
            dil[size_t(y) * img.w + x] = v;
        }
    img.rgba.assign(size_t(img.w) * img.h * 4, 0);
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            float r = 0, g = 0, b = 0, a = 0;
            auto over = [&](float cr, float cg, float cb, float ca) {
                r = cr * ca + r * (1 - ca);
                g = cg * ca + g * (1 - ca);
                b = cb * ca + b * (1 - ca);
                a = ca + a * (1 - ca);
            };
            const int sx = x - shadow, sy = y - shadow;
            if (sx >= 0 && sy >= 0) over(0.02f, 0.03f, 0.10f, 0.75f * dil[size_t(sy) * img.w + sx]);
            over(0.04f, 0.05f, 0.16f, dil[size_t(y) * img.w + x]);
            const float tt = float(y - pad) / float(std::max(1, h));
            const float shade = 1.f - 0.26f * std::clamp(tt, 0.f, 1.f);
            over(shade, shade * 1.01f > 1 ? 1 : shade * 1.01f, std::min(1.f, shade * 1.06f), m[size_t(y) * img.w + x]);
            uint8_t* p = &img.rgba[(size_t(y) * img.w + x) * 4];
            p[0] = uint8_t(a > 0 ? std::clamp(r / a, 0.f, 1.f) * 255 : 0);
            p[1] = uint8_t(a > 0 ? std::clamp(g / a, 0.f, 1.f) * 255 : 0);
            p[2] = uint8_t(a > 0 ? std::clamp(b / a, 0.f, 1.f) * 255 : 0);
            p[3] = uint8_t(std::clamp(a, 0.f, 1.f) * 255);
        }
    return img;
}

launcher::Image labelImage(const char* id) {
    for (const LabelImage& l : kLabels) {
        if (std::strcmp(l.id, id) != 0) continue;
        std::vector<uint8_t> mask;
        mask.reserve(size_t(l.w) * l.h);
        for (unsigned i = 0; i + 1 < l.size; i += 2) mask.insert(mask.end(), size_t(l.rle[i]) + 1, l.rle[i + 1]);
        mask.resize(size_t(l.w) * l.h);
        return buildLabel(mask, l.w, l.h, 4, 5);
    }
    return {};
}

launcher::Image softRing(float r, float g, float b) {
    launcher::Image img;
    img.w = img.h = 64;
    img.rgba.resize(64 * 64 * 4);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            const float d = std::hypot(x - 31.5f, y - 31.5f) / 30.f;
            const float ring = std::exp(-std::pow((d - 0.86f) / 0.1f, 2.f));
            const float body = d < 0.9f ? 0.35f : 0.f;
            const float a = std::clamp(std::max(ring, body * (1 - std::pow(1 - d, 3.f))), 0.f, 1.f) * (d < 1.05f ? 1.f : 0.f);
            uint8_t* p = &img.rgba[size_t(y * 64 + x) * 4];
            p[0] = uint8_t(r * 255);
            p[1] = uint8_t(g * 255);
            p[2] = uint8_t(b * 255);
            p[3] = uint8_t(a * 255);
        }
    return img;
}

// Convert opaque-black-backed bokeh textures into alpha-masked rings for ImGui alpha blending.
void bokehToAlpha(launcher::Image& img) {
    for (size_t i = 0; i + 3 < img.rgba.size(); i += 4) {
        const uint8_t lum = std::max({img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]});
        img.rgba[i + 3] = std::min(img.rgba[i + 3], lum);
    }
}

struct DiscText {
    static constexpr int kS = 3, kPad = 2, kCell = (launcher::Font::kCell + 2 * kPad) * kS;
    Tex atlas;
    int left[launcher::Font::kCount] = {};
    int width[launcher::Font::kCount] = {};

    bool build(const launcher::Font& f) {
        const int cols = 16, rows = (launcher::Font::kCount + cols - 1) / cols;
        launcher::Image img;
        img.w = cols * kCell;
        img.h = rows * kCell;
        img.rgba.assign(size_t(img.w) * img.h * 4, 0);
        std::vector<float> cov(size_t(kCell) * kCell), soft(cov.size()), ring(cov.size());
        for (int g = 0; g < launcher::Font::kCount; g++) {
            int lo = launcher::Font::kCell, hi = -1;
            std::fill(cov.begin(), cov.end(), 0.f);
            for (int y = 0; y < launcher::Font::kCell; y++)
                for (int x = 0; x < launcher::Font::kCell; x++)
                    if (f.pixel(g, x, y)) {
                        lo = std::min(lo, x);
                        hi = std::max(hi, x);
                        for (int sy = 0; sy < kS; sy++)
                            for (int sx = 0; sx < kS; sx++) cov[size_t((y + kPad) * kS + sy) * kCell + (x + kPad) * kS + sx] = 1.f;
                    }
            left[g] = hi < 0 ? 0 : lo;
            width[g] = hi < 0 ? 8 : hi - lo + 1;
            for (int y = 0; y < kCell; y++)
                for (int x = 0; x < kCell; x++) {
                    float s = 0;
                    int n = 0;
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++) {
                            const int sx = x + dx, sy = y + dy;
                            if (sx >= 0 && sy >= 0 && sx < kCell && sy < kCell) {
                                s += cov[size_t(sy) * kCell + sx];
                                n++;
                            }
                        }
                    soft[size_t(y) * kCell + x] = s / float(n);
                }
            for (int y = 0; y < kCell; y++)
                for (int x = 0; x < kCell; x++) {
                    float v = 0;
                    for (int dy = -4; dy <= 4; dy++)
                        for (int dx = -4; dx <= 4; dx++) {
                            if (dx * dx + dy * dy > 18) continue;
                            const int sx = x + dx, sy = y + dy;
                            if (sx >= 0 && sy >= 0 && sx < kCell && sy < kCell) v = std::max(v, soft[size_t(sy) * kCell + sx]);
                        }
                    ring[size_t(y) * kCell + x] = v;
                }
            const int ox = (g % cols) * kCell, oy = (g / cols) * kCell;
            for (int y = 0; y < kCell; y++)
                for (int x = 0; x < kCell; x++) {
                    const float fg = soft[size_t(y) * kCell + x], ol = ring[size_t(y) * kCell + x];
                    const float a = fg + ol * 0.85f * (1 - fg);
                    const float c = a > 0 ? fg / a : 0;
                    uint8_t* p = &img.rgba[(size_t(oy + y) * img.w + ox + x) * 4];
                    p[0] = p[1] = p[2] = uint8_t(c * 255);
                    p[3] = uint8_t(std::clamp(a, 0.f, 1.f) * 255);
                }
        }
        atlas = makeTex(img);
        return bool(atlas);
    }

    static std::vector<int> glyphs(const std::string& s) {
        std::vector<int> out;
        for (size_t i = 0; i < s.size();) {
            uint32_t c = uint8_t(s[i]);
            int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            if (n > 1) {
                c &= 0x3F >> (n - 1);
                for (int k = 1; k < n && i + k < s.size(); k++) c = c << 6 | (uint8_t(s[i + k]) & 0x3F);
            }
            i += size_t(n);
            static const std::map<uint32_t, uint32_t> kMap = {{0x20AC, 0x80}, {0x2026, 0x85}, {0x2018, 0x91}, {0x2019, 0x92},
                                                              {0x201C, 0x93}, {0x201D, 0x94}, {0x2013, 0x96}, {0x2014, 0x97}};
            if (auto it = kMap.find(c); it != kMap.end()) c = it->second;
            out.push_back(c >= 0x20 && c <= 0xFF ? int(c - 0x20) : '?' - 0x20);
        }
        return out;
    }

    float advance(int g) const { return float(width[g] + 2); }

    float measure(const std::string& s, float scale) const {
        if (!atlas) return ImGui::CalcTextSize(s.c_str()).x * scale;
        float w = 0;
        for (int g : glyphs(s)) w += advance(g);
        return w * scale;
    }

    void draw(ImDrawList* dl, const Xform& xf, const std::string& s, float x, float y, float scale, Color col, int align = 0) const {
        if (!atlas) {
            // Fallback before disc extraction finishes
            const float px = 20.f * scale * xf.scale;
            const ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(px, 1e9f, 0.f, s.c_str());
            float dx = xf.ox + x * xf.scale;
            if (align == 1) dx -= sz.x * 0.5f;
            else if (align == 2) dx -= sz.x;
            dl->AddText(ImGui::GetFont(), px, ImVec2(dx, xf.oy + y * xf.scale), colU32(col), s.c_str());
            return;
        }
        if (align) x -= measure(s, scale) * (align == 1 ? 0.5f : 1.f);
        for (int g : glyphs(s)) {
            const float sx = float((g % 16) * kCell + (left[g] + kPad - 1) * kS);
            const float sy = float((g / 16) * kCell);
            const float cw = float((width[g] + 2) * kS);
            drawSubTex(dl, xf, atlas, {sx, sy, cw, float(kCell)},
                    {x - scale, y - kPad * scale, cw / kS * scale, float(kCell) / kS * scale}, col);
            x += advance(g) * scale;
        }
    }

    void drawWrapped(ImDrawList* dl, const Xform& xf, const std::string& s, float x, float y, float w, float scale, Color col,
                     int align = 0, float lineH = 30.f, size_t maxLines = 99) const {
        std::vector<std::string> lines;
        std::string line, word;
        auto flushWord = [&] {
            const std::string t = line.empty() ? word : line + " " + word;
            if (!line.empty() && measure(t, scale) > w) {
                lines.push_back(line);
                line = word;
            } else {
                line = t;
            }
            word.clear();
        };
        for (char ch : s) {
            if (ch == ' ') flushWord();
            else if (ch == '\n') {
                flushWord();
                lines.push_back(line);
                line.clear();
            } else {
                word += ch;
            }
        }
        flushWord();
        if (!line.empty()) lines.push_back(line);
        if (lines.size() > maxLines) {
            lines.resize(maxLines);
            std::string& last = lines.back();
            while (!last.empty() && measure(last + "...", scale) > w) last.pop_back();
            last += "...";
        }
        for (size_t i = 0; i < lines.size(); i++) {
            const float ax = align == 1 ? x + w * 0.5f : align == 2 ? x + w : x;
            draw(dl, xf, lines[i], ax, y + float(i) * lineH * scale, scale, col, align);
        }
    }
};

struct Bokeh {
    float x, y, vx, vy, size, phase;
    int kind;
};

struct Skin {
    bool initialized = false;
    bool discLoaded = false;
    Tex pano, logo, bars, bokeh[3], ownBokeh[3];
    std::map<std::string, Tex> labels;
    launcher::Font font;
    DiscText text;
    std::vector<Bokeh> lights;
    float t = 0.f;

    void initBase() {
        if (initialized) return;
        initialized = true;
        static const float c[3][3] = {{0.3f, 0.9f, 1.f}, {1.f, 0.35f, 0.55f}, {0.45f, 0.5f, 1.f}};
        for (int k = 0; k < 3; k++) ownBokeh[k] = makeTex(softRing(c[k][0], c[k][1], c[k][2]));
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        lights.clear();
        for (int i = 0; i < 34; i++) {
            lights.push_back({u(rng) * kW, u(rng) * kH, (u(rng) - 0.5f) * 14.f, -6.f - u(rng) * 16.f,
                              30.f + u(rng) * u(rng) * 150.f, u(rng) * 6.28f, int(u(rng) * 3.f) % 3});
        }
    }

    bool loadDiscArt(const std::string& isoPath) {
        initBase();
        if (discLoaded) return true;
        launcher::Disc disc;
        std::string err;
        if (!disc.open(isoPath, err)) {
            log("[ui] cannot open disc for art: %s\n", err.c_str());
            return false;
        }
        launcher::Bytes raw;
        if (disc.read("alphaTitle_e.prs", raw)) {
            std::vector<launcher::Image> tex = launcher::gvrTextures(launcher::prsDecompress(raw));
            if (tex.size() >= 12) {
                launcher::Image p;
                p.w = 640;
                p.h = 1024;
                p.rgba.assign(size_t(p.w) * p.h * 4, 0);
                auto blit = [&](const launcher::Image& s, int ox, int oy) {
                    if (s.w <= 0 || s.h <= 0 || s.rgba.empty()) return;
                    for (int y = 0; y < s.h && oy + y < p.h; y++)
                        std::memcpy(&p.rgba[(size_t(oy + y) * p.w + ox) * 4],
                                    &s.rgba[size_t(y) * s.w * 4],
                                    size_t(std::min(s.w, p.w - ox)) * 4);
                };
                blit(tex[3], 0, 0);
                blit(tex[4], 512, 0);
                blit(tex[5], 512, 256);
                blit(tex[6], 0, 512);
                blit(tex[7], 512, 512);
                blit(tex[8], 512, 768);
                pano = makeTex(p);
                logo = makeTex(tex[2]);
                for (int k = 0; k < 3; k++) {
                    bokehToAlpha(tex[9 + k]);
                    bokeh[k] = makeTex(tex[9 + k]);
                }
            }
        }
        if (disc.read("newMenu_e.prs", raw)) {
            std::vector<launcher::Image> tex = launcher::gvrTextures(launcher::prsDecompress(raw));
            if (tex.size() > 6) bars = makeTex(tex[6]);
        }
        if (font.load(disc)) text.build(font);
        discLoaded = bool(bars) && bool(text.atlas);
        log("[ui] disc art loaded (logo=%d pano=%d bars=%d font=%d)\n", int(bool(logo)), int(bool(pano)), int(bool(bars)), int(bool(text.atlas)));
        return discLoaded;
    }

    Tex& label(const std::string& id) {
        Tex& tx = labels[id];
        if (!tx) tx = makeTex(labelImage(id.c_str()));
        return tx;
    }

    void drawBackground(ImDrawList* dl, const Xform& xf, float dt) {
        t += dt;
        // Fill whole screen (including ultrawide side areas) with SA2B midnight blue.
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(xf.dispW, xf.dispH), colU32({0.01f, 0.01f, 0.04f, 1.f}));
        if (pano) {
            const float sc = xf.dispW / pano.w;
            const float ph = pano.h * sc;
            const float y0 = -std::fmod(t * 120.f * (kW / pano.w) * xf.scale, ph);
            for (float yy = y0; yy < xf.dispH; yy += ph) {
                dl->AddImage(pano.id, ImVec2(0, yy), ImVec2(xf.dispW, yy + ph), ImVec2(0, 0), ImVec2(1, 1),
                             colU32({0.08f, 0.08f, 0.08f, 1.f}));
            }
        }
        dl->AddRectFilledMultiColor(ImVec2(0, xf.dispH - 160.f * xf.scale), ImVec2(xf.dispW, xf.dispH),
                                    colU32({0, 0, 0, 0}), colU32({0, 0, 0, 0}),
                                    colU32({0, 0, 0, 0.45f}), colU32({0, 0, 0, 0.45f}));
        for (Bokeh& b : lights) {
            b.x += b.vx * dt;
            b.y += b.vy * dt;
            if (b.y < -b.size) {
                b.y = kH + b.size;
                b.x = float(std::rand() % int(kW));
            }
            if (b.x < -b.size) b.x = kW + b.size;
            if (b.x > kW + b.size) b.x = -b.size;
            const Tex& tx = bokeh[b.kind] ? bokeh[b.kind] : ownBokeh[b.kind];
            const float a = 0.35f + 0.25f * std::sin(b.phase + t * 0.8f);
            drawTex(dl, xf, tx, {b.x - b.size * 0.5f, b.y - b.size * 0.5f, b.size, b.size}, {1, 1, 1, a});
        }
    }

    void drawBar(ImDrawList* dl, const Xform& xf, Rect r, bool selected, float glow, float appear) {
        r.x += (1.f - appear) * 40.f;
        if (bars) {
            const float k = selected ? 1.f : 0.78f;
            drawSubTex(dl, xf, bars, {0, 0, 256, 41}, r, {k, k, k, appear});
            if (glow > 0.f) {
                const float ga = glow * (0.28f + 0.12f * std::sin(t * 5.f)) * appear;
                drawSubTex(dl, xf, bars, {0, 0, 256, 41}, r, {0.55f, 0.88f, 1.f, ga});
            }
        } else {
            gradRect(dl, xf, r, {0.05f, 0.45f, 0.95f, 0.9f * appear}, {0.10f, 0.18f, 0.55f, 0.9f * appear},
                     {0.06f, 0.12f, 0.45f, 0.9f * appear}, {0.03f, 0.30f, 0.80f, 0.9f * appear});
            dl->AddRect(xf.p(r.x, r.y), xf.p(r.x + r.w, r.y + r.h),
                        colU32({0.3f, 0.95f, 1.f, (selected ? 1.f : 0.5f) * appear}), 0.f, 0, 2.f * xf.scale);
        }
    }

    void drawInsetBar(ImDrawList* dl, const Xform& xf, Rect r, bool selected, float glow, float appear) {
        r.x += (1.f - appear) * 40.f;
        if (bars) {
            const float k = selected ? 1.f : 0.7f;
            drawSubTex(dl, xf, bars, {0, 43, 256, 41}, r, {k, k, selected ? 1.f : 0.75f, appear});
            if (selected && glow > 0.f) {
                const float ga = glow * (0.35f + 0.1f * std::sin(t * 5.f)) * appear;
                drawSubTex(dl, xf, bars, {0, 0, 256, 41}, r, {0.6f, 0.85f, 1.f, ga});
            }
        } else {
            drawBar(dl, xf, r, selected, glow, appear);
        }
    }

    void drawLabelIn(ImDrawList* dl, const Xform& xf, const std::string& id, Rect r, bool selected, float appear) {
        Tex& tx = label(id);
        if (!tx) return;
        float s = r.h * 0.6f / std::max(1.f, tx.h - 52.f);
        s = std::min(s, (r.w - 30.f) / tx.w);
        const float w = tx.w * s, h = tx.h * s;
        const float slide = (1.f - appear) * 40.f;
        const Rect d{r.x + slide + (r.w - w) * 0.5f, r.y + (r.h - h) * 0.5f + 1.f, w, h};
        if (selected) drawTex(dl, xf, tx, d, {1, 1, 1, appear});
        else drawTex(dl, xf, tx, d, {0.16f, 0.24f, 0.55f, appear});
    }

    void progressBar(ImDrawList* dl, const Xform& xf, Rect track, float k, float glow = 0.f) {
        k = std::clamp(k, 0.f, 1.f);
        if (bars) {
            drawSubTex(dl, xf, bars, {0, 43, 256, 41}, track, {0.6f, 0.6f, 0.7f, 1.f});
            if (k > 0.001f) {
                drawSubTex(dl, xf, bars, {0, 0, 256.f * k, 41}, {track.x, track.y, track.w * k, track.h});
                if (glow > 0.f) {
                    drawSubTex(dl, xf, bars, {0, 0, 256.f * k, 41}, {track.x, track.y, track.w * k, track.h},
                            {0.55f, 0.88f, 1.f, glow});
                }
            }
        } else {
            fillRect(dl, xf, track, {0.06f, 0.08f, 0.20f, 0.9f});
            if (k > 0.001f) {
                gradRect(dl, xf, {track.x, track.y, track.w * k, track.h},
                         {0.08f, 0.75f, 1.f, 1.f}, {0.18f, 0.35f, 0.95f, 1.f},
                         {0.10f, 0.24f, 0.78f, 1.f}, {0.04f, 0.50f, 0.95f, 1.f});
            }
            dl->AddRect(xf.p(track.x, track.y), xf.p(track.x + track.w, track.y + track.h),
                        colU32({0.25f, 0.88f, 1.f, 0.8f}), 0.f, 0, 2.f * xf.scale);
        }
    }
};

Skin g_skin;

// ---- Event queue (fed by SDL_AddEventWatch because Aurora disables touch->mouse events) ----
struct UiEvent {
    enum Kind { Tap, KeyUp, KeyDown, KeyLeft, KeyRight, Accept, Cancel, Backspace, Text } kind;
    float nx = 0, ny = 0;
    std::string text;
};
std::mutex g_evLock;
std::vector<UiEvent> g_evQueue;
std::atomic<bool> g_uiCaptures{false};

bool SDLCALL uiEventWatch(void*, SDL_Event* ev) {
    if (!g_uiCaptures.load(std::memory_order_acquire)) return true;
    UiEvent out;
    bool push = false;
    switch (ev->type) {
    case SDL_EVENT_FINGER_DOWN:
        out.kind = UiEvent::Tap;
        out.nx = ev->tfinger.x;
        out.ny = ev->tfinger.y;
        push = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (ev->key.repeat) break;
        switch (ev->key.key) {
        case SDLK_UP: out.kind = UiEvent::KeyUp; push = true; break;
        case SDLK_DOWN: out.kind = UiEvent::KeyDown; push = true; break;
        case SDLK_LEFT: out.kind = UiEvent::KeyLeft; push = true; break;
        case SDLK_RIGHT: out.kind = UiEvent::KeyRight; push = true; break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE: out.kind = UiEvent::Accept; push = true; break;
        case SDLK_ESCAPE:
        case SDLK_AC_BACK: out.kind = UiEvent::Cancel; push = true; break;
        case SDLK_BACKSPACE: out.kind = UiEvent::Backspace; push = true; break;
        default: break;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (ev->gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: out.kind = UiEvent::KeyUp; push = true; break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: out.kind = UiEvent::KeyDown; push = true; break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: out.kind = UiEvent::KeyLeft; push = true; break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: out.kind = UiEvent::KeyRight; push = true; break;
        case SDL_GAMEPAD_BUTTON_SOUTH:
        case SDL_GAMEPAD_BUTTON_START: out.kind = UiEvent::Accept; push = true; break;
        case SDL_GAMEPAD_BUTTON_EAST: out.kind = UiEvent::Cancel; push = true; break;
        default: break;
        }
        break;
    case SDL_EVENT_TEXT_INPUT:
        out.kind = UiEvent::Text;
        out.text = ev->text.text;
        push = true;
        break;
    default: break;
    }
    if (push) {
        std::lock_guard<std::mutex> lock(g_evLock);
        g_evQueue.push_back(std::move(out));
    }
    return true;
}

std::vector<UiEvent> drainEvents() {
    std::lock_guard<std::mutex> lock(g_evLock);
    std::vector<UiEvent> out;
    out.swap(g_evQueue);
    return out;
}

struct CoopIni {
    std::vector<std::pair<std::string, std::string>> kv;
    std::string get(const std::string& k, const std::string& def = "") const {
        for (auto& [a, b] : kv)
            if (a == k) return b;
        return def;
    }
    void set(const std::string& k, const std::string& v) {
        for (auto& [a, b] : kv)
            if (a == k) return void(b = v);
        kv.push_back({k, v});
    }
    void load(const std::string& p) {
        kv.clear();
        std::ifstream f(p);
        for (std::string l; std::getline(f, l);) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            const size_t eq = l.find('=');
            if (eq != std::string::npos) kv.push_back({l.substr(0, eq), l.substr(eq + 1)});
        }
    }
    void save(const std::string& p) const {
        std::ofstream f(p);
        for (auto& [a, b] : kv) f << a << "=" << b << "\n";
    }
    coopnet::Relay relay() const {
        coopnet::Relay r;
        const std::string v = get("relay");
        const size_t colon = v.rfind(':');
        if (!v.empty()) r.host = v.substr(0, colon);
        if (colon != std::string::npos) r.port = uint16_t(std::atoi(v.c_str() + colon + 1));
        if (!r.port) r.port = coopnet::Relay{}.port;
        return r;
    }
};

const char* touchModeName(int m) {
    return m == 1 ? "On" : m == 2 ? "Off" : "Auto";
}

}  // namespace

void Config::load(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "widescreen") widescreen = (v != "0");
        else if (k == "framerate") fixed60 = (v == "60");
        else if (k == "volume") volume = std::clamp(std::atoi(v.c_str()), 0, 100);
        else if (k == "discloading") fastDisc = (v == "instant");
        else if (k == "touch") touchMode = (v == "on" ? 1 : v == "off" ? 2 : 0);
    }
}

void Config::save(const std::string& path) const {
    std::ofstream f(path);
    f << "widescreen=" << (widescreen ? 1 : 0) << "\n"
      << "framerate=" << (fixed60 ? "60" : "auto") << "\n"
      << "volume=" << volume << "\n"
      << "discloading=" << (fastDisc ? "instant" : "console") << "\n"
      << "touch=" << (touchMode == 1 ? "on" : touchMode == 2 ? "off" : "auto") << "\n";
}

bool runLauncher(const std::string& dataDir,
                 std::string& outIsoPath,
                 Config& outCfg,
                 std::vector<std::string>& outCoopArgs) {
    g_skin.initBase();
    const std::string iniPath = dataDir + "/launcher.ini";
    outCfg.load(iniPath);
    outCoopArgs.clear();

    SDL_AddEventWatch(uiEventWatch, nullptr);
    g_uiCaptures.store(true, std::memory_order_release);
    drainEvents();

    // Unpack bundled disc on a worker thread so the SA2B Setup screen renders smoothly.
    std::atomic<bool> discDone{false};
    std::string foundIso;
    std::string discErr;
    std::thread unpackThread([&] {
        std::string p = androidPrepareBundledDisc();
        if (p.empty() && !dataDir.empty()) {
            for (const char* name : {"/game.iso", "/GSNE8P.iso"}) {
                const std::string cand = dataDir + name;
                if (std::filesystem::is_regular_file(cand)) {
                    p = cand;
                    break;
                }
            }
        }
        if (p.empty()) discErr = "Missing disc image (game.iso)";
        foundIso = p;
        discDone.store(true, std::memory_order_release);
    });

    enum class Screen { Setup, Main, Settings, Coop };
    Screen screen = Screen::Setup;
    int sel = 0;
    float screenT = 0.f;
    float selGlow[16] = {};
    float logoK = 1.f;
    std::string statusMsg;
    float statusT = -100.f;
    bool startGame = false;
    bool quitApp = false;

    CoopIni coopIni;
    coopIni.load(dataDir + "/coop.ini");
    std::string coopName = coopIni.get("name", "Player");
    std::string coopJoin = coopIni.get("last_code");
    coopnet::Link coopLink;
    std::string* editing = nullptr;
    size_t editMax = 0;
    bool editUpper = false;

    auto say = [&](const std::string& s) {
        statusMsg = s;
        statusT = g_skin.t;
    };
    auto go = [&](Screen s, int index = 0) {
        screen = s;
        sel = index;
        screenT = 0.f;
        std::fill(std::begin(selGlow), std::end(selGlow), 0.f);
    };
    auto endEdit = [&] {
        if (!editing) return;
        std::string* was = editing;
        editing = nullptr;
        if (SDL_Window* w = aurora::window::get_sdl_window()) SDL_StopTextInput(w);
        if (was == &coopName) {
            if (coopName.empty()) coopName = "Player";
            coopIni.set("name", coopName);
            coopIni.save(dataDir + "/coop.ini");
        } else if (was == &coopJoin && !coopJoin.empty()) {
            const std::string code = coopnet::cleanCode(coopJoin);
            if (code.empty()) {
                say("Codes are six letters and digits.");
                return;
            }
            coopJoin = code;
            coopIni.set("last_code", code);
            coopIni.set("name", coopName);
            coopIni.save(dataDir + "/coop.ini");
            coopLink.start(false, code, coopName, coopIni.relay());
        }
    };
    auto beginEdit = [&](std::string* s, size_t max, bool upper) {
        editing = s;
        editMax = max;
        editUpper = upper;
        if (SDL_Window* w = aurora::window::get_sdl_window()) SDL_StartTextInput(w);
    };
    auto editText = [&](const std::string& s, const char* empty = "") -> std::string {
        if (editing == &s) return s + ((int(g_skin.t * 2) & 1) ? "_" : " ");
        return s.empty() ? empty : s;
    };

    struct Item {
        std::string label;
        std::function<std::string()> name;
        std::function<std::string()> value;
        std::function<void(int)> change;
        std::function<void()> activate;
        std::function<std::string()> help;
    };

    auto buildItems = [&] {
        std::vector<Item> v;
        auto lbl = [&](const char* id, std::function<void()> act, std::string help) {
            v.push_back({id, nullptr, nullptr, nullptr, std::move(act), [help] { return help; }});
        };
        auto row = [&](std::string n, std::function<std::string()> val, std::function<void(int)> ch, std::string help,
                       std::function<void()> act = nullptr) {
            v.push_back({"", [n] { return n; }, std::move(val), ch,
                         act ? std::move(act) : std::function<void()>([ch] { if (ch) ch(1); }),
                         [help] { return help; }});
        };
        if (screen == Screen::Main) {
            lbl("play", [&] { startGame = true; }, "Start Sonic Adventure 2: Battle.");
            lbl("coop", [&] { coopIni.load(dataDir + "/coop.ini"); go(Screen::Coop); },
                "Play the story together online, each on your own screen.");
            lbl("settings", [&] { go(Screen::Settings); }, "Aspect ratio, frame rate, volume, loading and touch controls.");
            lbl("quit", [&] { quitApp = true; }, "Close the app.");
        } else if (screen == Screen::Settings) {
            row("Aspect ratio", [&] { return outCfg.widescreen ? "Widescreen 16:9" : "Original 4:3"; },
                [&](int) { outCfg.widescreen = !outCfg.widescreen; },
                "Widescreen fills the screen; 4:3 keeps the GameCube picture.");
            row("Frame rate", [&] { return outCfg.fixed60 ? "60 fps" : "Match display"; },
                [&](int) { outCfg.fixed60 = !outCfg.fixed60; },
                "Match display draws smooth in-between frames on 120 Hz screens.");
            row("Volume", [&] { return std::to_string(outCfg.volume) + "%"; },
                [&](int d) { outCfg.volume = std::clamp(outCfg.volume + 10 * d, 0, 100); },
                "How loud the game plays.");
            row("Disc loading", [&] { return outCfg.fastDisc ? "Instant" : "Like the console"; },
                [&](int) { outCfg.fastDisc = !outCfg.fastDisc; },
                "Like the console keeps cutscene timing; Instant loads at once.");
            row("Touch controls", [&] { return std::string(touchModeName(outCfg.touchMode)); },
                [&](int d) { outCfg.touchMode = (outCfg.touchMode + d + 3) % 3; },
                "Auto hides virtual controls when a gamepad is connected.");
            lbl("back", [&] { outCfg.save(iniPath); go(Screen::Main, 2); }, "Back to the main menu. Settings are saved.");
        } else if (screen == Screen::Coop) {
            const coopnet::State st = coopLink.state();
            const bool linked = st != coopnet::State::Off;
            row("Your name", [&] { return editText(coopName); }, nullptr,
                "The name your partner sees. Tap to edit.", [&] { beginEdit(&coopName, 24, false); });
            if (!linked || coopLink.host()) {
                row("Host a game",
                    [&] { return coopLink.host() && linked ? "Code: " + coopLink.code() : std::string(""); },
                    nullptr, "Creates a room code for your partner.", [&] {
                        coopIni.set("name", coopName);
                        coopIni.save(dataDir + "/coop.ini");
                        coopLink.start(true, coopnet::newCode(), coopName, coopIni.relay());
                    });
            }
            if (!linked || !coopLink.host()) {
                row("Join with a code", [&] { return editText(coopJoin, "Tap to enter"); }, nullptr,
                    "Enter your partner's 6-character code.", [&] {
                        if (editing == &coopJoin) endEdit();
                        else beginEdit(&coopJoin, 6, true);
                    });
            }
            if (linked) {
                row("Status", [&] {
                    if (st == coopnet::State::Connected) {
                        std::string s = "With " + coopLink.partnerName();
                        if (coopLink.pingMs() >= 0) s += ", " + std::to_string(coopLink.pingMs()) + " ms";
                        return s;
                    }
                    std::string s = coopnet::stateName(st);
                    if (st == coopnet::State::Failed && !coopLink.error().empty()) s += ": " + coopLink.error();
                    return s;
                }, nullptr, "Link to your partner through the relay server.", nullptr);
                v.back().activate = nullptr;
                row("Stop", [] { return std::string(""); }, nullptr, "Leave this co-op room.", [&] { coopLink.stop(); });
            }
            if (linked && st == coopnet::State::Connected) {
                lbl("play", [&] {
                    const bool host = coopLink.host();
                    const std::string code = coopLink.code();
                    coopLink.stop();
                    outCoopArgs = {host ? "--coop-host" : "--coop-join", code, "--coop-name", coopName};
                    startGame = true;
                }, "Start the game together.");
            }
            lbl("back", [&] { endEdit(); go(Screen::Main, 1); }, "Back to the main menu.");
        }
        return v;
    };

    auto layoutRects = [&](const std::vector<Item>& v) {
        std::vector<Rect> r;
        if (screen == Screen::Main) {
            const float x = 700.f, w = 480.f, h = 66.f, step = 84.f;
            const float y0 = 365.f - float(v.size()) * step * 0.5f;
            for (size_t i = 0; i < v.size(); i++) r.push_back({x, y0 + float(i) * step, w, h});
        } else {
            const float x = 240.f, w = 800.f, step = 54.f, y0 = 152.f;
            for (size_t i = 0; i < v.size(); i++) {
                const bool lab = !v[i].label.empty();
                r.push_back({lab ? x + w * 0.5f - 170.f : x, y0 + float(i) * step + (lab ? 14.f : 0.f), lab ? 340.f : w, lab ? 56.f : 46.f});
            }
        }
        return r;
    };

    auto lastTp = std::chrono::steady_clock::now();
    while (!startGame && !quitApp) {
        for (const AuroraEvent* ev = aurora_update(); ev && ev->type != AURORA_NONE; ++ev) {
            if (ev->type == AURORA_EXIT) quitApp = true;
        }
        if (quitApp) break;

        if (!aurora_begin_frame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(0.1f, std::chrono::duration<float>(now - lastTp).count());
        lastTp = now;
        screenT += dt;

        // Finish disc unpack transition cleanly on main thread (Dawn texture upload).
        if (screen == Screen::Setup && discDone.load(std::memory_order_acquire)) {
            if (unpackThread.joinable()) unpackThread.join();
            if (!foundIso.empty()) {
                outIsoPath = foundIso;
                g_skin.loadDiscArt(outIsoPath);
                go(Screen::Main, 0);
            }
        }

        const Xform xf = Xform::current();
        auto v = buildItems();
        if (sel >= int(v.size())) sel = std::max(0, int(v.size()) - 1);
        const auto rects = layoutRects(v);

        if (androidConsumeBackPressed()) {
            if (editing) endEdit();
            else if (screen == Screen::Settings) { outCfg.save(iniPath); go(Screen::Main, 2); }
            else if (screen == Screen::Coop) go(Screen::Main, 1);
            else if (screen == Screen::Main) quitApp = true;
        }

        for (const UiEvent& e : drainEvents()) {
            if (editing) {
                if (e.kind == UiEvent::Text) {
                    for (char ch : e.text) {
                        if (uint8_t(ch) < 0x20 || uint8_t(ch) >= 0x7F || editing->size() >= editMax) continue;
                        if (editUpper && ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
                        *editing += ch;
                    }
                    continue;
                }
                if (e.kind == UiEvent::Backspace && !editing->empty()) { editing->pop_back(); continue; }
                if (e.kind == UiEvent::Accept || e.kind == UiEvent::Cancel) { endEdit(); continue; }
            }
            switch (e.kind) {
            case UiEvent::KeyUp:
                if (!v.empty()) sel = (sel - 1 + int(v.size())) % int(v.size());
                break;
            case UiEvent::KeyDown:
                if (!v.empty()) sel = (sel + 1) % int(v.size());
                break;
            case UiEvent::KeyLeft:
                if (sel < int(v.size()) && v[size_t(sel)].change) v[size_t(sel)].change(-1);
                break;
            case UiEvent::KeyRight:
                if (sel < int(v.size()) && v[size_t(sel)].change) v[size_t(sel)].change(1);
                break;
            case UiEvent::Accept:
                if (sel < int(v.size()) && v[size_t(sel)].activate) v[size_t(sel)].activate();
                break;
            case UiEvent::Cancel:
                if (screen == Screen::Settings) { outCfg.save(iniPath); go(Screen::Main, 2); }
                else if (screen == Screen::Coop) go(Screen::Main, 1);
                break;
            case UiEvent::Tap: {
                const float lx = (e.nx * xf.dispW - xf.ox) / xf.scale;
                const float ly = (e.ny * xf.dispH - xf.oy) / xf.scale;
                for (size_t i = 0; i < rects.size(); i++) {
                    const Rect& r = rects[i];
                    if (lx >= r.x && lx <= r.x + r.w && ly >= r.y && ly <= r.y + r.h) {
                        sel = int(i);
                        if (v[i].label.empty() && v[i].change) {
                            v[i].change(lx < r.x + r.w * 0.72f ? -1 : 1);
                        } else if (v[i].activate) {
                            v[i].activate();
                        }
                        break;
                    }
                }
                break;
            }
            default: break;
            }
        }

        // Draw frame using authentic SA2B disc art, lights, bars, and message font.
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        g_skin.drawBackground(dl, xf, dt);

        if (g_skin.logo) {
            const float target = screen == Screen::Main ? 1.f : 0.f;
            logoK += (target - logoK) * std::min(1.f, dt * 8.f);
            const float sz = 230.f + 300.f * logoK;
            const float lx = 40.f + (130.f - 40.f) * logoK - 40.f * (1.f - logoK);
            const float ly = 10.f + 90.f * logoK - 20.f * (1.f - logoK);
            drawTex(dl, xf, g_skin.logo, {lx, ly, sz, sz});
        }

        const char* titleId = screen == Screen::Settings ? "settings"
                            : screen == Screen::Coop     ? "coop"
                            : screen == Screen::Setup    ? "setup"
                                                         : nullptr;
        if (titleId) {
            Tex& tx = g_skin.label(titleId);
            if (tx) {
                const float s = 0.62f, a = std::min(1.f, screenT * 5.f);
                drawTex(dl, xf, tx, {kW - 60.f - tx.w * s, 52.f - (1.f - a) * 20.f, tx.w * s, tx.h * s}, {1, 1, 1, a});
            }
        }

        if (screen == Screen::Setup) {
            const AndroidDiscProgress pr = androidReadDiscProgress();
            const Color white{1, 1, 1, 1}, dim{0.62f, 0.70f, 0.90f, 1}, red{1, 0.5f, 0.45f, 1};
            if (!discErr.empty()) {
                g_skin.text.draw(dl, xf, discErr, kW * 0.5f, 280.f, 1.1f, red, 1);
            } else {
                g_skin.text.draw(dl, xf, "Preparing Sonic Adventure 2: Battle", kW * 0.5f, 220.f, 1.1f, white, 1);
                g_skin.text.draw(dl, xf, pr.message.empty() ? "Preparing game data" : pr.message, kW * 0.5f, 280.f, 0.9f, dim, 1);
                const float k = pr.percent >= 0 ? float(pr.percent) / 100.f : (0.5f + 0.4f * std::sin(g_skin.t * 3.f));
                g_skin.progressBar(dl, xf, {290.f, 340.f, 700.f, 34.f}, k, 0.14f + 0.08f * std::sin(g_skin.t * 4.f));
                if (pr.percent >= 0) {
                    g_skin.text.draw(dl, xf, std::to_string(pr.percent) + "%", kW * 0.5f, 396.f, 0.95f, white, 1);
                }
            }
        } else {
            for (size_t i = 0; i < v.size(); i++) {
                const bool on = int(i) == sel;
                selGlow[i % 16] += ((on ? 1.f : 0.f) - selGlow[i % 16]) * std::min(1.f, dt * 12.f);
                const float appear = std::clamp((screenT - 0.05f * float(i)) * 6.f, 0.f, 1.f);
                const float ease = 1.f - (1.f - appear) * (1.f - appear);
                const Rect r = rects[i];
                if (!v[i].label.empty()) {
                    g_skin.drawBar(dl, xf, r, on, selGlow[i % 16], ease);
                    g_skin.drawLabelIn(dl, xf, v[i].label, r, on, ease);
                    continue;
                }
                g_skin.drawInsetBar(dl, xf, r, on, selGlow[i % 16], ease);
                Rect rr = r;
                rr.x += (1.f - ease) * 40.f;
                const Color white{1, 1, 1, ease}, dim{0.72f, 0.80f, 1.f, ease};
                const float ty = rr.y + (rr.h - 24.f) * 0.5f;
                g_skin.text.draw(dl, xf, v[i].name ? v[i].name() : "", rr.x + 26.f, ty, 1.f, on ? white : dim);
                const std::string val = v[i].value ? v[i].value() : "";
                if (!val.empty()) {
                    const bool arrows = bool(v[i].change);
                    const float right = rr.x + rr.w - 26.f;
                    if (arrows && on) {
                        const float nudge = 2.f * std::sin(g_skin.t * 6.f);
                        g_skin.text.draw(dl, xf, ">", right + nudge, ty, 1.f, {1, 0.85f, 0.3f, ease}, 2);
                        g_skin.text.draw(dl, xf, "<", right - 34.f - g_skin.text.measure(val, 1.f) - 18.f - nudge, ty, 1.f,
                                         {1, 0.85f, 0.3f, ease}, 0);
                    }
                    g_skin.text.draw(dl, xf, val, right - (arrows ? 34.f : 0.f), ty, 1.f,
                                     on ? Color{1, 0.93f, 0.55f, ease} : dim, 2);
                }
            }
        }

        // Footer (exact upstream cyan divider + help text + disc filename)
        fillRect(dl, xf, {0, kH - 108.f, kW, 108.f}, {0, 0, 0, 0.45f});
        gradRect(dl, xf, {0, kH - 109.f, kW, 2.f},
                 {0.1f, 0.6f, 1.f, 0.f}, {0.1f, 0.9f, 1.f, 0.8f},
                 {0.1f, 0.9f, 1.f, 0.8f}, {0.1f, 0.6f, 1.f, 0.f});
        const bool recent = g_skin.t - statusT < 8.f;
        const std::string help = recent ? statusMsg
                               : (sel >= 0 && sel < int(v.size()) && v[size_t(sel)].help) ? v[size_t(sel)].help()
                                                                                           : "";
        g_skin.text.drawWrapped(dl, xf, help, 60.f, kH - 94.f, kW - 120.f, 0.92f,
                                recent ? Color{1, 0.85f, 0.4f, 1.f} : Color{1, 1, 1, 1.f}, 1, 29.f, 2);
        if (!outIsoPath.empty()) {
            const std::string fname = std::filesystem::path(outIsoPath).filename().string();
            g_skin.text.draw(dl, xf, "Disc: GSNE8P (" + fname + ")", kW * 0.5f, kH - 30.f, 0.7f,
                             {0.6f, 0.68f, 0.85f, 1.f}, 1);
        }

        aurora_end_frame();
    }

    if (unpackThread.joinable()) unpackThread.join();
    coopLink.stop();
    endEdit();
    outCfg.save(iniPath);
    g_uiCaptures.store(false, std::memory_order_release);
    drainEvents();
    return startGame && !outIsoPath.empty();
}

void drawLoadingFrame(const char* message) {
    if (!aurora_begin_frame()) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const Xform xf = Xform::current();
    g_skin.drawBackground(dl, xf, 1.f / 60.f);
    if (g_skin.logo) drawTex(dl, xf, g_skin.logo, {(kW - 360.f) * 0.5f, 100.f, 360.f, 360.f});
    g_skin.text.draw(dl, xf, message ? message : "Loading...", kW * 0.5f, 510.f, 1.05f, {1, 1, 1, 1}, 1);
    aurora_end_frame();
}

void drawInGameMenu(const std::string& dataDir,
                    bool& widescreen,
                    int& touchMode,
                    int& volume,
                    bool& quitRequested) {
    static bool s_open = false;
    static int s_sel = 0;
    static float s_openT = 0.f;
    static float s_glow[8] = {};
    static auto s_last = std::chrono::steady_clock::now();

    const bool toggle = androidConsumeMenuToggle() || androidConsumeBackPressed();
    if (toggle) {
        s_open = !s_open;
        s_openT = 0.f;
        s_sel = 0;
        g_uiCaptures.store(s_open, std::memory_order_release);
        drainEvents();
        if (s_open) {
            audioPause(true);
            androidSetTouchOverlayState(false, touchMode);
        } else {
            Config c;
            c.load(dataDir + "/launcher.ini");
            c.widescreen = widescreen;
            c.touchMode = touchMode;
            c.volume = volume;
            c.save(dataDir + "/launcher.ini");
            androidSetTouchOverlayState(true, touchMode);
        }
    }
    if (!s_open) return;

    const auto now = std::chrono::steady_clock::now();
    const float dt = std::min(0.1f, std::chrono::duration<float>(now - s_last).count());
    s_last = now;
    s_openT += dt;
    g_skin.t += dt;

    const Xform xf = Xform::current();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(xf.dispW, xf.dispH), colU32({0.01f, 0.02f, 0.06f, 0.72f}));

    if (g_skin.logo) drawTex(dl, xf, g_skin.logo, {44.f, 18.f, 180.f, 180.f});
    if (Tex& tx = g_skin.label("settings")) {
        const float s = 0.56f;
        drawTex(dl, xf, tx, {kW - 60.f - tx.w * s, 52.f, tx.w * s, tx.h * s}, {1, 1, 1, 1});
    }

    struct Row {
        std::string name;
        std::function<std::string()> val;
        std::function<void(int)> change;
        std::function<void()> act;
        bool isBack = false;
    };
    std::vector<Row> rows = {
        {"Resume", nullptr, nullptr, [&] {
             s_open = false;
             g_uiCaptures.store(false, std::memory_order_release);
             Config c;
             c.load(dataDir + "/launcher.ini");
             c.widescreen = widescreen;
             c.touchMode = touchMode;
             c.volume = volume;
             c.save(dataDir + "/launcher.ini");
             androidSetTouchOverlayState(true, touchMode);
         }},
        {"Aspect ratio", [&] { return widescreen ? "Widescreen 16:9" : "Original 4:3"; },
         [&](int) {
             widescreen = !widescreen;
             AuroraSetViewportPolicy(widescreen ? AURORA_VIEWPORT_STRETCH : AURORA_VIEWPORT_FIT);
             AuroraSetWidescreen(widescreen);
         }, nullptr},
        {"Volume", [&] { return std::to_string(volume) + "%"; },
         [&](int d) {
             volume = std::clamp(volume + 10 * d, 0, 100);
             audioSetVolume(float(volume) / 100.f);
         }, nullptr},
        {"Touch controls", [&] { return std::string(touchModeName(touchMode)); },
         [&](int d) { touchMode = (touchMode + d + 3) % 3; }, nullptr},
        {"Quit game", nullptr, nullptr, [&] { quitRequested = true; }, true},
    };

    const float rx = 280.f, rw = 720.f, step = 62.f, y0 = 200.f;
    std::vector<Rect> rects;
    for (size_t i = 0; i < rows.size(); i++) {
        rects.push_back({rx, y0 + float(i) * step, rw, 52.f});
    }

    for (const UiEvent& e : drainEvents()) {
        switch (e.kind) {
        case UiEvent::KeyUp: s_sel = (s_sel - 1 + int(rows.size())) % int(rows.size()); break;
        case UiEvent::KeyDown: s_sel = (s_sel + 1) % int(rows.size()); break;
        case UiEvent::KeyLeft:
            if (rows[size_t(s_sel)].change) rows[size_t(s_sel)].change(-1);
            break;
        case UiEvent::KeyRight:
            if (rows[size_t(s_sel)].change) rows[size_t(s_sel)].change(1);
            break;
        case UiEvent::Accept:
            if (rows[size_t(s_sel)].act) rows[size_t(s_sel)].act();
            else if (rows[size_t(s_sel)].change) rows[size_t(s_sel)].change(1);
            break;
        case UiEvent::Cancel:
            rows[0].act();
            break;
        case UiEvent::Tap: {
            const float lx = (e.nx * xf.dispW - xf.ox) / xf.scale;
            const float ly = (e.ny * xf.dispH - xf.oy) / xf.scale;
            for (size_t i = 0; i < rects.size(); i++) {
                const Rect& r = rects[i];
                if (lx >= r.x && lx <= r.x + r.w && ly >= r.y && ly <= r.y + r.h) {
                    s_sel = int(i);
                    if (rows[i].change) rows[i].change(lx < r.x + r.w * 0.72f ? -1 : 1);
                    else if (rows[i].act) rows[i].act();
                    break;
                }
            }
            break;
        }
        default: break;
        }
    }

    if (!s_open) return;

    for (size_t i = 0; i < rows.size(); i++) {
        const bool on = int(i) == s_sel;
        s_glow[i] += ((on ? 1.f : 0.f) - s_glow[i]) * std::min(1.f, dt * 12.f);
        const float appear = std::clamp((s_openT - 0.04f * float(i)) * 7.f, 0.f, 1.f);
        const float ease = 1.f - (1.f - appear) * (1.f - appear);
        const Rect& r = rects[i];
        g_skin.drawInsetBar(dl, xf, r, on, s_glow[i], ease);
        const float ty = r.y + (r.h - 24.f) * 0.5f;
        const Color white{1, 1, 1, ease}, dim{0.72f, 0.80f, 1.f, ease};
        g_skin.text.draw(dl, xf, rows[i].name, r.x + (1.f - ease) * 30.f + 26.f, ty, 1.f, on ? white : dim);
        if (rows[i].val) {
            const std::string val = rows[i].val();
            const float right = r.x + (1.f - ease) * 30.f + r.w - 26.f;
            if (on) {
                const float nudge = 2.f * std::sin(g_skin.t * 6.f);
                g_skin.text.draw(dl, xf, ">", right + nudge, ty, 1.f, {1, 0.85f, 0.3f, ease}, 2);
                g_skin.text.draw(dl, xf, "<", right - 34.f - g_skin.text.measure(val, 1.f) - 18.f - nudge, ty, 1.f,
                                 {1, 0.85f, 0.3f, ease}, 0);
            }
            g_skin.text.draw(dl, xf, val, right - 34.f, ty, 1.f, on ? Color{1, 0.93f, 0.55f, ease} : dim, 2);
        }
    }
}

}  // namespace rt::android_ui
#endif
