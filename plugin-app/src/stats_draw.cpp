// Native 1280x480 RGBA8888 software renderer for MINI Stats (Plan B, EntryNav2 C++98).
// Transparent background lets MINI ID6L's live ambient wallpaper shine around glass panels.
#include "stats_draw.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace mstats {
namespace {

typedef unsigned char Byte;
typedef unsigned Color;

const int kW = 1280;
const int kH = 480;
const int kSafeL = 4;
const int kSafeW = 1096; // x = 4..1100: 66px clear of left cyan arc (-62) & 22px clear of right '>' disc (1122) / 11px clear of halo
const int kSafeR = kSafeL + kSafeW; // 1100
const int kRingCx = 508; // aligned close to physical MINI F56 circular console center (~496..500)

// Exact MINI ID6L OEM colors (decoded from runtime.tar colorregistry.pbc)
const Color kWhite      = 0xFFFFFF;
const Color kInfoActive = 0xA6C3CC;
const Color kInfoMuted  = 0x8EAAB3;
const Color kInactive   = 0x98A5A9;
const Color kAmber      = 0xFF9D00;
const Color kSport      = 0xFF4B00;
const Color kGreen      = 0x56D600;
const Color kGreenSoft  = 0x78CE42;
const Color kAccept     = 0x00DA31;
const Color kRed        = 0xFF3B30;
const Color kRedSoft    = 0xFF8A80;
const Color kIce        = 0x77C0FD;
const Color kNotify     = 0xDEF0F6;
const Color kBorderDef  = 0x7995AF;

const double kPi = 3.14159265358979323846;

struct Glyph {
    unsigned code;
    int n, w, h, x, y, adv, start;
};

#include "stats_atlas.inc"
#include "topview_rgba.inc"

unsigned g_missingGlyphs = 0;

inline double dmin(double a, double b) { return a < b ? a : b; }
inline double dmax(double a, double b) { return a > b ? a : b; }
inline double sat(double x) { return dmax(0.0, dmin(1.0, x)); }
inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

const Glyph* findGlyph(unsigned code, int sz) {
    int lo = 0, hi = kAtlasGlyphCount;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        const Glyph& g = kAtlasGlyphs[mid];
        if (g.n < sz || (g.n == sz && g.code < code)) {
            lo = mid + 1;
        } else if (g.n == sz && g.code == code) {
            return &g;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

inline int glyphAlpha(const Glyph& g, int x, int y) {
    int i = g.w * y + x;
    int b = kAtlasCov[g.start + (i >> 1)];
    return ((i & 1) ? (b & 15) : (b >> 4)) * 17;
}

unsigned decodeUtf8(const char*& p) {
    unsigned c = static_cast<Byte>(*p++);
    if (c < 0x80) return c;
    int n = (c >= 0xF0) ? 3 : (c >= 0xE0 ? 2 : 1);
    c &= static_cast<unsigned>((1 << (6 - n)) - 1);
    while (n-- > 0 && (*p & 0xC0) == 0x80) {
        c = (c << 6) | static_cast<unsigned>(static_cast<Byte>(*p++) & 0x3F);
    }
    return c;
}

enum Align { kAlignLeft = 0, kAlignCenter = 1, kAlignRight = 2 };
enum PanelTint { kTintNormal = 0, kTintAccent = 1, kTintAlert = 2 };

struct Canvas {
    Byte* buf;

    explicit Canvas(Byte* rgba) : buf(rgba) {}

    inline void pix(int x, int y, Color c, int a) {
        if (a <= 0 || x < 0 || x >= kW || y < 0 || y >= kH) return;
        Byte* p = buf + 4 * (y * kW + x);
        if (a >= 255 || p[3] == 0) {
            p[0] = static_cast<Byte>((c >> 16) & 255);
            p[1] = static_cast<Byte>((c >> 8) & 255);
            p[2] = static_cast<Byte>(c & 255);
            p[3] = static_cast<Byte>(a >= 255 ? 255 : a);
            return;
        }
        int sa = a, da = p[3], inv = 255 - sa;
        int outA = sa + (da * inv + 127) / 255;
        if (outA <= 0) return;
        int denom = outA * 255;
        int sr = (c >> 16) & 255;
        int sg = (c >> 8) & 255;
        int sb = c & 255;
        p[0] = static_cast<Byte>((sr * sa * 255 + p[0] * da * inv) / denom);
        p[1] = static_cast<Byte>((sg * sa * 255 + p[1] * da * inv) / denom);
        p[2] = static_cast<Byte>((sb * sa * 255 + p[2] * da * inv) / denom);
        p[3] = static_cast<Byte>(outA);
    }

    void fillRect(int x, int y, int w, int h, Color c, int a) {
        int x0 = iclamp(x, 0, kW), y0 = iclamp(y, 0, kH);
        int x1 = iclamp(x + w, 0, kW), y1 = iclamp(y + h, 0, kH);
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                pix(px, py, c, a);
            }
        }
    }

    // Signed distance to a rounded box centered at (cx, cy) with half-extents (hx, hy) and radius r.
    static double sdRoundBox(double px, double py, double cx, double cy, double hx, double hy, double r) {
        double qx = fabs(px - cx) - (hx - r);
        double qy = fabs(py - cy) - (hy - r);
        double ox = dmax(qx, 0.0), oy = dmax(qy, 0.0);
        return sqrt(ox * ox + oy * oy) + dmin(dmax(qx, qy), 0.0) - r;
    }

    void fillRoundRectGrad(int x, int y, int w, int h, double r,
                           Color topC, int topA, Color botC, int botA) {
        if (w <= 0 || h <= 0) return;
        double cx = x + w * 0.5, cy = y + h * 0.5;
        double hx = w * 0.5, hy = h * 0.5;
        if (r > hx) r = hx;
        if (r > hy) r = hy;
        int x0 = iclamp(x - 1, 0, kW), y0 = iclamp(y - 1, 0, kH);
        int x1 = iclamp(x + w + 1, 0, kW), y1 = iclamp(y + h + 1, 0, kH);
        int tr = (topC >> 16) & 255, tg = (topC >> 8) & 255, tb = topC & 255;
        int br = (botC >> 16) & 255, bg = (botC >> 8) & 255, bb = botC & 255;
        double invH = (h > 1) ? (1.0 / static_cast<double>(h - 1)) : 0.0;
        for (int py = y0; py < y1; ++py) {
            double t = sat((py - y) * invH);
            Color rc = (static_cast<unsigned>(tr + (br - tr) * t + 0.5) << 16) |
                       (static_cast<unsigned>(tg + (bg - tg) * t + 0.5) << 8) |
                        static_cast<unsigned>(tb + (bb - tb) * t + 0.5);
            int ra = static_cast<int>(topA + (botA - topA) * t + 0.5);
            // Fast path for flat middle interior rows
            double dyEdge = dmin(py - y, (y + h - 1) - py);
            if (dyEdge > r + 1.5 && x >= 0 && x + w <= kW) {
                for (int px = x; px < x + w; ++px) pix(px, py, rc, ra);
                continue;
            }
            for (int px = x0; px < x1; ++px) {
                double d = sdRoundBox(px + 0.5, py + 0.5, cx, cy, hx, hy, r);
                double cov = sat(0.5 - d);
                if (cov > 0.0) pix(px, py, rc, static_cast<int>(ra * cov + 0.5));
            }
        }
    }

    void fillRoundRect(int x, int y, int w, int h, double r, Color c, int a) {
        fillRoundRectGrad(x, y, w, h, r, c, a, c, a);
    }

    void strokeRoundRect(int x, int y, int w, int h, double r, Color c, int a, double lineW = 1.0) {
        if (w <= 0 || h <= 0) return;
        double cx = x + w * 0.5, cy = y + h * 0.5;
        double hx = w * 0.5, hy = h * 0.5;
        if (r > hx) r = hx;
        if (r > hy) r = hy;
        double halfW = lineW * 0.5;
        int x0 = iclamp(x - 2, 0, kW), y0 = iclamp(y - 2, 0, kH);
        int x1 = iclamp(x + w + 2, 0, kW), y1 = iclamp(y + h + 2, 0, kH);
        for (int py = y0; py < y1; ++py) {
            bool midY = (py > y + static_cast<int>(r) + 2 && py < y + h - static_cast<int>(r) - 3);
            for (int px = x0; px < x1; ++px) {
                if (midY && px > x + 2 && px < x + w - 3) {
                    px = x + w - 3;
                    continue;
                }
                double d = fabs(sdRoundBox(px + 0.5, py + 0.5, cx, cy, hx, hy, r)) - halfW;
                double cov = sat(0.5 - d);
                if (cov > 0.0) pix(px, py, c, static_cast<int>(a * cov + 0.5));
            }
        }
    }

    void drawPanel(int x, int y, int w, int h, double r, PanelTint tint,
                   Color borderC = kBorderDef, int borderA = 92, Color leftBarC = 0) {
        if (tint == kTintAccent) {
            fillRoundRectGrad(x, y, w, h, r, 0x1E5670, 133, 0x122434, 168);
        } else if (tint == kTintAlert) {
            fillRoundRectGrad(x, y, w, h, r, 0x541818, 112, 0x1C1014, 168);
        } else {
            fillRoundRectGrad(x, y, w, h, r, 0x224157, 112, 0x0E1A26, 173);
        }
        strokeRoundRect(x, y, w, h, r, borderC, borderA, 1.0);
        if (leftBarC != 0) {
            fillRoundRect(x + 2, y + 8, 3, h - 16, 1.5, leftBarC, 255);
        }
    }

    void fillCircle(double cx, double cy, double r, Color c, int a) {
        int x0 = iclamp(static_cast<int>(floor(cx - r - 1)), 0, kW);
        int y0 = iclamp(static_cast<int>(floor(cy - r - 1)), 0, kH);
        int x1 = iclamp(static_cast<int>(ceil(cx + r + 1)), 0, kW);
        int y1 = iclamp(static_cast<int>(ceil(cy + r + 1)), 0, kH);
        for (int py = y0; py < y1; ++py) {
            double dy = py + 0.5 - cy;
            for (int px = x0; px < x1; ++px) {
                double dx = px + 0.5 - cx;
                double cov = sat(r + 0.5 - sqrt(dx * dx + dy * dy));
                if (cov > 0.0) pix(px, py, c, static_cast<int>(a * cov + 0.5));
            }
        }
    }

    void strokeCircle(double cx, double cy, double r, Color c, int a, double lineW = 1.0) {
        double halfW = lineW * 0.5;
        int x0 = iclamp(static_cast<int>(floor(cx - r - halfW - 1)), 0, kW);
        int y0 = iclamp(static_cast<int>(floor(cy - r - halfW - 1)), 0, kH);
        int x1 = iclamp(static_cast<int>(ceil(cx + r + halfW + 1)), 0, kW);
        int y1 = iclamp(static_cast<int>(ceil(cy + r + halfW + 1)), 0, kH);
        for (int py = y0; py < y1; ++py) {
            double dy = py + 0.5 - cy;
            for (int px = x0; px < x1; ++px) {
                double dx = px + 0.5 - cx;
                double d = fabs(sqrt(dx * dx + dy * dy) - r) - halfW;
                double cov = sat(0.5 - d);
                if (cov > 0.0) pix(px, py, c, static_cast<int>(a * cov + 0.5));
            }
        }
    }

    static double sdSeg(double px, double py, double ax, double ay, double bx, double by) {
        double pax = px - ax, pay = py - ay;
        double bax = bx - ax, bay = by - ay;
        double denom = bax * bax + bay * bay;
        double h = (denom > 1e-9) ? sat((pax * bax + pay * bay) / denom) : 0.0;
        double dx = pax - bax * h, dy = pay - bay * h;
        return sqrt(dx * dx + dy * dy);
    }

    void drawCheckmark(double cx, double cy, double scale, Color c, int a, double lineW = 2.4) {
        double x0 = cx - 5.2 * scale, y0 = cy + 0.3 * scale;
        double x1 = cx - 1.3 * scale, y1 = cy + 4.3 * scale;
        double x2 = cx + 5.8 * scale, y2 = cy - 4.0 * scale;
        double halfW = lineW * 0.5;
        int bx0 = iclamp(static_cast<int>(floor(cx - 8.0 * scale - halfW)), 0, kW);
        int by0 = iclamp(static_cast<int>(floor(cy - 7.0 * scale - halfW)), 0, kH);
        int bx1 = iclamp(static_cast<int>(ceil(cx + 8.0 * scale + halfW)), 0, kW);
        int by1 = iclamp(static_cast<int>(ceil(cy + 7.0 * scale + halfW)), 0, kH);
        for (int py = by0; py < by1; ++py) {
            for (int px = bx0; px < bx1; ++px) {
                double d1 = sdSeg(px + 0.5, py + 0.5, x0, y0, x1, y1);
                double d2 = sdSeg(px + 0.5, py + 0.5, x1, y1, x2, y2);
                double d = (d1 < d2 ? d1 : d2) - halfW;
                double cov = sat(0.5 - d);
                if (cov > 0.0) pix(px, py, c, static_cast<int>(a * cov + 0.5));
            }
        }
    }

    void drawSpotlight(double cx, double cy, double rIn, double rOut) {
        int x0 = iclamp(static_cast<int>(floor(cx - rOut - 1)), 0, kW);
        int y0 = iclamp(static_cast<int>(floor(cy - rOut - 1)), 0, kH);
        int x1 = iclamp(static_cast<int>(ceil(cx + rOut + 1)), 0, kW);
        int y1 = iclamp(static_cast<int>(ceil(cy + rOut + 1)), 0, kH);
        double span = rOut - rIn;
        if (span <= 0.0) return;
        for (int py = y0; py < y1; ++py) {
            double dy = py + 0.5 - cy;
            for (int px = x0; px < x1; ++px) {
                double dx = px + 0.5 - cx;
                double dist = sqrt(dx * dx + dy * dy);
                if (dist >= rOut) continue;
                double t = sat((dist - rIn) / span);
                Color col;
                int a;
                if (t < 0.56) {
                    double u = t / 0.56;
                    int r = static_cast<int>(166 + (66 - 166) * u);
                    int g = static_cast<int>(214 + (124 - 214) * u);
                    int b = static_cast<int>(240 + (164 - 240) * u);
                    col = (static_cast<unsigned>(r) << 16) | (static_cast<unsigned>(g) << 8) | static_cast<unsigned>(b);
                    a = static_cast<int>(138 + (66 - 138) * u);
                } else {
                    double u = (t - 0.56) / 0.44;
                    col = 0x427CA4;
                    a = static_cast<int>(66 * (1.0 - u));
                }
                if (a > 0) pix(px, py, col, a);
            }
        }
    }

    void drawSegmentedRing(double cx, double cy, double rIn, double rOut, int segs, Color c) {
        int x0 = iclamp(static_cast<int>(floor(cx - rOut - 2)), 0, kW);
        int y0 = iclamp(static_cast<int>(floor(cy - rOut - 2)), 0, kH);
        int x1 = iclamp(static_cast<int>(ceil(cx + rOut + 2)), 0, kW);
        int y1 = iclamp(static_cast<int>(ceil(cy + rOut + 2)), 0, kH);
        double step = 2.0 * kPi / static_cast<double>(segs);
        double duty = 0.64;
        for (int py = y0; py < y1; ++py) {
            double dy = py + 0.5 - cy;
            for (int px = x0; px < x1; ++px) {
                double dx = px + 0.5 - cx;
                double r = sqrt(dx * dx + dy * dy);
                if (r < rIn - 1.0 || r > rOut + 1.0) continue;
                double rCov = sat(dmin(r - rIn, rOut - r) + 0.5);
                if (rCov <= 0.0) continue;
                double ang = atan2(dy, dx) + kPi * 0.5;
                if (ang < 0.0) ang += 2.0 * kPi;
                double pos = ang / step;
                int idx = static_cast<int>(floor(pos));
                double frac = pos - idx;
                double segRad = r * step;
                // Compute signed angular pixel distance to the nearest segment (handling seam wrap to idx+1)
                double sDist;
                int bestIdx = idx;
                if (frac <= duty) {
                    sDist = dmin(frac, duty - frac) * segRad;
                } else {
                    double toCur = (frac - duty) * segRad;
                    double toNext = (1.0 - frac) * segRad;
                    if (toNext < toCur) {
                        sDist = -toNext;
                        bestIdx = (idx + 1) % segs;
                    } else {
                        sDist = -toCur;
                    }
                }
                double aCov = sat(sDist + 0.5);
                if (aCov <= 0.0) continue;
                double a0 = (bestIdx / static_cast<double>(segs)) * 2.0 * kPi - kPi * 0.5;
                double fade = 0.55 + 0.45 * cos(a0 + kPi * 0.15);
                int alpha = static_cast<int>(255.0 * (0.42 + 0.58 * fade) * rCov * aCov + 0.5);
                if (alpha > 0) pix(px, py, c, alpha);
            }
        }
    }

    void blitTopview(int cx, int cy) {
        int x0 = cx - kTopviewW / 2;
        int y0 = cy - kTopviewH / 2;
        for (int sy = 0; sy < kTopviewH; ++sy) {
            for (int sx = 0; sx < kTopviewW; ++sx) {
                const Byte* sp = kTopviewRGBA + 4 * (sy * kTopviewW + sx);
                int a = sp[3];
                if (a == 0) continue;
                // Gentle studio lift (brightness 1.22, contrast 1.06) matching Plan B preview
                int r = iclamp(static_cast<int>(((sp[0] * 1.22 - 128.0) * 1.06) + 128.0 + 0.5), 0, 255);
                int g = iclamp(static_cast<int>(((sp[1] * 1.22 - 128.0) * 1.06) + 128.0 + 0.5), 0, 255);
                int b = iclamp(static_cast<int>(((sp[2] * 1.22 - 128.0) * 1.06) + 128.0 + 0.5), 0, 255);
                Color col = (static_cast<unsigned>(r) << 16) | (static_cast<unsigned>(g) << 8) | static_cast<unsigned>(b);
                pix(x0 + sx, y0 + sy, col, a);
            }
        }
    }

    void drawSegmentedBar(int x, int y, int w, int h, double frac, Color c, int segs = 20, int minLit = 0) {
        double clamped = sat(frac);
        int gap = 3;
        double sw = static_cast<double>(w - gap * (segs - 1)) / static_cast<double>(segs);
        int lit = static_cast<int>(clamped * segs + 0.5);
        if (lit < minLit) lit = minLit;
        for (int i = 0; i < segs; ++i) {
            int sx = x + static_cast<int>(i * (sw + gap) + 0.5);
            int iw = static_cast<int>(sw + 0.5);
            if (i < lit) fillRoundRect(sx, y, iw, h, 1.5, c, 255);
            else fillRoundRect(sx, y, iw, h, 1.5, kBorderDef, 56);
        }
    }

    int measureText(const char* s, int sz) const {
        if (!s) return 0;
        int w = 0;
        const char* p = s;
        while (*p) {
            unsigned cp = decodeUtf8(p);
            const Glyph* g = findGlyph(cp, sz);
            if (g) w += g->adv;
        }
        return w;
    }

    // Draws UTF-8 text vertically centered at yMid, aligned horizontally per `align`.
    // If maxWidth > 0 and string overflows, truncates cleanly with "...".
    void drawText(int x, int yMid, const char* s, int sz, Color c, Align align = kAlignLeft, int maxWidth = 0) {
        if (!s || !s[0]) return;
        char truncBuf[192];
        const char* use = s;
        int fullW = measureText(s, sz);
        if (maxWidth > 0 && fullW > maxWidth) {
            int ellW = measureText("...", sz);
            int limit = maxWidth - ellW;
            if (limit < 0) limit = 0;
            size_t outPos = 0;
            int acc = 0;
            const char* p = s;
            while (*p && outPos + 4 < sizeof(truncBuf)) {
                const char* prev = p;
                unsigned cp = decodeUtf8(p);
                const Glyph* g = findGlyph(cp, sz);
                int adv = g ? g->adv : 0;
                if (acc + adv > limit) break;
                size_t clen = static_cast<size_t>(p - prev);
                if (outPos + clen + 4 >= sizeof(truncBuf)) break;
                memcpy(truncBuf + outPos, prev, clen);
                outPos += clen;
                acc += adv;
            }
            memcpy(truncBuf + outPos, "...", 3);
            truncBuf[outPos + 3] = '\0';
            use = truncBuf;
            fullW = measureText(use, sz);
        }

        int penX = x;
        if (align == kAlignCenter) penX = x - fullW / 2;
        else if (align == kAlignRight) penX = x - fullW;

        const char* p = use;
        while (*p) {
            unsigned cp = decodeUtf8(p);
            const Glyph* g = findGlyph(cp, sz);
            if (!g) {
                ++g_missingGlyphs;
                continue;
            }
            int gx = penX + g->x;
            int gy = yMid + g->y;
            penX += g->adv;
            for (int j = 0; j < g->h; ++j) {
                for (int i = 0; i < g->w; ++i) {
                    int a = glyphAlpha(*g, i, j);
                    if (a > 0) pix(gx + i, gy + j, c, a);
                }
            }
        }
    }
};

// Format helper for integer/float with comma thousands separator for odometer
void fmtThousands(double v, char* out, size_t cap, const char* unit) {
    long iv = static_cast<long>(v + 0.5);
    if (iv >= 1000) {
        snprintf(out, cap, "%ld,%03ld%s", iv / 1000L, labs(iv % 1000L), unit);
    } else {
        snprintf(out, cap, "%ld%s", iv, unit);
    }
}

void fmtDuration(double sec, char* out, size_t cap) {
    long total = static_cast<long>(sec + 0.5);
    if (total < 0) total = 0;
    long h = total / 3600L;
    long m = (total % 3600L) / 60L;
    long s = total % 60L;
    if (h > 0) snprintf(out, cap, "%ldh %02ldm", h, m);
    else snprintf(out, cap, "%ldm %02lds", m, s);
}

const char* ecuCnName(uint8_t addr) {
    switch (addr) {
    case 0x12: return "Engine";
    case 0x18: return "Aisin 8AT";
    case 0x29: return "Stability control";
    case 0x40: return "Body controller";
    case 0x60: return "Instrument cluster";
    case 0x63: return "Head unit";
    default:   return "Vehicle module";
    }
}

void formatEcuDtcLine(const EcuInfo& e, char* out, size_t cap) {
    if (!e.online) {
        snprintf(out, cap, "No response / scan pending");
        return;
    }
    if (e.totalDtcs == 0) {
        snprintf(out, cap, "No fault codes");
        return;
    }
    if (e.storedDtcs == 0) {
        snprintf(out, cap, "%u fault codes", e.totalDtcs);
        return;
    }
    if (e.storedDtcs == 1) {
        const DtcItem& d = e.dtcs[0];
        const char* tag = (d.status & 0x01) ? "Active/confirmed" : ((d.status & 0x08) ? "Confirmed" : "History");
        snprintf(out, cap, "%06X [0x%02X %s]", d.code, d.status, tag);
        return;
    }
    if (e.storedDtcs == 2) {
        snprintf(out, cap, "%06X · %06X", e.dtcs[0].code, e.dtcs[1].code);
        return;
    }
    unsigned extra = (e.totalDtcs > 3) ? (e.totalDtcs - 3) : 0;
    if (extra > 0) {
        snprintf(out, cap, "%06X · %06X · %06X +%u",
                 e.dtcs[0].code, e.dtcs[1].code, e.dtcs[2].code, extra);
    } else {
        snprintf(out, cap, "%06X · %06X · %06X",
                 e.dtcs[0].code, e.dtcs[1].code, e.dtcs[2].code);
    }
}

// Centered status capsule (pill) with leading status dot + text, used below center MINI car.
void drawStatusPill(Canvas& cv, int x, int y, int w, int h,
                    Color topC, int topA, Color botC, int botA,
                    Color borderC, int borderA, Color dotC,
                    const char* text, int textSz, Color textC) {
    const double r = h * 0.5;
    cv.fillRoundRectGrad(x, y, w, h, r, topC, topA, botC, botA);
    cv.strokeRoundRect(x, y, w, h, r, borderC, borderA, 1.2);
    const int midY = y + h / 2;
    const int maxTextW = w - 28;
    int tw = cv.measureText(text, textSz);
    if (tw > maxTextW) tw = maxTextW;
    const int dotGap = 9;
    const int totalW = 9 + dotGap + tw;
    const int startX = x + (w - totalW) / 2;
    cv.fillCircle(startX + 4.5, midY, 4.4, dotC, 255);
    cv.drawText(startX + 9 + dotGap, midY, text, textSz, textC, kAlignLeft, maxTextW);
}

// ================= PAGE 0: 1 机舱核心 (Full-Canvas Large-Typography) =================
void renderPage1(Canvas& cv, const StatsSnapshot& s) {
    bool running = (s.rpm.valid && s.rpm.val >= 50.0);

    // 4 Left Primary Cards (X = 4..344, W = 340; 4 x 109px + 3 x 10px gap -> Y = 7..473)
    struct LeftCard {
        const char* title;
        char sub[64];
        char val[24];
        const char* unit;
        double frac;
        Color color;
    };
    LeftCard cards[4];
    memset(cards, 0, sizeof(cards));

    // Card 0: Boost
    cards[0].title = "Boost pressure";
    if (s.boostAbsKpa.valid && s.ambKpa.valid) {
        snprintf(cards[0].sub, sizeof(cards[0].sub), "Absolute %.1f / ambient %.1f kPa",
                 s.boostAbsKpa.val, s.ambKpa.val);
    } else {
        snprintf(cards[0].sub, sizeof(cards[0].sub), "DME 01 0B / 01 33 · Waiting for data");
    }
    if (s.boostRelBar.valid) {
        snprintf(cards[0].val, sizeof(cards[0].val), "%+.2f", s.boostRelBar.val);
        cards[0].frac = sat(s.boostRelBar.val / 1.5);
        cards[0].color = (s.boostRelBar.val > 0.8) ? kSport : kIce;
    } else {
        snprintf(cards[0].val, sizeof(cards[0].val), "--");
        cards[0].frac = 0.0;
        cards[0].color = kInactive;
    }
    cards[0].unit = "bar";

    // Card 1: Oil Pressure
    cards[1].title = "Oil pressure";
    snprintf(cards[1].sub, sizeof(cards[1].sub), "%s",
             s.workerOnline ? "DME 22 586F · Live oil pressure" : "DME 22 586F · Waiting for data");
    if (s.oilPressBar.valid) {
        snprintf(cards[1].val, sizeof(cards[1].val), "%.2f", s.oilPressBar.val);
        cards[1].frac = sat(s.oilPressBar.val / 5.5);
        cards[1].color = running ? (s.oilPressBar.val >= 1.8 ? kGreen : kRed) : kInfoActive;
    } else {
        snprintf(cards[1].val, sizeof(cards[1].val), "--");
        cards[1].frac = 0.0;
        cards[1].color = kInactive;
    }
    cards[1].unit = "bar";

    // Card 2: High-pressure fuel rail
    cards[2].title = "Fuel rail pressure";
    snprintf(cards[2].sub, sizeof(cards[2].sub), "%s",
             s.workerOnline ? "DME 22 56D7 · Injection pressure" : "DME 22 56D7 · Waiting for data");
    if (s.railPressBar.valid) {
        snprintf(cards[2].val, sizeof(cards[2].val), "%.1f", s.railPressBar.val);
        cards[2].frac = sat(s.railPressBar.val / 250.0);
        cards[2].color = kIce;
    } else {
        snprintf(cards[2].val, sizeof(cards[2].val), "--");
        cards[2].frac = 0.0;
        cards[2].color = kInactive;
    }
    cards[2].unit = "bar";

    // Card 3: 12V Battery
    cards[3].title = "12V battery";
    if (s.batteryV.valid) {
        snprintf(cards[3].val, sizeof(cards[3].val), "%.2f", s.batteryV.val);
        cards[3].frac = sat((s.batteryV.val - 11.0) / 4.0);
        if (s.batteryV.val >= 13.5) {
            snprintf(cards[3].sub, sizeof(cards[3].sub), running && s.rpm.val > 2500 ? "Supply stable under load" : "Alternator charging normally");
            cards[3].color = kGreen;
        } else if (s.batteryV.val >= 12.2) {
            snprintf(cards[3].sub, sizeof(cards[3].sub), !running ? "Static supply (DTC clear permitted)" : "Low supply / check charging");
            cards[3].color = kAmber;
        } else {
            snprintf(cards[3].sub, sizeof(cards[3].sub), "Low battery voltage (<12.2V)");
            cards[3].color = kRed;
        }
    } else {
        snprintf(cards[3].sub, sizeof(cards[3].sub), "DME 01 42 · Waiting for data");
        snprintf(cards[3].val, sizeof(cards[3].val), "--");
        cards[3].frac = 0.0;
        cards[3].color = kInactive;
    }
    cards[3].unit = "V";

    for (int i = 0; i < 4; ++i) {
        int x = kSafeL, y = 7 + i * 119, w = 340, h = 109;
        cv.drawPanel(x, y, w, h, 9.0, kTintNormal, kBorderDef, 96, cards[i].color);
        cv.drawText(x + 15, y + 25, cards[i].title, 20, kNotify, kAlignLeft, 165);
        cv.drawText(x + 15, y + 61, cards[i].sub, 16, kInfoActive, kAlignLeft, w - 30);

        bool isMissing = (strcmp(cards[i].val, "--") == 0);
        Color valCol = isMissing ? kInactive : kWhite;
        int unitW = cv.measureText(cards[i].unit, 17);
        cv.drawText(x + w - 15, y + 39, cards[i].unit, 17, kInfoActive, kAlignRight);
        cv.drawText(x + w - 15 - unitW - 6, y + 30, cards[i].val, 38, valCol, kAlignRight);

        int minLit = (isMissing || (i == 0 && cards[i].frac <= 0.01)) ? 0 : 1;
        cv.drawSegmentedBar(x + 15, y + 82, w - 30, 14, cards[i].frac, cards[i].color, 20, minLit);
    }

    // Center Showcase Panel (X = 354..662, W = 308, cx = 508; Y = 7..303, H = 296)
    const int cx = kRingCx;
    const int boxX = cx - 154; // 354
    const int boxW = 308;
    cv.drawPanel(boxX, 7, boxW, 296, 10.0, kTintAccent, kBorderDef, 90, 0);

    // 2x3 ECU pills at top of showcase card (Y = 15..77, 15px crisp labels!)
    for (int idx = 0; idx < 6; ++idx) {
        const EcuInfo& e = s.ecus[idx];
        int col = idx % 3, row = idx / 3;
        int pw = 94, ph = 28, gx = 5, gy = 6;
        int px = (cx - 146) + col * (pw + gx);
        int py = 15 + row * (ph + gy);

        Color dotC = kInactive;
        Color bdrC = kBorderDef;
        int bdrA = 125;
        char lbl[20];
        if (!s.workerOnline || !s.scanDone) {
            snprintf(lbl, sizeof(lbl), "%s --", e.name);
        } else if (!e.online) {
            dotC = kRed; bdrC = kRed; bdrA = 190;
            snprintf(lbl, sizeof(lbl), "%s offline", e.name);
        } else if (e.activeDtcs > 0) {
            dotC = kRed; bdrC = kRed; bdrA = 235;
            snprintf(lbl, sizeof(lbl), "%s %u", e.name, e.totalDtcs);
        } else if (e.totalDtcs > 0) {
            dotC = kAmber; bdrC = kAmber; bdrA = 185;
            snprintf(lbl, sizeof(lbl), "%s %u", e.name, e.totalDtcs);
        } else {
            dotC = kGreen; bdrC = kGreen; bdrA = 185;
            snprintf(lbl, sizeof(lbl), "%s OK", e.name);
        }

        cv.fillRoundRect(px, py, pw, ph, 6.0, 0x0A141E, 235);
        cv.strokeRoundRect(px, py, pw, ph, 6.0, bdrC, bdrA, 1.0);
        cv.fillCircle(px + 9, py + ph / 2, 3.5, dotC, 255);
        cv.drawText(px + 17, py + ph / 2 + 1, lbl, 15, kWhite, kAlignLeft, pw - 20);
    }

    // 54-segment health ring + 176px OEM F56 topview (cy = 190, ring R=90..100)
    const int cy = 190;
    cv.drawSpotlight(cx, cy, 12.0, 112.0);
    Color ringC = !s.workerOnline ? kRed
                : ((!s.scanDone || s.dtcActiveCount > 0) ? kAmber : kGreen);
    cv.drawSegmentedRing(cx, cy, 90.0, 100.0, 54, ringC);
    cv.strokeCircle(cx, cy, 83.0, 0xB4D6E4, 74, 1.0);
    cv.blitTopview(cx, cy);

    // Status Capsule 1 (Y = 311..353, H = 42): Engine state & RPM (18px!)
    char engTxt[64];
    Color engDot = kAmber, engTxtC = kAmber, engBdr = kAmber;
    Color engTop = 0x263E4D, engBot = 0x101C26;
    int engBdrA = 150;
    if (!s.workerOnline) {
        snprintf(engTxt, sizeof(engTxt), "Worker disconnected");
        engDot = kRed; engTxtC = kRedSoft; engBdr = kRed;
        engTop = 0x4E191B; engBot = 0x1B0F13; engBdrA = 175;
    } else if (!s.pollingEnabled) {
        snprintf(engTxt, sizeof(engTxt), "MOST polling off");
        engDot = kAmber; engTxtC = kAmber; engBdr = kAmber;
    } else if (running) {
        snprintf(engTxt, sizeof(engTxt), "B48 running / %.0f RPM", s.rpm.val);
        engDot = kAccept; engTxtC = kWhite; engBdr = kGreen;
        engTop = 0x16443A; engBot = 0x0C1F24; engBdrA = 165;
    } else if (s.rpm.valid) {
        snprintf(engTxt, sizeof(engTxt), "Ignition ON / engine off, 0 RPM");
        engDot = kAmber; engTxtC = kAmber; engBdr = kAmber;
        engTop = 0x3D2E16; engBot = 0x1A1814; engBdrA = 165;
    } else {
        snprintf(engTxt, sizeof(engTxt), "Waiting for MOST data");
        engDot = kInfoActive; engTxtC = kInfoActive; engBdr = kBorderDef;
    }
    drawStatusPill(cv, boxX, 311, boxW, 42,
                   engTop, 165, engBot, 198,
                   engBdr, engBdrA, engDot,
                   engTxt, 18, engTxtC);

    // Status Capsule 2 (Y = 360..402, H = 42): MOST bus latency & fuel RON (16px!)
    char metaTxt[80];
    if (!s.workerOnline) {
        snprintf(metaTxt, sizeof(metaTxt), "Check /tmp/mini_stats.sock");
    } else {
        char ronBuf[16];
        if (s.fuelRon.valid) snprintf(ronBuf, sizeof(ronBuf), "%.1f RON", s.fuelRon.val);
        else snprintf(ronBuf, sizeof(ronBuf), "-- RON");
        if (!s.pollingEnabled) {
            snprintf(metaTxt, sizeof(metaTxt), "MOST 0x06/F0 / 0 packets / %s", ronBuf);
        } else {
            snprintf(metaTxt, sizeof(metaTxt), "MOST 0x06/F0 · %ums · %s", s.latencyMs, ronBuf);
        }
    }
    Color linkDot = !s.workerOnline ? kRed : (s.pollingEnabled ? kAccept : kAmber);
    drawStatusPill(cv, boxX, 360, boxW, 42,
                   0x193B50, 155, 0x0D1B28, 195,
                   kIce, 130, linkDot,
                   metaTxt, 16, kNotify);

    // Bottom ECU Summary Card (Y = 410..473, H = 63, symmetric 4-sided border — NO leftBar!)
    bool hasAlert = (!s.workerOnline || (s.scanDone && s.dtcActiveCount > 0));
    Color sumBdr = !s.workerOnline ? kRed : (hasAlert ? kAmber : kGreen);
    int sumBdrA = !s.workerOnline ? 165 : (hasAlert ? 148 : 132);
    cv.drawPanel(boxX, 410, boxW, 63, 8.0,
                 hasAlert ? kTintAlert : kTintAccent,
                 sumBdr, sumBdrA, 0);

    char sumLine1[64];
    if (!s.workerOnline) {
        snprintf(sumLine1, sizeof(sumLine1), "Worker disconnected / waiting to start");
    } else if (s.scanInProgress) {
        snprintf(sumLine1, sizeof(sumLine1), "Scanning 6 ECUs...");
    } else if (!s.scanDone) {
        snprintf(sumLine1, sizeof(sumLine1), "6 ECUs pending / press OPTION to scan");
    } else {
        unsigned hist = (s.dtcTotalCount >= s.dtcActiveCount)
                        ? (s.dtcTotalCount - s.dtcActiveCount) : 0;
        snprintf(sumLine1, sizeof(sumLine1), "%u/6 ECUs online / %u active / %u history",
                 s.ecuOnlineCount, s.dtcActiveCount, hist);
    }
    cv.drawText(cx, 431, sumLine1, 18, kWhite, kAlignCenter, boxW - 14);
    cv.drawText(cx, 456, "OPTION: scan / open console", 15, kNotify, kAlignCenter, boxW - 14);

    // Right 2x4 Compact Metric Grid (X = 672..1100, 2 cols x 209px + 10px gap; 4 rows x 109px + 10px gap)
    struct RightItem {
        int col, row;
        const char* label;
        char did[32];
        char val[32];
        const char* unit;
        Color bar;
        double frac;
        bool smallVal;
    };
    RightItem rItems[8];
    memset(rItems, 0, sizeof(rItems));

    // (0,0) Oil Temp
    rItems[0].col = 0; rItems[0].row = 0; rItems[0].label = "Oil temp";
    snprintf(rItems[0].did, sizeof(rItems[0].did), "01 5C");
    if (s.oilTempC.valid) {
        snprintf(rItems[0].val, sizeof(rItems[0].val), "%.0f", s.oilTempC.val);
        rItems[0].frac = sat((s.oilTempC.val - 40.0) / 100.0);
        rItems[0].bar = (s.oilTempC.val >= 120.0) ? kRed : kAmber;
    } else {
        snprintf(rItems[0].val, sizeof(rItems[0].val), "--");
        rItems[0].bar = kInactive;
    }
    rItems[0].unit = "°C";

    // (0,1) Coolant Temp
    rItems[1].col = 0; rItems[1].row = 1; rItems[1].label = "Coolant";
    snprintf(rItems[1].did, sizeof(rItems[1].did), "22 4300");
    if (s.coolantC.valid) {
        snprintf(rItems[1].val, sizeof(rItems[1].val), "%.1f", s.coolantC.val);
        rItems[1].frac = sat((s.coolantC.val - 40.0) / 90.0);
        rItems[1].bar = (s.coolantC.val >= 112.0) ? kRed : kIce;
    } else {
        snprintf(rItems[1].val, sizeof(rItems[1].val), "--");
        rItems[1].bar = kInactive;
    }
    rItems[1].unit = "°C";

    // (0,2) IAT
    rItems[2].col = 0; rItems[2].row = 2; rItems[2].label = "Intake air IAT";
    snprintf(rItems[2].did, sizeof(rItems[2].did), "22 580F");
    if (s.iatC.valid) {
        snprintf(rItems[2].val, sizeof(rItems[2].val), "%.1f", s.iatC.val);
        rItems[2].frac = sat(s.iatC.val / 90.0);
        rItems[2].bar = (s.iatC.val > 55.0) ? kAmber : kGreen;
    } else {
        snprintf(rItems[2].val, sizeof(rItems[2].val), "--");
        rItems[2].bar = kInactive;
    }
    rItems[2].unit = "°C";

    // (0,3) Cat Temp
    rItems[3].col = 0; rItems[3].row = 3; rItems[3].label = "Catalyst";
    snprintf(rItems[3].did, sizeof(rItems[3].did), "01 3C");
    if (s.catTempC.valid) {
        snprintf(rItems[3].val, sizeof(rItems[3].val), "%.0f", s.catTempC.val);
        rItems[3].frac = sat(s.catTempC.val / 900.0);
        rItems[3].bar = kSport;
    } else {
        snprintf(rItems[3].val, sizeof(rItems[3].val), "--");
        rItems[3].bar = kInactive;
    }
    rItems[3].unit = "°C";

    // (1,0) AFR / Lambda
    rItems[4].col = 1; rItems[4].row = 0; rItems[4].label = "AFR";
    if (running && s.afrAct.valid) {
        if (s.lambdaAct.valid) snprintf(rItems[4].did, sizeof(rItems[4].did), "λ %.3f", s.lambdaAct.val);
        else snprintf(rItems[4].did, sizeof(rItems[4].did), "22 5889");
        snprintf(rItems[4].val, sizeof(rItems[4].val), "%.2f", s.afrAct.val);
        rItems[4].bar = (s.afrAct.val < 13.5) ? kIce : kGreen;
        rItems[4].frac = dmax(0.25, dmin(0.92, (s.afrAct.val - 10.5) / 6.0));
    } else {
        snprintf(rItems[4].did, sizeof(rItems[4].did), running ? "22 5889" : "Hidden: engine off");
        snprintf(rItems[4].val, sizeof(rItems[4].val), "--");
        rItems[4].bar = kInactive;
        rItems[4].frac = 0.0;
    }
    rItems[4].unit = "";

    // (1,1) Ignition timing
    rItems[5].col = 1; rItems[5].row = 1; rItems[5].label = "Ignition";
    snprintf(rItems[5].did, sizeof(rItems[5].did), "22 4A49");
    if (running && s.ignTimingDeg.valid) {
        snprintf(rItems[5].val, sizeof(rItems[5].val), "%+.1f°", s.ignTimingDeg.val);
        rItems[5].bar = kIce;
        rItems[5].frac = sat((s.ignTimingDeg.val + 10.0) / 50.0);
    } else {
        snprintf(rItems[5].val, sizeof(rItems[5].val), "--");
        rItems[5].bar = kInactive;
        rItems[5].frac = 0.0;
    }
    rItems[5].unit = "";

    // (1,2) Fuel trims ST / LT
    rItems[6].col = 1; rItems[6].row = 2; rItems[6].label = "Fuel trim";
    snprintf(rItems[6].did, sizeof(rItems[6].did), "ST / LT");
    {
        char stBuf[16], ltBuf[16];
        if (s.stftPct.valid) snprintf(stBuf, sizeof(stBuf), "%+.1f%%", s.stftPct.val);
        else snprintf(stBuf, sizeof(stBuf), "--");
        if (s.ltftPct.valid) snprintf(ltBuf, sizeof(ltBuf), "%+.1f%%", s.ltftPct.val);
        else snprintf(ltBuf, sizeof(ltBuf), "--");
        snprintf(rItems[6].val, sizeof(rItems[6].val), "%s / %s", stBuf, ltBuf);
        rItems[6].bar = (s.stftPct.valid || s.ltftPct.valid) ? kAmber : kInactive;
        double maxTrim = dmax(s.stftPct.valid ? fabs(s.stftPct.val) : 0.0,
                              s.ltftPct.valid ? fabs(s.ltftPct.val) : 0.0);
        rItems[6].frac = (s.stftPct.valid || s.ltftPct.valid) ? dmax(0.18, sat(maxTrim / 20.0)) : 0.0;
        rItems[6].smallVal = true;
    }
    rItems[6].unit = "";

    // (1,3) MAF + Load
    rItems[7].col = 1; rItems[7].row = 3; rItems[7].label = "Intake / load";
    if (s.loadPct.valid) snprintf(rItems[7].did, sizeof(rItems[7].did), "Load %.0f%%", s.loadPct.val);
    else snprintf(rItems[7].did, sizeof(rItems[7].did), "Load --");
    if (s.mafGps.valid) snprintf(rItems[7].val, sizeof(rItems[7].val), "%.2f", s.mafGps.val);
    else snprintf(rItems[7].val, sizeof(rItems[7].val), "--");
    rItems[7].unit = "g/s";
    if (s.loadPct.valid) {
        rItems[7].frac = sat(s.loadPct.val / 100.0);
        rItems[7].bar = (s.loadPct.val >= 80.0) ? kAmber : kIce;
    } else {
        rItems[7].frac = 0.0;
        rItems[7].bar = kInactive;
    }

    for (int i = 0; i < 8; ++i) {
        const RightItem& it = rItems[i];
        int w = 209, h = 109, gapX = 10, gapY = 10;
        int x = 672 + it.col * (w + gapX);
        int y = 7 + it.row * (h + gapY);
        cv.drawPanel(x, y, w, h, 9.0, kTintNormal, kBorderDef, 96, it.bar);

        cv.drawText(x + 14, y + 23, it.label, 18, kNotify, kAlignLeft, 114);
        cv.drawText(x + w - 10, y + 23, it.did, 14, kInfoActive, kAlignRight, 84);

        int valSz = it.smallVal ? 22 : 33;
        int valY  = it.smallVal ? (y + 64) : (y + 60);
        Color vc = (strcmp(it.val, "--") == 0 || strcmp(it.val, "-- / --") == 0) ? kInactive : kWhite;
        cv.drawText(x + 14, valY, it.val, valSz, vc, kAlignLeft, w - 24);
        if (it.unit[0]) {
            int vw = cv.measureText(it.val, valSz);
            int uGap = (static_cast<unsigned char>(it.unit[0]) == 0xC2) ? 3 : 6;
            cv.drawText(x + 14 + vw + uGap, y + 66, it.unit, 17, kInfoActive, kAlignLeft);
        }

        // Bold smooth progress bar
        cv.fillRoundRect(x + 14, y + 90, w - 26, 6, 3.0, kBorderDef, 56);
        if (it.frac > 0.0) {
            int bw = static_cast<int>((w - 26) * sat(it.frac) + 0.5);
            if (bw < 10) bw = 10;
            cv.fillRoundRect(x + 14, y + 90, bw, 6, 3.0, it.bar, 255);
        }
    }
}

// ================= PAGE 1: 2 燃油 · 排放 (Full-Canvas Large-Typography) =================
void renderPage2(Canvas& cv, const StatsSnapshot& s) {
    // Left column: Extended fuel/O2/torque rows (X = 4..394, W = 390, Y = 7..473, H = 466)
    cv.drawPanel(kSafeL, 7, 390, 466, 9.0, kTintNormal, kBorderDef, 96, kIce);
    cv.drawText(kSafeL + 16, 34, "Fuel / oxygen sensors / load", 22, kNotify, kAlignLeft);

    struct KvRow { const char* k; char v[48]; };
    KvRow ext[9];
    memset(ext, 0, sizeof(ext));
    ext[0].k = "Lambda (01 44)";
    if (s.cmdLambda.valid) snprintf(ext[0].v, sizeof(ext[0].v), "%.3f", s.cmdLambda.val);
    else snprintf(ext[0].v, sizeof(ext[0].v), "--");

    ext[1].k = "O2 current";
    if (s.o2FrontMa.valid) {
        double v = (fabs(s.o2FrontMa.val) < 0.005) ? 0.0 : s.o2FrontMa.val;
        snprintf(ext[1].v, sizeof(ext[1].v), "%+.2f mA", v);
    } else snprintf(ext[1].v, sizeof(ext[1].v), "--");

    ext[2].k = "O2 voltage";
    if (s.o2RearV.valid) snprintf(ext[2].v, sizeof(ext[2].v), "%.2f V", s.o2RearV.val);
    else snprintf(ext[2].v, sizeof(ext[2].v), "--");

    ext[3].k = "Fuel rate (01 9D)";
    if (s.fuelRateGps.valid) snprintf(ext[3].v, sizeof(ext[3].v), "%.2f g/s", s.fuelRateGps.val);
    else snprintf(ext[3].v, sizeof(ext[3].v), "--");

    ext[4].k = "Exhaust flow";
    if (s.exhFlowKgh.valid) snprintf(ext[4].v, sizeof(ext[4].v), "%.1f kg/h", s.exhFlowKgh.val);
    else snprintf(ext[4].v, sizeof(ext[4].v), "--");

    ext[5].k = "EVAP purge (01 2E)";
    if (s.evapPurgePct.valid) snprintf(ext[5].v, sizeof(ext[5].v), "%.1f%%", s.evapPurgePct.val);
    else snprintf(ext[5].v, sizeof(ext[5].v), "--");

    ext[6].k = "Throttle / pedal D/E";
    if (s.tpsPct.valid && s.pedalDPct.valid && s.pedalEPct.valid) {
        snprintf(ext[6].v, sizeof(ext[6].v), "%.1f%% · %.0f%% / %.0f%%",
                 s.tpsPct.val, s.pedalDPct.val, s.pedalEPct.val);
    } else if (s.tpsPct.valid) {
        snprintf(ext[6].v, sizeof(ext[6].v), "%.1f%% · --", s.tpsPct.val);
    } else {
        snprintf(ext[6].v, sizeof(ext[6].v), "--");
    }

    ext[7].k = "Torque";
    if (s.actualTrqPct.valid && s.refTrqNm.valid) {
        snprintf(ext[7].v, sizeof(ext[7].v), "%.0f%% / %.0f Nm", s.actualTrqPct.val, s.refTrqNm.val);
    } else {
        snprintf(ext[7].v, sizeof(ext[7].v), "--");
    }

    ext[8].k = "Engine friction loss";
    if (s.fricTrqPct.valid) snprintf(ext[8].v, sizeof(ext[8].v), "%.0f%%", s.fricTrqPct.val);
    else snprintf(ext[8].v, sizeof(ext[8].v), "--");

    for (int i = 0; i < 9; ++i) {
        int ry = 66 + i * 44;
        if (i > 0) cv.fillRect(kSafeL + 16, ry - 4, 360, 1, kBorderDef, 50);
        cv.drawText(kSafeL + 16, ry + 19, ext[i].k, 20, kInfoActive, kAlignLeft, 204);
        Color vc = (strcmp(ext[i].v, "--") == 0) ? kInactive : kWhite;
        cv.drawText(kSafeL + 376, ry + 19, ext[i].v, 20, vc, kAlignRight, 186);
    }

    // Middle column: OBD Mode 01 Readiness (X = 404..766, W = 362, Y = 7..473, H = 466)
    Color midBar = (!s.readinessValid) ? kInfoActive : (s.milOn ? kRed : kGreen);
    cv.drawPanel(404, 7, 362, 466, 9.0, kTintNormal, kBorderDef, 96, midBar);
    cv.drawText(420, 34, "Emissions readiness (Mode 01)", 22, kNotify, kAlignLeft);

    unsigned supCnt = 0, rdyCnt = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if (s.readinessSup & (1u << bit)) {
            ++supCnt;
            if (s.readinessRdy & (1u << bit)) ++rdyCnt;
        }
    }

    bool milWarn = (s.readinessValid && s.milOn);
    cv.drawPanel(418, 62, 334, 78, 7.0,
                 milWarn ? kTintAlert : kTintAccent,
                 milWarn ? kRed : kGreen, milWarn ? 165 : 128, 0);
    cv.fillCircle(438, 101, 9.0, !s.readinessValid ? kInactive : (milWarn ? kRed : kGreen), 255);

    char milHead[64], milSub[64];
    if (!s.readinessValid) {
        snprintf(milHead, sizeof(milHead), "MIL: waiting for data");
        snprintf(milSub, sizeof(milSub), "Reading DME Mode 01 01 status");
    } else if (s.milOn) {
        snprintf(milHead, sizeof(milHead), "MIL: ON (%u codes)", s.obdDtcCount);
        snprintf(milSub, sizeof(milSub), "%u/%u supported ready / check DTCs first", rdyCnt, supCnt);
    } else {
        snprintf(milHead, sizeof(milHead), "MIL: OFF (normal)");
        if (supCnt > 0 && rdyCnt == supCnt) {
            snprintf(milSub, sizeof(milSub), "%u/%u supported ready / checks complete", rdyCnt, supCnt);
        } else {
            snprintf(milSub, sizeof(milSub), "%u/%u supported ready / others pending", rdyCnt, supCnt);
        }
    }
    cv.drawText(456, 86, milHead, 20, kWhite, kAlignLeft, 286);
    cv.drawText(456, 117, milSub, 17, milWarn ? kRedSoft : kGreenSoft, kAlignLeft, 286);

    static const char* const kMonNames[8] = {
        "Misfire", "Fuel system", "Components", "Catalyst",
        "O2 sensor", "O2 heater", "EVAP", "VVT / intake"
    };
    for (int idx = 0; idx < 8; ++idx) {
        int col = idx % 2, row = idx / 2;
        int mx = 418 + col * 172, my = 152 + row * 80;
        bool sup = s.readinessValid && ((s.readinessSup & (1u << idx)) != 0);
        bool ok  = sup && ((s.readinessRdy & (1u << idx)) != 0);
        Color cardBdr = !sup ? kBorderDef : (ok ? kGreen : kAmber);
        int cardBdrA  = !sup ? 76 : (ok ? 110 : 155);
        cv.drawPanel(mx, my, 162, 68, 7.0, kTintNormal, cardBdr, cardBdrA, 0);
        cv.drawText(mx + 12, my + 34, kMonNames[idx], 20, sup ? kWhite : kInactive, kAlignLeft, 112);

        double ix = mx + 139.0, iy = my + 34.0;
        if (!s.readinessValid) {
            cv.drawText(static_cast<int>(ix), static_cast<int>(iy) + 1, "--", 16, kInactive, kAlignCenter);
        } else if (!sup) {
            cv.strokeCircle(ix, iy, 12.0, kInactive, 110, 1.2);
            cv.drawText(static_cast<int>(ix), static_cast<int>(iy) + 1, "—", 16, kInactive, kAlignCenter);
        } else if (ok) {
            cv.fillCircle(ix, iy, 13.0, kGreen, 44);
            cv.strokeCircle(ix, iy, 13.0, kGreen, 210, 1.4);
            cv.drawCheckmark(ix, iy, 1.0, kGreen, 255, 2.5);
        } else {
            cv.fillCircle(ix, iy, 13.0, kAmber, 44);
            cv.strokeCircle(ix, iy, 13.0, kAmber, 210, 1.4);
            cv.drawText(static_cast<int>(ix), static_cast<int>(iy) + 1, "!", 18, kAmber, kAlignCenter);
        }
    }

    // Right column: Archive & clear history (X = 776..1100, W = 324, Y = 7..473, H = 466)
    cv.drawPanel(776, 7, 324, 466, 9.0, kTintNormal, kBorderDef, 96, kAmber);
    cv.drawText(792, 34, "ECU details / clear history", 22, kNotify, kAlignLeft);

    struct ArchRow { const char* k; char v[48]; Color col; };
    ArchRow arch[9];
    memset(arch, 0, sizeof(arch));

    arch[0].k = "Fuel RON"; arch[0].col = s.fuelRon.valid ? kGreen : kInactive;
    if (s.fuelRon.valid) snprintf(arch[0].v, sizeof(arch[0].v), "%.1f RON", s.fuelRon.val);
    else snprintf(arch[0].v, sizeof(arch[0].v), "--");

    arch[1].k = "Odometer"; arch[1].col = s.ecuOdoKm.valid ? kWhite : kInactive;
    if (s.ecuOdoKm.valid) fmtThousands(s.ecuOdoKm.val, arch[1].v, sizeof(arch[1].v), " km");
    else snprintf(arch[1].v, sizeof(arch[1].v), "--");

    arch[2].k = "Run time"; arch[2].col = s.runTimeS.valid ? kWhite : kInactive;
    if (s.runTimeS.valid) fmtDuration(s.runTimeS.val, arch[2].v, sizeof(arch[2].v));
    else snprintf(arch[2].v, sizeof(arch[2].v), "--");

    arch[3].k = "Since clear"; arch[3].col = s.clrDistKm.valid ? kIce : kInactive;
    if (s.clrDistKm.valid) fmtThousands(s.clrDistKm.val, arch[3].v, sizeof(arch[3].v), " km");
    else snprintf(arch[3].v, sizeof(arch[3].v), "--");

    arch[4].k = "Warmups"; arch[4].col = s.clrWarmups.valid ? kIce : kInactive;
    if (s.clrWarmups.valid) snprintf(arch[4].v, sizeof(arch[4].v), "%.0f cycles", s.clrWarmups.val);
    else snprintf(arch[4].v, sizeof(arch[4].v), "--");

    arch[5].k = "MIL distance"; arch[5].col = s.milDistKm.valid ? kWhite : kInactive;
    if (s.milDistKm.valid) fmtThousands(s.milDistKm.val, arch[5].v, sizeof(arch[5].v), " km");
    else snprintf(arch[5].v, sizeof(arch[5].v), "--");

    arch[6].k = "DME supplier"; arch[6].col = kNotify;
    snprintf(arch[6].v, sizeof(arch[6].v), "%s", s.dmeSupplier);

    arch[7].k = "EGS type"; arch[7].col = kNotify;
    snprintf(arch[7].v, sizeof(arch[7].v), "%s", s.egsSupplier);

    arch[8].k = "EGS HW ID"; arch[8].col = kNotify;
    snprintf(arch[8].v, sizeof(arch[8].v), "%s", s.egsHwId);

    for (int i = 0; i < 9; ++i) {
        int ry = 66 + i * 44;
        if (i > 0) cv.fillRect(792, ry - 4, 294, 1, kBorderDef, 50);
        cv.drawText(792, ry + 19, arch[i].k, 20, kInfoActive, kAlignLeft, 132);
        cv.drawText(1086, ry + 19, arch[i].v, 20, arch[i].col, kAlignRight, 166);
    }
}

// ================= PAGE 2: 3 全车 6 ECU (Full-Canvas Large-Typography) =================
void renderPage3(Canvas& cv, const StatsSnapshot& s) {
    Color banBar = !s.workerOnline ? kRed : (s.dtcActiveCount > 0 ? kAmber : kGreen);
    cv.drawPanel(kSafeL, 7, kSafeW, 58, 9.0, kTintAccent, kBorderDef, 96, banBar);

    const char* banTitle = "6-ECU UDS scan complete";
    if (!s.workerOnline) banTitle = "Diagnostic worker disconnected";
    else if (s.scanInProgress) banTitle = "Scanning 6 ECUs sequentially...";
    else if (!s.scanDone) banTitle = "6-ECU scan not run yet";
    cv.drawText(kSafeL + 16, 36, banTitle, 20, kWhite, kAlignLeft, 290);

    char banMeta[96];
    if (s.workerOnline && s.scanDone) {
        unsigned hist = (s.dtcTotalCount >= s.dtcActiveCount)
                        ? (s.dtcTotalCount - s.dtcActiveCount) : 0;
        snprintf(banMeta, sizeof(banMeta), "%.2fs / %u/6 online / %u active / %u history",
                 s.scanTotalMs / 1000.0, s.ecuOnlineCount, s.dtcActiveCount, hist);
    } else if (!s.workerOnline) {
        snprintf(banMeta, sizeof(banMeta), "Check mini_stats_worker is running");
    } else {
        snprintf(banMeta, sizeof(banMeta), "Full scan takes about 4-5 seconds");
    }
    cv.drawText(308, 36, banMeta, 17, kInfoActive, kAlignLeft, 480);
    cv.drawText(kSafeR - 14, 36,
                s.workerOnline ? "OPTION: scan / console >" : "Check worker is running",
                16, s.workerOnline ? kAmber : kInfoActive, kAlignRight, 290);

    for (int idx = 0; idx < 6; ++idx) {
        const EcuInfo& e = s.ecus[idx];
        int col = idx % 3, row = idx / 3;
        int w = 357, h = 191, gapX = 12, gapY = 14;
        int x = kSafeL + col * (w + gapX);
        int y = 77 + row * (h + gapY);

        Color colBar = (!s.workerOnline || !s.scanDone || !e.online) ? kInactive
                     : (e.activeDtcs > 0 ? kRed : (e.totalDtcs > 0 ? kAmber : kGreen));
        PanelTint tint = (s.workerOnline && s.scanDone && e.online && e.activeDtcs > 0) ? kTintAlert : kTintNormal;
        Color bdrC = (s.workerOnline && s.scanDone && e.online && e.activeDtcs > 0) ? kRed : kBorderDef;
        int bdrA = (s.workerOnline && s.scanDone && e.online && e.activeDtcs > 0) ? 132 : 96;

        cv.drawPanel(x, y, w, h, 9.0, tint, bdrC, bdrA, colBar);

        char badge[36];
        Color badgeBg = kBorderDef, badgeTxt = kInfoActive;
        if (!s.workerOnline) {
            snprintf(badge, sizeof(badge), "Worker offline");
            badgeBg = kRed; badgeTxt = kRedSoft;
        } else if (!s.scanDone) {
            snprintf(badge, sizeof(badge), "Scan pending");
        } else if (!e.online) {
            snprintf(badge, sizeof(badge), "No response");
            badgeBg = kRed; badgeTxt = kRedSoft;
        } else if (e.activeDtcs > 0) {
            snprintf(badge, sizeof(badge), "%u active / %u total codes", e.activeDtcs, e.totalDtcs);
            badgeBg = kRed; badgeTxt = kRedSoft;
        } else if (e.totalDtcs > 0) {
            snprintf(badge, sizeof(badge), "%u history/confirmed", e.totalDtcs);
            badgeBg = kAmber; badgeTxt = kAmber;
        } else {
            snprintf(badge, sizeof(badge), "0 faults / normal");
            badgeBg = kGreen; badgeTxt = kGreen;
        }
        int bw = cv.measureText(badge, 15) + 18;
        if (bw > 152) bw = 152;

        cv.drawText(x + 16, y + 32, e.name, 26, kWhite, kAlignLeft);
        int nw = cv.measureText(e.name, 26);
        char cnBuf[48];
        snprintf(cnBuf, sizeof(cnBuf), "%s %02X", ecuCnName(e.addr), e.addr);
        int cnMaxW = w - bw - nw - 32;
        if (cnMaxW < 72) cnMaxW = 72;
        cv.drawText(x + 16 + nw + 7, y + 34, cnBuf, 16, kInfoActive, kAlignLeft, cnMaxW);

        cv.fillRoundRect(x + w - bw - 10, y + 17, bw, 30, 15.0, badgeBg, 58);
        cv.strokeRoundRect(x + w - bw - 10, y + 17, bw, 30, 15.0, colBar, 255, 1.0);
        cv.drawText(x + w - bw / 2 - 10, y + 32, badge, 15, badgeTxt, kAlignCenter, bw - 8);

        cv.fillRect(x + 16, y + 60, w - 30, 1, kBorderDef, 58);

        char dtcLine[64];
        if (!s.workerOnline) snprintf(dtcLine, sizeof(dtcLine), "Diagnostic worker disconnected");
        else if (!s.scanDone) snprintf(dtcLine, sizeof(dtcLine), "OPTION: scan all ECUs");
        else formatEcuDtcLine(e, dtcLine, sizeof(dtcLine));
        Color dtcCol = (!s.workerOnline || !s.scanDone || !e.online) ? kInactive
                     : (e.totalDtcs == 0 ? kGreenSoft : kWhite);
        cv.drawText(x + 16, y + 90, dtcLine, 20, dtcCol, kAlignLeft, w - 30);

        char subLine[64];
        if (!s.workerOnline) snprintf(subLine, sizeof(subLine), "Start mini_stats_worker first");
        else if (!s.scanDone) snprintf(subLine, sizeof(subLine), "Waiting for 19 02 AF read");
        else if (!e.online) snprintf(subLine, sizeof(subLine), "Error %d / NRC 0x%02X", e.scanErr, e.scanNrc);
        else if (e.addr == 0x12) snprintf(subLine, sizeof(subLine), "Supplier %s / session 0x%02X", s.dmeSupplier, e.session ? e.session : 1);
        else if (e.addr == 0x18) snprintf(subLine, sizeof(subLine), "Supplier %s / hardware %s", s.egsSupplier, s.egsHwId);
        else if (e.totalDtcs == 0) snprintf(subLine, sizeof(subLine), "ECU online / no history or active codes");
        else snprintf(subLine, sizeof(subLine), "%u codes / session 0x%02X", e.totalDtcs, e.session ? e.session : 1);
        cv.drawText(x + 16, y + 127, subLine, 16, kInfoActive, kAlignLeft, w - 30);

        char msLine[32];
        if (s.workerOnline && s.scanDone && e.online) snprintf(msLine, sizeof(msLine), "Response %ums", e.respMs);
        else snprintf(msLine, sizeof(msLine), "Response --");
        cv.drawText(x + 16, y + 165, msLine, 16, kInfoMuted, kAlignLeft);

        const char* actHint = !s.workerOnline ? "Worker disconnected"
                            : ((!s.scanDone || !e.online) ? "Waiting for scan"
                               : (e.totalDtcs > 0 ? "OPTION: DTC clear console >" : "Normal / no action required"));
        cv.drawText(x + w - 12, y + 165, actHint, 16,
                    (s.scanDone && e.online && e.totalDtcs > 0) ? kAmber : kInfoActive,
                    kAlignRight);
    }
}

// ================= PAGE 3: 4 清码与控制 (Full-Canvas Large-Typography) =================
void renderPage4(Canvas& cv, const StatsSnapshot& s) {
    int selIdx = (s.selectedEcuIdx >= 0 && s.selectedEcuIdx < 6) ? s.selectedEcuIdx : 1;
    const EcuInfo& sel = s.ecus[selIdx];
    bool spdOk = (s.workerOnline && s.pollingEnabled && s.speedKmh.valid && s.speedKmh.val <= 0.5);
    bool rpmOk = (s.workerOnline && s.pollingEnabled && s.rpm.valid && s.rpm.val <= 0.5);
    bool chOk  = (s.workerOnline && s.pollingEnabled);
    bool canClear = (s.workerOnline && s.pollingEnabled && s.canClear && spdOk && rpmOk);

    // Left: Control overview panel (X = 4..620, W = 616, Y = 7..473, H = 466)
    cv.drawPanel(kSafeL, 7, 616, 466, 9.0, kTintNormal, kBorderDef, 96, kAmber);
    char leftTitle[96];
    snprintf(leftTitle, sizeof(leftTitle), "Console: %s (0x%02X) / clear and channel",
             sel.name, sel.addr);
    cv.drawText(kSafeL + 16, 34, leftTitle, 20, kNotify, kAlignLeft, 588);

    struct CtrlRow {
        char txt[96];
        char right[48];
        bool focus;
        Color color;
    };
    CtrlRow rows[6];
    memset(rows, 0, sizeof(rows));

    snprintf(rows[0].txt, sizeof(rows[0].txt), "Rescan all 6 ECUs (19 02 AF)");
    snprintf(rows[0].right, sizeof(rows[0].right), "%s", s.scanInProgress ? "Scanning..." : "About 4.4s");

    if (s.scanDone && sel.online && sel.totalDtcs > 0) {
        char dtcBuf[64];
        formatEcuDtcLine(sel, dtcBuf, sizeof(dtcBuf));
        snprintf(rows[1].txt, sizeof(rows[1].txt), "[%s] %s",
                 sel.activeDtcs > 0 ? "Active" : "History", dtcBuf);
        rows[1].color = sel.activeDtcs > 0 ? kRedSoft : kAmber;
    } else if (s.scanDone && sel.online) {
        snprintf(rows[1].txt, sizeof(rows[1].txt), "[OK] %s has no fault codes", sel.name);
        rows[1].color = kGreenSoft;
    } else {
        snprintf(rows[1].txt, sizeof(rows[1].txt), "[Pending] OPTION: console / select ECU");
        rows[1].color = kInfoActive;
    }
    snprintf(rows[1].right, sizeof(rows[1].right), "%s 0x%02X", sel.name, sel.addr);

    snprintf(rows[2].txt, sizeof(rows[2].txt), "Clear %s (0x%02X) DTCs (14 FF FF FF)...", sel.name, sel.addr);
    const char* clrHint = "Interlock check pending";
    if (canClear) clrHint = "OPTION: confirm >";
    else if (!s.workerOnline) clrHint = "Worker disconnected";
    else if (!s.pollingEnabled) clrHint = "Polling off";
    else if (s.speedKmh.valid && s.speedKmh.val > 0.5) clrHint = "Stop the vehicle first";
    else if (s.rpm.valid && s.rpm.val > 0.5) clrHint = "Engine off required";
    snprintf(rows[2].right, sizeof(rows[2].right), "%s", clrHint);
    rows[2].focus = true;

    snprintf(rows[3].txt, sizeof(rows[3].txt), "[%s] MOST polling (off for servicing)",
             s.pollingEnabled ? "✓" : " ");
    snprintf(rows[3].right, sizeof(rows[3].right), "%s",
             s.pollingEnabled ? "ON / 2 Hz" : "OFF / 0 packets");

    snprintf(rows[4].txt, sizeof(rows[4].txt), "Home vehicle view (F56 / 6 ECUs)");
    snprintf(rows[4].right, sizeof(rows[4].right), "MOST diagnostics");

    snprintf(rows[5].txt, sizeof(rows[5].txt), "Export snapshot to /tmp/mini_stats_last.txt");
    snprintf(rows[5].right, sizeof(rows[5].right), "Temporary RAM file");

    for (int i = 0; i < 6; ++i) {
        int ry = 66 + i * 66;
        if (rows[i].focus) {
            cv.fillRoundRect(kSafeL + 12, ry, 592, 54, 6.0, canClear ? kGreen : kAmber, canClear ? 44 : 54);
            cv.strokeRoundRect(kSafeL + 12, ry, 592, 54, 6.0, canClear ? kGreen : kAmber, 255, 1.5);
            cv.fillRect(kSafeL + 12, ry + 6, 4, 42, canClear ? kGreen : kAmber, 255);
        } else if (i < 5 && !rows[i + 1].focus) {
            cv.fillRect(kSafeL + 16, ry + 59, 584, 1, kBorderDef, 54);
        }
        Color lc = rows[i].color ? rows[i].color : (rows[i].focus ? kWhite : kInfoActive);
        Color rc = rows[i].focus ? (canClear ? kGreen : kAmber) : (rows[i].color ? rows[i].color : kInfoMuted);
        cv.drawText(kSafeL + 26, ry + 27, rows[i].txt, 18, lc, kAlignLeft, 424);
        cv.drawText(kSafeL + 594, ry + 27, rows[i].right, 16, rc, kAlignRight, 152);
    }

    // Top-right: Real-time Safety Interlock Monitor (X = 632..1100, W = 468, Y = 7..243, H = 236)
    cv.drawPanel(632, 7, 468, 236, 9.0,
                 canClear ? kTintAccent : kTintAlert,
                 canClear ? kGreen : kRed, 136,
                 canClear ? kGreen : kRed);
    cv.drawText(648, 34, "Clear interlock", 20, kNotify, kAlignLeft);

    const char* lockTxt = canClear ? "CLEAR ALLOWED" : "CLEAR BLOCKED";
    int lbw = cv.measureText(lockTxt, 16) + 20;
    cv.fillRoundRect(kSafeR - 12 - lbw, 19, lbw, 30, 15.0, canClear ? kGreen : kRed, 58);
    cv.strokeRoundRect(kSafeR - 12 - lbw, 19, lbw, 30, 15.0, canClear ? kGreen : kRed, 255, 1.0);
    cv.drawText(kSafeR - 12 - lbw / 2, 34, lockTxt, 16, canClear ? kGreen : kRedSoft, kAlignCenter);

    struct CheckRow { const char* k; char v[64]; bool ok; };
    CheckRow checks[3];
    memset(checks, 0, sizeof(checks));

    checks[0].k = "Speed (01 0D)";
    checks[0].ok = spdOk;
    if (!s.workerOnline) snprintf(checks[0].v, sizeof(checks[0].v), "✕ Worker disconnected");
    else if (!s.pollingEnabled) snprintf(checks[0].v, sizeof(checks[0].v), "✕ Polling off");
    else if (!s.speedKmh.valid) snprintf(checks[0].v, sizeof(checks[0].v), "✕ Speed unavailable");
    else if (s.speedKmh.val <= 0.5) snprintf(checks[0].v, sizeof(checks[0].v), "✓ 0 km/h / stationary");
    else snprintf(checks[0].v, sizeof(checks[0].v), "✕ %.0f km/h / moving", s.speedKmh.val);

    checks[1].k = "Engine state (DME)";
    checks[1].ok = rpmOk;
    if (!s.workerOnline) snprintf(checks[1].v, sizeof(checks[1].v), "✕ Worker disconnected");
    else if (!s.pollingEnabled) snprintf(checks[1].v, sizeof(checks[1].v), "✕ Polling off");
    else if (!s.rpm.valid) snprintf(checks[1].v, sizeof(checks[1].v), "✕ RPM unavailable");
    else if (s.rpm.val <= 0.5) snprintf(checks[1].v, sizeof(checks[1].v), "✓ 0 RPM / engine off");
    else snprintf(checks[1].v, sizeof(checks[1].v), "✕ %.0f RPM / stop engine first", s.rpm.val);

    checks[2].k = "MOST channel";
    checks[2].ok = chOk;
    if (chOk) snprintf(checks[2].v, sizeof(checks[2].v), "✓ 0x06/F0 idle / %ums", s.latencyMs);
    else if (s.workerOnline) snprintf(checks[2].v, sizeof(checks[2].v), "✕ Polling off (0 packets)");
    else snprintf(checks[2].v, sizeof(checks[2].v), "✕ Worker disconnected");

    for (int i = 0; i < 3; ++i) {
        int cy = 66 + i * 56;
        cv.fillRoundRect(644, cy, 444, 46, 6.0, checks[i].ok ? 0x0E222E : 0x401216, checks[i].ok ? 188 : 204);
        cv.strokeRoundRect(644, cy, 444, 46, 6.0, checks[i].ok ? kGreen : kRed, checks[i].ok ? 92 : 172, 1.0);
        cv.fillCircle(660, cy + 23, 4.8, checks[i].ok ? kGreen : kRed, 255);
        cv.drawText(673, cy + 23, checks[i].k, 17, kWhite, kAlignLeft, 176);
        cv.drawText(1078, cy + 23, checks[i].v, 16, checks[i].ok ? kGreenSoft : kRedSoft, kAlignRight, 226);
    }

    // Bottom-right: Last operation receipt & BMW UDS clear protection (X = 632..1100, W = 468, Y = 255..473, H = 218)
    cv.drawPanel(632, 255, 468, 218, 9.0, kTintNormal, kBorderDef, 96, kIce);
    cv.drawText(648, 282, "Last result / clear safeguards", 20, kNotify, kAlignLeft);

    char scanRec[96];
    if (s.workerOnline && s.scanDone) {
        unsigned hist = (s.dtcTotalCount >= s.dtcActiveCount)
                        ? (s.dtcTotalCount - s.dtcActiveCount) : 0;
        snprintf(scanRec, sizeof(scanRec), "%u/6 online / %u active / %u history (%.1fs)",
                 s.ecuOnlineCount, s.dtcActiveCount, hist, s.scanTotalMs / 1000.0);
    } else {
        snprintf(scanRec, sizeof(scanRec), "6-ECU scan not run yet");
    }

    const char* clrRec = s.hasLastClear ? s.lastClearSummary : "No clear / two-step confirmation required";
    const char* recKeys[4] = { "Last scan", "Clear history", "Session", "Verify" };
    const char* recVals[4] = {
        scanRec,
        clrRec,
        "No blind timeout retry / NRC 21 backoff",
        "10 01 after 10 03 / reread 19 02"
    };
    Color recCols[4] = { kWhite, s.hasLastClear ? kGreenSoft : kInfoActive, kInfoActive, kInfoActive };

    for (int i = 0; i < 4; ++i) {
        int ry = 320 + i * 38;
        cv.drawText(648, ry, recKeys[i], 16, kIce, kAlignLeft, 108);
        cv.drawText(770, ry, recVals[i], 16, recCols[i], kAlignLeft, 318);
    }
}

} // namespace

void drawPage(int pageIdx, const StatsSnapshot& s, unsigned char* rgba) {
    if (!rgba) return;
    memset(rgba, 0, static_cast<size_t>(kW) * static_cast<size_t>(kH) * 4u);
    Canvas cv(rgba);
    if (pageIdx == 0) renderPage1(cv, s);
    else if (pageIdx == 1) renderPage2(cv, s);
    else if (pageIdx == 2) renderPage3(cv, s);
    else renderPage4(cv, s);
}

unsigned missingGlyphCount() { return g_missingGlyphs; }
void resetMissingGlyphCount() { g_missingGlyphs = 0; }

} // namespace mstats
