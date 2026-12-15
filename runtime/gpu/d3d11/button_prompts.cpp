#include "button_prompts.h"

#include "host/gamepad.h"
#include "host/settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace tz {
bool traceEnabled(const char* category);
void logf(const char* format, ...);
}  // namespace tz

namespace tz::gpu::button_prompts {
namespace {

// ---- DXT decoding -------------------------------------------------------------------------
void color565(uint16_t v, int out[3]) {
    out[0] = ((v >> 11) & 31) * 255 / 31;
    out[1] = ((v >> 5) & 63) * 255 / 63;
    out[2] = (v & 31) * 255 / 31;
}

void decodeColor(const uint8_t* block, uint8_t* rgba, uint32_t stride) {
    const uint16_t c0 = uint16_t(block[0] | block[1] << 8), c1 = uint16_t(block[2] | block[3] << 8);
    int palette[4][3];
    color565(c0, palette[0]);
    color565(c1, palette[1]);
    for (int c = 0; c < 3; ++c) {  // DXT2-5 always use the four-colour mode
        palette[2][c] = (2 * palette[0][c] + palette[1][c]) / 3;
        palette[3][c] = (palette[0][c] + 2 * palette[1][c]) / 3;
    }
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const int index = (block[4 + y] >> (x * 2)) & 3;
            uint8_t* p = rgba + y * stride + x * 4;
            for (int c = 0; c < 3; ++c) p[c] = uint8_t(palette[index][c]);
        }
}

void decodeAlpha3(const uint8_t* block, uint8_t* rgba, uint32_t stride) {
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const int nibble = (block[y * 2 + x / 2] >> ((x & 1) * 4)) & 15;
            rgba[y * stride + x * 4 + 3] = uint8_t(nibble * 17);
        }
}

void decodeAlpha5(const uint8_t* block, uint8_t* rgba, uint32_t stride) {
    const int a0 = block[0], a1 = block[1];
    int palette[8] = {a0, a1};
    if (a0 > a1)
        for (int i = 1; i < 7; ++i) palette[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    else {
        for (int i = 1; i < 5; ++i) palette[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        palette[6] = 0;
        palette[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= uint64_t(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) rgba[(i / 4) * stride + (i % 4) * 4 + 3] = uint8_t(palette[(bits >> (3 * i)) & 7]);
}

// ---- Blobs and features -------------------------------------------------------------------
enum Icon : int { A, B, Y, X, RStick, LStick, RT, LT, Start, Back, DPad, Guide, LB, RB, kIcons };
constexpr const char* kIconNames[kIcons] = {"A", "B", "Y", "X", "RS", "LS", "RT", "LT", "Start", "Back", "D-pad", "Guide",
                                            "LB", "RB"};
constexpr int kFeature = 24;
using Feature = std::array<float, kFeature * kFeature * 4>;

struct Blob {
    int x = 0, y = 0, w = 0, h = 0;
    int id = 0;  // label in the blob map
};

struct Found {
    int x, y, w, h;
    Icon icon;
};

struct Image {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t>* rgba = nullptr;
    const uint8_t* at(int x, int y) const { return rgba->data() + (size_t(y) * width + x) * 4; }
    uint8_t* at(int x, int y) { return rgba->data() + (size_t(y) * width + x) * 4; }
};

constexpr int kOpaque = 110;

std::vector<Blob> findBlobs(const Image& image, std::vector<int>& labels) {
    std::vector<Blob> blobs;
    const int w = int(image.width), h = int(image.height);
    labels.assign(size_t(w) * h, 0);
    size_t opaque = 0;
    for (int i = 0; i < w * h; ++i) opaque += (*image.rgba)[size_t(i) * 4 + 3] > kOpaque;
    if (opaque > size_t(w) * h * 6 / 10) return blobs;  // not a picture on a transparent background
    std::vector<int> stack;
    int next = 0;
    for (int start = 0; start < w * h; ++start) {
        if (labels[start] || (*image.rgba)[size_t(start) * 4 + 3] <= kOpaque) continue;
        const int id = ++next;
        int x0 = w, y0 = h, x1 = -1, y1 = -1, count = 0;
        stack.assign(1, start);
        labels[start] = id;
        while (!stack.empty()) {
            const int p = stack.back();
            stack.pop_back();
            const int px = p % w, py = p / w;
            x0 = (std::min)(x0, px), x1 = (std::max)(x1, px), y0 = (std::min)(y0, py), y1 = (std::max)(y1, py);
            ++count;
            const int around[4] = {px > 0 ? p - 1 : -1, px + 1 < w ? p + 1 : -1, py > 0 ? p - w : -1, py + 1 < h ? p + w : -1};
            for (int q : around)
                if (q >= 0 && !labels[q] && (*image.rgba)[size_t(q) * 4 + 3] > kOpaque) {
                    labels[q] = id;
                    stack.push_back(q);
                }
        }
        const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
        if (bw < 12 || bh < 12 || bw > 120 || bh > 96 || bw > bh * 3 || bh > bw * 2) continue;
        if (count * 2 < bw * bh) continue;  // thin shapes: letters, frames
        blobs.push_back({x0, y0, bw, bh, id});
    }
    return blobs;
}

// The blob's pixels (others transparent) scaled to kFeature x kFeature, box-filtered.
Feature feature(const Image& image, const std::vector<int>& labels, int id, int x, int y, int w, int h) {
    Feature f{};
    for (int ty = 0; ty < kFeature; ++ty)
        for (int tx = 0; tx < kFeature; ++tx) {
            const float sx0 = x + tx * float(w) / kFeature, sx1 = x + (tx + 1) * float(w) / kFeature;
            const float sy0 = y + ty * float(h) / kFeature, sy1 = y + (ty + 1) * float(h) / kFeature;
            float sum[4] = {}, weight = 0;
            for (int sy = int(sy0); sy < int(std::ceil(sy1)); ++sy)
                for (int sx = int(sx0); sx < int(std::ceil(sx1)); ++sx) {
                    const float wx = (std::min)(sx1, float(sx + 1)) - (std::max)(sx0, float(sx));
                    const float wy = (std::min)(sy1, float(sy + 1)) - (std::max)(sy0, float(sy));
                    const float k = wx * wy;
                    if (k <= 0) continue;
                    const uint8_t* p = image.at(sx, sy);
                    const bool inside = labels[size_t(sy) * image.width + sx] == id;
                    const float alpha = inside ? p[3] / 255.f : 0.f;
                    for (int c = 0; c < 3; ++c) sum[c] += k * p[c] / 255.f;
                    sum[3] += k * alpha;
                    weight += k;
                }
            float* out = &f[size_t(ty * kFeature + tx) * 4];
            for (int c = 0; c < 4; ++c) out[c] = weight > 0 ? sum[c] / weight : 0;
        }
    return f;
}

float distance(const Feature& a, const Feature& b) {
    float alpha = 0, color = 0, weights = 0;
    for (int i = 0; i < kFeature * kFeature; ++i) {
        const float* p = &a[size_t(i) * 4];
        const float* q = &b[size_t(i) * 4];
        alpha += std::fabs(p[3] - q[3]);
        const float w = (std::min)(p[3], q[3]);
        color += w * (std::fabs(p[0] - q[0]) + std::fabs(p[1] - q[1]) + std::fabs(p[2] - q[2])) / 3;
        weights += w;
    }
    return alpha / (kFeature * kFeature) + (weights > 0 ? color / weights : 1.f);
}

void hsv(const uint8_t* p, float& h, float& s, float& v) {
    const float r = p[0] / 255.f, g = p[1] / 255.f, b = p[2] / 255.f;
    const float mx = (std::max)({r, g, b}), mn = (std::min)({r, g, b}), d = mx - mn;
    v = mx;
    s = mx > 0 ? d / mx : 0;
    if (d <= 0) h = 0;
    else if (mx == r) h = 60 * std::fmod((g - b) / d + 6, 6.f);
    else if (mx == g) h = 60 * ((b - r) / d + 2);
    else h = 60 * ((r - g) / d + 4);
}

// The median hue of a blob's saturated pixels, or -1 when it is mostly grey.
float blobHue(const Image& image, const std::vector<int>& labels, const Blob& blob) {
    std::vector<float> hues;
    int pixels = 0;
    for (int y = blob.y; y < blob.y + blob.h; ++y)
        for (int x = blob.x; x < blob.x + blob.w; ++x) {
            if (labels[size_t(y) * image.width + x] != blob.id) continue;
            ++pixels;
            float h, s, v;
            hsv(image.at(x, y), h, s, v);
            if (s > 0.45f && v > 0.25f) hues.push_back(h);
        }
    if (hues.size() * 10 < size_t(pixels) * 4) return -1;
    std::nth_element(hues.begin(), hues.begin() + hues.size() / 2, hues.end());
    return hues[hues.size() / 2];
}

// ---- State --------------------------------------------------------------------------------
struct Templates {
    bool known = false;
    Feature features[kIcons];
    float aspect[kIcons] = {};
};

std::mutex g_mutex;
Templates g_templates;
uint64_t g_sheetHash = 0;
std::map<uint64_t, std::vector<Found>> g_found;  // by content hash, for every style
std::atomic<uint32_t> g_generation{1};
std::atomic<int> g_lastStyle{-1};

bool isRow(const std::vector<Blob>& row, size_t first) {
    for (size_t i = first + 1; i < first + 4; ++i)
        if (std::abs(row[i].y - row[first].y) > 6 || std::abs(row[i].h - row[first].h) > 6) return false;
    return true;
}

// The icon sheet: A, B, Y, X circles in a row, then R/L sticks, RT, LT, and a row of Start, Back,
// d-pad, guide, LB, RB below (the game's own order). Learns the templates from it.
bool learnSheet(const Image& image, const std::vector<int>& labels, std::vector<Blob> blobs, std::vector<Found>& found) {
    // Rows: blobs whose tops lie within 12 pixels of the row's first one, then left to right.
    std::sort(blobs.begin(), blobs.end(), [](const Blob& a, const Blob& b) { return a.y < b.y; });
    std::vector<int> row(blobs.size());
    for (size_t i = 0, start = 0; i < blobs.size(); ++i) {
        if (blobs[i].y - blobs[start].y > 12) start = i;
        row[i] = int(start);
    }
    std::vector<size_t> order(blobs.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return row[a] != row[b] ? row[a] < row[b] : blobs[a].x < blobs[b].x;
    });
    std::vector<Blob> sorted;
    for (size_t i : order) sorted.push_back(blobs[i]);
    blobs = std::move(sorted);
    for (size_t first = 0; first + kIcons <= blobs.size(); ++first) {
        if (!isRow(blobs, first)) continue;
        const float hues[4] = {blobHue(image, labels, blobs[first]), blobHue(image, labels, blobs[first + 1]),
                               blobHue(image, labels, blobs[first + 2]), blobHue(image, labels, blobs[first + 3])};
        const bool green = hues[0] > 70 && hues[0] < 160, red = hues[1] >= 0 && (hues[1] < 20 || hues[1] > 340);
        const bool yellow = hues[2] > 40 && hues[2] < 70, blue = hues[3] > 190 && hues[3] < 240;
        if (!(green && red && yellow && blue)) continue;
        Templates t;
        for (int i = 0; i < kIcons; ++i) {
            const Blob& b = blobs[first + i];
            t.features[i] = feature(image, labels, b.id, b.x, b.y, b.w, b.h);
            t.aspect[i] = float(b.w) / float(b.h);
            found.push_back({b.x, b.y, b.w, b.h, Icon(i)});
        }
        t.known = true;
        g_templates = t;
        return true;
    }
    return false;
}

uint8_t luma(const uint8_t* p) { return uint8_t((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8); }

// Start (an arrow pointing right) or Back (pointing left): the arrow's broad end holds most of its
// dark pixels, so their centre lies on the side it points away from.
Icon startOrBack(const Image& image, const Blob& blob) {
    double sum = 0, count = 0;
    int x0 = blob.x + blob.w, x1 = blob.x;
    for (int y = blob.y + blob.h / 5; y < blob.y + blob.h - blob.h / 5; ++y)
        for (int x = blob.x + blob.w / 5; x < blob.x + blob.w - blob.w / 5; ++x) {
            const uint8_t* p = image.at(x, y);
            if (p[3] > 200 && luma(p) < 150) sum += x, ++count, x0 = (std::min)(x0, x), x1 = (std::max)(x1, x);
        }
    if (!count) return Start;
    return sum / count < (x0 + x1) / 2.0 ? Start : Back;
}

// Whether a blob's colour fits a face button (green A, red B, yellow Y, blue X).
bool hueFits(Icon icon, float hue) {
    switch (icon) {
    case A: return hue > 70 && hue < 160;
    case B: return hue >= 0 && (hue < 20 || hue > 340);
    case Y: return hue > 40 && hue < 70;
    case X: return hue > 190 && hue < 240;
    default: return true;
    }
}

void classify(const Image& image, const std::vector<int>& labels, const std::vector<Blob>& blobs, std::vector<Found>& found) {
    for (const Blob& blob : blobs) {
        const float aspect = float(blob.w) / float(blob.h);
        const Feature f = feature(image, labels, blob.id, blob.x, blob.y, blob.w, blob.h);
        float best = 1e9f, second = 1e9f;
        int bestIcon = -1;
        for (int i = 0; i < kIcons; ++i) {
            if (std::fabs(aspect / g_templates.aspect[i] - 1) > 0.25f) continue;
            const float d = distance(f, g_templates.features[i]);
            if (d < best) second = best, best = d, bestIcon = i;
            else if (d < second) second = d;
        }
                // Start and Back differ only in the arrow's direction: told apart by that.
        const bool arrow = bestIcon == Start || bestIcon == Back;
        if (arrow && best < 0.12f) {
            found.push_back({blob.x, blob.y, blob.w, blob.h, startOrBack(image, blob)});
            continue;
        }
        if (bestIcon >= 0 && best < 0.2f && second - best > 0.06f &&
            (bestIcon > X || hueFits(Icon(bestIcon), blobHue(image, labels, blob)))) {
            found.push_back({blob.x, blob.y, blob.w, blob.h, Icon(bestIcon)});
            continue;
        }
        // A circle touching a neighbouring letter: try round windows along the blob.
        if (aspect < 1.2f) continue;
        float windowBest = 1e9f;
        Found windowFound{};
        for (int x = blob.x; x + blob.h <= blob.x + blob.w; x += 2) {
            const Feature g = feature(image, labels, blob.id, x, blob.y, blob.h, blob.h);
            for (int i : {A, B, X, Y}) {
                const float d = distance(g, g_templates.features[i]);
                if (d < windowBest) windowBest = d, windowFound = {x, blob.y, blob.h, blob.h, Icon(i)};
            }
        }
        if (windowBest < 0.18f) {
            Blob window = blob;
            window.x = windowFound.x, window.w = windowFound.w;
            if (hueFits(windowFound.icon, blobHue(image, labels, window))) found.push_back(windowFound);
        }
    }
}

// ---- Drawing ------------------------------------------------------------------------------
struct Point {
    float x, y;
};
using Stroke = std::vector<Point>;
struct Glyph {
    float width;
    std::vector<Stroke> strokes;
};

Stroke arc(float cx, float cy, float r, float from, float to, std::initializer_list<Point> before = {},
           std::initializer_list<Point> after = {}) {
    Stroke s(before);
    for (int i = 0; i <= 10; ++i) {
        const float a = (from + (to - from) * i / 10) * 3.14159265f / 180;
        s.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
    }
    s.insert(s.end(), after);
    return s;
}

// Letters in a box 1 unit tall (y down).
const Glyph* glyph(char c) {
    static const std::map<char, Glyph> glyphs = [] {
        std::map<char, Glyph> g;
        g['A'] = {0.7f, {{{0, 1}, {0.35f, 0}, {0.7f, 1}}, {{0.14f, 0.64f}, {0.56f, 0.64f}}}};
        g['B'] = {0.62f, {{{0, 0}, {0, 1}}, arc(0.36f, 0.25f, 0.25f, -90, 90, {{0, 0}}, {{0, 0.5f}}),
                          arc(0.37f, 0.75f, 0.25f, -90, 90, {{0, 0.5f}}, {{0, 1}})}};
        g['X'] = {0.7f, {{{0, 0}, {0.7f, 1}}, {{0.7f, 0}, {0, 1}}}};
        g['Y'] = {0.7f, {{{0, 0}, {0.35f, 0.5f}, {0.7f, 0}}, {{0.35f, 0.5f}, {0.35f, 1}}}};
        g['L'] = {0.55f, {{{0, 0}, {0, 1}, {0.55f, 1}}}};
        g['R'] = {0.62f, {arc(0.36f, 0.25f, 0.25f, -90, 90, {{0, 1}, {0, 0}}, {{0, 0.5f}}), {{0.3f, 0.5f}, {0.62f, 1}}}};
        g['Z'] = {0.62f, {{{0, 0}, {0.62f, 0}, {0, 1}, {0.62f, 1}}}};
        g['1'] = {0.5f, {{{0.08f, 0.2f}, {0.3f, 0}, {0.3f, 1}}, {{0.05f, 1}, {0.5f, 1}}}};
        g['2'] = {0.62f, {arc(0.31f, 0.3f, 0.29f, 200, 375, {}, {{0, 1}, {0.62f, 1}})}};
        g['+'] = {0.7f, {{{0, 0.5f}, {0.7f, 0.5f}}, {{0.35f, 0.15f}, {0.35f, 0.85f}}}};
        g['-'] = {0.7f, {{{0, 0.5f}, {0.7f, 0.5f}}}};
        g['='] = {0.7f, {{{0, 0.22f}, {0.7f, 0.22f}}, {{0, 0.5f}, {0.7f, 0.5f}}, {{0, 0.78f}, {0.7f, 0.78f}}}};  // menu
        g['^'] = {0.6f, {{{0.3f, 1}, {0.3f, 0.05f}}, {{0.05f, 0.3f}, {0.3f, 0.02f}, {0.55f, 0.3f}}}};               // share
        return g;
    }();
    auto it = glyphs.find(c);
    return it == glyphs.end() ? nullptr : &it->second;
}

float segmentDistance(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float len = dx * dx + dy * dy;
    const float t = len > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len, 0.f, 1.f) : 0.f;
    const float ex = p.x - (a.x + t * dx), ey = p.y - (a.y + t * dy);
    return std::sqrt(ex * ex + ey * ey);
}

// A shape test in a unit square centred at 0 (inside -> true), drawn with 4x4 supersampling.
template <typename Inside>
void paint(Image& image, float cx, float cy, float size, const uint8_t color[3], int x0, int y0, int x1, int y1,
           Inside inside) {
    x0 = (std::max)(x0, 0), y0 = (std::max)(y0, 0);
    x1 = (std::min)(x1, int(image.width)), y1 = (std::min)(y1, int(image.height));
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            int hits = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                    hits += inside(Point{(x + (sx + 0.5f) / 4 - cx) / size, (y + (sy + 0.5f) / 4 - cy) / size});
            if (!hits) continue;
            uint8_t* p = image.at(x, y);
            const float k = hits / 16.f;
            for (int c = 0; c < 3; ++c) p[c] = uint8_t(p[c] + (color[c] - p[c]) * k + 0.5f);
        }
}

// Text centred in a box (box height = letter height unless the text is too wide).
void drawText(Image& image, const std::string& text, float cx, float cy, float boxW, float boxH, const uint8_t color[3]) {
    float width = 0;
    std::vector<const Glyph*> glyphs;
    for (char c : text)
        if (const Glyph* g = glyph(c)) {
            width += (glyphs.empty() ? 0 : 0.22f) + g->width;
            glyphs.push_back(g);
        }
    if (glyphs.empty()) return;
    const float stroke = 0.17f;
    float scale = (std::min)(boxH / (1 + stroke), boxW / (width + stroke));
    const float left = cx - width * scale / 2, top = cy - scale / 2;
    float x = left;
    for (const Glyph* g : glyphs) {
        const float ox = x, oy = top;
        paint(image, 0, 0, 1, color, int(ox - scale), int(oy - scale), int(ox + (g->width + 1) * scale) + 1,
              int(oy + 2 * scale) + 1, [&](Point p) {
                  const Point q{(p.x - ox) / scale, (p.y - oy) / scale};
                  for (const Stroke& s : g->strokes)
                      for (size_t i = 0; i + 1 < s.size(); ++i)
                          if (segmentDistance(q, s[i], s[i + 1]) < stroke / 2) return true;
                  return false;
              });
        x += (g->width + 0.22f) * scale;
    }
}

// A coloured face button: the body turns dark grey (keeping its shading), then the symbol.
void drawFace(Image& image, const std::vector<int>* labels, const Found& f, Style style) {
    const float cx = f.x + f.w / 2.f, cy = f.y + f.h / 2.f, r = (std::min)(f.w, f.h) / 2.f;
    std::vector<float> body;
    for (int y = f.y; y < f.y + f.h; ++y)
        for (int x = f.x; x < f.x + f.w; ++x) {
            float h, s, v;
            hsv(image.at(x, y), h, s, v);
            if (image.at(x, y)[3] > kOpaque && s > 0.35f) body.push_back(v);
        }
    if (body.empty()) return;
    std::nth_element(body.begin(), body.begin() + body.size() / 2, body.end());
    const float median = body[body.size() / 2];
    const float base = style == Style::PlayStation ? 40 : 66;
    for (int y = f.y; y < f.y + f.h; ++y)
        for (int x = f.x; x < f.x + f.w; ++x) {
            uint8_t* p = image.at(x, y);
            if (!p[3]) continue;
            if (labels && (*labels)[size_t(y) * image.width + x] == 0 && p[3] > kOpaque) continue;
            float h, s, v;
            hsv(p, h, s, v);
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            if (dx * dx + dy * dy > (r + 1) * (r + 1)) continue;  // neighbouring text in the corners
            const bool inner = dx * dx + dy * dy < r * r * 0.6f;
            float shade;
            if (v < 0.3f) shade = v / 0.3f * 0.7f;                         // outline
            else if (inner && s < 0.3f) shade = 1;                         // the letter
            else if (inner) shade = std::clamp(v / median, 0.85f, 1.15f);  // its soft edge, body
            else shade = std::clamp(v / median, 0.6f, 1.35f);              // rim
            const float g = std::clamp(base * shade, 0.f, 255.f);
            p[0] = uint8_t(g), p[1] = uint8_t(g), p[2] = uint8_t(g * 1.08f > 255 ? 255 : g * 1.08f);
        }
    if (style == Style::PlayStation) {
        // Positions: A south = cross, B east = circle, X west = square, Y north = triangle.
        static const uint8_t blue[3] = {126, 166, 232}, red[3] = {236, 104, 104}, pink[3] = {226, 148, 200},
                             green[3] = {72, 208, 168};
        const float size = r * 1.15f, t = 0.16f;
        const int x0 = f.x, y0 = f.y, x1 = f.x + f.w, y1 = f.y + f.h;
        switch (f.icon) {
        case A:
            paint(image, cx, cy, size, blue, x0, y0, x1, y1, [&](Point p) {
                return segmentDistance(p, {-0.32f, -0.32f}, {0.32f, 0.32f}) < t / 2 ||
                       segmentDistance(p, {-0.32f, 0.32f}, {0.32f, -0.32f}) < t / 2;
            });
            break;
        case B:
            paint(image, cx, cy, size, red, x0, y0, x1, y1, [&](Point p) {
                const float d = std::sqrt(p.x * p.x + p.y * p.y);
                return std::fabs(d - 0.32f) < t / 2;
            });
            break;
        case X:
            paint(image, cx, cy, size, pink, x0, y0, x1, y1, [&](Point p) {
                const float m = (std::max)(std::fabs(p.x), std::fabs(p.y));
                return std::fabs(m - 0.28f) < t / 2;
            });
            break;
        default:
            paint(image, cx, cy, size, green, x0, y0, x1, y1, [&](Point p) {
                const Point a{0, -0.34f}, b{-0.33f, 0.24f}, c{0.33f, 0.24f};
                return segmentDistance(p, a, b) < t / 2 || segmentDistance(p, b, c) < t / 2 ||
                       segmentDistance(p, c, a) < t / 2;
            });
            break;
        }
    } else {
        // Nintendo's letters sit the other way round: south B, east A, west Y, north X.
        static const uint8_t white[3] = {240, 240, 240};
        const char* letter = f.icon == A ? "B" : f.icon == B ? "A" : f.icon == X ? "Y" : "X";
        drawText(image, letter, cx, cy, r * 1.0f, r * 0.95f, white);
    }
}

// LB/RB/LT/RT and Start/Back: the light body keeps its shape; its dark marking is painted over with
// the body colour and the new label drawn in the marking's colour.
void drawLabelled(Image& image, const Found& f, Style style) {
    std::vector<uint8_t> values;
    for (int y = f.y; y < f.y + f.h; ++y)
        for (int x = f.x; x < f.x + f.w; ++x)
            if (image.at(x, y)[3] > 200) values.push_back(luma(image.at(x, y)));
    if (values.size() < 20) return;
    std::sort(values.begin(), values.end());
    const int body = values[values.size() * 3 / 4];
    const int ix0 = f.x + f.w * 18 / 100, ix1 = f.x + f.w - f.w * 18 / 100;
    const int iy0 = f.y + f.h * 18 / 100, iy1 = f.y + f.h - f.h * 18 / 100;
    int mx0 = ix1, my0 = iy1, mx1 = ix0, my1 = iy0, marks = 0;
    int markSum[3] = {}, bodySum[3] = {}, bodyCount = 0;
    for (int y = iy0; y < iy1; ++y)
        for (int x = ix0; x < ix1; ++x) {
            const uint8_t* p = image.at(x, y);
            if (p[3] <= 200) continue;
            if (luma(p) < body - 50) {
                mx0 = (std::min)(mx0, x), mx1 = (std::max)(mx1, x), my0 = (std::min)(my0, y), my1 = (std::max)(my1, y);
                for (int c = 0; c < 3; ++c) markSum[c] += p[c];
                ++marks;
            } else if (luma(p) >= body - 20) {
                for (int c = 0; c < 3; ++c) bodySum[c] += p[c];
                ++bodyCount;
            }
        }
    if (!marks || !bodyCount) return;
    uint8_t mark[3], fill[3];
    for (int c = 0; c < 3; ++c) mark[c] = uint8_t(markSum[c] / marks), fill[c] = uint8_t(bodySum[c] / bodyCount);
    // Cover the marking (and its soft edge) with the body colour.
    for (int y = (std::max)(iy0, my0 - 1); y <= (std::min)(iy1 - 1, my1 + 1); ++y)
        for (int x = (std::max)(ix0, mx0 - 1); x <= (std::min)(ix1 - 1, mx1 + 1); ++x) {
            uint8_t* p = image.at(x, y);
            if (p[3] > 200 && luma(p) < body - 8) std::memcpy(p, fill, 3);
        }
    const bool ps = style == Style::PlayStation;
    const char* label = "";
    switch (f.icon) {
    case LB: label = ps ? "L1" : "L"; break;
    case RB: label = ps ? "R1" : "R"; break;
    case LT: label = ps ? "L2" : "ZL"; break;
    case RT: label = ps ? "R2" : "ZR"; break;
    case Start: label = ps ? "=" : "+"; break;
    default: label = ps ? "^" : "-"; break;
    }
    const float cx = (mx0 + mx1 + 1) / 2.f, cy = (my0 + my1 + 1) / 2.f;
    const float boxW = float(ix1 - ix0) * 0.95f, boxH = float(my1 - my0 + 1) * (f.icon == Start || f.icon == Back ? 0.9f : 1.f);
    drawText(image, label, cx, cy, boxW, boxH, mark);
}

void draw(Image& image, const std::vector<Found>& found, Style style, bool sheet) {
    for (const Found& f : found) {
        switch (f.icon) {
        case A: case B: case X: case Y: drawFace(image, nullptr, f, style); break;
        case LB: case RB: case LT: case RT: case Start: case Back: drawLabelled(image, f, style); break;
        default: break;
        }
        // The icon sheet writes START and BACK under their buttons: no such words on other pads.
        if (sheet && (f.icon == Start || f.icon == Back))
            for (int y = f.y + f.h; y < (std::min)(int(image.height), f.y + f.h + f.h / 2); ++y)
                for (int x = (std::max)(0, f.x - 6); x < (std::min)(int(image.width), f.x + f.w + 6); ++x)
                    image.at(x, y)[3] = 0;
    }
}

}  // namespace

void decodeBlocks(uint32_t format, uint32_t width, uint32_t height, const uint8_t* blocks, std::vector<uint8_t>& rgba) {
    rgba.assign(size_t(width) * height * 4, 255);
    const uint32_t stride = width * 4;
    for (uint32_t by = 0; by < height / 4; ++by)
        for (uint32_t bx = 0; bx < width / 4; ++bx) {
            const uint8_t* block = blocks + (size_t(by) * (width / 4) + bx) * 16;
            uint8_t* out = rgba.data() + size_t(by) * 4 * stride + bx * 16;
            if (format == 19) decodeAlpha3(block, out, stride);
            else decodeAlpha5(block, out, stride);
            decodeColor(block + 8, out, stride);
        }
}

Style style() {
    const int chosen = host::settings().buttonPrompts;
    if (chosen >= 1 && chosen <= 3) return Style(chosen - 1);
    switch (host::lastControllerFamily()) {
    case host::ControllerFamily::PlayStation: return Style::PlayStation;
    case host::ControllerFamily::Nintendo: return Style::Nintendo;
    default: return Style::Xbox;
    }
}

uint32_t generation() {
    const int now = int(style());
    const int before = g_lastStyle.exchange(now);
    if (before != now && before != -1) {
        logf("[prompts] button prompts: %s", now == 1 ? "PlayStation" : now == 2 ? "Nintendo" : "Xbox");
        ++g_generation;
    }
    return g_generation.load();
}

bool restyle(uint32_t format, uint32_t width, uint32_t height, const uint8_t* blocks, size_t size, uint64_t contentHash,
             std::vector<uint8_t>& rgba) {
    const Style current = style();
    if (current == Style::Xbox || (format != 19 && format != 20) || width < 16 || height < 16 || width > 1024 ||
        height > 1024 || size < size_t(width / 4) * (height / 4) * 16)
        return false;
    std::lock_guard lock(g_mutex);
    std::vector<Found> found;
    bool sheet = false;
    if (auto it = g_found.find(contentHash); it != g_found.end()) {
        if (it->second.empty()) return false;
        found = it->second;
        sheet = contentHash == g_sheetHash;
        decodeBlocks(format, width, height, blocks, rgba);
    } else {
        decodeBlocks(format, width, height, blocks, rgba);
        Image image{width, height, &rgba};
        std::vector<int> labels;
        const std::vector<Blob> blobs = findBlobs(image, labels);
        if (blobs.empty()) {
            g_found[contentHash] = {};
            return false;
        }
        if (!g_templates.known) {
            if (!learnSheet(image, labels, blobs, found)) return false;  // looked at again once the sheet is known
            g_sheetHash = contentHash;
            sheet = true;
            logf("[prompts] learned the button icons from a %ux%u texture", width, height);
            ++g_generation;  // textures seen before now get searched
        } else {
            classify(image, labels, blobs, found);
        }
        g_found[contentHash] = found;
        if (traceEnabled("prompts"))
            for (const Found& f : found)
                logf("[prompts] %016llx %ux%u: %s at %d,%d %dx%d", (unsigned long long)contentHash, width, height,
                     kIconNames[f.icon], f.x, f.y, f.w, f.h);
        if (found.empty()) return false;
    }
    Image image{width, height, &rgba};
    draw(image, found, current, sheet);
    return true;
}

}  // namespace tz::gpu::button_prompts
