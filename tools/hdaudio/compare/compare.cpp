// Gauntlet audio listening test: plays every version of a sound at the same position, switches without a gap, shows
// waveform and spectrum, and keeps the listener's choices. Reads data\samples.tsv and data\<sound>\<version>.wav next
// to the exe (tools/hdaudio/poc.py writes them); choices go to choices.tsv next to the exe.
// Tests without a window: --shot <file.png> [sound number] [version number], --selftest, --smoke (hidden window, real sound device, muted)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>
using namespace Gdiplus;

struct Version { std::string id; float matchDb = 0; std::string flags; std::vector<int16_t> pcm; std::vector<float> spectrum; };
struct Sound { std::string id, category, ai; std::wstring title; int rate = 0; bool loops = false, loaded = false; std::vector<Version> v; int best = -1, verdict = 0; };
static std::vector<Sound> g_s;
static std::wstring g_dir, g_choices = L"choices.tsv";
static bool g_mute = false;
static int g_cur = 0, g_ver = 0;
static bool g_match = true, g_loop = false, g_blind = false;
static int g_perm[7] = { 0, 1, 2, 3, 4, 5, 6 };      // blind test: button -> version

static const struct { const char *id; const wchar_t *name, *what; } kVer[] = {
    { "original", L"Original", L"What the game plays today" },
    { "faithful", L"Faithful", L"Cleaner and clearer, very close to the original" },
    { "remastered", L"Remastered", L"Fuller and more detailed, modern balance" },
    { "cinematic", L"Cinematic", L"Big lows, strong hits, dungeon space" },
    { "clean", L"Clean only", L"Better resampling only, nothing added" },
    { "ai", L"AI only", L"High band made by an AI model, no mastering" },
    { "ai_master", L"AI + Remaster", L"The AI high band with the Remastered chain" } };
static const int kVers = 7;

static std::wstring wide(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n); return w;
}
static const wchar_t *categoryName(const std::string &c) {
    static const std::map<std::string, const wchar_t *> m = { {"announcer", L"Announcer"}, {"character_voice", L"Hero voice"}, {"enemy_voice", L"Enemy voice"},
        {"boss_voice", L"Boss voice"}, {"music", L"Music"}, {"magic", L"Magic"}, {"weapon", L"Weapon"}, {"explosion", L"Explosion"}, {"pickup", L"Pickup"},
        {"ambience", L"Environment"}, {"ui", L"Menu"}, {"scene", L"Full mix"} };
    auto i = m.find(c); return i == m.end() ? L"Sound" : i->second;
}

// ---------------------------------------------------------------- data
static std::vector<std::string> split(const std::string &l) {
    std::vector<std::string> o; size_t a = 0;
    for (;;) { size_t b = l.find('\t', a); o.push_back(l.substr(a, b == std::string::npos ? b : b - a)); if (b == std::string::npos) return o; a = b + 1; }
}
static std::string readFile(const std::wstring &p) {
    std::string s; FILE *f = _wfopen(p.c_str(), L"rb"); if (!f) return s;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); s.resize(n); s.resize(fread(s.data(), 1, n, f)); fclose(f); return s;
}
static std::vector<std::vector<std::string>> rows(const std::string &t) {
    std::vector<std::vector<std::string>> o; size_t a = 0;
    while (a < t.size()) { size_t b = t.find('\n', a); if (b == std::string::npos) b = t.size(); std::string l = t.substr(a, b - a);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty()) o.push_back(split(l)); a = b + 1; }
    return o;
}
static bool loadWav(const std::wstring &p, std::vector<int16_t> &out) {
    std::string d = readFile(p);
    if (d.size() < 44 || d.compare(0, 4, "RIFF")) return false;
    for (size_t o = 12; o + 8 <= d.size();) {
        uint32_t n; memcpy(&n, &d[o + 4], 4);
        if (!d.compare(o, 4, "fmt ")) { uint16_t f[8]; memcpy(f, &d[o + 8], 16); uint32_t r; memcpy(&r, &d[o + 12], 4); if (f[1] != 2 || r != 48000 || f[7] != 16) return false; }
        if (!d.compare(o, 4, "data")) { n = (uint32_t)std::min<size_t>(n, d.size() - o - 8); out.resize(n / 2); memcpy(out.data(), &d[o + 8], n / 4 * 4); return !out.empty(); }
        o += 8 + n + (n & 1);
    }
    return false;
}
static void fft(std::vector<std::complex<float>> &a) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) {
        std::complex<float> w0 = std::polar(1.f, -6.2831853f / len);
        for (size_t i = 0; i < n; i += len) { std::complex<float> w = 1; for (size_t k = 0; k < len / 2; k++) { auto u = a[i + k], v = a[i + k + len / 2] * w; a[i + k] = u + v; a[i + k + len / 2] = u - v; w *= w0; } }
    }
}
// average spectrum in dB over 96 steps from 40 Hz to 20 kHz (equal steps in pitch)
static const int kBands = 96;
static std::vector<float> spectrum(const std::vector<int16_t> &p, float gain) {
    const size_t N = 4096; size_t frames = p.size() / 2; std::vector<double> pw(N / 2, 0); size_t count = 0;
    size_t step = std::max<size_t>(N / 2, frames / 160);
    for (size_t s = 0; s == 0 || s + N <= frames; s += step) {
        std::vector<std::complex<float>> a(N);
        for (size_t i = 0; i < N && s + i < frames; i++) a[i] = (p[2 * (s + i)] + p[2 * (s + i) + 1]) / 65536.f * gain * (0.5f - 0.5f * cosf(6.2831853f * i / N));
        fft(a); for (size_t i = 0; i < N / 2; i++) pw[i] += std::norm(a[i]); count++;
    }
    std::vector<float> o(kBands);
    for (int b = 0; b < kBands; b++) {
        double lo = 40 * pow(500, (double)b / kBands), hi = 40 * pow(500, (double)(b + 1) / kBands); size_t i0 = (size_t)(lo * N / 48000), i1 = std::max(i0 + 1, (size_t)(hi * N / 48000));
        double s = 0; for (size_t i = i0; i < i1 && i < N / 2; i++) s += pw[i];
        o[b] = (float)(10 * log10(s / (i1 - i0) / std::max<size_t>(count, 1) / (N * N / 16.0) + 1e-12));
    }
    return o;
}
static float gainOf(const Version &v) { return g_match ? powf(10, v.matchDb / 20) : 1.f; }
static void loadSound(Sound &s) {
    if (s.loaded) return;
    std::vector<std::thread> t;
    for (auto &v : s.v) t.emplace_back([&s, &v] { loadWav(g_dir + L"data\\" + wide(s.id) + L"\\" + wide(v.id) + L".wav", v.pcm); v.spectrum = spectrum(v.pcm, powf(10, v.matchDb / 20)); });
    for (auto &x : t) x.join();
    s.loaded = true;
}
static Version *find(Sound &s, int ver) { for (auto &v : s.v) if (v.id == kVer[ver].id) return &v; return nullptr; }
// button -> version (-1: none). In the blind test the versions a sound has sit behind letters, in a new order each time
static int slot(Sound &s, int i) { int v = g_blind ? g_perm[i] : i; return v >= 0 && find(s, v) ? v : -1; }
static void shuffle(Sound &s) {
    static std::mt19937 rng{ std::random_device{}() }; std::vector<int> a; for (int i = 0; i < kVers; i++) if (find(s, i)) a.push_back(i);
    std::shuffle(a.begin(), a.end(), rng); for (int i = 0; i < kVers; i++) g_perm[i] = i < (int)a.size() ? a[i] : -1;
}
static bool loadList() {
    for (auto &r : rows(readFile(g_dir + L"data\\samples.tsv"))) {
        if (r.size() < 9) continue;
        if (g_s.empty() || g_s.back().id != r[0]) { Sound s; s.id = r[0]; s.title = wide(r[1]); s.category = r[2]; s.rate = atoi(r[3].c_str()); s.loops = r[4] == "1"; s.ai = r[7]; g_s.push_back(s); }
        Version v; v.id = r[5]; v.matchDb = (float)atof(r[6].c_str()); v.flags = r[8] == "-" ? "" : r[8]; g_s.back().v.push_back(v);
    }
    for (auto &r : rows(readFile(g_dir + g_choices)))
        if (r.size() >= 3) for (auto &s : g_s) if (s.id == r[0]) { s.verdict = r[1] == "approved" ? 1 : r[1] == "rejected" ? 2 : 0; for (int i = 0; i < kVers; i++) if (r[2] == kVer[i].id) s.best = i; }
    return !g_s.empty();
}
static void saveChoices() {
    std::wstring p = g_dir + g_choices, t = p + L".tmp"; FILE *f = _wfopen(t.c_str(), L"wb"); if (!f) return;
    fprintf(f, "sound\tverdict\tbest version\tcategory\n");
    for (auto &s : g_s) fprintf(f, "%s\t%s\t%s\t%s\n", s.id.c_str(), s.verdict == 1 ? "approved" : s.verdict == 2 ? "rejected" : "open", s.best >= 0 ? kVer[s.best].id : "-", s.category.c_str());
    bool ok = !ferror(f); ok = !fclose(f) && ok; if (ok) MoveFileExW(t.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// ---------------------------------------------------------------- player: one position, all versions; a switch is a 10 ms crossfade
struct Player {
    CRITICAL_SECTION cs; Sound *s = nullptr; const Version *a = nullptr, *b = nullptr; float ga = 0, gb = 0; int fade = 0; size_t pos = 0; bool playing = false; float start = 0;
    static const int kFade = 480;
    Player() { InitializeCriticalSection(&cs); }
    void fill(float *o, int n) {
        EnterCriticalSection(&cs);
        for (int i = 0; i < n; i++) {
            float l = 0, r = 0;
            size_t len = a ? a->pcm.size() / 2 : 0;
            if (playing && pos < len) {
                auto get = [&](const Version *v, float g, float w) { if (v && pos * 2 + 1 < v->pcm.size()) { l += v->pcm[2 * pos] / 32768.f * g * w; r += v->pcm[2 * pos + 1] / 32768.f * g * w; } };
                float w = fade > 0 ? (float)fade / kFade : 0;
                get(a, ga, 1 - w); if (fade > 0) { get(b, gb, w); fade--; }
                start = std::min(1.f, start + 1 / 96.f); l *= start; r *= start;
                if (++pos >= len) { pos = 0; if (!g_loop) { playing = false; start = 0; } }
            }
            o[2 * i] = g_mute ? 0 : l; o[2 * i + 1] = g_mute ? 0 : r;
        }
        LeaveCriticalSection(&cs);
    }
    void set(Sound *ns, const Version *v, bool restart) {
        EnterCriticalSection(&cs);
        if (ns != s || restart) { pos = 0; fade = 0; start = 0; } else { b = a; gb = ga; fade = kFade; }
        s = ns; a = v; ga = v ? gainOf(*v) : 0;
        if (v && pos >= v->pcm.size() / 2) pos = 0;
        LeaveCriticalSection(&cs);
    }
    void run() {
        WAVEFORMATEX wf = { WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0 }; HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); HWAVEOUT wo;
        if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) { noDevice = true; return; }
        static float buf[4][960]; WAVEHDR h[4] = {};
        for (int i = 0; i < 4; i++) { h[i].lpData = (LPSTR)buf[i]; h[i].dwBufferLength = sizeof buf[i]; waveOutPrepareHeader(wo, &h[i], sizeof h[i]); fill(buf[i], 480); waveOutWrite(wo, &h[i], sizeof h[i]); }
        for (;;) { WaitForSingleObject(ev, 100); for (int i = 0; i < 4; i++) if (h[i].dwFlags & WHDR_DONE) { fill(buf[i], 480); waveOutWrite(wo, &h[i], sizeof h[i]); } }
    }
    std::atomic<bool> noDevice{ false };
};
static Player *g_p;

// ---------------------------------------------------------------- picture
enum { H_NONE, H_SOUND = 100, H_VER = 1000, H_PLAY = 2000, H_LOOP, H_MATCH, H_APPROVE, H_REJECT, H_BEST, H_BESTCAT, H_WAVE, H_BLIND };
struct Hit { RectF r; int id; };
static std::vector<Hit> g_hits; static int g_hot = 0; static Image *g_back; static const int VW = 1280, VH = 800;
static const Color cText(255, 245, 222, 179), cDim(255, 196, 168, 132), cGold(255, 240, 192, 80), cBronze(255, 150, 98, 48), cPanel(214, 14, 8, 12), cField(235, 30, 19, 24), cRed(255, 226, 92, 70), cGreen(255, 138, 200, 110), cGrey(255, 150, 150, 158);

static void text(Graphics &g, const std::wstring &s, float x, float y, float w, float h, float size, Color c, bool serif = false, int align = 0, bool bold = false) {
    FontFamily ff(serif ? L"Georgia" : L"Segoe UI"); Font f(&ff, size, bold ? FontStyleBold : FontStyleRegular, UnitPixel); SolidBrush b(c); StringFormat sf;
    sf.SetAlignment(align == 1 ? StringAlignmentCenter : align == 2 ? StringAlignmentFar : StringAlignmentNear); sf.SetLineAlignment(StringAlignmentCenter); sf.SetTrimming(StringTrimmingEllipsisCharacter); sf.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(s.c_str(), -1, &f, RectF(x, y, w, h), &sf, &b);
}
static void plate(Graphics &g, RectF r, Color fill, Color edge, float cut = 8, float pw = 1.5f) {   // a plate with cut corners
    PointF p[8] = { {r.X + cut, r.Y}, {r.GetRight() - cut, r.Y}, {r.GetRight(), r.Y + cut}, {r.GetRight(), r.GetBottom() - cut}, {r.GetRight() - cut, r.GetBottom()}, {r.X + cut, r.GetBottom()}, {r.X, r.GetBottom() - cut}, {r.X, r.Y + cut} };
    SolidBrush b(fill); Pen e(edge, pw); g.FillPolygon(&b, p, 8); g.DrawPolygon(&e, p, 8);
}
static void button(Graphics &g, RectF r, int id, const std::wstring &s, bool on, Color accent = cGold, float size = 17) {
    bool hot = g_hot == id; plate(g, r, on ? Color(255, 92, 54, 18) : hot ? Color(240, 56, 34, 30) : cField, on ? accent : hot ? cText : cBronze, 7, on ? 2.5f : 1.3f);
    text(g, s, r.X + 4, r.Y, r.Width - 8, r.Height, size, on ? Color(255, 255, 236, 190) : cText, false, 1, on); g_hits.push_back({ r, id });
}
static std::wstring tm(size_t frames) { wchar_t b[32]; swprintf(b, 32, L"%zu:%02zu.%zu", frames / 48000 / 60, frames / 48000 % 60, frames / 4800 % 10); return b; }

static void paint(Graphics &g, int w, int h) {
    g_hits.clear(); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit); g.SetInterpolationMode(InterpolationModeBilinear);
    float k = std::min(w / (float)VW, h / (float)VH), ox = (w - VW * k) / 2, oy = (h - VH * k) / 2;
    g.Clear(Color(255, 10, 6, 9));
    if (g_back) { float iw = (float)g_back->GetWidth(), ih = (float)g_back->GetHeight(), q = std::max(w / iw, h / ih); g.DrawImage(g_back, (w - iw * q) / 2, (h - ih * q) / 2, iw * q, ih * q); SolidBrush d(Color(150, 6, 3, 6)); g.FillRectangle(&d, 0, 0, w, h); }
    g.TranslateTransform(ox, oy); g.ScaleTransform(k, k);
    Sound &s = g_s[g_cur];
    // list
    RectF L(20, 20, 330, 760); plate(g, L, cPanel, cBronze, 12);
    text(g, L"The Sounds", 36, 28, 300, 34, 24, cGold, true, 0, true);
    int done = 0; for (auto &x : g_s) done += x.verdict != 0;
    text(g, std::to_wstring(done) + L" of " + std::to_wstring(g_s.size()) + L" judged", 36, 30, 298, 34, 15, cDim, false, 2);
    for (int i = 0; i < (int)g_s.size(); i++) {
        float y = 70 + i * 28.f; RectF r(30, y, 310, 26);
        if (i == g_cur || g_hot == H_SOUND + i) { SolidBrush b(i == g_cur ? Color(255, 92, 54, 18) : Color(200, 50, 30, 28)); g.FillRectangle(&b, r); }
        text(g, g_s[i].title, 40, y, 236, 26, 16, i == g_cur ? Color(255, 255, 236, 190) : cText);
        if (g_s[i].verdict) text(g, g_s[i].verdict == 1 ? L"yes" : L"no", 280, y, 52, 26, 15, g_s[i].verdict == 1 ? cGreen : cRed, false, 2, true);
        g_hits.push_back({ r, H_SOUND + i });
    }
    // title
    RectF R(370, 20, 890, 760); plate(g, R, cPanel, cBronze, 12);
    text(g, s.title, 392, 30, 620, 44, 32, cGold, true, 0, true);
    wchar_t info[200]; if (s.rate) swprintf(info, 200, L"%ls, %g kHz in the game%ls", categoryName(s.category), s.rate / 1000., s.loops ? L", loops" : L""); else swprintf(info, 200, L"Announcer, hits, magic and music together");
    text(g, info, 820, 34, 420, 40, 16, cDim, false, 2);
    // versions
    if (!g_blind) { text(g, L"Presets", 392, 82, 200, 22, 15, cDim); text(g, L"Methods", 822, 82, 200, 22, 15, cDim); } else text(g, L"Blind test: the original is one of these", 392, 82, 500, 22, 15, cDim);
    for (int i = 0; i < kVers; i++) {
        float x = i < 4 ? 392 + i * 105.f : 822 + (i - 4) * 140.f, bw = i < 4 ? 99.f : 134.f; RectF r(x, 106, bw, 42);
        int vi = slot(s, i); if (g_blind && vi < 0) continue;
        if (vi >= 0) button(g, r, H_VER + i, g_blind ? std::wstring(L"Version ") + wchar_t(L'A' + i) : kVer[i].name, vi == g_ver, cGold, 15); else { plate(g, r, Color(120, 20, 14, 18), Color(120, 90, 62, 40), 7, 1); text(g, kVer[i].name, x, 106, bw, 42, 16, Color(110, 196, 168, 132), false, 1); }
        if (vi >= 0 && s.best == vi) { SolidBrush b(cGreen); g.FillEllipse(&b, x + bw - 14, 111.f, 8.f, 8.f); }
    }
    Version *v = find(s, g_ver); std::wstring what = kVer[g_ver].what;
    if ((g_ver == 5 || g_ver == 6) && s.ai != "-") what += L" (" + wide(s.ai) + L")";
    if (g_blind) what = L"Pick the one that sounds best, then turn the blind test off to see its name";
    text(g, what, 392, 154, g_blind ? 840 : 400, 26, 16, cText);
    // waveform, all versions share one scale
    RectF W(392, 190, 846, 220); plate(g, W, cField, cBronze, 8, 1.2f); g_hits.push_back({ W, H_WAVE });
    size_t pos = 0; bool playing = false; if (g_p) { EnterCriticalSection(&g_p->cs); pos = g_p->pos; playing = g_p->playing; LeaveCriticalSection(&g_p->cs); }
    size_t len = v ? v->pcm.size() / 2 : 0;
    auto wave = [&](Version *q, Color c) {
        if (!q || q->pcm.empty()) return; Pen p(c, 1); float gain = gainOf(*q), mid = W.Y + W.Height / 2; int n = 826; size_t ln = q->pcm.size() / 2;
        for (int i = 0; i < n; i++) { size_t a = ln * i / n, b = std::max(a + 1, ln * (i + 1) / n); int lo = 32767, hi = -32768; size_t st = std::max<size_t>(1, (b - a) / 200); for (size_t j = a; j < b; j += st) { int z = (q->pcm[2 * j] + q->pcm[2 * j + 1]) / 2; lo = std::min(lo, z); hi = std::max(hi, z); }
            float y0 = mid - std::min(1.f, hi / 32768.f * gain) * 100, y1 = mid - std::max(-1.f, lo / 32768.f * gain) * 100; g.DrawLine(&p, W.X + 10 + i, y0, W.X + 10 + i, std::max(y1, y0 + 1)); }
    };
    g.SetSmoothingMode(SmoothingModeNone);
    if (g_ver && !g_blind) wave(find(s, 0), Color(120, 150, 150, 158));
    // blind test: always the original's waveform and no spectrum, the picture would give the version away
    wave(g_blind ? find(s, 0) : v, g_ver || g_blind ? Color(190, 240, 192, 80) : cGrey);
    if (len) { Pen p(cText, 2); float x = W.X + 10 + 826.f * pos / len; g.DrawLine(&p, x, W.Y + 6, x, W.GetBottom() - 6); }
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    // spectrum
    RectF S(392, 420, 846, 206); plate(g, S, cField, cBronze, 8, 1.2f);
    Pen grid(Color(70, 196, 168, 132), 1); static const struct { float f; const wchar_t *n; } gf[] = { {100, L"100 Hz"}, {300, L"300"}, {1000, L"1 kHz"}, {3000, L"3 kHz"}, {6000, L"6 kHz"}, {10000, L"10 kHz"}, {16000, L"16 kHz"} };
    auto fx = [&](float f) { return S.X + 12 + 822 * logf(f / 40) / logf(500); };
    for (auto &q : gf) { g.DrawLine(&grid, fx(q.f), S.Y + 8, fx(q.f), S.GetBottom() - 26); text(g, q.n, fx(q.f) - 40, S.GetBottom() - 25, 80, 20, 13, cDim, false, 1); }
    float top = -100; for (auto &q : s.v) for (float z : q.spectrum) top = std::max(top, z);
    auto curve = [&](Version *q, Color c, float pw) { if (!q || q->spectrum.empty()) return; std::vector<PointF> p; float off = g_match ? 0 : -q->matchDb; for (int i = 0; i < kBands; i++) p.push_back({ S.X + 12 + 822.f * (i + .5f) / kBands, S.Y + 12 + 164 * std::clamp((top - q->spectrum[i] - off) / 84, 0.f, 1.f) }); Pen e(c, pw); e.SetLineJoin(LineJoinRound); g.DrawLines(&e, p.data(), (int)p.size()); };
    if (!g_blind) curve(find(s, 0), cGrey, 2);
    if (g_ver && !g_blind) curve(v, cGold, 2.6f);
    if (g_blind) text(g, L"Hidden during the blind test", S.X, S.Y, S.Width, S.Height - 20, 18, cDim, false, 1);
    if (!g_blind) text(g, L"Original", S.X + 620, S.Y + 8, 90, 20, 14, cGrey, false, 2, true); if (g_ver && !g_blind) text(g, kVer[g_ver].name, S.X + 712, S.Y + 8, 122, 20, 14, cGold, false, 2, true);
    text(g, L"Level at each pitch", S.X + 620, S.Y + 28, 214, 20, 13, cDim, false, 2);
    // controls
    button(g, RectF(392, 640, 130, 50), H_PLAY, playing ? L"Pause" : L"Play", playing, cGold, 20);
    text(g, tm(pos) + L" / " + tm(len), 530, 640, 150, 50, 16, cText, false, 1);
    button(g, RectF(690, 644, 130, 42), H_LOOP, g_loop ? L"Repeat: on" : L"Repeat: off", g_loop); button(g, RectF(828, 644, 190, 42), H_MATCH, g_match ? L"Same loudness: on" : L"Same loudness: off", g_match);
    button(g, RectF(1026, 644, 212, 42), H_BLIND, g_blind ? L"Blind test: on" : L"Blind test: off", g_blind);
    if (v && !v->flags.empty() && !g_blind) text(g, L"Check: " + wide(v->flags), 800, 154, 438, 26, 14, cRed, false, 2);
    if (g_p && g_p->noDevice) text(g, L"No sound device found", 800, 80, 438, 24, 15, cRed, false, 2);
    button(g, RectF(392, 704, 150, 46), H_APPROVE, L"Approve", s.verdict == 1, cGreen, 18); button(g, RectF(550, 704, 150, 46), H_REJECT, L"Reject", s.verdict == 2, cRed, 18);
    button(g, RectF(716, 704, 250, 46), H_BEST, s.best == g_ver ? L"My pick for this sound" : L"Pick this version", s.best == g_ver, cGreen);
    button(g, RectF(974, 704, 264, 46), H_BESTCAT, std::wstring(L"Pick for all: ") + categoryName(s.category), false);
    text(g, L"Space play, 1 to 7 version, arrows sound, A approve, R reject, P pick, B blind test. Choices are saved at once.", 392, 752, 846, 22, 14, cDim);
    g.ResetTransform();
    for (auto &q : g_hits) { q.r.X = q.r.X * k + ox; q.r.Y = q.r.Y * k + oy; q.r.Width *= k; q.r.Height *= k; }
}

// ---------------------------------------------------------------- window
static HWND g_wnd;
static void select(int i, bool play) {
    g_cur = std::clamp(i, 0, (int)g_s.size() - 1); loadSound(g_s[g_cur]); shuffle(g_s[g_cur]); if (g_blind) g_ver = g_perm[0]; if (!find(g_s[g_cur], g_ver)) g_ver = 0;
    g_loop = g_s[g_cur].loops; g_p->set(&g_s[g_cur], find(g_s[g_cur], g_ver), true);
    EnterCriticalSection(&g_p->cs); g_p->playing = play; LeaveCriticalSection(&g_p->cs);
}
static void act(int id, float x = 0) {
    Sound &s = g_s[g_cur];
    if (id >= H_VER && id < H_VER + kVers) { int vi = slot(s, id - H_VER); if (vi >= 0) { g_ver = vi; g_p->set(&s, find(s, g_ver), false); } }
    else if (id >= H_SOUND && id < H_SOUND + (int)g_s.size()) select(id - H_SOUND, true);
    else switch (id) {
    case H_PLAY: EnterCriticalSection(&g_p->cs); g_p->playing = !g_p->playing; g_p->start = 0; LeaveCriticalSection(&g_p->cs); break;
    case H_BLIND: g_blind = !g_blind; if (g_blind) { shuffle(s); g_ver = g_perm[0]; g_p->set(&s, find(s, g_ver), false); } break;
    case H_LOOP: g_loop = !g_loop; break;
    case H_MATCH: g_match = !g_match; g_p->set(&s, find(s, g_ver), false); break;
    case H_APPROVE: s.verdict = s.verdict == 1 ? 0 : 1; if (s.verdict && s.best < 0) s.best = g_ver; saveChoices(); break;
    case H_REJECT: s.verdict = s.verdict == 2 ? 0 : 2; saveChoices(); break;
    case H_BEST: s.best = s.best == g_ver ? -1 : g_ver; saveChoices(); break;
    case H_BESTCAT: for (auto &q : g_s) if (q.category == s.category && find(q, g_ver)) q.best = g_ver; saveChoices(); break;
    case H_WAVE: { EnterCriticalSection(&g_p->cs); size_t n = g_p->a ? g_p->a->pcm.size() / 2 : 0; g_p->pos = n ? std::min(n - 1, (size_t)(std::clamp(x, 0.f, 1.f) * n)) : 0; g_p->start = 0; LeaveCriticalSection(&g_p->cs); break; }
    }
    if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE);
}
static int hitAt(int x, int y, float *fx = nullptr) { for (auto &q : g_hits) if (q.r.Contains((float)x, (float)y)) { if (fx) *fx = ((float)x - q.r.X) / q.r.Width; return q.id; } return 0; }
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); RECT r; GetClientRect(w, &r); if (r.right > 0 && r.bottom > 0) { HDC md = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom), ob = (HBITMAP)SelectObject(md, bm); { Graphics g(md); paint(g, r.right, r.bottom); } BitBlt(dc, 0, 0, r.right, r.bottom, md, 0, 0, SRCCOPY); SelectObject(md, ob); DeleteObject(bm); DeleteDC(md); } EndPaint(w, &ps); return 0; }
    case WM_TIMER: { static bool was; EnterCriticalSection(&g_p->cs); bool p = g_p->playing; LeaveCriticalSection(&g_p->cs); if (p || was) InvalidateRect(w, nullptr, FALSE); was = p; return 0; }
    case WM_MOUSEMOVE: { int h = hitAt(GET_X_LPARAM(l), GET_Y_LPARAM(l)); if (h != g_hot) { g_hot = h; InvalidateRect(w, nullptr, FALSE); } SetCursor(LoadCursor(nullptr, h ? IDC_HAND : IDC_ARROW)); return 0; }
    case WM_LBUTTONDOWN: { float x = 0; int h = hitAt(GET_X_LPARAM(l), GET_Y_LPARAM(l), &x); if (h) act(h, h == H_WAVE ? (x * 846 - 10) / 826 : 0); return 0; }
    case WM_KEYDOWN:
        if (a >= '1' && a <= '7') act(H_VER + (int)a - '1');
        else switch (a) { case VK_SPACE: act(H_PLAY); break; case VK_DOWN: act(H_SOUND + std::min(g_cur + 1, (int)g_s.size() - 1)); break; case VK_UP: act(H_SOUND + std::max(g_cur - 1, 0)); break;
            case VK_RIGHT: case VK_LEFT: { int d = a == VK_RIGHT ? 1 : -1, i = 0; while (i < kVers && slot(g_s[g_cur], i) != g_ver) i++; for (i += d; i >= 0 && i < kVers; i += d) if (slot(g_s[g_cur], i) >= 0) { act(H_VER + i); break; } break; }
            case 'A': act(H_APPROVE); break; case 'R': act(H_REJECT); break; case 'P': act(H_BEST); break; case 'L': act(H_LOOP); break; case 'M': act(H_MATCH); break; case 'B': act(H_BLIND); break; }
        return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)l)->ptMinTrackSize = { 900, 600 }; return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, l);
}
// Every sound: files load, versions have one length, the position survives a switch, nothing clips at either loudness setting
static int selftest() {
    int bad = 0, n = 0; g_p = new Player;
    for (auto &s : g_s) {
        loadSound(s); size_t len = s.v[0].pcm.size();
        for (auto &v : s.v) { n++; if (v.pcm.empty() || v.pcm.size() != len) { printf("%s/%s: missing or other length\n", s.id.c_str(), v.id.c_str()); bad++; } }
        for (int mm = 0; mm < 2; mm++) {
            g_match = mm; g_p->set(&s, &s.v[0], true); g_p->playing = true; float pk = 0; size_t played = 0; int k = 0;
            for (; played + 480 < len / 2; played += 480) { if (++k % 7 == 0) g_p->set(&s, &s.v[k / 7 % s.v.size()], false); float b[960]; g_p->fill(b, 480); for (float z : b) pk = std::max(pk, fabsf(z)); if (g_p->pos != played + 480) { printf("%s: position lost\n", s.id.c_str()); bad++; break; } }
            if (pk > 1) { printf("%s: clips (%.3f)\n", s.id.c_str(), pk); bad++; }
        }
    }
    g_blind = true;                                        // every version behind exactly one letter
    for (auto &s : g_s) { shuffle(s); int c[7] = {}, t = 0; for (int i = 0; i < kVers; i++) { int v = slot(s, i); if (v >= 0) { c[v]++; t++; } } for (int x : c) if (x > 1) bad++; if (t != (int)s.v.size()) bad++; }
    printf("selftest: %d sounds, %d versions, %d problems\n", (int)g_s.size(), n, bad); return bad != 0;
}
int wmain(int argc, wchar_t **argv) {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); g_dir = p; g_dir.resize(g_dir.find_last_of(L'\\') + 1);
    bool smoke = argc > 1 && !wcscmp(argv[1], L"--smoke"); if (smoke) { g_mute = true; g_choices = L"choices_smoke.tsv"; }
    if (!loadList()) { if (argc < 2) MessageBoxW(nullptr, L"data\\samples.tsv is missing. Keep the data folder next to this program.", L"Gauntlet audio listening test", MB_ICONERROR); return 1; }
    if (argc > 1 && !wcscmp(argv[1], L"--selftest")) return selftest();
    GdiplusStartupInput gi; ULONG_PTR tok; GdiplusStartup(&tok, &gi, nullptr);
    HRSRC rs = FindResourceW(nullptr, MAKEINTRESOURCEW(2), (LPCWSTR)RT_RCDATA);
    if (rs) { DWORD n = SizeofResource(nullptr, rs); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n); memcpy(GlobalLock(g), LockResource(LoadResource(nullptr, rs)), n); GlobalUnlock(g); IStream *st; if (CreateStreamOnHGlobal(g, TRUE, &st) == S_OK) g_back = Image::FromStream(st); }
    if (argc > 2 && !wcscmp(argv[1], L"--shot")) {
        g_cur = argc > 3 ? _wtoi(argv[3]) : 0; g_ver = argc > 4 ? _wtoi(argv[4]) : 2; loadSound(g_s[g_cur]); g_blind = argc > 5; shuffle(g_s[g_cur]); g_p = new Player; g_p->set(&g_s[g_cur], find(g_s[g_cur], g_ver), true); g_p->pos = 30000;
        Bitmap b(VW, VH, PixelFormat32bppARGB); { Graphics g(&b); paint(g, VW, VH); } UINT n = 0, sz = 0; GetImageEncodersSize(&n, &sz); std::vector<char> e(sz); auto *c = (ImageCodecInfo *)e.data(); GetImageEncoders(n, sz, c);
        for (UINT i = 0; i < n; i++) if (!wcscmp(c[i].MimeType, L"image/png")) b.Save(argv[2], &c[i].Clsid, nullptr); return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_p = new Player; select(0, false); std::thread([] { g_p->run(); }).detach();
    WNDCLASSW wc = {}; wc.lpfnWndProc = proc; wc.hInstance = GetModuleHandleW(nullptr); wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1)); wc.lpszClassName = L"GauntletAudioTest"; RegisterClassW(&wc);
    UINT dpi = GetDpiForSystem(); RECT r = { 0, 0, MulDiv(VW, dpi, 96), MulDiv(VH, dpi, 96) }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_wnd = CreateWindowW(wc.lpszClassName, L"Project Gauntlet: audio listening test", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (smoke) {
        auto key = [](int k) { SendMessageW(g_wnd, WM_KEYDOWN, k, 0); }; int bad = 0; auto check = [&](bool ok, const char *n) { printf("%-28s %s\n", n, ok ? "ok" : "FAILED"); bad += !ok; };
        { Bitmap b(VW, VH); Graphics g(&b); paint(g, VW, VH); }
        key(VK_SPACE); Sleep(700); size_t a = g_p->pos; check(!g_p->noDevice && a > 9600, "sound device plays"); key('3'); Sleep(200); check(g_ver == 2 && g_p->pos > a, "switch keeps the position");
        key(VK_SPACE); Sleep(60); a = g_p->pos; Sleep(150); check(g_p->pos == a, "pause"); key(VK_DOWN); check(g_cur == 1, "next sound");
        for (auto &q : g_hits) if (q.id == H_WAVE) { SendMessageW(g_wnd, WM_LBUTTONDOWN, 0, MAKELPARAM((int)(q.r.X + q.r.Width / 2), (int)(q.r.Y + 50))); break; }
        size_t n = g_p->a->pcm.size() / 2; check(g_p->pos > n * 45 / 100, "click in the waveform"); key('B'); check(g_blind, "blind test"); key('B');
        key('A'); key('P'); key('P'); for (auto &q : g_s) { q.verdict = 0; q.best = -1; } int had = g_ver; g_s.clear(); loadList(); check(g_s[1].verdict == 1 && g_s[1].best == had, "choices saved and read back");
        DeleteFileW((g_dir + g_choices).c_str()); printf("smoke: %d problems\n", bad); fflush(stdout); _exit(bad != 0);
    }
    ShowWindow(g_wnd, SW_SHOW); SetTimer(g_wnd, 1, 33, nullptr);
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
