/*
 * PartyLink 7.1 - PS5 native interface
 */

#include "http_local.h"
#include "chat_image.h"
#include "motion.hpp"
#ifdef PLNK_EMBEDDED
#include "mobile.h"
extern "C" {
#include "ps5_audio.h"
}
#include "third_party/qrcodegen.h"
extern "C" int plnk_internal_active(void);
extern "C" int plnk_refresh_async(void);
extern "C" int plnk_audio_error(int mic);
extern "C" int plnk_audio_output_preference(void);
extern "C" void plnk_audio_music_asset(const short *,size_t);
extern "C" void plnk_audio_music_state(int,int);
extern "C" void plnk_audio_button(void);
extern "C" void plnk_audio_probe_mic(void);
extern "C" void plnk_audio_mute_media(int);
extern "C" void plnk_audio_flush_media(void);
extern "C" void ps5_audio_trigger_chime(void);
extern "C" int plnk_service_error(void);
extern "C" int plnk_storage_status(void);
extern "C" int plnk_export_voice_log(void);
extern "C" const char *psn_webrtc_last_offer_sdp(void);
extern "C" int psn_webrtc_sctp_state(void);
extern "C" const char *psn_api_peer_cd4_diag(void);
extern "C" const char *psn_webrtc_dc_log(void);
#endif

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/time.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STBTT_assert(x) ((void)0)
#include "third_party/stb_truetype.h"

// Dedicated 32 MiB static .bss pool for stb_image so 1080p/4K photos & avatars never hit libc heap limits.
struct StbiBlk { std::size_t sz; int free_f; StbiBlk *next; StbiBlk *prev; };
alignas(16) static unsigned char g_stbi_pool[32u * 1024u * 1024u];
static StbiBlk *g_stbi_head = nullptr;
static void stbi_pool_init() noexcept {
    if (g_stbi_head) return;
    g_stbi_head = reinterpret_cast<StbiBlk *>(g_stbi_pool);
    g_stbi_head->sz = sizeof(g_stbi_pool) - sizeof(StbiBlk);
    g_stbi_head->free_f = 1;
    g_stbi_head->next = nullptr;
    g_stbi_head->prev = nullptr;
}
static void *stbi_pool_malloc(std::size_t n) noexcept {
    stbi_pool_init();
    if (n == 0) n = 16;
    n = (n + 15u) & ~std::size_t{15u};
    for (StbiBlk *b = g_stbi_head; b; b = b->next) {
        if (!b->free_f || b->sz < n) continue;
        if (b->sz >= n + sizeof(StbiBlk) + 32u) {
            auto *nb = reinterpret_cast<StbiBlk *>(reinterpret_cast<unsigned char *>(b + 1) + n);
            nb->sz = b->sz - n - sizeof(StbiBlk);
            nb->free_f = 1;
            nb->next = b->next;
            nb->prev = b;
            if (b->next) b->next->prev = nb;
            b->next = nb;
            b->sz = n;
        }
        b->free_f = 0;
        return b + 1;
    }
    return nullptr;
}
static void stbi_pool_free(void *p) noexcept {
    if (!p) return;
    auto *b = static_cast<StbiBlk *>(p) - 1;
    if (b->free_f) return;
    b->free_f = 1;
    if (b->next && b->next->free_f) {
        StbiBlk *nx = b->next;
        b->sz += sizeof(StbiBlk) + nx->sz;
        b->next = nx->next;
        if (nx->next) nx->next->prev = b;
    }
    if (b->prev && b->prev->free_f) {
        StbiBlk *pv = b->prev;
        pv->sz += sizeof(StbiBlk) + b->sz;
        pv->next = b->next;
        if (b->next) b->next->prev = pv;
    }
}
static void *stbi_pool_realloc(void *p, std::size_t n) noexcept {
    if (!p) return stbi_pool_malloc(n);
    if (n == 0) { stbi_pool_free(p); return nullptr; }
    auto *b = static_cast<StbiBlk *>(p) - 1;
    std::size_t aligned = (n + 15u) & ~std::size_t{15u};
    if (b->sz >= aligned) return p;
    void *np = stbi_pool_malloc(aligned);
    if (!np) return nullptr;
    std::memcpy(np, p, b->sz);
    stbi_pool_free(p);
    return np;
}
#define STBI_MALLOC(sz)          stbi_pool_malloc(sz)
#define STBI_REALLOC(p,newsz)    stbi_pool_realloc(p,newsz)
#define STBI_FREE(p)             stbi_pool_free(p)
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ASSERT(x) ((void)0)
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#include "third_party/stb_image.h"
#pragma clang diagnostic pop

extern "C"
{
    std::size_t sceKernelGetDirectMemorySize();
    int sceKernelAllocateDirectMemory(std::int64_t search_start, std::int64_t search_end,
                                      std::size_t length, std::size_t alignment, int memory_type,
                                      std::int64_t *physical_address);
    int sceKernelMapDirectMemory(void **address, std::size_t length, int protection, int flags,
                                 std::int64_t physical_address, std::size_t alignment);
    int sceKernelSendNotificationRequest(std::uint32_t device, void *request, std::size_t size,
                                         int blocking);
    int sceKernelUsleep(std::uint32_t microseconds);
    int sceSystemServiceHideSplashScreen();
    int sceSystemServiceGetStatus(void *);

    int sceUserServiceInitialize(const void *params);
    int sceUserServiceGetInitialUser(int *user);
    int scePadInit();
    int scePadOpen(int user, int type, int index, const void *parameters);

    struct RawPadTouch
    {
        std::uint16_t x;
        std::uint16_t y;
        std::uint8_t id;
        std::uint8_t pad[3];
    };
    struct RawPadTouchData
    {
        std::uint8_t fingers;
        std::uint8_t pad1[3];
        std::uint32_t pad2;
        RawPadTouch touch[2];
    };
    static_assert(sizeof(RawPadTouchData) == 24);
    struct RawPadSample
    {
        std::uint32_t buttons;
        std::uint8_t left_x;
        std::uint8_t left_y;
        std::uint8_t right_x;
        std::uint8_t right_y;
        std::uint8_t l2;
        std::uint8_t r2;
        std::uint16_t padding;
        float orientation[4];
        float acceleration[3];
        float angular_velocity[3];
        RawPadTouchData touch_data;
        std::int32_t connected;
        std::uint64_t timestamp_us;
        std::uint8_t extension[16];
        std::uint8_t connected_count;
        std::uint8_t reserved1[15];
    };
    static_assert(sizeof(RawPadSample) == 120);
    static_assert(offsetof(RawPadSample, touch_data) == 0x34);
    int scePadRead(int handle, RawPadSample *samples, int count);

    int sceVideoOutOpen(std::int32_t user_id, std::int32_t bus_type, std::int32_t index,
                        const void *param);
    int sceVideoOutSetFlipRate(std::int32_t handle, std::int32_t rate);
    int sceVideoOutSubmitFlip(std::int32_t handle, std::int32_t buffer_index,
                              std::uint32_t flip_mode, std::int64_t flip_argument);
    int sceVideoOutWaitVblank(std::int32_t handle);

    int open(const char *path, int flags, ...);
    long read(int fd, void *buf, std::size_t n);
    long lseek(int fd, long offset, int whence);
    int close(int fd);
}

namespace
{
constexpr int kW = 1920, kH = 1080;
constexpr std::size_t kFrameBytes = 0x1000000, kMemoryBytes = kFrameBytes * 2, kMemoryAlign = 0x200000;
constexpr int kMemTypeWcGarlic = 3, kMapProt = 0x33;
constexpr std::uint64_t kPixelFormatRgba8Srgb = UINT64_C(0x8000000022000000);
constexpr int kAlreadyInitialized = static_cast<int>(0x80960003);

constexpr std::uint32_t kBtnUp = 0x10u, kBtnRight = 0x20u, kBtnDown = 0x40u, kBtnLeft = 0x80u;
constexpr std::uint32_t kBtnR3 = 0x4u;
constexpr std::uint32_t kBtnL2 = 0x100u, kBtnR2 = 0x200u;
constexpr std::uint32_t kBtnL1 = 0x400u, kBtnR1 = 0x800u, kBtnTouchPad = 0x100000u;
constexpr std::uint32_t kBtnTriangle = 0x1000u, kBtnCircle = 0x2000u, kBtnCross = 0x4000u, kBtnSquare = 0x8000u;

struct VideoBuffer { void *data; void *metadata; void *r0; void *r1; };
struct VideoAttribute { std::uint8_t reserved[80]; };
extern "C" void sceVideoOutSetBufferAttribute2(VideoAttribute *, std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, std::uint32_t, std::uint64_t);
extern "C" int sceVideoOutRegisterBuffers2(std::int32_t, std::int32_t, std::int32_t, VideoBuffer *, std::int32_t, VideoAttribute *, std::int32_t, void *);
struct NotificationRequest { std::uint8_t reserved[45]; char message[3075]; };
NotificationRequest g_notif{};
[[noreturn]] void halt(const char *msg) noexcept { std::snprintf(g_notif.message, sizeof(g_notif.message), "%s", msg); (void)sceKernelSendNotificationRequest(0, &g_notif, sizeof(g_notif), 0); for (;;) (void)sceKernelUsleep(1000000); }

struct RGB { std::uint8_t r, g, b; };
constexpr RGB hex(std::uint32_t v) noexcept { return {static_cast<std::uint8_t>((v >> 16) & 0xFFu), static_cast<std::uint8_t>((v >> 8) & 0xFFu), static_cast<std::uint8_t>(v & 0xFFu)}; }
constexpr std::uint32_t pack_rgb(RGB c) noexcept { return (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b; }
constexpr RGB lerp_rgb(RGB a, RGB b, int num, int den) noexcept {
    if (den <= 0 || num <= 0) return a; if (num >= den) return b;
    return {static_cast<std::uint8_t>(a.r + ((static_cast<int>(b.r) - a.r) * num) / den),
            static_cast<std::uint8_t>(a.g + ((static_cast<int>(b.g) - a.g) * num) / den),
            static_cast<std::uint8_t>(a.b + ((static_cast<int>(b.b) - a.b) * num) / den)};
}

std::uint32_t g_lut_r[256], g_lut_g[256], g_lut_b[256];
void init_srgb_lut() noexcept {
    for (int i = 0; i < 256; ++i) {
        int v = static_cast<int>(__builtin_powf(static_cast<float>(i) / 255.0f, 1.04f) * 255.0f + 0.5f);
        if (v < 0) v = 0; if (v > 255) v = 255;
        auto uv = static_cast<std::uint32_t>(v);
        g_lut_r[i] = uv; g_lut_g[i] = uv << 8; g_lut_b[i] = (uv << 16) | 0xFF000000u;
    }
}

struct Theme { const char *name; RGB c1; RGB c2; };
constexpr std::array<Theme, 8> kThemes{{
    {"VOID", hex(0xa6b1c2u), hex(0x687487u)},
    {"ELECTRIC BLUE", hex(0x93cfeau), hex(0x9389edu)},
    {"MIDNIGHT", hex(0xA9AAFFu), hex(0x5D62C9u)},
    {"AQUAMARINE", hex(0x72d5aeu), hex(0x06B6D4u)},
    {"VICE CITY", hex(0xf37eb7u), hex(0xb7dc8fu)},
    {"LIME", hex(0xbbdc8eu), hex(0x92be5cu)},
    {"FULL RED", hex(0xf7938fu), hex(0xcf667au)},
    {"PINK", hex(0xe895d4u), hex(0xbb8edau)},
}};

constexpr int kNumLangs = 5;
constexpr const char *kLangCodes[kNumLangs] = {"ES", "EN", "FR", "DE", "PT"};
constexpr const char *kTabNames[kNumLangs][4] = {
    {"Social", "Chats", "Grupo", "Ajustes"},
    {"Social", "Chats", "Party", "Settings"},
    {"Social", "Chats", "Groupe", "Réglages"},
    {"Sozial", "Chats", "Party", "Optionen"},
    {"Social", "Chats", "Grupo", "Ajustes"},
};
int g_lang = 0;
int g_theme = 0;
void build_background() noexcept;
#include "themes.hpp"
bool vice_city() noexcept { return g_theme==0 || g_theme==4 || studio::custom(); }
bool g_sfx_enabled = true;
bool g_music_enabled = true;
#ifdef PLNK_EMBEDDED
bool g_music_available=false;
constexpr char audio_settings[]="/download0/PartyLink.audio";
void load_interface_audio(){
    if(auto *file=std::fopen(audio_settings,"rb")){
        unsigned char prefs[5]={0};
        const size_t n=std::fread(prefs,1,sizeof prefs,file);
        if(n>=3 && prefs[0]==1 && prefs[1]<=1 && prefs[2]<=1){
            g_sfx_enabled=prefs[1]!=0;
            g_music_enabled=prefs[2]!=0;
        } else if(n>=5 && prefs[0]==2 && prefs[1]<=1 && prefs[2]<=1) {
            g_sfx_enabled=prefs[1]!=0;
            g_music_enabled=prefs[2]!=0;
            int out=(int)prefs[4]-1; if(out<-1||out>2) out=2;
            ps5_audio_set_out_port(out);
        }
        std::fclose(file);
    }
}
bool save_interface_audio(bool effects,bool music_on){
    auto *file=std::fopen("/download0/PartyLink.audio.tmp","wb");
    if(!file)return false;
    ps5_audio_stats_t st{}; ps5_audio_get_stats(&st);
    const int out=plnk_audio_output_preference();
    const unsigned char prefs[]={2,(unsigned char)effects,(unsigned char)music_on,
        (unsigned char)(st.mode<0?0:(st.mode>2?2:st.mode)),
        (unsigned char)(out+1)};
    bool written=std::fwrite(prefs,1,sizeof prefs,file)==sizeof prefs;
    if(std::fclose(file)||!written)return false;
    return !std::rename("/download0/PartyLink.audio.tmp",audio_settings);
}
#endif

std::uint32_t g_bg[kW * kH];
std::uint32_t g_canvas[kW * kH];
std::uint8_t *g_icon_rgba = nullptr;
constexpr int g_icon_sz = 76;

std::uint8_t *g_font_reg_buf = nullptr, *g_font_bold_buf = nullptr;
stbtt_fontinfo g_font_reg{}, g_font_bold{};
bool g_has_reg = false, g_has_bold = false;

constexpr int kMaxGlyphs = 4096, kGlyphPoolBytes = 4 * 1024 * 1024;
struct CachedGlyph { int cp, px_size, bold, w, h, x0, y0, adv; std::uint32_t offset; bool used; };
CachedGlyph g_gcache[kMaxGlyphs];
std::uint8_t g_gpool[kGlyphPoolBytes];
std::uint32_t g_gpool_used = 0;

const CachedGlyph *get_glyph(int cp, int px_size, int bold) noexcept {
    bold = bold && g_has_bold;
    int slot = (cp * 31 + px_size * 257 + bold * 733) & (kMaxGlyphs-1);
    int probes = 0;
    while (g_gcache[slot].used && probes < kMaxGlyphs) {
        const auto &entry = g_gcache[slot];
        if (entry.cp == cp && entry.px_size == px_size && entry.bold == bold) return &entry;
        slot = (slot+1) & (kMaxGlyphs-1); ++probes;
    }
    bool ub = (bold != 0) && g_has_bold; if (!ub && !g_has_reg) return nullptr;
    stbtt_fontinfo *fi = ub ? &g_font_bold : &g_font_reg;
    float sc = stbtt_ScaleForPixelHeight(fi, static_cast<float>(px_size));
    int adv = 0, lsb = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointHMetrics(fi, cp, &adv, &lsb);
    stbtt_GetCodepointBitmapBox(fi, cp, sc, sc, &x0, &y0, &x1, &y1);
    int gw = x1 - x0, gh = y1 - y0; std::uint32_t need = (gw > 0 && gh > 0) ? static_cast<std::uint32_t>(gw * gh) : 0;
    if (need > kGlyphPoolBytes) return nullptr;
    if (probes == kMaxGlyphs || g_gpool_used + need > kGlyphPoolBytes) {
        // Bitmaps are consumed immediately. Recycle the atlas on exhaustion.
        for (auto &entry : g_gcache) entry.used = false;
        g_gpool_used = 0;
        slot = (cp * 31 + px_size * 257 + bold * 733) & (kMaxGlyphs-1);
    }
    CachedGlyph &g = g_gcache[slot];
    g = {cp, px_size, bold, gw, gh, x0, y0, static_cast<int>(static_cast<float>(adv) * sc + 0.5f), g_gpool_used, true};
    if (need > 0) { stbtt_MakeCodepointBitmap(fi, g_gpool + g.offset, gw, gh, gw, sc, sc, cp); g_gpool_used += need; }
    return &g;
}

int g_clip_top = 0, g_clip_bot = kH;
inline void blend_px(int x, int y, RGB c, int alpha) noexcept {
    if (static_cast<unsigned>(x) >= kW || y < g_clip_top || y >= g_clip_bot || static_cast<unsigned>(y) >= kH || alpha <= 0) return;
    std::uint32_t &dst = g_canvas[y * kW + x];
    if (alpha >= 255) { dst = pack_rgb(c); return; }
    int dr = static_cast<int>((dst >> 16) & 0xFFu), dg = static_cast<int>((dst >> 8) & 0xFFu), db = static_cast<int>(dst & 0xFFu), inv = 255 - alpha;
    dst = (static_cast<std::uint32_t>((c.r * alpha + dr * inv) >> 8) << 16) |
          (static_cast<std::uint32_t>((c.g * alpha + dg * inv) >> 8) << 8) |
          static_cast<std::uint32_t>((c.b * alpha + db * inv) >> 8);
}
void fill_rect_a(int x, int y, int w, int h, RGB c, int alpha) noexcept {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > kW ? kW : x + w, y1 = y + h > kH ? kH : y + h;
    for (int py = y0; py < y1; ++py) for (int px = x0; px < x1; ++px) blend_px(px, py, c, alpha);
}
// Signed distance in half-pixels. Only the one-pixel fringe needs a square root.
inline int coverage(int dx,int dy,int r) noexcept {
    if(dx<=0||dy<=0)return 255;
    int d=dx*dx+dy*dy;
    if(d<=(2*r-1)*(2*r-1))return 255;
    if(d>=(2*r+1)*(2*r+1))return 0;
    return int((2*r+1-__builtin_sqrtf(float(d)))*127.5f);
}
inline int corner(int i,int j,int w,int h,int r) noexcept {
    int u=i<w-1-i?i:w-1-i,v=j<h-1-j?j:h-1-j;
    return coverage(2*(r-u)-1,2*(r-v)-1,r);
}
void fill_round_rect(int x,int y,int w,int h,int r,RGB c,int alpha) noexcept {
    if(w<1||h<1||alpha<=0)return;
    if(r>w/2)r=w/2;if(r>h/2)r=h/2;
    for(int j=0;j<h;++j){
        int edge=(j<r||j>=h-r)?r:0;
        for(int i=0;i<edge;++i){
            int a=alpha*corner(i,j,w,h,r)/255;
            blend_px(x+i,y+j,c,a);blend_px(x+w-1-i,y+j,c,a);
        }
        for(int i=edge;i<w-edge;i++)blend_px(x+i,y+j,c,alpha);
    }
}
void stroke_round_rect(int x,int y,int w,int h,int r,int t,RGB c,int alpha) noexcept {
    if(w<1||h<1||t<1||alpha<=0)return;
    if(r>w/2)r=w/2;if(r>h/2)r=h/2;
    int inner=r>t?r-t:0;
    for(int j=0;j<h;j++){
        int span=(j<t||j>=h-t)?w:(j<r||j>=h-r?r:t);
        for(int i=0;i<w;i++){
            if(i==span && w>span*2)i=w-span;
            int a=corner(i,j,w,h,r);
            if(i>=t&&j>=t&&i<w-t&&j<h-t)a-=corner(i-t,j-t,w-2*t,h-2*t,inner);
            blend_px(x+i,y+j,c,alpha*a/255);
        }
    }
}
void fill_circle(int cx,int cy,int r,RGB c,int alpha) noexcept {
    for(int j=-r;j<=r;j++)for(int i=-r;i<=r;i++){
        int d=i*i+j*j;
        int a=d<=r*(r-1)?255:d>r*(r+1)?0:int((r+.5f-__builtin_sqrtf(float(d)))*255);
        blend_px(cx+i,cy+j,c,alpha*a/255);
    }
}
void draw_line(int x0, int y0, int x1, int y1, int thick, RGB c) noexcept {
    int dx = x1 - x0, dy = y1 - y0, steps = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    if (steps <= 0) { fill_circle(x0, y0, thick, c, 255); return; }
    for (int i = 0; i <= steps; ++i) fill_circle(x0 + (dx * i) / steps, y0 + (dy * i) / steps, thick, c, 255);
}
void draw_line_thin(int x0, int y0, int x1, int y1, RGB c, int alpha) noexcept {
    int dx = x1 - x0, dy = y1 - y0, adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy, steps = adx > ady ? adx : ady;
    if (steps <= 0) { blend_px(x0, y0, c, alpha); return; }
    for (int i = 0; i <= steps; ++i) blend_px(x0 + (dx * i) / steps, y0 + (dy * i) / steps, c, alpha);
}
void draw_ps_btn(int cx, int cy, char kind) noexcept {
    fill_circle(cx, cy, 11, hex(0x1E293Bu), 245);
    if (kind == 'X') { RGB col = hex(0x60A5FAu); draw_line(cx - 4, cy - 4, cx + 4, cy + 4, 1, col); draw_line(cx + 4, cy - 4, cx - 4, cy + 4, 1, col); }
    else if (kind == 'O') stroke_round_rect(cx - 5, cy - 5, 11, 11, 5, 2, hex(0xF87171u), 255);
    else if (kind == 'S') stroke_round_rect(cx - 4, cy - 4, 9, 9, 1, 2, hex(0xF472B6u), 255);
    else if (kind == 'T') { RGB col = hex(0x4ADE80u); draw_line(cx, cy - 5, cx + 5, cy + 4, 1, col); draw_line(cx + 5, cy + 4, cx - 5, cy + 4, 1, col); draw_line(cx - 5, cy + 4, cx, cy - 5, 1, col); }
}

void draw_star(int cx, int cy, int r, RGB c, bool filled) noexcept {
    constexpr float vx_unit[10] = { 0.0f, 0.2469f, 0.9511f, 0.3994f, 0.5878f, 0.0f, -0.5878f, -0.3994f, -0.9511f, -0.2469f };
    constexpr float vy_unit[10] = { -1.0f, -0.3398f, -0.3090f, 0.1298f, 0.8090f, 0.4200f, 0.8090f, 0.1298f, -0.3090f, -0.3398f };
    float vx[10], vy[10];
    for (int i = 0; i < 10; ++i) { vx[i] = static_cast<float>(cx) + vx_unit[i] * static_cast<float>(r); vy[i] = static_cast<float>(cy) + vy_unit[i] * static_cast<float>(r); }
    if (filled) {
        for (int py = cy - r - 1; py <= cy + r + 1; ++py) for (int px = cx - r - 1; px <= cx + r + 1; ++px) {
            float fx = static_cast<float>(px), fy = static_cast<float>(py); bool inside = false;
            for (int i = 0, j = 9; i < 10; j = i++) {
                if (((vy[i] > fy) != (vy[j] > fy)) && (fx < (vx[j] - vx[i]) * (fy - vy[i]) / (vy[j] - vy[i] + 1e-6f) + vx[i])) inside = !inside;
            }
            if (inside) blend_px(px, py, c, 255);
        }
    } else {
        for (int i = 0; i < 10; ++i) { int j = (i + 1) % 10; draw_line_thin(static_cast<int>(vx[i] + 0.5f), static_cast<int>(vy[i] + 0.5f), static_cast<int>(vx[j] + 0.5f), static_cast<int>(vy[j] + 0.5f), c, 225); }
    }
}
void draw_img_icon(int x, int y, RGB c) noexcept {
    stroke_round_rect(x, y, 16, 12, 2, 1, c, 220); fill_circle(x + 5, y + 4, 1, c, 220);
    draw_line_thin(x + 2, y + 9, x + 6, y + 6, c, 220); draw_line_thin(x + 6, y + 6, x + 9, y + 8, c, 220);
    draw_line_thin(x + 9, y + 8, x + 12, y + 5, c, 220); draw_line_thin(x + 12, y + 5, x + 14, y + 9, c, 220);
}
void draw_scrollbar(int x, int y, int h, int total, int visible, int offset, RGB ac) noexcept {
    if (total <= visible || total <= 0) return;
    fill_round_rect(x, y, 6, h, 3, hex(0xFFFFFFu), 36);
    int th = (h * visible) / total; if (th < 28) th = 28;
    int max_off = total - visible, ty = y + ((h - th) * offset) / (max_off > 0 ? max_off : 1);
    if (ty < y) ty = y; if (ty + th > y + h) ty = y + h - th;
    fill_round_rect(x, ty, 6, th, 3, ac, 230);
}
void fill_grad_h(int x, int y, int w, int h, int r, RGB c1, RGB c2, int alpha) noexcept {
    if (w <= 0 || h <= 0) return; if (r * 2 > w) r = w / 2; if (r * 2 > h) r = h / 2;
    for(int i=0;i<w;i++){
        RGB ink=lerp_rgb(c1,c2,i,w);
        for(int j=0;j<h;j++)blend_px(x+i,y+j,ink,alpha*corner(i,j,w,h,r)/255);
    }
}
void fill_bar_v(int x, int y, int w, int h, RGB top, RGB bot, int alpha) noexcept { for (int yy = 0; yy < h; ++yy) fill_rect_a(x, y + yy, w, 1, lerp_rgb(top, bot, yy, h), alpha); }
// Only shade pixels close to the rim. The large panel interiors stay flat.
void neon_rim(int x,int y,int w,int h,int r,RGB left,RGB right,int power) noexcept {
    power=power/(vice_city()?4:2);
    const int glow=9;
    for(int py=-glow;py<h+glow;++py) {
        int dy=py<r?r-py:py>=h-r?py-h+r+1:0;
        int vert=py<h/2?py:h-1-py;
        for(int px=-glow;px<w+glow;++px) {
            if(vert>glow && px==r+glow+1) px=w-r-glow-1;
            int horiz=px<w/2?px:w-1-px;
            int dx=horiz<r?r-horiz:0;
            // Distance in quarter pixels, using the exact circle at the corners.
            int d=(vert<horiz?vert:horiz)*4;
            if(dx && dy) {
                int square=16*(dx*dx+dy*dy);
                int lo=0,hi=4*(dx+dy)+1;
                while(hi-lo>1) {
                    int mid=(lo+hi)/2;
                    if(mid*mid<=square) lo=mid; else hi=mid;
                }
                d=4*r-lo;
            }
            if(d<0) d=-d;
            if(d>glow*4) continue;
            RGB tone=lerp_rgb(left,right,px,w);
            int k=d<=4?255-33*d:(37-d)*(37-d)/12;
            blend_px(x+px,y+py,tone,k*power/255);
        }
    }
}
void draw_card(int x,int y,int w,int h,RGB ac,RGB ac2,bool hi,bool modal=false) noexcept {
    if(vice_city()) {
        const RGB surface=studio::custom()?studio::current().panel:
            g_theme==0?hex(0x11151eu):hex(0x11192bu);
        fill_round_rect(x,y,w,h,24,surface,modal?252:232);
        stroke_round_rect(x,y,w,h,24,1,hi?ac:hex(0xc1cbe4u),hi?89:39);
        return;
    }
    fill_round_rect(x,y,w,h,24,hex(0x070e22u),modal?249:212);
    // Opposite pools of colour echo the two lights on the headset.
    for(int i=0;i<2;++i) {
        int rw=w<960?w/2:480;
        for(int v=3;v<156 && v<h/2;++v) {
            int fade=(156-v)*(156-v);
            for(int u=3;u<rw;++u) {
                if(u<24 && v<24 && (24-u)*(24-u)+(24-v)*(24-v)>441) continue;
                int a=(rw-u)*fade/rw;
                blend_px(i?x+w-u-1:x+u,i?y+h-v-1:y+v,i?ac2:ac,a/650);
            }
        }
    }
    neon_rim(x,y,w,h,24,ac,ac2,hi?185:112);
}
void draw_icon(int x, int y, int r, RGB bc) noexcept {
    if (!g_icon_rgba) return; int sz = g_icon_sz;
    for (int py = 0; py < sz; ++py) for (int px = 0; px < sz; ++px) {
        int aa=corner(px,py,sz,sz,r); if(!aa)continue;
        std::size_t idx = static_cast<std::size_t>(py * sz + px) * 4;
        blend_px(x + px, y + py, {g_icon_rgba[idx], g_icon_rgba[idx + 1], g_icon_rgba[idx + 2]}, g_icon_rgba[idx+3]*aa/255);
    }
    stroke_round_rect(x, y, sz, sz, r, 1, bc, 180);
}
void draw_rgba_rounded(int x, int y, int w, int h, int r, const std::uint8_t *rgba, RGB border) noexcept {
    if (!rgba || w <= 0 || h <= 0) return;
    for (int py = 0; py < h; ++py) for (int px = 0; px < w; ++px) {
        int aa=corner(px,py,w,h,r); if(!aa)continue;
        std::size_t idx = static_cast<std::size_t>(py * w + px) * 4;
        blend_px(x + px, y + py, {rgba[idx], rgba[idx + 1], rgba[idx + 2]}, rgba[idx+3]*aa/255);
    }
    stroke_round_rect(x, y, w, h, r, 1, border, 90);
}

int utf8_next(const char *&p) noexcept {
    auto c = static_cast<unsigned char>(*p); if (!c) return 0; if (c < 0x80) { ++p; return c; }
    if ((c & 0xE0) == 0xC0 && p[1]) { int cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(p[1]) & 0x3F); p += 2; return cp; }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) { int cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(p[1]) & 0x3F) << 6) | (static_cast<unsigned char>(p[2]) & 0x3F); p += 3; return cp; }
    if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { p += 4; return '?'; }
    ++p; return '?';
}
void draw_ttf(int x, int y, const char *text, int px_size, RGB c, bool bold, int max_w = 0) noexcept {
    if (!text) return; stbtt_fontinfo *fi = (bold && g_has_bold) ? &g_font_bold : &g_font_reg; if (!g_has_reg && !g_has_bold) return;
    float sc = stbtt_ScaleForPixelHeight(fi, static_cast<float>(px_size)); int asc = 0, desc = 0, gap = 0; stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    int base = y + static_cast<int>(static_cast<float>(asc) * sc), limit = max_w > 0 ? x + max_w : kW - 16, cx = x; const char *p = text;
    while (*p) {
        int cp = utf8_next(p); if (!cp) break; const CachedGlyph *g = get_glyph(cp, px_size, bold ? 1 : 0); if (!g) continue;
        if (cx + g->adv > limit) break;
        if (g->w > 0 && g->h > 0) {
            const std::uint8_t *bm = g_gpool + g->offset; int dx = cx + g->x0, dy = base + g->y0;
            for (int r = 0; r < g->h; ++r) for (int co = 0; co < g->w; ++co) if (bm[r * g->w + co]) blend_px(dx + co, dy + r, c, bm[r * g->w + co]);
        }
        cx += g->adv;
    }
}
int measure_ttf(const char *text, int px_size, bool bold) noexcept {
    if (!text) return 0; int w = 0; const char *p = text;
    while (*p) { int cp = utf8_next(p); if (!cp) break; if (const CachedGlyph *g = get_glyph(cp, px_size, bold ? 1 : 0)) w += g->adv; }
    return w;
}
void draw_btn_box(int x, int y, int w, int h, const char *label, RGB bg, RGB bd, RGB tc, bool bold = true) noexcept {
    bool primary=bg.r==16 && bg.g==85 && bg.b==75;
    bool join_btn=bg.r==0x0E && bg.g==0x4A && bg.b==0x6B;
    bool disabled_btn=bg.r==0x12 && bg.g==0x19 && bg.b==0x28;
    bool active=bg.r==bd.r && bg.g==bd.g && bg.b==bd.b;
    if(vice_city()) {
        if(active)tc=hex(0x10182cu);
        if(primary){bg=hex(0x254942u);tc=hex(0xc0f2ddu);}
        else if(join_btn){bg=hex(0x0E4A6Bu);tc=hex(0xE0F2FEu);}
        else if(disabled_btn){bg=hex(0x111726u);tc=hex(0x4B5568u);}
        else if(bg.r>bg.b&&!active){bg=hex(0x442939u);tc=hex(0xffc7cfu);}
        else if(!active)bg=hex(0x26334bu);
        fill_round_rect(x,y,w,h,9,bg,disabled_btn?165:238);
        stroke_round_rect(x,y,w,h,9,1,bd,(primary||join_btn)?130:disabled_btn?28:34);
    } else if(primary || join_btn || active) {
        if(join_btn) {
            fill_grad_h(x,y,w,h,h/2,hex(0x0284C7u),hex(0x38BDF8u),255);
            stroke_round_rect(x,y,w,h,h/2,1,hex(0xBAE6FDu),200);
            tc=hex(0x082F49u);
        } else {
            fill_grad_h(x,y,w,h,h/2,hex(0x53f1ffu),hex(0x9caaffu),255);
            stroke_round_rect(x,y,w,h,h/2,1,hex(0xe0ffffu),182);
            tc=hex(0x041029u);
        }
    } else if(disabled_btn) {
        fill_round_rect(x,y,w,h,h/2,hex(0x101726u),165);
        stroke_round_rect(x,y,w,h,h/2,1,hex(0x334155u),65);
        tc=hex(0x4B5568u);
    } else {
        bool danger=bg.r>bg.b;
        fill_round_rect(x,y,w,h,h/2,danger?hex(0x42142fu):hex(0x122243u),237);
        stroke_round_rect(x,y,w,h,h/2,1,danger?hex(0xff709cu):hex(0x74bbffu),danger?190:122);
    }
    if (!label || !*label) return;
    int size=h>=38?22:19;
    while(size>14 && measure_ttf(label,size,bold)>w-10) --size;
    int lw=measure_ttf(label,size,bold);

    draw_ttf(x+(lw<w-8?(w-lw)/2:4),y+(h-size)/2-1,label,size,tc,bold,w-8);
}
void draw_star_btn(int x, int y, int w, int h, bool fav, RGB gold, RGB mut) noexcept {
    if(vice_city()) {
        fill_round_rect(x,y,w,h,9,fav?hex(0x3a3340u):hex(0x1B2742u),240);
        stroke_round_rect(x,y,w,h,9,1,fav?gold:hex(0xffffffu),fav?65:26);
    }
    draw_star(x + w / 2, y + h / 2, 8, fav ? gold : mut, fav);
}

std::uint8_t *load_file_bytes(const char *path, std::size_t *out_sz) noexcept {
#ifdef PARTY_PREVIEW
    if (!std::strncmp(path,"/app0/",6)) path+=6;
#endif
    if (out_sz) *out_sz = 0;
    int fd = open(path, 0); if (fd < 0) return nullptr;
    long sz = lseek(fd, 0, 2); if (lseek(fd, 0, 0) != 0) { close(fd); return nullptr; }
    if (sz <= 0 || sz > 16 * 1024 * 1024) { close(fd); return nullptr; }
    auto *buf = static_cast<std::uint8_t *>(std::malloc(static_cast<std::size_t>(sz))); if (!buf) { close(fd); return nullptr; }
    std::size_t got = 0; while (got < static_cast<std::size_t>(sz)) { long r = read(fd, buf + got, static_cast<std::size_t>(sz) - got); if (r <= 0) break; got += static_cast<std::size_t>(r); }
    close(fd);
    if (got != static_cast<std::size_t>(sz)) { std::free(buf); return nullptr; }
    if (out_sz) *out_sz = got;
    return buf;
}

[[nodiscard]] constexpr std::size_t tiled_byte_offset(unsigned x, unsigned y) noexcept {
    std::uint32_t offset = ((y << 4) & 0x70U) ^ ((y << 5) & 0xf00U) ^ ((y << 9) & 0x1000U) ^ ((y << 8) & 0x4000U) ^ ((x << 2) & 0xcU) ^ ((x << 5) & 0x380U) ^ ((x << 4) & 0x400U) ^ ((x << 6) & 0x800U) ^ ((x << 9) & 0xa000U);
    return (static_cast<std::size_t>(((y >> 7) * ((kW + 127U) >> 7)) + (x >> 7)) << 16) + offset;
}
inline void write_fb_px(std::uint8_t *fb, unsigned x, unsigned y, std::uint32_t p) noexcept {
    *reinterpret_cast<std::uint32_t *>(fb + tiled_byte_offset(x, y)) = g_lut_b[p & 0xFFu] | g_lut_g[(p >> 8) & 0xFFu] | g_lut_r[(p >> 16) & 0xFFu];
}
void blit_rect_fb(std::uint8_t *fb, int x, int y, int w, int h) noexcept {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > kW ? kW : x + w, y1 = y + h > kH ? kH : y + h;
    for (int py = y0; py < y1; ++py) { const std::uint32_t *src = g_canvas + py * kW; for (int px = x0; px < x1; ++px) write_fb_px(fb, static_cast<unsigned>(px), static_cast<unsigned>(py), src[px]); }
    __asm__ volatile("sfence" ::: "memory");
}
void blit_full_fb(std::uint8_t *fb) noexcept { blit_rect_fb(fb, 0, 0, kW, kH); }
void draw_cursor_fb(std::uint8_t *fb, int cx, int cy, RGB ac) noexcept {
    for (int r = 0; r < 18; ++r) {
        int w = (r < 12) ? (r + 1) : (18 - r) / 2 + 2;
        for (int c = 0; c < w; ++c) {
            int px = cx + c, py = cy + r; if (static_cast<unsigned>(px) >= kW || static_cast<unsigned>(py) >= kH) continue;
            write_fb_px(fb, static_cast<unsigned>(px), static_cast<unsigned>(py), (c == 0 || c == w - 1 || r == 0 || r == 17) ? pack_rgb(ac) : 0xFFFFFFu);
        }
    }
    __asm__ volatile("sfence" ::: "memory");
}

void build_background() noexcept {
    for (int y = 0; y < kH; ++y) { std::uint32_t px = pack_rgb(hex(0x070B19u)); for (int x = 0; x < kW; ++x) g_bg[y * kW + x] = px; }
    std::size_t sz = 0;
    if (std::uint8_t *raw = load_file_bytes("/app0/assets/images/banner.jpg", &sz)) {
        int iw = 0, ih = 0, ch = 0;
        if (std::uint8_t *img = stbi_load_from_memory(raw, static_cast<int>(sz), &iw, &ih, &ch, 3)) {
            for (int y = 0; y < kH; ++y) {
                int sy = (y * ih) / kH, dark = 112+(y*58)/kH, inv = 255 - dark;
                for (int x = 0; x < kW; ++x) {
                    std::size_t si = static_cast<std::size_t>(sy * iw + ((x * iw) / kW)) * 3;
                    g_bg[y * kW + x] = (static_cast<std::uint32_t>((img[si] * inv + 6 * dark) >> 8) << 16) |
                                       (static_cast<std::uint32_t>((img[si + 1] * inv + 10 * dark) >> 8) << 8) |
                                       static_cast<std::uint32_t>((img[si + 2] * inv + 24 * dark) >> 8);
                }
            }
            stbi_image_free(img);
        }
        std::free(raw);
    }
    if (std::uint8_t *raw = load_file_bytes("/app0/sce_sys/icon0.png", &sz)) {
        int iw = 0, ih = 0, ch = 0;
        if (std::uint8_t *img = stbi_load_from_memory(raw, static_cast<int>(sz), &iw, &ih, &ch, 4)) {
            g_icon_rgba = static_cast<std::uint8_t *>(std::malloc(static_cast<std::size_t>(g_icon_sz * g_icon_sz * 4)));
            if (g_icon_rgba) for (int y = 0; y < g_icon_sz; ++y) for (int x = 0; x < g_icon_sz; ++x)
                std::memcpy(g_icon_rgba + static_cast<std::size_t>(y * g_icon_sz + x) * 4, img + static_cast<std::size_t>(((y * ih) / g_icon_sz) * iw + ((x * iw) / g_icon_sz)) * 4, 4);
            stbi_image_free(img);
        }
        std::free(raw);
    }
}

// --- Data structures ---
struct LiveState {
    char online_id[64]{}; char account_id[40]{}; int logged_in = 0, can_refresh = 0, audio_mode = 0, out_port_type = 2, volume_pct = 100, mic_gain_pct = 100;
    int muted = 0, deafened = 0, hw_muted = 0; std::uint32_t in_rate = 48000;
    int mic_peak = 0; float mic_rms_db = -96.0f; int bands[16]{}; int voice_state = 0;
    bool can_send_voice = true, can_receive_voice = true;
    int dcep_state = 0;
    std::uint64_t tx_errors = 0, rx_rtp = 0, rx_decoded = 0;
    std::uint64_t tx_pkts = 0, rx_pkts = 0, rx_udp = 0, rx_stun = 0, rx_rtcp = 0, rx_srtp_err = 0, rx_opus_err = 0;
    int daemon_ok = 0;
    char rtc_remote[64]{};
    char psn_diag[64]{};
};
struct VoicePeer { std::uint32_t ssrc = 0; int vol_pct = 100; int muted = 0; int speaking = 0; };
struct Avatar {
    std::uint64_t id;
    const std::uint8_t *bytes;
    std::uint32_t size;
    bool tried,valid;
    std::uint8_t small[40*40*4],large[64*64*4];
};
Avatar avatars[96]{};
int avatar_count=0;
std::uint8_t *avatar_data=nullptr;
void load_avatars(const char *file) noexcept {
    std::size_t n=0;
    avatar_data=load_file_bytes(file,&n);
    if(!avatar_data || n<5 || std::memcmp(avatar_data,"PLAV1",5)) return;
    std::size_t pos=5;
    while(n-pos>=12 && avatar_count<96) {
        auto &a=avatars[avatar_count]; a=Avatar{};
        std::memcpy(&a.id,avatar_data+pos,8);
        std::memcpy(&a.size,avatar_data+pos+8,4);
        pos+=12;
        if(!a.size || a.size>524288 || a.size>n-pos) break;
        a.bytes=avatar_data+pos; pos+=a.size; ++avatar_count;
    }
}
bool decode_avatar(Avatar &a) noexcept {
        if(!a.tried) {
            a.tried=true;
            int w=0,h=0,c=0;
            if(!stbi_info_from_memory(a.bytes,int(a.size),&w,&h,&c) || w<1 || h<1 || w>2048 || h>2048) return false;
            auto *img=stbi_load_from_memory(a.bytes,int(a.size),&w,&h,&c,4);
            if(!img) return false;
            int side=w<h?w:h;
            for(int s=40;s<=64;s+=24) {
                auto *pixels=s==40?a.small:a.large;
                for(int yy=0;yy<s;++yy) for(int xx=0;xx<s;++xx) {
                    int sx=(w-side)/2+xx*side/s,sy=(h-side)/2+yy*side/s;
                    std::memcpy(pixels+4*(yy*s+xx),img+4*(sy*w+sx),4);
                }
            }
            stbi_image_free(img); a.valid=true;
        }
    return a.valid;
}
bool draw_avatar(const char *id,int x,int y,int size) noexcept {
    std::uint64_t uid=std::strtoull(id,nullptr,10);
    if (!uid || size<16 || size>96) return false;
    for(int i=0;i<avatar_count;++i) {
        auto &a=avatars[i];
        if(a.id!=uid) continue;
        if(!a.tried && !decode_avatar(a)) return false;
        if(!a.valid) return false;
        if(size==40) {
            draw_rgba_rounded(x,y,40,40,20,a.small,hex(0xB6CEEDu));
        } else if(size==64) {
            draw_rgba_rounded(x,y,64,64,32,a.large,hex(0xB6CEEDu));
        } else {
            static std::uint8_t scaled[96*96*4];
            const std::uint8_t *src = (size < 40) ? a.small : a.large;
            const int src_sz = (size < 40) ? 40 : 64;
            for(int yy=0;yy<size;++yy) for(int xx=0;xx<size;++xx)
                std::memcpy(scaled+4*(yy*size+xx),src+4*((yy*src_sz/size)*src_sz+(xx*src_sz/size)),4);
            draw_rgba_rounded(x,y,size,size,size/2,scaled,hex(0xB6CEEDu));
        }
        return true;
    }
    return false;
}
struct FriendItem { bool has_avatar=false; char id[40]{}; char name[48]{}; char game[64]{}; int online = 0; int fav = 0; };
struct Streamer { char account[40]{},name[48]{},platform[20]{}; };
struct PartyItem { Streamer streams[16]{}; int count=0; char member_names[16][48]{}; char member_ids[16][40]{}; int member_count=0; char sid[96]{}; char gid[96]{}; char name[64]{}; };
struct GroupItem {
    char gid[96]{}; char tid[96]{}; char name[64]{};
    int fav = 0; int hidden = 0; int member_count = 0;
    char members_preview[128]{}; char last_sender[48]{}; char last_text[180]{};
    char last_time[20]{}; int last_is_img = 0; int preview_loaded = 0;
};
struct MsgItem { char sender[48]{}; char body[180]{}; char time_str[20]{}; char res_id[256]{}; char yt_id[16]{}; int is_img = 0; bool is_sticker = false; bool video=false,resource_video=false,is_yt=false; };
struct YtMeta { char id[16]{}; char title[140]{}; char author[64]{}; bool fetched = false; };
YtMeta g_yt_meta[16]{}; int g_yt_meta_next = 0;
const YtMeta *find_yt_meta(const char *id) noexcept {
    if (!id || !id[0]) return nullptr;
    for (int i = 0; i < 16; ++i)
        if (g_yt_meta[i].fetched && !std::strcmp(g_yt_meta[i].id, id)) return &g_yt_meta[i];
    return nullptr;
}
bool extract_youtube_id(const char *text, char out[16]) noexcept {
    out[0] = '\0';
    if (!text || !text[0]) return false;
    const char *p = nullptr;
    if ((p = std::strstr(text, "youtu.be/")) != nullptr) p += 9;
    else if ((p = std::strstr(text, "youtube.com/watch?v=")) != nullptr) p += 20;
    else if ((p = std::strstr(text, "youtube.com/shorts/")) != nullptr) p += 19;
    else if ((p = std::strstr(text, "youtube.com/live/")) != nullptr) p += 17;
    else if ((p = std::strstr(text, "youtube.com/watch?")) != nullptr) {
        p = std::strstr(p, "&v=");
        if (p) p += 3;
    }
    if (!p) return false;
    for (int i = 0; i < 11; ++i) {
        unsigned char c = static_cast<unsigned char>(p[i]);
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') || c == '_' || c == '-')) return false;
        out[i] = static_cast<char>(c);
    }
    out[11] = '\0';
    return true;
}
struct ImgThumb { char gid[96]{}; std::uint8_t *compressed=nullptr; int bytes=0; char rid[256]{}; char err[64]{}; int w = 0, h = 0; std::uint8_t *rgba = nullptr; bool used = false; bool ok = false; };

LiveState g_live{};
VoicePeer g_peers[8]{}; int g_peer_count = 0;
char g_last_left_sid[96]{};
std::uint64_t g_last_left_until = 0;
char g_voice_err[96] = "";
FriendItem g_friends[96]{}; int g_friend_count = 0; int g_online_count = 0;
FriendItem g_vis_friends[96]{}; int g_vis_friend_count = 0;
PartyItem g_parties[16]{}; int g_party_count = 0;
GroupItem g_groups[64]{}; int g_group_count = 0;
GroupItem g_vis_groups[64]{}; int g_vis_group_count = 0;
MsgItem g_msgs[32]{}; int g_msg_count = 0;
constexpr int kMaxThumbs = 16;
ImgThumb g_thumbs[kMaxThumbs]{}; int g_thumb_next = 0;

constexpr int kStickerCount = 25;
constexpr char kStickerPkg[] = "PRESET0000000017";
constexpr char kStickerManifest[] = "https://psn-rsc.prod.dl.playstation.net/psn-rsc/sticker/preset/PRESET0000000017_1D694D5E61E354E5EDF4/manifest.json";
constexpr char kStickerBase[] = "https://psn-rsc.prod.dl.playstation.net/psn-rsc/sticker/preset/PRESET0000000017_1D694D5E61E354E5EDF4/size278x240";
struct StickerPreview { bool tried=false, ok=false; int w=0, h=0; std::uint8_t *rgba=nullptr; };
StickerPreview g_stk_tex[kStickerCount]{};
bool g_osk_stickers = false;
int g_stk_pack = 0; // 0 = Pack 1 (00..11), 1 = Pack 2 (12..24)
int g_stk_sel = 0;

struct PeerPref { char name[48]; int vol; int muted; };
PeerPref g_peer_prefs[32]{};
int g_peer_pref_count = 0;
std::uint32_t g_applied_ssrcs[16]{};
int g_applied_ssrc_cnt = 0;

bool g_app_foreground = true;
bool g_notifs_enabled = true;
bool g_notif_sfx = true;
int g_notif_sec = 5; // 3, 5, 8, 10 seconds
struct UiNotif {
    std::uint32_t id = 0;
    int kind = 4; // 1=call/online (green), 2=leave/err (red), 3=msg/req (accent), 4=info (gold)
    char msg[160]{};
    char action[24]{};
    char target[96]{};
    std::uint64_t born_ms = 0;
    std::uint64_t dur_ms = 5000;
    bool active = false;
};
constexpr int kMaxUiNotifs = 3;
UiNotif g_ui_notifs[kMaxUiNotifs]{};
std::uint32_t g_last_daemon_notif_id = 0;
bool g_daemon_notifs_seeded = false;

char g_fav_friends[4096]{};
char g_fav_groups[4096]{};
char g_hidden_groups[8192]{};

bool g_show_hidden = false, g_only_online = false;
int g_confirm_group_idx = -1, g_profile_idx = -1;
int g_profile_btn = 0, g_profile_confirm = 0, g_confirm_group_btn = 0;
struct ProfileDetail {
    char id[40]{};
    bool loaded = false;
    bool is_plus = false;
    char about[160]{};
    int level = 0, progress = 0;
    int plat = 0, gold = 0, silver = 0, bronze = 0;
};
ProfileDetail g_prof{};
bool g_confirm_logout = false;
int g_tab = 0, g_col = 0, g_sel = 0, g_gfocus = 0, g_cur_chat = 0;
int g_row_action = 0;
int g_scroll_f = 0, g_scroll_g = 0, g_scroll_c = 0, g_scroll_m = 0, g_scroll_p = 0;
float g_chat_scroll_px = 0.0f;
char g_self_av_diag[64] = "";
int g_mx = 960, g_my = 540, g_prev_mx = 960, g_prev_my = 540;
bool g_show_cursor = false, g_pad_ok = false;
int g_header_focus = -1; // -1 none, 0-3 tabs, 4 mute, 5 deaf
char g_status_msg[96] = "Listo", g_toast_msg[96] = "";
std::uint64_t g_toast_until = 0;

// Built-in on-screen keyboard (OSK) state
// mode: 0=off, 1=send chat msg, 2=add friend onlineId, 3=paste NPSSO token
int g_osk_mode = 0, g_osk_row = 0, g_osk_col = 0, g_osk_pos = 0;
char g_osk_buf[256] = "";
constexpr const char *lower_keys[4] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm_."};

constexpr const char *upper_keys[4]={"1234567890","QWERTYUIOP","ASDFGHJKL-","ZXCVBNM_."};
constexpr const char *symbol_keys[4]={"!?.,:;@#%&","+-*/=()[]_","<>$^~{}|!?",".,:;@#%&="};
const char *const *kOskRows=lower_keys;
std::uint64_t mono_ms() noexcept { timeval tv{}; gettimeofday(&tv, nullptr); return static_cast<std::uint64_t>(tv.tv_sec) * 1000ULL + static_cast<std::uint64_t>(tv.tv_usec / 1000); }
constexpr char kNotifCfgFile[] = "/download0/PartyLink.notif";
void sync_notif_settings_to_daemon() noexcept {
    char body[96], r[64];
    std::snprintf(body, sizeof(body), "{\"notifs_enabled\":%d,\"notif_sfx\":%d}",
                  g_notifs_enabled ? 1 : 0, (g_sfx_enabled && g_notif_sfx) ? 1 : 0);
    (void)plnk_http_post("/api/audio", body, r, sizeof(r));
}
void send_ui_log(const char *msg) noexcept {
    if (!msg || !msg[0] || !g_live.daemon_ok) return;
    char body[320], r[64], clean[220];
    std::size_t j = 0;
    for (std::size_t i = 0; msg[i] && j + 1 < sizeof(clean); ++i) {
        unsigned char c = static_cast<unsigned char>(msg[i]);
        clean[j++] = (c < 32 || c == '"' || c == '\\') ? ' ' : static_cast<char>(c);
    }
    clean[j] = '\0';
    std::snprintf(body, sizeof(body), "{\"msg\":\"%s\"}", clean);
    (void)plnk_http_post("/api/client_log", body, r, sizeof(r));
}
void save_notif_settings() noexcept {
    if (FILE *fp = std::fopen(kNotifCfgFile, "wb")) {
        std::fprintf(fp, "%d %d %d\n", g_notifs_enabled ? 1 : 0, g_notif_sfx ? 1 : 0, g_notif_sec);
        std::fclose(fp);
    }
    sync_notif_settings_to_daemon();
}
void load_notif_settings() noexcept {
    if (FILE *fp = std::fopen(kNotifCfgFile, "rb")) {
        int en = 1, sfx = 1, sec = 5;
        if (std::fscanf(fp, "%d %d %d", &en, &sfx, &sec) == 3) {
            g_notifs_enabled = (en != 0);
            g_notif_sfx = (sfx != 0);
            if (sec == 3 || sec == 5 || sec == 8 || sec == 10) g_notif_sec = sec;
        }
        std::fclose(fp);
    }
}
void push_inapp_notif(int kind, const char *msg, const char *action="", const char *target="", bool force_show=false) noexcept {
    if (!msg || !msg[0]) return;
    if (!g_notifs_enabled && !force_show) return;
    const char *clean = (!std::strncmp(msg, "PartyLink: ", 11)) ? (msg + 11) : msg;
    const auto now = mono_ms();
    // Deduplicate identical active card
    for (int i = 0; i < kMaxUiNotifs; ++i) {
        if (g_ui_notifs[i].active && !std::strcmp(g_ui_notifs[i].msg, clean) && now < g_ui_notifs[i].born_ms + g_ui_notifs[i].dur_ms) {
            g_ui_notifs[i].born_ms = now;
            g_ui_notifs[i].dur_ms = static_cast<std::uint64_t>(g_notif_sec) * 1000ULL;
            return;
        }
    }
    // Shift down and insert newest at slot 0
    for (int i = kMaxUiNotifs - 1; i > 0; --i) g_ui_notifs[i] = g_ui_notifs[i - 1];
    UiNotif &u = g_ui_notifs[0];
    u = UiNotif{};
    u.kind = kind ? kind : 4;
    std::snprintf(u.msg, sizeof(u.msg), "%s", clean);
    std::snprintf(u.action, sizeof(u.action), "%s", action ? action : "");
    std::snprintf(u.target, sizeof(u.target), "%s", target ? target : "");
    u.born_ms = now;
    u.dur_ms = static_cast<std::uint64_t>(g_notif_sec) * 1000ULL;
    u.active = true;
}
int active_ui_notif_count(std::uint64_t now) noexcept {
    int cnt = 0;
    for (int i = 0; i < kMaxUiNotifs; ++i) {
        if (g_ui_notifs[i].active) {
            if (now >= g_ui_notifs[i].born_ms + g_ui_notifs[i].dur_ms) g_ui_notifs[i].active = false;
            else ++cnt;
        }
    }
    return cnt;
}
void show_toast(const char *msg) noexcept {
    if (!msg || !msg[0]) return;
    std::snprintf(g_toast_msg, sizeof(g_toast_msg), "%s", msg);
    std::snprintf(g_status_msg, sizeof(g_status_msg), "%s", msg);
    g_toast_until = mono_ms() + static_cast<std::uint64_t>(g_notif_sec) * 1000ULL;
    int kind = 4;
    if (std::strstr(msg, "Error") || std::strstr(msg, "No se pudo") || std::strstr(msg, "Saliste") || std::strstr(msg, "Silenciado") || std::strstr(msg, "caducada")) kind = 2;
    else if (std::strstr(msg, "Conectado") || std::strstr(msg, "enviado") || std::strstr(msg, "Llamada") || std::strstr(msg, "guardado")) kind = 1;
    push_inapp_notif(kind, msg, "", "", true);
}

void play_ui_chime(int kind = 1) noexcept {
    if (!g_sfx_enabled) return;
#ifdef PLNK_EMBEDDED
    ps5_audio_trigger_sfx(kind);
#else
    (void)kind;
    char r[64]; (void)plnk_http_post("/api/audio", "{\"test_chime\":1}", r, sizeof(r));
#endif
}
void format_ts_hhmm(const char *ts_ms_str, char *out, std::size_t cap) noexcept {
    out[0] = '\0'; if (!ts_ms_str || !ts_ms_str[0]) return;
    std::uint64_t ms = std::strtoull(ts_ms_str, nullptr, 10); if (ms < 1000000000ULL) return;
    time_t sec = static_cast<time_t>((ms / 1000ULL) + 3600ULL);
    struct tm tmv{};
    if (gmtime_r(&sec, &tmv))
        std::snprintf(out, cap, "%02d/%02d %02d:%02d", tmv.tm_mday, tmv.tm_mon + 1, tmv.tm_hour, tmv.tm_min);
    else {
        std::uint64_t s = static_cast<std::uint64_t>(sec);
        std::snprintf(out, cap, "%02d:%02d", static_cast<int>((s / 3600ULL) % 24ULL), static_cast<int>((s / 60ULL) % 60ULL));
    }
}
int json_find_int(const char *j, const char *k, int fb) noexcept { char pat[64]; std::snprintf(pat, sizeof(pat), "\"%s\":", k); const char *p = std::strstr(j, pat); if (!p) return fb; p += std::strlen(pat); while (*p == ' ' || *p == '\t') ++p; return std::atoi(p); }
std::uint64_t json_find_u64(const char *j, const char *k) noexcept { char pat[64]; std::snprintf(pat, sizeof(pat), "\"%s\":", k); const char *p = std::strstr(j, pat); if (!p) return 0; p += std::strlen(pat); while (*p == ' ' || *p == '\t') ++p; return std::strtoull(p, nullptr, 10); }
int json_find_str(const char *j, const char *k, char *out, std::size_t cap) noexcept { char pat[64]; std::snprintf(pat, sizeof(pat), "\"%s\":\"", k); const char *p = std::strstr(j, pat); if (!p) return 0; p += std::strlen(pat); std::size_t i = 0; while (*p && *p != '"' && i + 1 < cap) { if (*p == '\\' && p[1]) ++p; out[i++] = *p++; } out[i] = '\0'; return 1; }
void extract_json_array(const char *json, const char *key, char *dst, std::size_t cap) noexcept {
    dst[0] = '\0'; char pat[64]; std::snprintf(pat, sizeof(pat), "\"%s\":[", key);
    const char *p = std::strstr(json, pat); if (!p) return; p += std::strlen(pat);
    const char *end = std::strchr(p, ']'); if (!end) return;
    std::size_t n = static_cast<std::size_t>(end - p); if (n >= cap) n = cap - 1;
    std::memcpy(dst, p, n); dst[n] = '\0';
}
bool in_list(const char *arr, const char *id) noexcept { if (!id || !id[0]) return false; char q[128]; std::snprintf(q, sizeof(q), "\"%s\"", id); return std::strstr(arr, q) != nullptr; }

void fetch_favs() noexcept {
    static char buf[16384]; if (plnk_http_get("/api/psn/favorites", buf, sizeof(buf)) != 0 || buf[0] != '{') return;
    extract_json_array(buf, "friends", g_fav_friends, sizeof(g_fav_friends));
    extract_json_array(buf, "groups", g_fav_groups, sizeof(g_fav_groups));
    extract_json_array(buf, "hidden_groups", g_hidden_groups, sizeof(g_hidden_groups));
}
void reset_session() noexcept;
bool reload_session=false;
void fetch_live() noexcept {
    const auto previous=g_live;
    static char buf[8192];
    const char *live_url = g_app_foreground ? "/api/live?bands=1&fg=1" : "/api/live?bands=1&fg=0";
    if (plnk_http_get(live_url, buf, sizeof(buf)) != 0 || buf[0] != '{' || !std::strstr(buf,"\"logged_in\"")) {
        g_live=LiveState{};
        if(previous.daemon_ok) reset_session();
        return;
    }
    g_live.daemon_ok = 1;
    g_live.online_id[0]=0;
    g_live.account_id[0]=0;
    g_live.audio_mode = json_find_int(buf, "mode", 0);
    g_live.out_port_type = json_find_int(buf, "out_port_type", 2);
    g_live.volume_pct = json_find_int(buf, "volume_pct", 100);
    g_live.mic_gain_pct = json_find_int(buf, "mic_gain_pct", 100);
    g_live.muted = json_find_int(buf, "muted", 0);
    g_live.deafened = json_find_int(buf, "deafened", 0);
    g_live.hw_muted = json_find_int(buf, "hw_muted", 0);
    g_live.in_rate = static_cast<std::uint32_t>(json_find_int(buf, "in_rate", 48000));
    g_live.mic_peak = json_find_int(buf, "mic_peak", 0);
    if (const char *rms = std::strstr(buf, "\"mic_rms_db\":")) g_live.mic_rms_db = static_cast<float>(std::atof(rms + 13));
    g_live.logged_in = json_find_int(buf, "logged_in", 0);
    g_live.can_refresh = json_find_int(buf,"has_refresh",0);
    (void)json_find_str(buf, "online_id", g_live.online_id, sizeof(g_live.online_id));
    (void)json_find_str(buf, "account_id", g_live.account_id, sizeof(g_live.account_id));
    g_live.voice_state = json_find_int(buf, "state", 0);
    g_live.tx_pkts = json_find_u64(buf, "tx_packets");
    g_live.rx_pkts = json_find_u64(buf, "rx_packets");
    g_live.tx_errors = json_find_u64(buf, "tx_errors");
    g_live.rx_rtp = json_find_u64(buf, "rx_rtp");
    g_live.rx_decoded = json_find_u64(buf, "rx_decoded");
    g_live.can_send_voice = json_find_int(buf, "can_send", 1) != 0;
    g_live.can_receive_voice = json_find_int(buf, "can_receive", 1) != 0;
    g_live.dcep_state = json_find_int(buf, "dcep_state", 0);
    g_live.rx_udp = json_find_u64(buf, "rx_udp");
    g_live.rx_stun = json_find_u64(buf, "rx_stun");
    g_live.rx_rtcp = json_find_u64(buf, "rx_rtcp");
    g_live.rx_srtp_err = json_find_u64(buf, "rx_srtp_err");
    g_live.rx_opus_err = json_find_u64(buf, "rx_opus_err");
    g_live.rtc_remote[0] = '\0';
    (void)json_find_str(buf, "remote", g_live.rtc_remote, sizeof(g_live.rtc_remote));
    g_live.psn_diag[0] = '\0';
    (void)json_find_str(buf, "last_error", g_live.psn_diag, sizeof(g_live.psn_diag));
    if (const char *bp = std::strstr(buf, "\"bands\":[")) { bp += 9; for (int i = 0; i < 16; ++i) { g_live.bands[i] = std::atoi(bp); const char *c = std::strchr(bp, ','); if (!c) break; bp = c + 1; } }
    if (const char *np = std::strstr(buf, "\"notifs\":[")) {
        np += 10;
        std::uint32_t max_seen = g_last_daemon_notif_id;
        while ((np = std::strstr(np, "{\"id\":")) != nullptr) {
            const char *end = std::strchr(np, '}');
            if (!end) break;
            char sl[512];
            std::size_t n = static_cast<std::size_t>(end - np + 1);
            if (n >= sizeof(sl)) n = sizeof(sl) - 1;
            std::memcpy(sl, np, n); sl[n] = '\0';
            std::uint32_t nid = static_cast<std::uint32_t>(json_find_u64(sl, "id"));
            if (nid > max_seen) max_seen = nid;
            if (g_daemon_notifs_seeded && nid > g_last_daemon_notif_id) {
                int kind = json_find_int(sl, "kind", 4);
                char nmsg[160] = "", nact[24] = "", ntgt[96] = "";
                (void)json_find_str(sl, "msg", nmsg, sizeof(nmsg));
                (void)json_find_str(sl, "action", nact, sizeof(nact));
                (void)json_find_str(sl, "target", ntgt, sizeof(ntgt));
                if (nmsg[0]) {
                    push_inapp_notif(kind, nmsg, nact, ntgt, false);
                    if (g_notifs_enabled && g_notif_sfx) play_ui_chime(kind);
                }
            }
            np = end + 1;
        }
        g_last_daemon_notif_id = max_seen;
        g_daemon_notifs_seeded = true;
    }
    if(previous.daemon_ok && (previous.logged_in!=g_live.logged_in ||
       (g_live.logged_in && std::strcmp(previous.online_id,g_live.online_id)))) reset_session();
}
void fetch_peer_prefs() noexcept {
    static char buf[4096];
    if (plnk_http_get("/api/psn/voice/peer_prefs", buf, sizeof(buf)) != 0 || buf[0] != '{') return;
    g_peer_pref_count = 0;
    const char *p = std::strstr(buf, "\"peers\":[");
    if (!p) return;
    p += 9;
    while (g_peer_pref_count < 32 && (p = std::strstr(p, "{\"name\":\"")) != nullptr) {
        const char *end = std::strchr(p, '}');
        if (!end) break;
        char sl[160];
        std::size_t n = static_cast<std::size_t>(end - p + 1);
        if (n >= sizeof(sl)) n = sizeof(sl) - 1;
        std::memcpy(sl, p, n); sl[n] = '\0';
        PeerPref &pf = g_peer_prefs[g_peer_pref_count];
        pf = PeerPref{};
        if (json_find_str(sl, "name", pf.name, sizeof(pf.name)) && pf.name[0]) {
            pf.vol = json_find_int(sl, "vol", 100);
            pf.muted = json_find_int(sl, "muted", 0);
            g_peer_pref_count++;
        }
        p = end + 1;
    }
}
void save_peer_prefs() noexcept {
    static char body[4096], resp[128];
    std::size_t pos = static_cast<std::size_t>(std::snprintf(body, sizeof(body), "{\"peers\":["));
    for (int i = 0; i < g_peer_pref_count && pos + 96 < sizeof(body); ++i) {
        pos += static_cast<std::size_t>(std::snprintf(body + pos, sizeof(body) - pos,
                                                      "%s{\"name\":\"%s\",\"vol\":%d,\"muted\":%d}",
                                                      i ? "," : "", g_peer_prefs[i].name,
                                                      g_peer_prefs[i].vol, g_peer_prefs[i].muted));
    }
    (void)std::snprintf(body + pos, sizeof(body) - pos, "]}");
    (void)plnk_http_post("/api/psn/voice/peer_prefs", body, resp, sizeof(resp));
}
const char *remote_name_for_peer_idx(int pidx) noexcept;
void apply_saved_peer_prefs() noexcept {
    if (g_live.voice_state != 3 || g_peer_count <= 0 || g_peer_pref_count <= 0) return;
    for (int i = 0; i < g_peer_count; ++i) {
        std::uint32_t ssrc = g_peers[i].ssrc;
        bool already = false;
        for (int a = 0; a < g_applied_ssrc_cnt; ++a) if (g_applied_ssrcs[a] == ssrc) { already = true; break; }
        if (already) continue;
        const char *nm = remote_name_for_peer_idx(i);
        if (!nm || !nm[0]) continue;
        if (g_applied_ssrc_cnt < 16) g_applied_ssrcs[g_applied_ssrc_cnt++] = ssrc;
        for (int k = 0; k < g_peer_pref_count; ++k) {
            if (!std::strcmp(g_peer_prefs[k].name, nm)) {
                char b[160], r[128];
                std::snprintf(b, sizeof(b), "{\"ssrc\":%u,\"vol_pct\":%d,\"muted\":%d}",
                              ssrc, g_peer_prefs[k].vol, g_peer_prefs[k].muted);
                if (plnk_http_post("/api/psn/voice/peer", b, r, sizeof(r)) == 0) {
                    g_peers[i].vol_pct = g_peer_prefs[k].vol;
                    g_peers[i].muted = g_peer_prefs[k].muted;
                }
                break;
            }
        }
    }
}
void fetch_voice_peers() noexcept {
    if (g_live.voice_state != 3) {
        g_peer_count = 0;
        g_applied_ssrc_cnt = 0;
        return;
    }
    static char buf[4096]; if (plnk_http_get("/api/psn/voice/status", buf, sizeof(buf)) != 0 || buf[0] != '{') return;
    g_voice_err[0] = '\0';
    (void)json_find_str(buf, "last_error", g_voice_err, sizeof(g_voice_err));
    g_peer_count = 0; const char *p = std::strstr(buf, "\"peers\":["); if (!p) { g_applied_ssrc_cnt = 0; return; } p += 9;
    while (g_peer_count < 8 && (p = std::strstr(p, "{\"ssrc\":")) != nullptr) {
        VoicePeer &vp = g_peers[g_peer_count++]; vp = VoicePeer{};
        vp.ssrc = static_cast<std::uint32_t>(json_find_u64(p, "ssrc"));
        vp.vol_pct = json_find_int(p, "vol_pct", 100);
        vp.muted = json_find_int(p, "muted", 0);
        vp.speaking = json_find_int(p, "speaking", 0);
        p += 8;
    }
    if (g_peer_count == 0) g_applied_ssrc_cnt = 0;
    else apply_saved_peer_prefs();
}
void rebuild_vis_friends() noexcept {
    g_online_count = 0;
    for (int i = 0; i < g_friend_count; ++i) if (g_friends[i].online) ++g_online_count;
    for (int i = 0; i < g_friend_count; ++i) for (int j = i + 1; j < g_friend_count; ++j) {
        int si = g_friends[i].online * 4 + g_friends[i].fav * 2, sj = g_friends[j].online * 4 + g_friends[j].fav * 2;
        if (sj > si) { FriendItem tmp = g_friends[i]; g_friends[i] = g_friends[j]; g_friends[j] = tmp; }
    }
    g_vis_friend_count = 0;
    for (int i = 0; i < g_friend_count; ++i) if (!g_only_online || g_friends[i].online) g_vis_friends[g_vis_friend_count++] = g_friends[i];
    if (g_scroll_f > g_vis_friend_count - 8) g_scroll_f = g_vis_friend_count > 8 ? g_vis_friend_count - 8 : 0;
}
char loaded_group[96]{};
bool chat_failed=false;
int find_active_party_for(const GroupItem &gr) noexcept;
void rebuild_vis_groups() noexcept {
    char selected[96]{};
    if (g_cur_chat>=0 && g_cur_chat<g_vis_group_count)
        std::snprintf(selected,sizeof(selected),"%s",g_vis_groups[g_cur_chat].gid);
    g_vis_group_count = 0;
    for (int i = 0; i < g_group_count; ++i) {
        g_groups[i].fav = in_list(g_fav_groups, g_groups[i].gid) ? 1 : 0;
        g_groups[i].hidden = in_list(g_hidden_groups, g_groups[i].gid) ? 1 : 0;
        if (g_show_hidden || !g_groups[i].hidden || g_groups[i].fav || find_active_party_for(g_groups[i]) >= 0)
            g_vis_groups[g_vis_group_count++] = g_groups[i];
    }
    // Priority #1: groups with an active voice party, then favorites, then the rest
    for (int i = 0; i < g_vis_group_count; ++i) for (int j = i + 1; j < g_vis_group_count; ++j) {
        int si = (find_active_party_for(g_vis_groups[i]) >= 0 ? 4 : 0) + (g_vis_groups[i].fav ? 2 : 0);
        int sj = (find_active_party_for(g_vis_groups[j]) >= 0 ? 4 : 0) + (g_vis_groups[j].fav ? 2 : 0);
        if (sj > si) { GroupItem t = g_vis_groups[i]; g_vis_groups[i] = g_vis_groups[j]; g_vis_groups[j] = t; }
    }
    g_cur_chat=0;
    for (int i=0;i<g_vis_group_count;++i)
        if (!std::strcmp(g_vis_groups[i].gid,selected)) g_cur_chat=i;
    if (!g_vis_group_count || std::strcmp(loaded_group,g_vis_groups[g_cur_chat].gid)) {
        g_msg_count=g_scroll_m=0; g_chat_scroll_px=0.0f; loaded_group[0]=0; chat_failed=false;
    }
    if (g_scroll_c>=g_vis_group_count) g_scroll_c=0;
    if (g_scroll_g>=g_vis_group_count) g_scroll_g=0;
}
void fetch_friends(bool cached = false) noexcept {
    static char buf[65536];
    if (plnk_http_get(cached ? "/api/psn/friends?cached=1" : "/api/psn/friends", buf, sizeof(buf)) != 0 || !std::strstr(buf, "\"friends\":[")) return;
    g_friend_count = 0; const char *p = buf;
    while (g_friend_count < 96 && (p = std::strstr(p, "\"accountId\":\"")) != nullptr) {
        FriendItem &f = g_friends[g_friend_count]; f = FriendItem{};
        const char *end = std::strchr(p, '}'); if (!end) end = p + std::strlen(p);
        char sl[640]; std::size_t n = static_cast<std::size_t>(end - p); if (n >= sizeof(sl)) n = sizeof(sl) - 1;
        std::memcpy(sl, p, n); sl[n] = '\0';
        (void)json_find_str(sl, "accountId", f.id, sizeof(f.id));
        (void)json_find_str(sl, "onlineId", f.name, sizeof(f.name));
        char st[32] = ""; (void)json_find_str(sl, "onlineStatus", st, sizeof(st));
        f.online = std::strcmp(st, "online") == 0 ? 1 : 0;
        f.fav = in_list(g_fav_friends, f.id) ? 1 : 0;
        (void)json_find_str(sl, "gameTitle", f.game, sizeof(f.game));
        char url[256]{};
        f.has_avatar=json_find_str(sl,"avatarUrl",url,sizeof(url)) && url[0];
        if (f.name[0]) ++g_friend_count; if (!*end) break; p = end + 1;
    }
    rebuild_vis_friends();
}
// End of a balanced JSON structure. Ignore brackets within string values.
const char *object_end(const char *p) noexcept {
    if (!p || (*p!='{' && *p!='[')) return nullptr;
    int depth=0; bool quoted=false;
    for (;*p;++p) {
        if (quoted && *p=='\\' && p[1]) { ++p; continue; }
        if (*p=='"') quoted=!quoted;
        if (quoted) continue;
        if (*p=='{' || *p=='[') ++depth;
        if ((*p=='}' || *p==']') && --depth==0) return p;
    }
    return nullptr;
}
int first_party=0;
char current_session[96]{};
void save_active_party(const char *sid) noexcept;
bool parse_parties(char *buf) noexcept {
    char *arr=std::strstr(buf,"\"v2PartySessions\":");
    if (!arr) arr=std::strstr(buf,"\"partySessions\":");
    if (!arr || !(arr=std::strchr(arr,'['))) return false;
    const char *end=object_end(arr);
    if (!end) return false;
    g_party_count=0;
    for(char *p=arr+1; p<end && g_party_count<16; ) {
        char *obj=std::strchr(p,'{');
        if(!obj || obj>=end) break;
        char *last=const_cast<char*>(object_end(obj));
        if(!last || last>=end) break;
        p=last+1; *last=0;
        auto &pt=g_parties[g_party_count]; pt=PartyItem{};
        json_find_str(obj,"sessionId",pt.sid,sizeof(pt.sid));
        json_find_str(obj,"groupId",pt.gid,sizeof(pt.gid));
        if(!pt.gid[0]) json_find_str(obj,"linkedGroupId",pt.gid,sizeof(pt.gid));
        json_find_str(obj,"sessionName",pt.name,sizeof(pt.name));
        if(!pt.name[0]) json_find_str(obj,"groupName",pt.name,sizeof(pt.name));
        if(!pt.name[0]) std::snprintf(pt.name,sizeof(pt.name),"Grupo de voz %d",g_party_count+1);
        char *members=std::strstr(obj,"\"members\":");
        if(members && (members=std::strchr(members,'['))) {
            const char *limit=object_end(members);
            char *m=members+1;
            while(limit && m<limit) {
                m=std::strchr(m,'{'); if(!m || m>=limit) break;
                char *stop=const_cast<char*>(object_end(m)); if(!stop || stop>=limit) break;
                *stop=0;
                char mname[48]="", maid[40]="";
                json_find_str(m,"accountId",maid,sizeof(maid));
                if(json_find_str(m,"onlineId",mname,sizeof(mname)) && mname[0] && pt.member_count<16) {
                    std::snprintf(pt.member_names[pt.member_count],48,"%s",mname);
                    std::snprintf(pt.member_ids[pt.member_count],40,"%s",maid);
                    pt.member_count++;
                }
                if(pt.count<16 && (std::strstr(m,"\"isOnShareScreen\":true") || json_find_int(m,"isOnShareScreen",0)==1)) {
                    auto &item=pt.streams[pt.count]; item=Streamer{};
                    json_find_str(m,"accountId",item.account,sizeof(item.account));
                    json_find_str(m,"platform",item.platform,sizeof(item.platform));
                    json_find_str(m,"onlineId",item.name,sizeof(item.name));
                    if(item.account[0]) ++pt.count;
                }
                *stop='}'; m=stop+1;
            }
        }
        *last='}';
        if(pt.sid[0]) ++g_party_count;
    }
    return true;
}
enum class PartyRefresh { failed, unchanged, changed };
PartyRefresh fetch_parties(bool silent=false,const char *target=nullptr) noexcept {
    char prev_sids[16][96]{},prev_gids[16][96]{};
    int prev_members[16]{}, prev_streams[16]{};
    const int prev_n=g_party_count;
    for(int i=0;i<prev_n;++i) {
        std::snprintf(prev_sids[i],sizeof(prev_sids[i]),"%s",g_parties[i].sid);
        std::snprintf(prev_gids[i],sizeof(prev_gids[i]),"%s",g_parties[i].gid);
        prev_members[i]=g_parties[i].member_count;
        prev_streams[i]=g_parties[i].count;
    }
    char path[144]="/api/psn/parties";
    if(target && *target && std::strspn(target,"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_~")==std::strlen(target))
        std::snprintf(path,sizeof(path),"/api/psn/parties?groupId=%s",target);
    static char buf[98304];
    if (plnk_http_get(path,buf,sizeof(buf)) || !parse_parties(buf)) {
        if(!silent) show_toast("No se pudieron consultar las llamadas disponibles");
        return PartyRefresh::failed;
    }
    if (first_party>=g_party_count) first_party=0;
    if (!current_session[0] && g_live.online_id[0]) {
        for (int i=0;i<g_party_count && !current_session[0];++i) {
            if (g_last_left_sid[0] && mono_ms() < g_last_left_until && !std::strcmp(g_parties[i].sid, g_last_left_sid)) {
                /* Do not re-adopt a party we just left while async DELETE is finishing */
            } else {
                for (int m=0;m<g_parties[i].member_count;++m) {
                    if (!std::strcmp(g_parties[i].member_names[m],g_live.online_id)) {
                        std::snprintf(current_session,sizeof(current_session),"%s",g_parties[i].sid);
                        save_active_party(current_session);
                        break;
                    }
                }
            }
        }
    }
    bool changed=prev_n!=g_party_count;
    int arrived=-1;
    for (int i=0;i<g_party_count;++i) {
        changed|=std::strcmp(prev_sids[i],g_parties[i].sid)!=0 ||
            std::strcmp(prev_gids[i],g_parties[i].gid)!=0 ||
            prev_members[i]!=g_parties[i].member_count ||
            prev_streams[i]!=g_parties[i].count;
        bool seen=false;
        for(int j=0;j<prev_n;++j) if(!std::strcmp(prev_sids[j],g_parties[i].sid)) { seen=true; break; }
        const bool is_just_left = (g_last_left_sid[0] && !std::strcmp(g_last_left_sid, g_parties[i].sid));
        if(arrived<0 && !seen && !is_just_left && std::strcmp(current_session,g_parties[i].sid)!=0) arrived=i;
    }
    if(changed) rebuild_vis_groups();
    if(arrived>=0) {
        first_party=arrived;
        char msg[128]; std::snprintf(msg,sizeof(msg),"Llamada disponible: %.95s",g_parties[arrived].name);
        if (g_notifs_enabled && g_notif_sfx) play_ui_chime();
        push_inapp_notif(1, msg, "join_party", g_parties[arrived].sid, false);
    }
    return changed ? PartyRefresh::changed : PartyRefresh::unchanged;
}

int eq_ci(const char *a,const char *b) noexcept {
    if(!a || !b) return 0;
    while(*a && *b) {
        unsigned char ca=static_cast<unsigned char>(*a++), cb=static_cast<unsigned char>(*b++);
        if(ca>='A' && ca<='Z') ca+=32;
        if(cb>='A' && cb<='Z') cb+=32;
        if(ca!=cb) return 0;
    }
    return *a=='\0' && *b=='\0';
}
int find_active_party_for(const GroupItem &gr) noexcept {
    for(int i=0;i<g_party_count;++i) {
        if(gr.gid[0] && g_parties[i].gid[0]) {
            if(!std::strcmp(g_parties[i].gid,gr.gid)) return i;
            continue;
        }
        if(gr.name[0] && g_parties[i].name[0] && eq_ci(g_parties[i].name,gr.name)) return i;
    }
    return -1;
}
void parse_members_preview(const char *mstart, GroupItem &gr) noexcept {
    gr.member_count = 0; gr.members_preview[0] = '\0'; if (!mstart) return;
    const char *mend = std::strchr(mstart, ']'); if (!mend) return;
    char fav_n[3][40]{}; int nfav = 0; char oth_n[3][40]{}; int noth = 0; const char *q = mstart;
    while (q < mend && (q = std::strstr(q, "\"accountId\":\"")) != nullptr && q < mend) {
        const char *oe = std::strchr(q, '}'); if (!oe || oe > mend) oe = mend;
        char sl[256]; std::size_t n = static_cast<std::size_t>(oe - q); if (n >= sizeof(sl)) n = sizeof(sl) - 1;
        std::memcpy(sl, q, n); sl[n] = '\0';
        char aid[40] = "", oid[40] = ""; (void)json_find_str(sl, "accountId", aid, sizeof(aid)); (void)json_find_str(sl, "onlineId", oid, sizeof(oid));
        if (oid[0]) {
            ++gr.member_count;
            if (in_list(g_fav_friends, aid)) { if (nfav < 3) std::snprintf(fav_n[nfav++], 40, "%s", oid); }
            else if (noth < 3 && std::strcmp(oid, g_live.online_id) != 0) std::snprintf(oth_n[noth++], 40, "%s", oid);
        }
        q = oe + 1;
    }
    char picked[3][40]{}; int np = 0;
    for (int i = 0; i < nfav && np < 3; ++i) std::snprintf(picked[np++], 40, "%s", fav_n[i]);
    for (int i = 0; i < noth && np < 3; ++i) std::snprintf(picked[np++], 40, "%s", oth_n[i]);
    std::size_t pos = 0;
    for (int i = 0; i < np && pos + 4 < sizeof(gr.members_preview); ++i)
        pos += static_cast<std::size_t>(std::snprintf(gr.members_preview + pos, sizeof(gr.members_preview) - pos, "%s%s", i ? ", " : "", picked[i]));
    int rest = gr.member_count - np;
    if (rest > 0 && pos + 16 < sizeof(gr.members_preview))
        (void)std::snprintf(gr.members_preview + pos, sizeof(gr.members_preview) - pos, " +%d más", rest);
}
void fetch_groups(bool cached = false) noexcept {
    static char buf[65536];
    if (plnk_http_get(cached ? "/api/psn/groups?cached=1" : "/api/psn/groups", buf, sizeof(buf)) != 0 || !std::strstr(buf, "\"groups\":[")) return;
    g_group_count = 0; const char *p = buf;
    while (g_group_count < 64 && (p = std::strstr(p, "\"groupId\":\"")) != nullptr) {
        GroupItem &gr = g_groups[g_group_count]; gr = GroupItem{};
        const char *mstart = std::strstr(p, "\"members\":[");
        const char *end = mstart ? mstart : std::strchr(p, '}'); if (!end) end = p + std::strlen(p);
        char sl[512]; std::size_t n = static_cast<std::size_t>(end - p); if (n >= sizeof(sl)) n = sizeof(sl) - 1;
        std::memcpy(sl, p, n); sl[n] = '\0';
        (void)json_find_str(sl, "groupId", gr.gid, sizeof(gr.gid)); (void)json_find_str(sl, "threadId", gr.tid, sizeof(gr.tid)); (void)json_find_str(sl, "name", gr.name, sizeof(gr.name));
        if (mstart) parse_members_preview(mstart, gr);
        if (!gr.name[0] || !std::strcmp(gr.name, "Grupo") || !std::strcmp(gr.name, "Grupo PSN")) {
            if (gr.members_preview[0]) std::snprintf(gr.name, sizeof(gr.name), "%s", gr.members_preview);
            else if (!gr.name[0]) std::snprintf(gr.name, sizeof(gr.name), "Grupo PSN");
        }
        if (gr.gid[0]) ++g_group_count;
        p = mstart ? (std::strchr(mstart, ']') ? std::strchr(mstart, ']') + 1 : mstart + 10) : (p + 11);
    }
    rebuild_vis_groups();
}
const char *message_list(const char *buf) noexcept {
    auto p=std::strstr(buf,"\"messages\"");
    if(!p) return nullptr;
    p+=10;
    while(*p && (*p==' ' || *p=='\t' || *p=='\n' || *p=='\r' || *p==':')) ++p;
    return *p=='[' ? p : nullptr;
}
// Bound field searches to one message and preserve spaces inside quoted values.
int parse_messages_buf(const char *buf,MsgItem *out,int max_n) noexcept {
    auto p=message_list(buf);
    if(!p) return 0;
    ++p;
    int count=0;
    while(*p && count<max_n) {
        while(*p && (*p==',' || static_cast<unsigned char>(*p)<=32)) ++p;
        if(*p!='{') break;
        auto end=object_end(p);
        if(!end) break;
        char sl[8192];
        int n=0; bool quoted=false;
        for(;p<=end && n<8190;++p) {
            if(quoted && *p=='\\' && p<end) {
                sl[n++]=*p; sl[n++]=*++p; continue;
            }
            if(*p=='"') quoted=!quoted;
            if(quoted || static_cast<unsigned char>(*p)>32) sl[n++]=*p;
        }
        sl[n]=0; p=end+1;
        MsgItem &m=out[count]; m=MsgItem{};
        json_find_str(sl,"body",m.body,sizeof(m.body));
        char ts[32]{};
        if(!json_find_str(sl,"createdTimestamp",ts,sizeof(ts)))
            std::snprintf(ts,sizeof(ts),"%llu",static_cast<unsigned long long>(json_find_u64(sl,"createdTimestamp")));
        format_ts_hhmm(ts,m.time_str,sizeof(m.time_str));
        auto detail=[&](const char *key,const char *field,char *dest,std::size_t cap) {
            auto start=std::strstr(sl,key);
            if(!start) return false;
            start+=std::strlen(key);
            auto last=object_end(start);
            if(!last || *last!='}') return false;
            auto stop=sl+(last-sl);
            *stop=0;
            bool found=json_find_str(start,field,dest,cap);
            *stop='}'; return found && *dest;
        };
        if(!detail("\"sender\":","onlineId",m.sender,sizeof(m.sender))) std::strcpy(m.sender,"PSN");
        m.is_img=detail("\"imageMessageDetail\":","resourceId",m.res_id,sizeof(m.res_id));
        if(!m.is_img && detail("\"stickerMessageDetail\":","imageUrl",m.res_id,sizeof(m.res_id))) {
            m.is_img = 1; m.is_sticker = true;
        }
        if(!m.is_img && detail("\"stickerDetail\":","imageUrl",m.res_id,sizeof(m.res_id))) {
            m.is_img = 1; m.is_sticker = true;
        }
        m.video=!m.is_img && detail("\"videoMessageDetail\":","ugcId",m.res_id,sizeof(m.res_id));
        if(!m.is_img && detail("\"videoMessageDetail\":","resourceId",m.res_id,sizeof(m.res_id)))
            m.resource_video=m.video=true;
        if(!m.is_img && !m.video && m.body[0] && extract_youtube_id(m.body, m.yt_id)) {
            m.is_yt = true;
            std::snprintf(m.res_id, sizeof(m.res_id), "yt:%s", m.yt_id);
        }
        if(!m.body[0]) {
            if(m.is_sticker) std::strcpy(m.body,"Sticker");
            else if(m.is_img) std::strcpy(m.body,"Foto");
            else if(m.video) std::strcpy(m.body,"Clip de vídeo");
            else if(std::strstr(sl,"\"stickerDetail\":") || std::strstr(sl,"\"stickerMessageDetail\":")) std::strcpy(m.body,"Sticker");
            else if(const char *vm = std::strstr(sl,"\"voiceMessageDetail\":")) {
                int dur = json_find_int(vm, "playbackTime", 0);
                if (dur > 0) std::snprintf(m.body, sizeof(m.body), "Nota de voz (%ds)", dur);
                else std::strcpy(m.body, "Nota de voz");
            } else if(std::strstr(sl,"\"audioMessageDetail\":")) std::strcpy(m.body,"Nota de voz");
        }
        if(m.body[0]) ++count;
    }
    return count;
}
void save_preview(const GroupItem &vg) noexcept {
    for(int i=0;i<g_group_count;++i) if(!std::strcmp(g_groups[i].gid,vg.gid)) {
        g_groups[i]=vg;
        break;
    }
}
std::uint64_t next_messages=0;
void cancel_media() noexcept;
void fetch_msgs(int idx,bool refresh=false) noexcept {
    next_messages=mono_ms()+10000;
    if(!refresh) {
        cancel_media();
        g_msg_count=g_scroll_m=0;
        loaded_group[0]=0;
        chat_failed=true;
    }
    if(idx<0 || idx>=g_vis_group_count) return;
    if(refresh && loaded_group[0] && std::strcmp(loaded_group,g_vis_groups[idx].gid)) return;
    if(!refresh) g_scroll_c=idx<10?0:idx-9;
    char path[320]; std::snprintf(path, sizeof(path), "/api/psn/messages?groupId=%s&threadId=%s", g_vis_groups[idx].gid, g_vis_groups[idx].tid[0] ? g_vis_groups[idx].tid : g_vis_groups[idx].gid);
    static char buf[65536]; if (plnk_http_get(path, buf, sizeof(buf)) != 0 || buf[0] != '{') return;
    auto list=message_list(buf);
    if(!list || !object_end(list)) return;
    chat_failed=false;
    std::snprintf(loaded_group,sizeof(loaded_group),"%s",g_vis_groups[idx].gid);
    if(!refresh) { g_scroll_m = 0; g_chat_scroll_px = 0.0f; }
    g_msg_count = parse_messages_buf(buf, g_msgs, 32);
    if (g_msg_count > 0) {
        GroupItem &vg = g_vis_groups[idx];
        std::snprintf(vg.last_sender, sizeof(vg.last_sender), "%s", g_msgs[0].sender);
        std::snprintf(vg.last_text, sizeof(vg.last_text), "%s", g_msgs[0].body);
        std::snprintf(vg.last_time, sizeof(vg.last_time), "%s", g_msgs[0].time_str);
        vg.last_is_img = g_msgs[0].is_img; vg.preview_loaded = 1; save_preview(vg);
    }
}
ImgThumb *find_thumb(const char *rid) noexcept {
    if (!rid || !rid[0]) return nullptr;
    for (int i = 0; i < kMaxThumbs; ++i) if (g_thumbs[i].used && !std::strcmp(g_thumbs[i].gid,loaded_group) && std::strcmp(g_thumbs[i].rid, rid) == 0) return &g_thumbs[i];
    return nullptr;
}
char active_media[512]{};
std::uint64_t media_deadline=0;
void cancel_media() noexcept {
    plnk_cancel_media(); active_media[0]=0;
}
int media_step(const char *path,std::size_t limit,std::uint8_t **data,std::size_t *len) noexcept {
    auto now=mono_ms();
    if(std::strcmp(active_media,path)) {
        cancel_media();
        std::snprintf(active_media,sizeof(active_media),"%s",path);
        media_deadline=now+(!std::strncmp(path,"/api/psn/clip/",14)?75000ULL:20000ULL);
    }
    if(now>=media_deadline) { cancel_media(); return PLNK_MEDIA_TIMEOUT; }
    int result=plnk_media_step(path,limit,data,len);
    if(result) active_media[0]=0;
    return result;
}
struct AvatarRefresh { std::uint64_t id,retry; };
AvatarRefresh updated[96]{};
int avatar_replace=0;
bool portrait_pending=false;
bool refresh_portrait(const FriendItem &f) noexcept {
    if(!f.has_avatar || !f.id[0]) return false;
    char *end=nullptr;
    auto id=std::strtoull(f.id,&end,10);
    if(!id || *end) return false;
    AvatarRefresh *state=nullptr;
    for(auto &entry:updated) {
        if(entry.id==id || !entry.id) { state=&entry; break; }
    }
    auto now=mono_ms();
    if(!state) {
        for(auto &entry:updated) {
            bool member=false;
            for(int j=0;j<g_friend_count;++j) if(entry.id==std::strtoull(g_friends[j].id,nullptr,10)) {member=true;break;}
            if(!member) {entry={}; state=&entry;break;}
        }
    }
    if(!state || state->retry>now) return false;
    char path[80];
    std::snprintf(path,sizeof(path),"/api/psn/avatar/%llu",static_cast<unsigned long long>(id));
    std::size_t n=0;std::uint8_t *bytes=nullptr;
    int result=media_step(path,524288,&bytes,&n);
    if(!result) {portrait_pending=true;return false;}
    *state={id,now+60000};
    bool is_self = (g_live.account_id[0] && !std::strcmp(f.id, g_live.account_id));
    if(result<0) {
        if(is_self) std::snprintf(g_self_av_diag,sizeof(g_self_av_diag),"av:%d",result);
        return false;
    }
    Avatar temp{};
    temp.id=id;temp.bytes=bytes;temp.size=static_cast<std::uint32_t>(n);
    bool valid=decode_avatar(temp);
    std::free(bytes);
    if(!valid) {
        if(is_self) std::snprintf(g_self_av_diag,sizeof(g_self_av_diag),"av:dec(%zu)",n);
        return false;
    }
    if(is_self) g_self_av_diag[0]='\0';
    temp.bytes=nullptr;temp.size=0;
    int i=0;
    while(i<avatar_count && avatars[i].id!=id) ++i;
    if(i==avatar_count) {
        if(i<96) ++avatar_count;
        else { i=avatar_replace; avatar_replace=(avatar_replace+1)%96; }
    }
    avatars[i]=temp;state->retry=now+900000;return true;
}
bool request_visible_avatar() noexcept {
    if(g_live.logged_in && g_live.account_id[0]) {
        FriendItem self{}; std::snprintf(self.id,sizeof(self.id),"%s",g_live.account_id); self.has_avatar=true;
        if(refresh_portrait(self)) return true;
        if(portrait_pending) return false;
    }
    if(g_profile_idx>=0 && g_profile_idx<g_vis_friend_count)
        return refresh_portrait(g_vis_friends[g_profile_idx]);
    if(g_tab==0) {
        for(int i=g_scroll_f;i<g_vis_friend_count && i<g_scroll_f+8;++i) {
            if(refresh_portrait(g_vis_friends[i])) return true;
            if(portrait_pending) break;
        }
    } else if(g_tab==1) {
        for(int m=0;m<g_msg_count && m<24;++m)
            for(int i=0;i<g_friend_count;++i) if(!std::strcmp(g_msgs[m].sender,g_friends[i].name)) {
                if(refresh_portrait(g_friends[i])) return true;
                if(portrait_pending) return false;
            }
    } else if(g_tab==2 && current_session[0]) {
        for(int pi=0;pi<g_party_count;++pi) {
            if(std::strcmp(g_parties[pi].sid,current_session)) continue;
            for(int m=0;m<g_parties[pi].member_count;++m) {
                FriendItem tmp{};
                tmp.has_avatar=true;
                if(g_parties[pi].member_ids[m][0]) std::snprintf(tmp.id,sizeof(tmp.id),"%s",g_parties[pi].member_ids[m]);
                else {
                    for(int fi=0;fi<g_friend_count;++fi)
                        if(!std::strcmp(g_friends[fi].name,g_parties[pi].member_names[m])) {
                            std::snprintf(tmp.id,sizeof(tmp.id),"%s",g_friends[fi].id); break;
                        }
                }
                if(!tmp.id[0]) continue;
                if(refresh_portrait(tmp)) return true;
                if(portrait_pending) return false;
            }
            break;
        }
    }
    return false;
}
bool visible_avatars() noexcept {
    static std::uint64_t next_av_ms = 0;
    const auto now = mono_ms();
    if (!portrait_pending && now < next_av_ms) return false;
    portrait_pending=false;
    bool changed=request_visible_avatar();
    if (changed) next_av_ms = now + 180ULL;
    if(!portrait_pending && !std::strncmp(active_media,"/api/psn/avatar/",16)) cancel_media();
    return changed;
}
const char *media_error_text(int rc) noexcept {
    switch(rc) {
        case PLNK_MEDIA_TIMEOUT: return "Tiempo de descarga agotado";
        case PLNK_MEDIA_TOO_LARGE: return "Adjunto demasiado grande";
        case PLNK_MEDIA_HTTP_BASE-401: return "Sesión PSN caducada (401)";
        case PLNK_MEDIA_HTTP_BASE-403: return "PSN denegó el acceso (403)";
        case PLNK_MEDIA_HTTP_BASE-404: return "Adjunto no encontrado (404)";
        case PLNK_MEDIA_HTTP_BASE-415: return "PSN devolvió un formato desconocido (415)";
        case PLNK_MEDIA_HTTP_BASE-429: return "PSN pidió esperar (429)";
        case PLNK_MEDIA_HTTP_BASE-502: return "PSN no devolvió el adjunto (502)";
        default: return "No se pudo descargar el adjunto";
    }
}
bool load_one_pending_thumb() noexcept {
    if (g_cur_chat < 0 || g_cur_chat >= g_vis_group_count || std::strcmp(loaded_group,g_vis_groups[g_cur_chat].gid)) {
        if(!std::strncmp(active_media,"/api/psn/media?",15) || !std::strncmp(active_media,"/api/psn/sticker?",17) || !std::strncmp(active_media,"/api/psn/clip_thumb/",20) || !std::strncmp(active_media,"/api/yt/thumb/",14)) cancel_media();
        return false;
    }
    const char *gid = g_vis_groups[g_cur_chat].gid;
    for (int i = 0; i < g_msg_count && i < 24; ++i) {
        if (g_msgs[i].is_yt && g_msgs[i].yt_id[0] && !find_yt_meta(g_msgs[i].yt_id)) {
            char ipath[64], ibuf[512];
            std::snprintf(ipath, sizeof(ipath), "/api/yt/info/%s", g_msgs[i].yt_id);
            YtMeta &ym = g_yt_meta[g_yt_meta_next];
            g_yt_meta_next = (g_yt_meta_next + 1) & 15;
            ym = YtMeta{};
            std::snprintf(ym.id, sizeof(ym.id), "%s", g_msgs[i].yt_id);
            ym.fetched = true;
            if (plnk_http_get(ipath, ibuf, sizeof(ibuf)) == 0 && ibuf[0] == '{') {
                (void)json_find_str(ibuf, "title", ym.title, sizeof(ym.title));
                (void)json_find_str(ibuf, "author", ym.author, sizeof(ym.author));
            }
            return true;
        }
        const bool want_thumb = g_msgs[i].is_img || (g_msgs[i].video && !g_msgs[i].resource_video) || g_msgs[i].is_yt;
        if (!want_thumb || !g_msgs[i].res_id[0] || find_thumb(g_msgs[i].res_id) != nullptr) continue;
        char path[448];
        if (g_msgs[i].is_yt) {
            std::snprintf(path,sizeof(path),"/api/yt/thumb/%s",g_msgs[i].yt_id);
        } else if (g_msgs[i].video) {
            std::snprintf(path,sizeof(path),"/api/psn/clip_thumb/%s/%s",gid,g_msgs[i].res_id);
        } else if (g_msgs[i].is_sticker) {
            std::snprintf(path,sizeof(path),"/api/psn/sticker?url=%s",g_msgs[i].res_id);
        } else {
            std::snprintf(path,sizeof(path),"/api/psn/media?groupId=%s&resourceId=%s",gid,g_msgs[i].res_id);
        }
        std::size_t rlen=0;std::uint8_t *s_raw_img=nullptr;
        int hrc=media_step(path,8u*1024u*1024u,&s_raw_img,&rlen);
        if(!hrc) return false;
        ImgThumb &slot = g_thumbs[g_thumb_next]; g_thumb_next = (g_thumb_next + 1) % kMaxThumbs;
        if (slot.rgba) { std::free(slot.rgba); slot.rgba = nullptr; }
        std::free(slot.compressed);
        slot = ImgThumb{}; std::snprintf(slot.gid,sizeof(slot.gid),"%s",gid); slot.used = true; std::snprintf(slot.rid, sizeof(slot.rid), "%s", g_msgs[i].res_id);
        if(hrc<0) {
            char diag[64]="";
            plnk_media_diag(diag,sizeof(diag));
            if(diag[0] && hrc==-1) std::snprintf(slot.err,sizeof(slot.err),"No se pudo descargar (%s)",diag);
            else std::snprintf(slot.err,sizeof(slot.err),"%s",media_error_text(hrc));
            return true;
        }
        slot.compressed=s_raw_img;slot.bytes=static_cast<int>(rlen);
        auto fail=[&](const char *why) {
            std::free(slot.compressed);slot.compressed=nullptr;slot.bytes=0;
            std::snprintf(slot.err,sizeof(slot.err),"%s",why);return true;
        };
        if (rlen <= 12) return fail("Imagen incompleta");
        int iw=0,ih=0,ch=0;
        const bool webp=plnk_image_is_webp(s_raw_img,rlen);
        const bool dimensions=webp?plnk_webp_info(s_raw_img,rlen,&iw,&ih):
            stbi_info_from_memory(s_raw_img,static_cast<int>(rlen),&iw,&ih,&ch);
        if(!dimensions || iw<=0 || ih<=0 || iw>8192 || ih>8192 || iw*ih>12582912)
            return fail("Foto demasiado grande o formato no compatible");
        std::uint8_t *img=webp?plnk_webp_decode(s_raw_img,rlen,4,&iw,&ih):
            stbi_load_from_memory(s_raw_img,static_cast<int>(rlen),&iw,&ih,&ch,4);
        if(img) {
            int tw = iw, th = ih;
            const int kMaxW = g_msgs[i].is_sticker ? 176 : 320;
            const int kMaxH = g_msgs[i].is_sticker ? 152 : 160;
            if (tw > kMaxW) { th = (th * kMaxW) / tw; tw = kMaxW; }
            if (th > kMaxH) { tw = (tw * kMaxH) / th; th = kMaxH; }
            if (tw < 1) tw = 1; if (th < 1) th = 1;
            slot.rgba = static_cast<std::uint8_t *>(std::malloc(static_cast<std::size_t>(tw * th * 4)));
            if (slot.rgba) {
                for (int y = 0; y < th; ++y) { int sy = (y * ih) / th; for (int x = 0; x < tw; ++x) std::memcpy(slot.rgba + static_cast<std::size_t>(y * tw + x) * 4, img + static_cast<std::size_t>(sy * iw + (x * iw) / tw) * 4, 4); }
                slot.w = tw; slot.h = th; slot.ok = true;
            }
            if(webp) std::free(img); else stbi_image_free(img);
            if(!slot.ok) return fail("Memoria insuficiente");
        } else {
            char why[112];
            std::snprintf(why,sizeof(why),"No se pudo leer (%s %s %dx%d %zuB)",
                          webp?"webp":"stb",webp?"dec":stbi_failure_reason(),iw,ih,rlen);
            return fail(why);
        }
        return true;
    }
    if(!std::strncmp(active_media,"/api/psn/media?",15) || !std::strncmp(active_media,"/api/psn/sticker?",17) || !std::strncmp(active_media,"/api/psn/clip_thumb/",20) || !std::strncmp(active_media,"/api/yt/thumb/",14)) cancel_media();
    return false;
}

bool load_one_pending_sticker_preview() noexcept {
    const int start_i = (g_stk_pack == 0) ? 0 : 12;
    const int end_i = (g_stk_pack == 0) ? 12 : kStickerCount;
    for (int i = start_i; i < end_i; ++i) {
        if (g_stk_tex[i].tried) continue;
        char path[384];
        std::snprintf(path, sizeof(path), "/api/psn/sticker?url=%s/sticker%02d.png", kStickerBase, i);
        std::size_t rlen = 0; std::uint8_t *raw = nullptr;
        int rc = media_step(path, 512u * 1024u, &raw, &rlen);
        if (!rc) return false;
        g_stk_tex[i].tried = true;
        if (rc > 0 && raw && rlen > 12) {
            int iw = 0, ih = 0, ch = 0;
            std::uint8_t *img = stbi_load_from_memory(raw, static_cast<int>(rlen), &iw, &ih, &ch, 4);
            if (img && iw > 0 && ih > 0) {
                int tw = iw, th = ih;
                constexpr int kMW = 92, kMH = 80;
                if (tw > kMW) { th = (th * kMW) / tw; tw = kMW; }
                if (th > kMH) { tw = (tw * kMH) / th; th = kMH; }
                if (tw < 1) tw = 1; if (th < 1) th = 1;
                g_stk_tex[i].rgba = static_cast<std::uint8_t *>(std::malloc(static_cast<std::size_t>(tw * th * 4)));
                if (g_stk_tex[i].rgba) {
                    for (int y = 0; y < th; ++y) {
                        int sy = (y * ih) / th;
                        for (int x = 0; x < tw; ++x)
                            std::memcpy(g_stk_tex[i].rgba + static_cast<std::size_t>(y * tw + x) * 4,
                                        img + static_cast<std::size_t>(sy * iw + (x * iw) / tw) * 4, 4);
                    }
                    g_stk_tex[i].w = tw; g_stk_tex[i].h = th; g_stk_tex[i].ok = true;
                }
                stbi_image_free(img);
            }
            std::free(raw);
        }
        return true;
    }
    return false;
}

struct PhotoHit { int top,bottom,index,left,right; };
PhotoHit photos[12]{};
int photo_count=0, photo_w=0, photo_h=0, g_photo_idx=-1;
std::uint8_t *photo=nullptr;
bool photo_is_webp=false;
void free_photo() noexcept {
    if(!photo) return;
    if(photo_is_webp) std::free(photo); else stbi_image_free(photo);
    photo=nullptr; photo_is_webp=false;
}
void open_photo(int i) noexcept {
    if (i<0 || i>=g_msg_count || !g_msgs[i].is_img) return;
    auto *thumb=find_thumb(g_msgs[i].res_id);
    if (!thumb) { show_toast("Espera a que se cargue la foto"); return; }
    if (!thumb->ok || !thumb->compressed) { g_thumb_next=int(thumb-g_thumbs); thumb->used=false; show_toast("Reintentando la descarga"); return; }
    free_photo();
    int channels=0;
    if(thumb->compressed){
        if(plnk_image_is_webp(thumb->compressed,thumb->bytes)) {
            photo=plnk_webp_decode(thumb->compressed,thumb->bytes,3,&photo_w,&photo_h);
            photo_is_webp=(photo!=nullptr);
        } else {
            photo=stbi_load_from_memory(thumb->compressed,thumb->bytes,&photo_w,&photo_h,&channels,3);
            photo_is_webp=false;
        }
    }
    if (!photo) { show_toast("No se pudo ampliar la foto"); return; }
    g_photo_idx=i;
    g_show_cursor=false;
}
void open_attachment(int idx) noexcept;
void step_photo(int dir) noexcept {
    if(g_photo_idx<0 || g_msg_count<=1) return;
    for(int step=1;step<g_msg_count;++step) {
        int next=(g_photo_idx+dir*step+g_msg_count*4)%g_msg_count;
        const auto &m=g_msgs[next];
        if(!m.is_img && !m.video) continue;
        if(m.is_img) {
            auto *t=find_thumb(m.res_id);
            if(!t || !t->ok || !t->compressed) continue;
            open_photo(next);
            return;
        }
        if(m.video) {
            free_photo(); g_photo_idx=-1;
            open_attachment(next);
            return;
        }
    }
    show_toast("No hay más fotos cargadas");
}
void draw_photo() noexcept {
    std::memset(g_canvas,0,sizeof(g_canvas));
    int w=kW,h=kW*photo_h/photo_w;
    if (h>kH) { h=kH; w=kH*photo_w/photo_h; }
    if(w<1 || h<1) return;
    for(int y=0;y<h;++y) {
        auto *row=photo+3*photo_w*(y*photo_h/h);
        auto *dest=g_canvas+(y+(kH-h)/2)*kW+(kW-w)/2;
        for(int x=0;x<w;++x) {
            auto *p=row+3*(x*photo_w/w);
            dest[x]=pack_rgb({p[0],p[1],p[2]});
        }
    }
    fill_round_rect(50,985,152,48,24,hex(0x0C1426u),214);
    draw_ps_btn(78,1009,'O'); draw_ttf(102,998,"Volver",21,hex(0xFFFFFFu),true);
    fill_round_rect(1520,985,350,48,24,hex(0x0C1426u),214);
    draw_ttf(1548,998,"L1 / R1  o  ← / →   Siguiente",19,hex(0xFFFFFFu),true);
}

void save_favs_to_server() noexcept {
    static char body[8192], resp[128];
    std::size_t pos = static_cast<std::size_t>(std::snprintf(body, sizeof(body), "{\"friends\":["));
    int nf = 0; for (int i = 0; i < g_friend_count; ++i) if (g_friends[i].fav && g_friends[i].id[0] && pos + 64 < sizeof(body))
        pos += static_cast<std::size_t>(std::snprintf(body + pos, sizeof(body) - pos, "%s\"%s\"", nf++ ? "," : "", g_friends[i].id));
    pos += static_cast<std::size_t>(std::snprintf(body + pos, sizeof(body) - pos, "],\"groups\":["));
    int ng = 0; for (int i = 0; i < g_group_count; ++i) if (g_groups[i].fav && g_groups[i].gid[0] && pos + 128 < sizeof(body))
        pos += static_cast<std::size_t>(std::snprintf(body + pos, sizeof(body) - pos, "%s\"%s\"", ng++ ? "," : "", g_groups[i].gid));
    (void)std::snprintf(body + pos, sizeof(body) - pos, "],\"hidden_groups\":[%s]}", g_hidden_groups);
    (void)plnk_http_post("/api/psn/favorites", body, resp, sizeof(resp)); fetch_favs();
}
void hide_group_by_id(const char *gid) noexcept {
    if (!gid || !gid[0]) return;
    if (in_list(g_hidden_groups,gid)) {
        char target[120]; std::snprintf(target,sizeof(target),"\"%s\"",gid);
        char *start=std::strstr(g_hidden_groups,target);
        if(!start) return;
        char *after=start+std::strlen(target);
        if(*after==',') ++after;
        else if(start>g_hidden_groups && start[-1]==',') --start;
        std::memmove(start,after,std::strlen(after)+1);
        save_favs_to_server(); rebuild_vis_groups(); show_toast("Grupo visible"); return;
    } else {
        std::size_t len = std::strlen(g_hidden_groups);
        if (len + std::strlen(gid) + 8 < sizeof(g_hidden_groups)) (void)std::snprintf(g_hidden_groups + len, sizeof(g_hidden_groups) - len, "%s\"%s\"", len ? "," : "", gid);
    }
    for (int k = 0; k < g_group_count; ++k) if (std::strcmp(g_groups[k].gid, gid) == 0) { g_groups[k].fav = 0; g_groups[k].hidden = 1; }
    save_favs_to_server(); rebuild_vis_groups(); play_ui_chime(); show_toast("Grupo ocultado");
}
void toggle_friend_fav_by_id(const char *aid) noexcept {
    for (int k = 0; k < g_friend_count; ++k) if (std::strcmp(g_friends[k].id, aid) == 0) g_friends[k].fav ^= 1;
    rebuild_vis_friends(); save_favs_to_server(); play_ui_chime(); show_toast("Favorito actualizado");
}
void fetch_friend_profile(const char *aid) noexcept {
    if (!aid || !aid[0]) return;
    if (g_prof.loaded && !std::strcmp(g_prof.id, aid)) return;
    g_prof = ProfileDetail{};
    std::snprintf(g_prof.id, sizeof(g_prof.id), "%s", aid);
    char path[96];
    std::snprintf(path, sizeof(path), "/api/psn/profile?accountId=%s", aid);
    static char buf[32768];
    if (plnk_http_get(path, buf, sizeof(buf)) != 0 || buf[0] != '{') return;
    g_prof.loaded = true;
    g_prof.is_plus = (std::strstr(buf, "\"isPlus\":true") != nullptr);
    (void)json_find_str(buf, "aboutMe", g_prof.about, sizeof(g_prof.about));
    const char *tr = std::strstr(buf, "\"trophies\":");
    if (tr) {
        char lvls[24] = "";
        if (json_find_str(tr, "trophyLevel", lvls, sizeof(lvls)) && lvls[0]) g_prof.level = std::atoi(lvls);
        else g_prof.level = json_find_int(tr, "trophyLevel", 0);
        g_prof.progress = json_find_int(tr, "progress", 0);
        const char *et = std::strstr(tr, "\"earnedTrophies\":");
        if (et) {
            g_prof.plat = json_find_int(et, "platinum", 0);
            g_prof.gold = json_find_int(et, "gold", 0);
            g_prof.silver = json_find_int(et, "silver", 0);
            g_prof.bronze = json_find_int(et, "bronze", 0);
        }
    }
}
void open_friend_profile(int idx) noexcept {
    if (idx < 0 || idx >= g_vis_friend_count) return;
    g_profile_idx = idx;
    g_profile_btn = 0;
    g_profile_confirm = 0;
    fetch_friend_profile(g_vis_friends[idx].id);
}
void remove_friend_by_id(const char *aid) noexcept {
    if (!aid || !aid[0]) return;
    char b[128], r[256];
    std::snprintf(b, sizeof(b), "{\"accountId\":\"%s\"}", aid);
    if (plnk_http_post("/api/psn/friends/remove", b, r, sizeof(r)) == 0) {
        play_ui_chime();
        show_toast("Amigo eliminado");
        fetch_friends();
    } else show_toast("No se pudo eliminar al amigo");
}
void block_user_by_id(const char *aid) noexcept {
    if (!aid || !aid[0]) return;
    char b[128], r[256];
    std::snprintf(b, sizeof(b), "{\"accountId\":\"%s\"}", aid);
    if (plnk_http_post("/api/psn/friends/block", b, r, sizeof(r)) == 0) {
        play_ui_chime();
        show_toast("Usuario bloqueado en PSN");
        fetch_friends();
    } else show_toast("No se pudo bloquear al usuario");
}
void open_dm_with(const char *aid) noexcept {
    char b[128], r[384], gid[96] = "", tid[96] = "";
    std::snprintf(b, sizeof(b), "{\"accountId\":\"%s\"}", aid);
    if (plnk_http_post("/api/psn/dm", b, r, sizeof(r)) == 0 && json_find_str(r, "groupId", gid, sizeof(gid)) && gid[0]) {
        (void)json_find_str(r, "threadId", tid, sizeof(tid));
        fetch_groups();
        int found = -1;
        for (int i = 0; i < g_vis_group_count; ++i) if (std::strcmp(g_vis_groups[i].gid, gid) == 0) { found = i; break; }
        if (found < 0) { g_show_hidden = true; rebuild_vis_groups(); for (int i = 0; i < g_vis_group_count; ++i) if (std::strcmp(g_vis_groups[i].gid, gid) == 0) { found = i; break; } }
        if (found >= 0) { g_cur_chat = found; g_tab = 1; fetch_msgs(found); show_toast("Chat abierto"); return; }
    }
    show_toast("No se pudo abrir el chat");
}
constexpr char kActivePartyFile[] = "/download0/PartyLink.party";
void save_active_party(const char *sid) noexcept {
    if (!sid || !sid[0]) { (void)std::remove(kActivePartyFile); return; }
    if (FILE *fp = std::fopen(kActivePartyFile, "wb")) {
        std::fputs(sid, fp);
        std::fclose(fp);
    }
}
void leave_stale_party_on_startup() noexcept {
    /* If the background daemon already has an active voice call, keep it alive! */
    if (plnk_daemon_active() && g_live.voice_state >= 1 && g_live.voice_state <= 3) {
        return;
    }
    FILE *fp = std::fopen(kActivePartyFile, "rb");
    if (!fp) return;
    char stale[96]{};
    std::size_t n = std::fread(stale, 1, sizeof(stale) - 1, fp);
    std::fclose(fp);
    (void)std::remove(kActivePartyFile);
    while (n > 0 && (stale[n - 1] == '\n' || stale[n - 1] == '\r' || stale[n - 1] == ' ')) stale[--n] = '\0';
    if (stale[0]) {
        char b[160], r[128];
        std::snprintf(b, sizeof(b), "{\"sessionId\":\"%s\"}", stale);
        (void)plnk_http_post("/api/psn/parties/leave", b, r, sizeof(r));
        current_session[0] = '\0';
    }
}
bool g_joining_party = false;
std::uint64_t g_joining_since = 0;
void sync_session() noexcept {
    char r[4096]{};
    if (!plnk_http_get("/api/psn/voice/status",r,sizeof(r)) && json_find_int(r,"active",0)) {
        (void)json_find_str(r,"sessionId",current_session,sizeof(current_session));
    } else if (!current_session[0] && g_live.online_id[0]) {
        const std::uint64_t now = mono_ms();
        for (int i = 0; i < g_party_count; ++i) {
            if (g_last_left_sid[0] && now < g_last_left_until && !std::strcmp(g_parties[i].sid, g_last_left_sid)) continue;
            for (int m = 0; m < g_parties[i].member_count; ++m) {
                if (!std::strcmp(g_parties[i].member_names[m], g_live.online_id)) {
                    std::snprintf(current_session, sizeof(current_session), "%s", g_parties[i].sid);
                    return;
                }
            }
        }
    }
}
int g_video_out = -1;
std::uint8_t *g_fbs[2] = {nullptr, nullptr};
int g_flip_cur = 0;
void render_ui() noexcept;
void flush_ui_now() noexcept {
    if (g_video_out < 0 || !g_fbs[0]) return;
    render_ui();
    blit_full_fb(g_fbs[g_flip_cur]);
    if (g_show_cursor) draw_cursor_fb(g_fbs[g_flip_cur], g_mx, g_my, studio::theme().cursor);
    (void)sceVideoOutSubmitFlip(g_video_out, g_flip_cur, 1, 1);
    (void)sceVideoOutWaitVblank(g_video_out);
    g_flip_cur ^= 1;
}
void leave_current_party() noexcept {
    g_joining_party = false;
    if (!current_session[0]) return;
    char sid_copy[96];
    std::snprintf(sid_copy, sizeof(sid_copy), "%s", current_session);
    /* Clear local UI immediately (0ms freeze!) and run voice_disconnect + DELETE /members/me asynchronously */
    std::snprintf(g_last_left_sid, sizeof(g_last_left_sid), "%s", sid_copy);
    g_last_left_until = mono_ms() + 12000ULL;
    current_session[0] = '\0';
    save_active_party("");
    g_peer_count = 0;
    g_scroll_p = 0;
    g_live.voice_state = 0;
    for (int i = 0; i < g_party_count; ++i) {
        if (!std::strcmp(g_parties[i].sid, sid_copy)) {
            for (int j = i + 1; j < g_party_count; ++j) g_parties[j - 1] = g_parties[j];
            --g_party_count;
            break;
        }
    }
    char b[160], r[128];
    std::snprintf(b, sizeof(b), "{\"sessionId\":\"%s\"}", sid_copy);
    if (plnk_http_post("/api/psn/parties/leave_async", b, r, sizeof(r)) != 0) {
        (void)plnk_http_post("/api/psn/voice/disconnect", "{}", r, sizeof(r));
        (void)plnk_http_post("/api/psn/parties/leave", b, r, sizeof(r));
    }
    show_toast("Saliste del grupo");
}
void enter_voice(const char *id,bool join) noexcept {
    if (!id || !*id) { show_toast("Grupo sin identificador"); return; }
    if (current_session[0] && std::strcmp(id,current_session)) {
        show_toast("Sal del grupo actual antes de cambiar"); return;
    }
    std::snprintf(current_session,sizeof(current_session),"%s",id);
    save_active_party(current_session);
    g_scroll_p=0;
    g_tab=2; g_gfocus=3;
    g_joining_party = true;
    g_joining_since = mono_ms();
    show_toast("Uniéndote al grupo...");
    char body[192],reply[256];
    std::snprintf(body,sizeof(body),"{\"sessionId\":\"%s\",\"join\":%d}",id,join?1:0);
    if (plnk_http_post("/api/psn/voice/connect_async",body,reply,sizeof(reply)) != 0) {
        /* Fallback to synchronous path if daemon is older */
        flush_ui_now();
        std::snprintf(body,sizeof(body),"{\"sessionId\":\"%s\"}",id);
        if (join && plnk_http_post("/api/psn/parties/join",body,reply,sizeof(reply))) {
            g_joining_party = false;
            current_session[0] = '\0';
            save_active_party("");
            show_toast("No se pudo entrar en el grupo"); return;
        }
        int rc=plnk_http_post("/api/psn/voice/connect",body,reply,sizeof(reply));
        g_joining_party = false;
        fetch_parties(true, "__voice_cached__");
        fetch_live();
        if (rc) show_toast(g_live.psn_diag[0] ? g_live.psn_diag : "No se pudo iniciar la voz. Pulsa X para reintentar");
        else show_toast(plnk_daemon_active() ? "Conectado · Al salir sigues en el grupo (usa Salir del grupo)" : "Conexión de voz solicitada");
    }
}
void join_or_find_chat_party() noexcept {
    if(g_cur_chat<0 || g_cur_chat>=g_vis_group_count) return;
    const int party=find_active_party_for(g_vis_groups[g_cur_chat]);
    if(party>=0) {
        char sid[96]; std::snprintf(sid,sizeof(sid),"%s",g_parties[party].sid);
        if(!std::strcmp(sid,current_session)) { g_tab=2; g_gfocus=3; }
        else enter_voice(sid,true);
        return;
    }
    char group[96]; std::snprintf(group,sizeof(group),"%s",g_vis_groups[g_cur_chat].gid);
    if(fetch_parties(false,group)==PartyRefresh::failed) return;
    if(g_cur_chat<g_vis_group_count && find_active_party_for(g_vis_groups[g_cur_chat])>=0) {
        show_toast("Llamada disponible. Pulsa R3 o Unirse");
    } else show_toast("No se detectó una llamada en este chat");
}
extern "C" int video_begin(void);
extern "C" int video_feed(const std::uint8_t*,int,std::uint32_t*);
extern "C" void video_end(void);
extern "C" int movie_begin(const std::uint8_t*,int);
extern "C" int movie_tick(std::uint32_t*,std::int64_t);
extern "C" int ts_begin(void);
extern "C" int ts_feed(const std::uint8_t*,std::size_t);
extern "C" void ts_eof(void);
extern "C" std::size_t ts_buffered(void);
extern "C" int ts_tick(std::uint32_t*,std::int64_t);
extern "C" void ts_get_diag(int*,int*,int*,int*);
extern "C" void ts_get_diag_ex(int*,int*,std::uint64_t*,char*,std::size_t);
char movie_path[384]{};
std::uint8_t *movie_bytes=nullptr;
std::uint64_t movie_start=0;
std::uint64_t movie_paused_at=0;
std::uint64_t movie_dur_ms=0;
std::uint64_t movie_base_ms=0;
int movie_ui_focus=1;
bool movie_osd_dirty=false;
bool movie_paused=false;
bool movie_muted=false;
std::uint64_t movie_osd_until=0;
std::uint64_t movie_osd_last_draw=0;
std::uint64_t chat_fetch_due=0;
bool clip_streaming=false;
bool clip_stream_eof=false;
bool clip_stream_started=false;
std::uint64_t clip_stream_cursor=0;
std::uint64_t clip_stream_last_rx=0;
void format_mmss(std::uint64_t ms, char *out, std::size_t cap) noexcept {
    std::uint64_t s = ms / 1000ULL;
    std::snprintf(out, cap, "%02llu:%02llu",
                  static_cast<unsigned long long>(s / 60ULL),
                  static_cast<unsigned long long>(s % 60ULL));
}
void seek_clip_stream(std::int64_t delta_ms) noexcept {
    if (!clip_streaming) return;
    std::uint64_t now = mono_ms();
    std::uint64_t ref_now = movie_paused ? movie_paused_at : now;
    std::uint64_t elapsed = (clip_stream_started && ref_now >= movie_start) ? (ref_now - movie_start) : 0ULL;
    std::int64_t cur = static_cast<std::int64_t>(movie_base_ms + elapsed);
    std::int64_t target = cur + delta_ms;
    if (target < 0) target = 0;
    if (movie_dur_ms > 2000ULL && static_cast<std::uint64_t>(target) > movie_dur_ms - 1500ULL)
        target = static_cast<std::int64_t>(movie_dur_ms - 1500ULL);
    char body[64], resp[128];
    std::snprintf(body, sizeof(body), "{\"ms\":%lld}", static_cast<long long>(target));
    if (plnk_http_post("/api/psn/clip_stream/seek", body, resp, sizeof(resp)) == 0 && ts_begin() == 0) {
        std::uint64_t actual = json_find_u64(resp, "actual_ms");
#ifdef PLNK_EMBEDDED
        plnk_audio_flush_media();
#endif
        clip_stream_cursor = 0;
        clip_stream_eof = false;
        clip_stream_started = false;
        clip_stream_last_rx = now;
        movie_base_ms = actual;
        movie_start = now;
        movie_paused = false;
        movie_paused_at = 0;
        movie_osd_until = now + 4500ULL;
        movie_osd_last_draw = 0;
        movie_osd_dirty = true;
    }
}
void draw_movie_player_ui(std::uint64_t now) noexcept {
    const RGB ac = studio::theme().c1, ac2 = studio::theme().c2;
    const RGB txt = hex(0xF8FAFCu), dim = hex(0x94A3B8u), err = hex(0xEF4444u);
    fill_round_rect(200, 868, 1520, 170, 20, hex(0x091024u), 240);
    neon_rim(200, 868, 1520, 170, 20, ac, ac2, 210);

    std::uint64_t ref_now = movie_paused ? movie_paused_at : now;
    std::uint64_t elapsed = ((clip_stream_started || movie_bytes) && ref_now >= movie_start) ? (ref_now - movie_start) : 0ULL;
    std::uint64_t cur_ms = movie_base_ms + elapsed;
    if (movie_dur_ms > 0 && cur_ms > movie_dur_ms) cur_ms = movie_dur_ms;

    char t_cur[16], t_tot[16];
    format_mmss(cur_ms, t_cur, sizeof(t_cur));
    if (movie_dur_ms > 0) format_mmss(movie_dur_ms, t_tot, sizeof(t_tot));
    else std::snprintf(t_tot, sizeof(t_tot), "--:--");

    draw_ttf(232, 892, t_cur, 20, txt, true);
    draw_ttf(1624, 892, t_tot, 20, dim, true);

    const int sx = 324, sy = 901, sw = 1276, sh = 10;
    fill_round_rect(sx, sy, sw, sh, 5, hex(0x1E293Bu), 240);
    int fill_w = 0;
    if (movie_dur_ms > 0) {
        fill_w = static_cast<int>((cur_ms * static_cast<std::uint64_t>(sw)) / movie_dur_ms);
        if (fill_w < 0) fill_w = 0;
        if (fill_w > sw) fill_w = sw;
    }
    if (fill_w >= 6) fill_grad_h(sx, sy, fill_w, sh, 5, ac, ac2, 255);
    fill_circle(sx + fill_w, sy + 5, 11, ac, 175);
    fill_circle(sx + fill_w, sy + 5, 7, txt, 255);

    struct MBtn { int x, w; const char *lbl; RGB fill; RGB edge; };
    const MBtn btns[7] = {
        {232, 146, "L2  -5s", hex(0x15223Bu), dim},
        {392, 196, movie_paused ? "Reanudar" : "Pausa", hex(0x163254u), ac},
        {602, 146, "+5s  R2", hex(0x15223Bu), dim},
        {786, 196, movie_muted ? "Activar voz" : "Silenciar", movie_muted ? hex(0x45141Cu) : hex(0x15223Bu), movie_muted ? err : dim},
        {996, 112, "Vol -", hex(0x15223Bu), dim},
        {1256, 112, "Vol +", hex(0x15223Bu), dim},
        {1508, 180, "Salir (O)", hex(0x3D141Du), err}
    };
    for (int i = 0; i < 7; ++i) {
        const bool foc = (movie_ui_focus == i);
        draw_btn_box(btns[i].x, 942, btns[i].w, 46, btns[i].lbl,
                     foc ? hex(0x213962u) : btns[i].fill,
                     foc ? txt : btns[i].edge, txt);
        if (foc) stroke_round_rect(btns[i].x - 4, 938, btns[i].w + 8, 54, 12, 2, txt, 255);
    }
    char vstr[32];
    std::snprintf(vstr, sizeof(vstr), "Vol %d%%", g_live.volume_pct);
    draw_ttf(1126, 954, vstr, 20, txt, true);

    const char *hint = clip_streaming
        ? "HD 540p60  ·  ←/→ elegir control  ·  X pulsar  ·  L2/R2 mover barra  ·  □ silenciar  ·  O cerrar"
        : "←/→ elegir control  ·  X pulsar  ·  □ silenciar  ·  O cerrar";
    draw_ttf(232, 1004, hint, 16, dim, false, 1456);
}
void close_movie(const char *msg) noexcept {
    if (clip_streaming) {
        int vp = 0, se = 0, fo = 0, le = 0, af = 0, sd = 0;
        std::uint64_t rxb = 0;
        char avlog[96] = "";
        ts_get_diag(&vp, &se, &fo, &le);
        ts_get_diag_ex(&af, &sd, &rxb, avlog, sizeof(avlog));
        char dlog[256];
        std::snprintf(dlog, sizeof(dlog),
                      "clip_close vpes=%d serr=%d frames=%d afok=%d rx=%llu sdrop=%d lerr=%d av='%s'",
                      vp, se, fo, af, static_cast<unsigned long long>(rxb), sd, le, avlog);
        send_ui_log(dlog);
        char r[64];
        (void)plnk_http_post("/api/psn/clip_stream/stop", "{}", r, sizeof(r));
        clip_streaming = false;
        clip_stream_eof = false;
        clip_stream_started = false;
        clip_stream_cursor = 0;
    }
    cancel_media();video_end();
    plnk_media_free(movie_bytes);movie_bytes=nullptr;movie_path[0]=0;
#ifdef PLNK_EMBEDDED
    plnk_audio_mute_media(0);
#endif
    movie_muted=false;
    movie_paused=false; movie_paused_at=0; movie_osd_until=0; movie_osd_last_draw=0;
    movie_dur_ms=0; movie_base_ms=0; movie_ui_focus=1;
    if(msg) show_toast(msg);
}
void open_attachment(int idx) noexcept {
    if(idx<0 || idx>=g_msg_count || g_cur_chat<0 || g_cur_chat>=g_vis_group_count ||
       !loaded_group[0] || std::strcmp(loaded_group,g_vis_groups[g_cur_chat].gid)) return;
    auto &m=g_msgs[idx];
    if(!m.video) {open_photo(idx);return;}
    cancel_media();g_show_cursor=false;
#ifdef PLNK_EMBEDDED
    plnk_audio_mute_media(0);
#endif
    if (!m.resource_video) {
        /* Instant online HLS streaming: starts playback in ~0.4s without waiting for full download! */
        char body[320], resp[192];
        std::snprintf(body, sizeof(body), "{\"groupId\":\"%s\",\"ugcId\":\"%s\"}", loaded_group, m.res_id);
        int src = plnk_http_post("/api/psn/clip_stream/start", body, resp, sizeof(resp));
        if (src == 0 && ts_begin() == 0) {
            clip_streaming = true;
            clip_stream_eof = false;
            clip_stream_started = false;
            clip_stream_cursor = 0;
            clip_stream_last_rx = mono_ms();
            movie_dur_ms = json_find_u64(resp, "duration_ms");
            movie_base_ms = 0;
            movie_ui_focus = 1;
            movie_paused = false;
            movie_muted = false;
            movie_osd_last_draw = 0;
            std::snprintf(movie_path, sizeof(movie_path), "__stream__");
            return;
        } else {
            char uilog[160];
            std::snprintf(uilog, sizeof(uilog), "clip_stream_start_fail rc=%d uid=%.32s", src, m.res_id);
            send_ui_log(uilog);
        }
    }
    movie_dur_ms = 0;
    movie_base_ms = 0;
    movie_ui_focus = 1;
    std::snprintf(movie_path,sizeof(movie_path),m.resource_video?
        "/api/psn/media?groupId=%s&resourceId=%s":"/api/psn/clip/%s/%s",loaded_group,m.res_id);
}
bool watching=false;
int stream_index=0;
// All reads of live state, including manual login, go through the same transition.
void reset_session() noexcept {
    cancel_media();
    if(movie_path[0]) close_movie(nullptr);
    if(watching) {video_end();watching=false;}
    free_photo();
    photo_count=0;g_thumb_next=0;
    for(auto &t:g_thumbs) { std::free(t.rgba); std::free(t.compressed); t=ImgThumb{}; }
    for(auto &entry:updated) entry={};
    avatar_count=avatar_replace=0;
    std::free(avatar_data);avatar_data=nullptr;
    if(g_live.logged_in) load_avatars("/app0/assets/images/avatars.dat");
    current_session[0]=loaded_group[0]=0;
    g_party_count=g_friend_count=g_vis_friend_count=g_online_count=g_group_count=g_vis_group_count=g_msg_count=g_peer_count=0;
    g_osk_mode=0; std::memset(g_osk_buf,0,sizeof(g_osk_buf)); g_confirm_logout=false;
    g_scroll_m=g_scroll_c=g_scroll_g=g_scroll_f=g_scroll_p=g_sel=g_cur_chat=0;
    first_party=stream_index=g_col=g_gfocus=0;
    g_confirm_group_idx=g_profile_idx=-1;
    g_fav_friends[0]=g_fav_groups[0]=g_hidden_groups[0]=0;
    g_toast_msg[0]=0;std::strcpy(g_status_msg,"Listo");
    chat_failed=false;next_messages=0;
    reload_session=true;
}
std::uint64_t video_cursor=0,video_last=0;
const Streamer *selected_stream() noexcept {
    for(int i=0;i<g_party_count;++i) {
        const auto &pt=g_parties[i];
        if(pt.count && !std::strcmp(pt.sid,current_session)) {
            if(stream_index>=pt.count) stream_index=0;
            return &pt.streams[stream_index];
        }
    }
    return nullptr;
}
void stop_video(const char *note) noexcept {
    watching=false; video_end(); char res[256];
    if(plnk_http_post("/api/psn/share/stop","{}",res,sizeof(res))) show_toast("No se confirmó el cierre de la pantalla");
    else show_toast(note);
}
void watch_video() noexcept {
    if (!current_session[0]) { show_toast("Entra primero en un grupo de voz"); return; }
    auto *item=selected_stream();
    if(!item) { fetch_parties(); item=selected_stream(); }
    if(!item) { show_toast("Nadie comparte pantalla en este grupo"); return; }
    cancel_media();
    if(video_begin()) { show_toast("No se pudo iniciar el visor"); return; }
    char body[320],res[512];
    std::snprintf(body,sizeof(body),"{\"sessionId\":\"%s\",\"accountId\":\"%s\",\"platform\":\"%s\"}",current_session,item->account,item->platform);
    if(plnk_http_post("/api/psn/share/start",body,res,sizeof(res))) {
        video_end(); show_toast("No se pudo abrir la pantalla"); return;
    }
    watching=true; video_last=mono_ms(); video_cursor=0; g_show_cursor=false;
}
int pump_video() noexcept {
    static std::uint8_t data[65544];
    char path[112]; std::size_t n=0;
    std::snprintf(path,sizeof(path),"/api/psn/share/video?cursor=%llu",static_cast<unsigned long long>(video_cursor));
    if(plnk_http_get_bin(path,data,sizeof(data),&n) || n<8) return -1;
    std::memcpy(&video_cursor,data,8);
    if(n==8) return 0;
    int rc=video_feed(data+8,static_cast<int>(n-8),g_canvas);
    if(rc>0) video_last=mono_ms();
    return rc;
}
void voice_action() noexcept {
    if (g_live.voice_state==3) {
        char r[256];
        if (plnk_http_post("/api/psn/voice/disconnect","{}",r,sizeof(r))) { show_toast("No se pudo desconectar"); return; }
        g_peer_count=0; fetch_live(); show_toast("Voz desconectada");
    } else if (current_session[0]) {
        char sid[96]; std::snprintf(sid,sizeof(sid),"%s",current_session);
        enter_voice(sid,false);
    } else { g_tab=0; g_col=g_sel=0; fetch_parties(); show_toast("Elige un grupo para entrar"); }
}
void invite_friend_to_party(const char *aid) noexcept {
    if (!current_session[0]) { show_toast("Entra primero en un grupo de voz"); return; }
    char b[256], r[128]; std::snprintf(b, sizeof(b), "{\"sessionId\":\"%s\",\"accountId\":\"%s\"}", current_session, aid);
    if (plnk_http_post("/api/psn/parties/invite", b, r, sizeof(r)) == 0) { play_ui_chime(); show_toast("Invitación enviada"); }
    else show_toast("Error al invitar");
}
void toggle_mute() noexcept { char b[64], r[128]; int nm = g_live.muted ? 0 : 1; std::snprintf(b, sizeof(b), "{\"muted\":%d}", nm); if (plnk_http_post("/api/audio", b, r, sizeof(r)) == 0) { g_live.muted = nm; show_toast(nm ? "Micro silenciado" : "Micro activo"); } }
void toggle_deaf() noexcept { char b[64], r[128]; int nd = g_live.deafened ? 0 : 1; std::snprintf(b, sizeof(b), "{\"deafened\":%d}", nd); if (plnk_http_post("/api/audio", b, r, sizeof(r)) == 0) { g_live.deafened = nd; show_toast(nd ? "Grupo silenciado" : "Audio grupo activo"); } }
void step_volume(int delta) noexcept {
    int nv = g_live.volume_pct + delta; if (nv < 0) nv = 0; if (nv > 200) nv = 200;
    char b[64], r[128]; std::snprintf(b, sizeof(b), "{\"volume_pct\":%d}", nv);
    if (plnk_http_post("/api/audio", b, r, sizeof(r)) == 0) { g_live.volume_pct = nv; char t[48]; std::snprintf(t, sizeof(t), "Volumen: %d%%", nv); show_toast(t); }
}
void step_mic_gain(int delta) noexcept {
    int ng = g_live.mic_gain_pct + delta; if (ng < 20) ng = 20; if (ng > 200) ng = 200;
    char b[64], r[128]; std::snprintf(b, sizeof(b), "{\"mic_gain_pct\":%d}", ng);
    if (plnk_http_post("/api/audio", b, r, sizeof(r)) == 0) { g_live.mic_gain_pct = ng; char t[48]; std::snprintf(t, sizeof(t), "Nivel de micro: %d%%", ng); show_toast(t); }
}
int selected_audio_output() noexcept {
#ifdef PLNK_EMBEDDED
    if(!plnk_daemon_active()) return plnk_audio_output_preference();
#endif
    return g_live.out_port_type;
}
const char *audio_output_name(int route) noexcept {
    return route==2?"Voz del grupo":route==1?"Mezcla":"TV / sistema";
}
void cycle_mode() noexcept {
    if(g_live.voice_state>=1 && g_live.voice_state<=3){
        show_toast("El grupo gestiona el modo mientras estás en llamada");
        return;
    }
    const int next=(g_live.audio_mode+1)%3;
#ifdef PLNK_EMBEDDED
    if(!plnk_daemon_active()){
        ps5_audio_set_mode(next);
        (void)save_interface_audio(g_sfx_enabled,g_music_enabled);
        g_live.audio_mode=next;
        show_toast(next==0?"Modo: En espera":next==1?"Modo: Eco local":"Modo: Puente PSN");
        return;
    }
#endif
    char body[64],reply[128];
    std::snprintf(body,sizeof(body),"{\"mode\":%d}",next);
    if(plnk_http_post("/api/audio",body,reply,sizeof(reply))){
        show_toast("No se pudo cambiar el modo");return;
    }
    g_live.audio_mode=next;
    show_toast(next==0?"Modo: En espera":next==1?"Modo: Eco local":"Modo: Puente PSN");
}
void cycle_out() noexcept {
    const int next=(selected_audio_output()+1)%3;
#ifdef PLNK_EMBEDDED
    if(!plnk_daemon_active()){
        ps5_audio_set_out_port(next);
        (void)save_interface_audio(g_sfx_enabled,g_music_enabled);
        char note[64];
        std::snprintf(note,sizeof(note),"Salida: %s",audio_output_name(next));
        show_toast(note);
        return;
    }
#endif
    char body[64],reply[128];
    std::snprintf(body,sizeof(body),"{\"out_port_type\":%d}",next);
    if(plnk_http_post("/api/audio",body,reply,sizeof(reply))){
        show_toast("No se pudo cambiar la salida");return;
    }
    g_live.out_port_type=next;
    char note[64];
    std::snprintf(note,sizeof(note),"Salida: %s",audio_output_name(next));
    show_toast(note);
}

bool escape_chat_text(const char *text,char *out,size_t cap) noexcept {
    size_t written=0;
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(text);*p;++p){
        const unsigned char c=*p;
        if(c<32 || written+(c=='"' || c=='\\'?2:1)>=cap)return false;
        if(c=='"' || c=='\\')out[written++]='\\';
        out[written++]=static_cast<char>(c);
    }
    out[written]=0;
    return true;
}
void submit_osk() noexcept {
    int mode = g_osk_mode; g_osk_mode = 0;
    if (mode == 4) {
        std::snprintf(studio::draft.name,sizeof(studio::draft.name),"%.24s",g_osk_buf);
        g_osk_buf[0]=0;
        return;
    }
    if (!g_osk_buf[0]) return;
    char b[1024], r[512];
    if (mode == 1 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
        char escaped[sizeof(g_osk_buf)*2];
        if(!escape_chat_text(g_osk_buf,escaped,sizeof(escaped))){
            g_osk_mode=1;show_toast("El mensaje tiene caracteres no compatibles");return;
        }
        std::snprintf(b, sizeof(b), "{\"groupId\":\"%s\",\"threadId\":\"%s\",\"body\":\"%s\"}",
                      g_vis_groups[g_cur_chat].gid, g_vis_groups[g_cur_chat].tid[0] ? g_vis_groups[g_cur_chat].tid : g_vis_groups[g_cur_chat].gid, escaped);
        if (!std::strcmp(loaded_group,g_vis_groups[g_cur_chat].gid) && plnk_http_post("/api/psn/messages/send", b, r, sizeof(r)) == 0) { play_ui_chime(); show_toast("Mensaje enviado"); fetch_msgs(g_cur_chat); }
        else { g_osk_mode=1; show_toast("No se confirmó el envío. Revisa el chat"); return; }
    } else if (mode == 2) {
        std::snprintf(b, sizeof(b), "{\"id\":\"%s\"}", g_osk_buf);
        if (plnk_http_post("/api/psn/friends/add", b, r, sizeof(r)) == 0) { play_ui_chime(); show_toast("Solicitud enviada"); fetch_friends(); }
        else show_toast("Error añadiendo amigo");
    } else if (mode == 3) {
        std::snprintf(b, sizeof(b), "{\"npsso\":\"%s\"}", g_osk_buf);
#ifndef PLNK_EMBEDDED
        if (plnk_http_post("/api/config", b, r, sizeof(r))) { show_toast("No se pudo guardar el código"); g_osk_buf[0]=0; return; }
#endif
        if (plnk_http_post("/api/psn/login", b, r, sizeof(r)) == 0) { play_ui_chime(); fetch_live(); reload_session=true; show_toast(g_live.logged_in?"Cuenta PSN vinculada":"Comprobando la sesión"); }
        else show_toast("Error vinculando cuenta");
        std::memset(b,0,sizeof(b));std::memset(g_osk_buf,0,sizeof(g_osk_buf));
    }
    g_osk_buf[0] = '\0';
}
void send_sticker_idx(int idx) noexcept {
    if (idx < 0 || idx >= kStickerCount || g_cur_chat < 0 || g_cur_chat >= g_vis_group_count) return;
    char body[1024], r[256];
    const auto &g = g_vis_groups[g_cur_chat];
    std::snprintf(body, sizeof(body),
                  "{\"groupId\":\"%s\",\"threadId\":\"%s\",\"packageId\":\"%s\",\"number\":\"%02d\","
                  "\"manifestFileUrl\":\"%s\",\"imageUrl\":\"%s/sticker%02d.png\"}",
                  g.gid, g.tid[0] ? g.tid : g.gid, kStickerPkg, idx, kStickerManifest, kStickerBase, idx);
    g_osk_mode = 0; g_osk_stickers = false; g_osk_buf[0] = '\0';
    if (plnk_http_post("/api/psn/messages/sticker", body, r, sizeof(r)) == 0) {
        play_ui_chime();
        show_toast("Sticker enviado");
        fetch_msgs(g_cur_chat);
    } else {
        show_toast("No se pudo enviar el sticker");
    }
}

void draw_pill(int x, int y, int w, int h, const char *txt, RGB dot_c, RGB txt_c, bool active) noexcept {
    fill_round_rect(x, y, w, h, h / 2, active ? hex(0x1B2948u) : hex(0x131E36u), 232);
    stroke_round_rect(x, y, w, h, h / 2, 1, active ? dot_c : hex(0xFFFFFFu), active ? 165 : 44);
    fill_circle(x + 18, y + h / 2, 4, dot_c, 255); draw_ttf(x + 30, y + (h - 17) / 2 - 1, txt, 16, txt_c, true);
}
const char *remote_name_for_peer_idx(int pidx) noexcept {
    if (pidx < 0 || !current_session[0]) return nullptr;
    for (int pi = 0; pi < g_party_count; ++pi) {
        if (std::strcmp(g_parties[pi].sid, current_session)) continue;
        int remote_seen = 0;
        for (int mi = 0; mi < g_parties[pi].member_count; ++mi) {
            if (g_live.online_id[0] && !std::strcmp(g_parties[pi].member_names[mi], g_live.online_id)) continue;
            if (remote_seen == pidx) return g_parties[pi].member_names[mi];
            remote_seen++;
        }
    }
    return nullptr;
}
void adjust_peer(int i,int delta) noexcept {
    if (i<0 || i>=g_peer_count || g_live.voice_state!=3) return;
    auto &v=g_peers[i]; int volume=v.vol_pct+delta;
    if(volume<0) volume=0;
    if(volume>200) volume=200;
    int muted=delta?v.muted:!v.muted;
    char body[160],res[128];
    std::snprintf(body,sizeof(body),"{\"ssrc\":%u,\"vol_pct\":%d,\"muted\":%d}",v.ssrc,volume,muted);
    if(plnk_http_post("/api/psn/voice/peer",body,res,sizeof(res))) {
        show_toast("No se pudo ajustar el audio"); return;
    }
    v.vol_pct=volume; v.muted=muted;
    const char *nm = remote_name_for_peer_idx(i);
    if (nm && nm[0]) {
        int slot = -1;
        for (int k = 0; k < g_peer_pref_count; ++k) if (!std::strcmp(g_peer_prefs[k].name, nm)) { slot = k; break; }
        if (slot < 0 && g_peer_pref_count < 32) slot = g_peer_pref_count++;
        if (slot >= 0) {
            std::snprintf(g_peer_prefs[slot].name, sizeof(g_peer_prefs[slot].name), "%s", nm);
            g_peer_prefs[slot].vol = volume;
            g_peer_prefs[slot].muted = muted;
            save_peer_prefs();
        }
    }
}
void render_spectrum_only() noexcept {
    const auto th = studio::theme();
    const RGB ac = (th.c1.r == 0 && th.c1.g == 0 && th.c1.b == 0) ? hex(0x64748Bu) : th.c1;
    const RGB ac2 = (th.c2.r == 0 && th.c2.g == 0 && th.c2.b == 0) ? hex(0x1E293Bu) : th.c2;
    const RGB txt = hex(0xFFFFFFu);
    fill_round_rect(88, 488, 1744, 16, 8, hex(0x0B1328u), 255); stroke_round_rect(88, 488, 1744, 16, 8, 1, hex(0xFFFFFFu), 36);
    int volume=g_live.volume_pct<0?0:g_live.volume_pct>200?200:g_live.volume_pct;
    int vw=(volume>100?100:volume)*1744/100;
    if(vw) fill_grad_h(88,488,vw,16,vw<16?0:8,ac,ac2,255);
    if(volume>100) fill_grad_h(88,488,(volume-100)*1744/100,16,8,hex(0xffc457u),hex(0xff625eu),255);
    fill_round_rect(88, 532, 610, 314, 16, hex(0x091024u), 245); stroke_round_rect(88, 532, 610, 314, 16, 1, hex(0xFFFFFFu), 42);
    draw_ttf(114,554,"Entrada del micrófono",21,txt,true);
    int peak=g_live.mic_peak;
    if(peak<0)peak=0;
    if(peak>32767)peak=32767;
    char level[24]; std::snprintf(level,sizeof(level),"Pico   %d%%",peak*100/32767);
    draw_ttf(510,554,level,21,txt,true);
    for (int b = 0; b < 16; ++b) {
        int raw = g_live.bands[b]<0?0:g_live.bands[b]>100?100:g_live.bands[b], boost = 100 + b * 6; if (b >= 4 && b <= 10) boost += 30;
        int pct = (raw * boost) / 100; if (pct < 3) pct = 3; if (pct > 100) pct = 100;
        int bh = (pct * 218) / 100;
        int bx=120+b*35, by=711-bh/2;
        fill_round_rect(bx-4,by-4,28,bh+8,8,ac,16);
        fill_bar_v(bx,by,20,bh,ac,ac2,245);
        fill_rect_a(bx,by,20,2,txt,135);
        
    }
}

const char *voice_label() noexcept {
    switch (g_live.voice_state) {
        case 1: return "Conectando transporte";
        case 2: return "Negociando voz";
        case 3:
            if(!g_live.can_receive_voice) return g_live.can_send_voice ? "Solo voz saliente" : "Sin pistas de voz";
            if(g_live.rx_decoded) return "Audio entrante";
            if(g_live.rx_rtp || g_live.tx_pkts + g_live.tx_errors >= 400) return "Sin voz entrante";
            return "Conectando la voz";
        case 4: return "Error de voz";
        default: return "Sin llamada";
    }
}
struct SettingsTarget { int x,y,w,h; };
constexpr SettingsTarget controls[]={
    {88,602,90,36},{190,602,90,36},{292,602,90,36},{394,602,90,36},{496,602,90,36},
    {88,684,240,38},{340,684,240,38},{592,684,240,38},
    {88,768,210,40},{310,768,166,40},{488,768,212,40},{712,768,204,40},
    {88,864,110,40},{212,864,110,40},{340,864,200,40},{552,864,200,40},
    {1000,774,210,46},{1226,774,210,46},{1452,774,180,46}
};
int setting_move(int sel,int dx,int dy) noexcept {
    constexpr int first[]={0,4,8,13,16,20,24,27};
    auto allowed=[&](int v){ return v!=26; }; // logout excluded from D-pad
    if(sel<0 || sel>26 || !allowed(sel)) sel=0;
    for(int tries=0;tries<32;++tries){
        int row=0; while(row<6 && sel>=first[row+1]) ++row;
        int count=first[row+1]-first[row], col=sel-first[row];
        if(dx) sel=first[row]+(col+count+dx)%count;
        else {
            row=(row+7+dy)%7;
            int width=first[row+1]-first[row];
            sel=first[row]+(col<width?col:width-1);
        }
        if(allowed(sel)) return sel;
    }
    return sel;
}
void portrait(const char *name,int x,int y,int size,const char *id=nullptr) noexcept {
    if(!id) for(int j=0;j<g_friend_count;++j)
        if(!std::strcmp(g_friends[j].name,name)) { id=g_friends[j].id; break; }
    if(id && draw_avatar(id,x,y,size)) return;
    unsigned hash=0;
    for(const char *p=name;*p;++p) hash=hash*31u+static_cast<unsigned char>(*p);
    RGB tones[]={hex(0x4654a2u),hex(0x267384u),hex(0x87529eu),hex(0xa34b6bu),hex(0x24649du)};
    fill_circle(x+size/2,y+size/2,size/2,tones[hash%5],255);
    char c[2]={name[0]>32?name[0]:'?',0};
    int fs=size*3/5;
    draw_ttf(x+(size-measure_ttf(c,fs,true))/2,y+(size-fs)/2,c,fs,hex(0xffffffu),true);
}
void wave_mark(int x,int y,RGB a,RGB b) noexcept {
    int heights[]={12,26,38,19,30,16,8};
    for(int i=0;i<7;++i) fill_round_rect(x+i*7,y-heights[i]/2,5,heights[i],2,i<4?a:b,255);
}
bool local_account() noexcept {
#ifdef PLNK_EMBEDDED
    return plnk_internal_active();
#else
    return false;
#endif
}
#include "wave.hpp"
#include "studio_ui.hpp"
#ifdef PLNK_EMBEDDED
int draw_mobile_qr(int x,int y,int scale) {
    constexpr int version=5;
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(version)];
    static char previous[96];
    char url[96];
    plnk_mobile_qr_url(url,sizeof(url));
    if(!url[0]) return 0;
    if(std::strcmp(url,previous)) {
        uint8_t work[sizeof(qr)];
        if(!qrcodegen_encodeText(url,work,qr,qrcodegen_Ecc_MEDIUM,1,version,qrcodegen_Mask_AUTO,true)) return 0;
        std::snprintf(previous,sizeof(previous),"%s",url);
    }
    const int size=qrcodegen_getSize(qr);
    const int side=(size+8)*scale;
    fill_rect_a(x,y,side,side,hex(0xffffffu),255);
    for(int row=0;row<size;++row) for(int col=0;col<size;++col)
        if(qrcodegen_getModule(qr,col,row))
            fill_rect_a(x+(col+4)*scale,y+(row+4)*scale,scale,scale,hex(0x000000u),255);
    return side;
}
#endif
void render_ui() noexcept {
    ribbon::ready=false;
    photo_count=0;
    if (movie_path[0]) {
        std::memcpy(g_canvas,g_bg,sizeof(g_canvas));
        draw_ttf(785,485,"Cargando videoclip…",36,hex(0xffffffu),true);
        draw_ttf(825,550,"Círculo para cancelar",24,hex(0xdce4f0u),true);
        return;
    }
    if (watching) {
        std::memset(g_canvas,0,sizeof(g_canvas));
        draw_ttf(710,500,"Conectando a la pantalla compartida…",28,hex(0xFFFFFFu),true);
        draw_ttf(835,565,"Círculo para volver",22,hex(0xCDDEF4u),true); return;
    }
    if (photo) { draw_photo(); return; }
    std::memcpy(g_canvas, g_bg, static_cast<std::size_t>(kW * kH) * sizeof(std::uint32_t));
    const auto th = studio::theme();
    const RGB ac = (th.c1.r == 0 && th.c1.g == 0 && th.c1.b == 0) ? hex(0x64748Bu) : th.c1;
    const RGB ac2 = (th.c2.r == 0 && th.c2.g == 0 && th.c2.b == 0) ? hex(0x1E293Bu) : th.c2;
    const RGB txt = hex(0xF8FAFCu), mut = hex(0xc4cedeU), dim = hex(0xA8B5C9u);
    const RGB ok = vice_city()?hex(0x72d5aeu):hex(0x3ef5b5u), err = hex(0xf1939eu), gold = hex(0xf0cd91u), green = hex(0x10554Bu);
    if(studio::custom()) fill_rect_a(0,0,kW,kH,studio::current().bg,139);
    if(g_theme || studio::custom()){
        for(int y=0;y<560;y+=8)
            fill_rect_a(0,y,kW,8,ac,(560-y)*(560-y)*37/(560*560));
    }


    if(vice_city()) {
        fill_rect_a(0,0,kW,kH,hex(0x060a18u),34);
        draw_card(56,14,1808,84,ac,ac2,true);
        fill_round_rect(410,25,614,68,34,hex(0x0d1529u),232);
        stroke_round_rect(410,25,614,68,34,1,txt,44);
    }
    if(g_icon_rgba) {
        draw_icon(57,18,16,ac);
        neon_rim(57,18,g_icon_sz,g_icon_sz,16,ac,ac2,184);
    } else wave_mark(68,59,ac,ac2);
    draw_ttf(150,34,"Party",44,txt,true);
    draw_ttf(150+measure_ttf("Party",44,true),34,"Link",44,ac,true);
    if(!vice_city()) fill_grad_h(56,102,1808,1,0,ac,ac2,118);
    for(int i=0;i<4;++i) {
        int x=420+i*150;
        auto name=kTabNames[g_lang][i];
        if(g_tab==i) {
            if(vice_city()) fill_grad_h(x,32,144,54,27,ac,ac2,245);
            else fill_grad_h(x,32,144,54,27,hex(0x0d4462u),hex(0x302367u),243);
            neon_rim(x,32,144,54,27,ac,ac2,vice_city()?175:255);

        }
        if(!g_show_cursor && g_header_focus==i) stroke_round_rect(x-3,29,150,60,30,2,txt,245);
        draw_ttf(x+(144-measure_ttf(name,25,true))/2,46,name,25,g_tab==i?(vice_city()?hex(0x171b2bu):txt):mut,true);
    }
    bool muted=g_live.muted || g_live.hw_muted;
    draw_btn_box(1140,41,128,36,muted?"Micro off":"Micrófono",muted?hex(0x591e30u):hex(0x1b2742u),dim,txt);
    draw_btn_box(1278,41,128,36,g_live.deafened?"Sin audio":"Audio",g_live.deafened?hex(0x591e30u):hex(0x1b2742u),dim,txt);
    if(!g_show_cursor && g_header_focus==4) stroke_round_rect(1136,37,136,44,10,2,txt,245);
    if(!g_show_cursor && g_header_focus==5) stroke_round_rect(1274,37,136,44,10,2,txt,245);
    auto user=g_live.daemon_ok && g_live.logged_in && g_live.online_id[0]?g_live.online_id:"Sin sesión";
    int name_w=measure_ttf(user,24,true); if(name_w>334)name_w=334;
    if(g_live.logged_in) {
        const int ax=1802-name_w;
        portrait(user,ax,39,40,g_live.account_id[0]?g_live.account_id:nullptr);
        fill_circle(ax+34,73,7,g_live.daemon_ok?ok:err,255);
    } else {
        fill_circle(1838-name_w,59,6,g_live.daemon_ok && g_live.logged_in?ok:err,255);
    }
    draw_ttf(1856-name_w,46,user,24,txt,true,334);
    const char *titles[]={"Centro social","Mensajes","Sala de voz","Preferencias"};
    draw_ttf(60,108,titles[g_tab],50,txt,true);
    if (!g_toast_msg[0] || mono_ms()>=g_toast_until) {
        auto state=!g_live.daemon_ok?"Sin servicio":g_pad_ok?voice_label():"Mando desconectado";
        int x=1856-measure_ttf(state,22,true);

        draw_ttf(x,124,state,22,mut,true);
    }

    if (!g_live.daemon_ok) {
        draw_card(56, 188, kW - 112, 772, err, ac2, true);
        draw_icon(94,288,16,ac);
#ifdef PLNK_EMBEDDED
        draw_ttf(180,304,"Iniciando PartyLink",36,txt,true);
        draw_ttf(112,384,"Conectando al servicio de la consola. Se reintentará automáticamente.",24,mut,false);
        if(plnk_service_error()){
            char reason[120];
            std::snprintf(reason,sizeof(reason),"Servicio integrado   ·   Error local %d",plnk_service_error());
            draw_ttf(112,438,reason,21,err,true);
        }
#else
        draw_ttf(180,304,"Esperando al servicio local",36,txt,true);
        draw_ttf(112,384,"Comprueba que PartyLink está activo. Volveremos a intentar la conexión automáticamente.",24,mut,false);
        draw_ttf(112,438,"partylink.elf   ·   127.0.0.1:8095",21,dim,true);
#endif
    } else if (g_tab == 0) {
        if(vice_city()) draw_card(56,188,886,200,ac,ac2,false);
        else {
            fill_grad_h(56,188,886,200,24,hex(0x073552u),hex(0x321865u),232);
            neon_rim(56,188,886,200,24,ac,ac2,196);
        }
        ribbon::ready=true;
        ribbon::render(mono_ms(),true);
        draw_ttf(88,201,"Grupos de voz",34,txt,true);
        draw_btn_box(88, 252, 120, 34, "Actualizar", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        if (current_session[0]) draw_btn_box(218, 252, 92, 34, "Salir", hex(0x45141Cu), err, txt);
        if (g_party_count == 0) draw_ttf(88, 314, !g_live.logged_in ? (g_live.can_refresh ? "Recuperando tu sesión de PSN…" : "Vincula tu cuenta para ver tus grupos.") : "No se han detectado llamadas. Puedes buscarlas desde Chats.", 17, dim, false);
        else for (int i = 0; i+first_party < g_party_count && i < 2; ++i) {
            int iy = 298 + i * 42;
            fill_round_rect(88, iy, 822, 36, 10, hex(0x182540u), 235); fill_circle(108, iy + 18, 5, ok, 255);
            draw_ttf(124, iy + 8, g_parties[i+first_party].name, 17, txt, true, 520);
            if(current_session[0] && !std::strcmp(current_session,g_parties[i+first_party].sid))
                draw_ttf(798,iy+7,"En curso",19,ok,true);
            else draw_btn_box(798, iy + 3, 102, 30, "Unirse", green, ok, txt);
        }

        // Card 2: Mis grupos
        draw_card(56, 408, 886, 552, ac, ac2, g_col == 0);
        draw_ttf(88,434,"Mis grupos",34,txt,true);
        char gc[64]; std::snprintf(gc,sizeof(gc),"%d de %d",g_vis_group_count,g_group_count);
        draw_ttf(910-measure_ttf(gc,21,true),443,gc,21,dim,true);
        if(!g_vis_group_count) draw_ttf(88,575,"No hay grupos visibles. Prueba a ver todos o crea uno.",22,mut,false);
        draw_btn_box(88, 498, 96, 32, "Actualizar", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(194, 498, 114, 32, g_show_hidden ? "Visibles" : "Ver todos", g_show_hidden ? ac : hex(0x1B2742u), g_show_hidden ? ac : hex(0xFFFFFFu), txt);
        draw_btn_box(318, 498, 146, 32, "+ Crear grupo", green, ok, txt);

        for (int i = 0; i < 3 && i + g_scroll_g < g_vis_group_count; ++i) {
            int idx = i + g_scroll_g; const GroupItem &gr = g_vis_groups[idx]; int iy = 548 + i * 132;
            bool sel = (!g_show_cursor && g_col == 0 && idx == g_sel);
            if(vice_city()) {
                fill_round_rect(88,iy,804,120,18,sel?hex(0x252a41u):hex(0x192338u),236);
                stroke_round_rect(88,iy,804,120,18,sel?2:1,sel?ac:txt,sel?200:22);
            } else fill_round_rect(88,iy,804,120,18,sel?hex(0x132e54u):hex(0x131f3du),226);
            if(sel) neon_rim(88,iy,804,120,18,ac,ac2,vice_city()?68:235);
            int active_pi = find_active_party_for(gr);
            portrait(gr.last_sender[0]?gr.last_sender:gr.name,108,iy+18,40);
            draw_ttf(164,iy+10,gr.name,25,txt,true,active_pi>=0?460:570);
            if(active_pi>=0) {
                const auto &ap = g_parties[active_pi];
                char badge[40]; std::snprintf(badge,sizeof(badge),"VOZ ACTIVA · %d",ap.member_count);
                draw_pill(646,iy+8,228,30,badge,ok,txt,true);
                int avx = 164;
                int show_av = ap.member_count < 4 ? ap.member_count : 4;
                for (int mi = 0; mi < show_av; ++mi) {
                    portrait(ap.member_names[mi], avx, iy + 40, 28);
                    fill_circle(avx + 24, iy + 64, 5, ok, 255);
                    avx += 22;
                }
                if (ap.member_count > 4) {
                    char more[16]; std::snprintf(more, sizeof(more), "+%d", ap.member_count - 4);
                    fill_circle(avx + 14, iy + 54, 14, hex(0x1B2742u), 255);
                    draw_ttf(avx + 6, iy + 45, more, 13, txt, true);
                    avx += 32;
                }
                char mline[200];
                std::size_t pos=0;
                for(int mi=0;mi<ap.member_count && pos+6<sizeof(mline);++mi)
                    pos+=static_cast<std::size_t>(std::snprintf(mline+pos,sizeof(mline)-pos,"%s%s",mi?", ":"",ap.member_names[mi]));
                draw_ttf(avx + 14, iy + 44, mline, 19, ok, true, 870 - (avx + 14));
            } else {
                draw_ttf(786,iy+15,gr.last_time,18,dim,false,95);
                char snippet[270];
                if(gr.last_sender[0]) std::snprintf(snippet,sizeof(snippet),"%s   ·   %s",gr.last_sender,gr.last_is_img?"Foto":gr.last_text);
                else std::snprintf(snippet,sizeof(snippet),"%s",gr.members_preview);
                if(gr.last_is_img) draw_img_icon(164,iy+47,mut);
                draw_ttf(gr.last_is_img?192:164,iy+43,snippet,20,mut,false,666);
            }
            const bool is_active = (active_pi >= 0);
            const bool in_this = (is_active && current_session[0] && !std::strcmp(current_session, g_parties[active_pi].sid));
            draw_star_btn(108, iy + 84, 40, 28, gr.fav != 0, gold, mut);
            draw_btn_box(158, iy + 84, 76, 28, "Chat", hex(0x1B2742u), hex(0xFFFFFFu), txt);
            draw_btn_box(244, iy + 84, 88, 28, gr.hidden ? "Mostrar" : "Ocultar", hex(0x1B2742u), hex(0xFFFFFFu), txt);
            // Iniciar: bright green when group has NO active party; dimmed/disabled when already active
            draw_btn_box(342, iy + 84, 88, 28, "Iniciar",
                         is_active ? hex(0x121928u) : green,
                         is_active ? hex(0x2B364Du) : ok,
                         is_active ? hex(0x5B6982u) : txt);
            // Unirse: distinct bright cyan/blue when active; dimmed/disabled when NO active party
            draw_btn_box(440, iy + 84, in_this ? 116 : 88, 28,
                         in_this ? "En el grupo" : "Unirse",
                         is_active ? hex(0x0E4A6Bu) : hex(0x121928u),
                         is_active ? hex(0x38BDF8u) : hex(0x2B364Du),
                         is_active ? txt : hex(0x5B6982u));
            if(sel && g_row_action>0) {
                if(g_row_action==1) stroke_round_rect(104,iy+80,48,36,8,2,txt,245);
                if(g_row_action==2) stroke_round_rect(154,iy+80,84,36,8,2,txt,245);
                if(g_row_action==3) stroke_round_rect(240,iy+80,96,36,8,2,txt,245);
                if(g_row_action==4) stroke_round_rect(338,iy+80,96,36,8,2,is_active?dim:txt,245);
                if(g_row_action==5) stroke_round_rect(436,iy+80,(in_this?124:96),36,8,2,is_active?txt:dim,245);
            }
        }
        draw_scrollbar(914, 548, 384, g_vis_group_count, 3, g_scroll_g, ac);

#ifdef PLNK_EMBEDDED
        if(!g_live.logged_in && !g_live.can_refresh) {
            draw_card(966,188,898,772,ac,ac2,false);
            draw_ttf(1000,224,"Cuenta PSN",34,txt,true);
            if(draw_mobile_qr(1512,307,7)) {
                draw_ttf(1000,321,"Vincula tu cuenta",33,txt,true);
                draw_ttf(1000,380,"1. Escanea el QR con la cámara del móvil.",21,mut,false);
                draw_ttf(1000,421,"2. Sigue los pasos para obtener tu NPSSO.",21,mut,false);
                draw_ttf(1000,462,plnk_mobile_is_secure()?
                    "3. Pégalo y pulsa Vincular PS5 desde el móvil.":
                    "3. Introdúcelo en Ajustes de PartyLink.",21,mut,false);
                draw_ttf(1000,530,"Conecta el móvil y la PS5 a la misma red.",18,dim,false);
                char address[64];
                plnk_mobile_url(address,sizeof(address));
                draw_ttf(1000,565,address,17,ac,true);
            } else {
                const bool failed=plnk_mobile_status()<0;
                draw_ttf(1000,321,failed?"El panel móvil no está disponible":"Preparando el panel móvil…",26,txt,true);
                draw_ttf(1000,375,"También puedes vincular desde Ajustes.",20,mut,false);
            }
        } else
#endif
        {
        // Right column: Amigos PSN
        draw_card(966, 188, 898, 772, ac, ac2, g_col == 1);
        draw_ttf(1000,199,"Amigos",34,txt,true);
        char fc[64]; std::snprintf(fc,sizeof(fc),"%d en línea de %d",g_online_count,g_friend_count);
        draw_ttf(1830-measure_ttf(fc,21,true),209,fc,21,mut,true);
        if(!g_vis_friend_count) draw_ttf(1000,333,g_only_online?"No hay amigos conectados":"No hay amigos visibles",22,mut,false);
        draw_btn_box(1000, 244, 126, 30, "En línea", g_only_online ? ac : hex(0x1B2742u), g_only_online ? ac : hex(0xFFFFFFu), txt);
        draw_btn_box(1136, 244, 114, 30, "+ Añadir", green, ok, txt);
        draw_btn_box(1736, 244, 94, 30, "Actualizar", hex(0x1B2742u), hex(0xFFFFFFu), txt);

        for(int n=0;n<8 && n+g_scroll_f<g_vis_friend_count;++n) {
            int idx=n+g_scroll_f,y=290+81*n;
            const auto &f=g_vis_friends[idx];
            bool sel=!g_show_cursor && g_col==1 && idx==g_sel;
            if(vice_city()) {
                fill_round_rect(992,y,834,78,18,f.online?hex(0x16213au):hex(0x111a2eu),235);
                stroke_round_rect(992,y,834,78,18,sel?2:1,sel?ac:txt,sel?200:16);
            } else if(sel) {
                fill_grad_h(992,y,834,78,18,hex(0x103554u),hex(0x251d50u),230);
                neon_rim(992,y,834,78,18,ac,ac2,212);
            }
            else if(n) fill_rect_a(1086,y,718,1,dim,35);
            portrait(f.name,1004,y+7,64,f.id);
            fill_circle(1059,y+61,10,hex(0x101a31u),255);
            fill_circle(1059,y+61,7,f.online?ok:dim,255);
            draw_ttf(1088,y+10,f.name,25,txt,true,494);
            draw_ttf(1088,y+41,f.online?(f.game[0]?f.game:"En línea"):"Desconectado",20,f.online?mut:dim,false,494);
            draw_star_btn(1600,y+23,38,32,f.fav!=0,gold,dim);
            draw_btn_box(1646,y+23,72,32,"Chat",hex(0x1B2742u),dim,txt);
            draw_btn_box(1726,y+23,80,32,"Invitar",hex(0x1B2742u),dim,txt);
            if(sel && g_row_action>0) {
                if(g_row_action==1) stroke_round_rect(1596,y+19,46,40,8,2,txt,245);
                if(g_row_action==2) stroke_round_rect(1642,y+19,80,40,8,2,txt,245);
                if(g_row_action==3) stroke_round_rect(1722,y+19,88,40,8,2,txt,245);
            }
        }
        draw_scrollbar(1836, 286, 646, g_vis_friend_count, 8, g_scroll_f, ac);
        }
    } else if (g_tab == 1) {
        draw_card(56, 188, 560, 772, ac, ac2, g_col == 0);
        char ch[64]; std::snprintf(ch, sizeof(ch), "Conversaciones (%d / %d)", g_vis_group_count, g_group_count); draw_ttf(88, 212, ch, 21, txt, true);
        draw_btn_box(88, 246, 126, 30, "Visibles", !g_show_hidden ? ac : hex(0x1B2742u), !g_show_hidden ? ac : hex(0xFFFFFFu), txt);
        draw_btn_box(224, 246, 126, 30, "Ver todos", g_show_hidden ? ac : hex(0x1B2742u), g_show_hidden ? ac : hex(0xFFFFFFu), txt);
        for (int i = 0; i < 10 && i + g_scroll_c < g_vis_group_count; ++i) {
            int idx = i + g_scroll_c; int iy = 290 + i * 62; bool sel = (idx == g_cur_chat);
            auto &group=g_vis_groups[idx];
            if(vice_city()) {
                fill_round_rect(80,iy,492,52,16,sel?hex(0x1e3058u):hex(0x141f36u),235);
                stroke_round_rect(80,iy,492,52,16,sel?2:1,sel?ac:group.fav?gold:txt,sel?225:group.fav?155:42);
            } else if(sel) {
                fill_grad_h(80,iy,492,52,16,hex(0x0f3a5du),hex(0x282056u),245);
                neon_rim(80,iy,492,52,16,ac,ac2,210);
            }
            portrait(group.last_sender[0]?group.last_sender:group.name,92,iy+6,40);
            const bool c_active = (find_active_party_for(group) >= 0);
            if (c_active) fill_circle(127, iy + 39, 6, ok, 255);
            draw_ttf(148,iy+13,group.name,23,c_active?ok:vice_city() && group.fav?gold:sel?txt:mut,true,360);
            draw_star_btn(522,iy+10,38,32,group.fav!=0,gold,dim);
        }
        draw_scrollbar(588, 290, 620, g_vis_group_count, 10, g_scroll_c, ac);

        draw_card(640, 188, 1224, 772, ac, ac2, false);
        draw_ttf(674, 214, (g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) ? g_vis_groups[g_cur_chat].name : "Mensajes PSN", 27, txt, true, 780);
        if(g_cur_chat>=0 && g_cur_chat<g_vis_group_count)
            draw_ttf(674,248,g_vis_groups[g_cur_chat].members_preview,19,dim,false,780);
        fill_rect_a(674,283,1156,1,mut,44);
        if(g_vis_group_count>0 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
            const int c_api = find_active_party_for(g_vis_groups[g_cur_chat]);
            const bool c_active = (c_api >= 0);
            const bool c_in_this = (c_active && current_session[0] && !std::strcmp(current_session, g_parties[c_api].sid));
            draw_btn_box(1508, 212, 146, 38, "Iniciar",
                         c_active ? hex(0x121928u) : green,
                         c_active ? hex(0x2B364Du) : ok,
                         c_active ? hex(0x5B6982u) : txt);
            draw_btn_box(1666, 212, 164, 38,
                         c_in_this ? "En el grupo" : c_active ? "Unirse" : "Buscar llamada",
                         c_active ? hex(0x0E4A6Bu) : hex(0x1B2742u),
                         c_active ? hex(0x38BDF8u) : dim,
                         txt);
        }
        if (g_msg_count == 0) draw_ttf(674, 316, chat_failed ? "Error de carga. Vuelve a seleccionar el chat." : g_vis_group_count ? "Sin mensajes disponibles" : "Selecciona un chat", 19, mut, false);
        else {
            int bottom=864+static_cast<int>(g_chat_scroll_px),shown=0;
            int total_h=0;
            g_clip_top=296; g_clip_bot=872;
            for(int idx=0;idx<g_msg_count && shown<24;++idx) {
                auto &m=g_msgs[idx];
                auto *t=(m.is_img || m.video || m.is_yt)?find_thumb(m.res_id):nullptr;
                bool image=t && t->ok && t->rgba;
                bool own=g_live.online_id[0] && !std::strcmp(m.sender,g_live.online_id);
                if (m.is_yt) {
                    const YtMeta *ym = find_yt_meta(m.yt_id);
                    const int tw = image ? t->w : 280;
                    const int th = image ? t->h : 158;
                    const int w = tw < 340 ? 340 : tw + 24;
                    const int h = th + 76;
                    const int y = bottom - h, x = own ? 1810 - w : 734;
                    if (bottom >= 296 && y <= 872) {
                        if (!own) portrait(m.sender, 674, y - 24, 40);
                        char label[96]; std::snprintf(label, sizeof(label), "%s    ·    %s", own ? "Tú" : m.sender, m.time_str);
                        draw_ttf(own ? 1810 - measure_ttf(label, 19, true) : x, y - 28, label, 19, own ? ac : mut, true, 650);
                        fill_round_rect(x, y, w, h, 16, hex(0x101B32u), 248);
                        stroke_round_rect(x, y, w, h, 16, 1, own ? ac2 : hex(0xDC2626u), 160);
                        const int ix = x + (w - tw) / 2;
                        if (image) {
                            draw_rgba_rounded(ix, y + 10, tw, th, 10, t->rgba, hex(0xDC2626u));
                        } else {
                            fill_round_rect(ix, y + 10, tw, th, 10, hex(0x0B1324u), 240);
                            draw_ttf(ix + 24, y + th / 2, "Cargando miniatura...", 17, dim, false, tw - 48);
                        }
                        fill_round_rect(ix + 8, y + 18, 92, 22, 11, hex(0xDC2626u), 235);
                        draw_ttf(ix + 18, y + 21, "YouTube", 14, hex(0xFFFFFFu), true);
                        const char *yt_title = (ym && ym->title[0]) ? ym->title : "Enlace de YouTube";
                        const char *yt_sub = (ym && ym->author[0]) ? ym->author : "youtube.com";
                        draw_ttf(x + 14, y + th + 18, yt_title, 19, txt, true, w - 28);
                        draw_ttf(x + 14, y + th + 45, yt_sub, 16, dim, false, w - 28);
                        ++shown;
                    }
                    int step_h = h + 38;
                    bottom -= step_h;
                    total_h += step_h;
                    continue;
                }
                char error_label[110]{};
                if(m.is_img && t && !image) std::snprintf(error_label,sizeof(error_label),"%s   ·   Pulsa para reintentar",t->err);
                const char *body=m.is_img?(t?error_label:"Cargando foto…"):m.body;
                int lines=1;
                char wrapped[4][184]{};
                int lineWidth=0,width=0,len=0;
                for(const char *p=body;*p && !image;) {
                    const char *start=p;
                    int cp=utf8_next(p); if(!cp || p<=start) break;
                    auto *glyph=get_glyph(cp,23,0);
                    int adv=glyph?glyph->adv:0;
                    if(cp=='\n' || lineWidth+adv>840) {
                        if(lines==4) break;
                        ++lines; lineWidth=0; len=0;
                        if(cp=='\n') continue;
                    }
                    if(len+(p-start)>=183) break;
                    while(start<p) wrapped[lines-1][len++]=*start++;
                    lineWidth+=adv; if(lineWidth>width) width=lineWidth;
                }
                int h=image?t->h:24+lines*27+(m.video?27:0);
                int w=image?t->w:width+40;
                if(m.video && !image && w<460)w=460;
                int y=bottom-h,x=own?1810-w:734;
                if(bottom>=296 && y<=872) {
                    if(!own) portrait(m.sender,674,y-24,40);
                    char label[96]; std::snprintf(label,sizeof(label),"%s    ·    %s",own?"Tú":m.sender,m.time_str);
                    draw_ttf(own?1810-measure_ttf(label,19,true):x,y-28,label,19,own?ac:mut,true,650);
                    if((m.is_img || m.video) && photo_count<12) photos[photo_count++]={y<296?296:y,bottom>872?872:bottom,idx,x,x+w};
                    if(image) {
                        int r=(w<32 || h<32)?0:14;
                        draw_rgba_rounded(x,y,w,h,r,t->rgba,ac);
                        if (m.video) {
                            // Centered translucent Play button overlay on video thumbnail
                            int cx = x + w / 2, cy = y + h / 2;
                            fill_circle(cx, cy, 29, hex(0x070B19u), 205);
                            fill_circle(cx, cy, 26, ac, 85);
                            // Crisp white Play triangle pointing right
                            for (int dy = -12; dy <= 12; ++dy) {
                                int span = ((12 - (dy < 0 ? -dy : dy)) * 18) / 12;
                                if (span > 0) fill_rect_a(cx - 6, cy + dy, span, 1, hex(0xFFFFFFu), 255);
                            }
                            fill_round_rect(x + 8, y + h - 30, 128, 22, 11, hex(0x070B19u), 215);
                            draw_ttf(x + 18, y + h - 27, "Clip de vídeo", 14, hex(0xFFFFFFu), true);
                        }
                    } else {
                        if(own && vice_city()) fill_grad_h(x,y,w,h,18,hex(0x541747u),hex(0x352343u),250);
                        else if(own) fill_grad_h(x,y,w,h,18,hex(0x16416fu),hex(0x442581u),250);
                        else fill_round_rect(x,y,w,h,18,hex(0x132442u),245);
                        stroke_round_rect(x,y,w,h,18,1,own?ac2:ac,own?210:80);
                        for(int l=0;l<lines;++l) draw_ttf(x+20,y+11+l*27,wrapped[l],23,txt,false,w-34);
                        if(m.video) draw_ttf(x+20,bottom-34,"▶   Pulsa X para reproducir vídeo",19,ac,true,w-34);
                    }
                    ++shown;
                }
                int step_h=h+38;
                bottom-=step_h;
                total_h+=step_h;
            }
            g_clip_top=0; g_clip_bot=kH;
            int max_px=total_h>568?total_h-568:0;
            if(g_chat_scroll_px>static_cast<float>(max_px)) g_chat_scroll_px=static_cast<float>(max_px);
            if(g_chat_scroll_px<0.0f) g_chat_scroll_px=0.0f;
            int sb_off=max_px>0?(max_px-static_cast<int>(g_chat_scroll_px)):0;
            draw_scrollbar(1830,300,568,total_h>568?total_h:568,568,sb_off,ac);
        }
        // Bottom message input bar
        if(g_vis_group_count>0 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
            fill_rect_a(674,878,1156,1,mut,44);
            const bool bar_hover = g_show_cursor && g_mx >= 674 && g_mx <= 1830 && g_my >= 888 && g_my <= 944;
            fill_round_rect(674,890,1156,50,24,hex(0x0B1326u),245);
            stroke_round_rect(674,890,1156,50,24,bar_hover?2:1,bar_hover?ac:dim,bar_hover?235:115);
            draw_ttf(702,904,"Escribe un mensaje...",20,bar_hover?mut:dim,false,960);
            draw_ps_btn(1800,915,'X');
        }
    } else if (g_tab == 2) {
        draw_card(56, 188, kW - 112, 772, ac, ac2, true);
        draw_ttf(88, 224, current_session[0] ? "Chat de voz  ·  En grupo" : "Chat de voz", 30, txt, true);
        auto *stream=selected_stream();
        int cur_streams = 0;
        for (int pi = 0; pi < g_party_count; ++pi)
            if (current_session[0] && !std::strcmp(g_parties[pi].sid, current_session)) { cur_streams = g_parties[pi].count; break; }
        if (current_session[0]) draw_btn_box(796,216,188,44,"Salir del grupo",hex(0x45141Cu),err,txt);
        draw_btn_box(1000,216,160,44,"Actualizar",hex(0x1B2742u),dim,txt);
        draw_btn_box(1176,216,180,44,"Siguiente",
                     cur_streams > 1 ? hex(0x1B2742u) : hex(0x121928u),
                     cur_streams > 1 ? dim : hex(0x2B364Du),
                     cur_streams > 1 ? txt : hex(0x5B6982u));
        char watch[112];
        if (stream) std::snprintf(watch,sizeof(watch),"%s comparte · Pulsa para ver",stream->name);
        else std::snprintf(watch,sizeof(watch),"Nadie comparte pantalla");
        draw_btn_box(1372,216,460,44,watch,
                     stream ? green : hex(0x121928u),
                     stream ? ok : hex(0x2B364Du),
                     stream ? txt : hex(0x5B6982u));
        if(!g_show_cursor && g_header_focus<0) {
            if(g_gfocus==4) stroke_round_rect(996,212,168,52,10,2,txt,245);
            if(g_gfocus==5) stroke_round_rect(1172,212,188,52,10,2,txt,245);
            if(g_gfocus==6) stroke_round_rect(1368,212,468,52,10,2,txt,245);
            if(g_gfocus==9 && current_session[0]) stroke_round_rect(792,212,196,52,10,2,err,245);
        }
        const char *ms = g_live.voice_state==3 && g_live.audio_mode!=2 ? "Sin audio de grupo" : g_live.audio_mode == 0 ? "En espera" : g_live.audio_mode == 1 ? "Eco local" : "Puente PSN";
        const char *os = audio_output_name(selected_audio_output());
        const bool no_rx_warn = g_live.voice_state == 3 && !g_live.rx_decoded &&
            (!g_live.can_receive_voice || g_live.rx_rtp || g_live.tx_pkts + g_live.tx_errors >= 400);
        const char *vs = g_live.voice_state==3 ? "Desconectar" : current_session[0] ? "Reconectar" : "Buscar grupo";
        struct M { const char *l; const char *v; RGB c; };
        const M m4[4] = {{"Modo de audio", ms, ac}, {"Salida de voz", os, txt},
                         {"Micrófono", (g_live.muted || g_live.hw_muted) ? "Silenciado" : !g_live.in_rate ? "En espera" : "Activo", (g_live.muted || g_live.hw_muted) ? err : ok},
                         {voice_label(), vs, (g_live.voice_state == 3 && !no_rx_warn) ? ok : (g_live.voice_state == 4 || no_rx_warn) ? err : mut}};
        for (int i = 0; i < 4; ++i) {
            int x = 88 + i * 444; bool foc = (!g_show_cursor && g_gfocus == i);
            fill_round_rect(x, 292, 420, 120, 16, foc ? hex(0x213256u) : hex(0x141F36u), 235);
            if(vice_city()) {
                stroke_round_rect(x,292,420,120,16,foc?2:1,txt,foc?235:46);
                fill_grad_h(x+20,292,380,2,1,ac,ac2,220);
            } else neon_rim(x,292,420,120,16,ac,ac2,foc?255:72);
            draw_ttf(x + 28, 316, m4[i].l, 16, dim, false); draw_ttf(x + 28, 350, m4[i].v, 26, m4[i].c, true);
        }
        char info[128]; std::snprintf(info,sizeof(info),"Voz %d%%  ·  Micro %d%%",g_live.volume_pct,g_live.mic_gain_pct);
        draw_ttf(92,440,info,22,txt,true);
        const char *call_line = "El nivel del micrófono es local. No estás en una llamada.";
        RGB call_col = dim;
        if (g_live.voice_state == 4) { call_line = g_voice_err[0] ? g_voice_err : "Error de conexión de voz (STUN/DTLS)"; call_col = err; }
        else if (current_session[0] && g_live.voice_state == 0 && (g_voice_err[0] || g_live.psn_diag[0])) {
            call_line = g_voice_err[0] ? g_voice_err : g_live.psn_diag; call_col = err;
        }
        else if (g_live.voice_state == 1) { call_line = "Conectando con el servidor de voz…"; call_col = ac; }
        else if (g_live.voice_state == 2) { call_line = "Estableciendo el canal de audio…"; call_col = ac; }
        else if (g_live.voice_state == 3 && g_live.tx_errors && !g_live.tx_pkts) {
            call_line = "Error al enviar voz desde la consola."; call_col = err;
        }
        else if (g_live.voice_state == 3 && !g_live.can_receive_voice) {
            call_line = "La sesión aún no ofrece una pista de voz entrante."; call_col = err;
        } else if (no_rx_warn) {
            call_line = g_live.rx_rtp ? "Llegan paquetes, pero no se ha decodificado voz." : "No llegan paquetes de voz.";
            call_col = err;
        }
        else if (g_live.voice_state == 3 && g_live.audio_mode == 2) { call_line = (g_live.rx_decoded > 0) ? "Audio entrante decodificado" : "Conectando pista de voz..."; call_col = (g_live.rx_decoded > 0) ? ok : ac; }
        else if (g_live.voice_state == 3) { call_line = "Reconecta la voz para activar el audio del grupo"; call_col = ac; }
        draw_ttf(416,442,call_line,18,call_col,no_rx_warn || g_live.voice_state==4,956);
        draw_btn_box(1396, 434, 104, 36, "Micro -", hex(0x1B2742u), ac, txt);
        draw_btn_box(1510, 434, 104, 36, "Micro +", hex(0x1B2742u), ac, txt);
        draw_btn_box(1636, 434, 90, 36, "Vol -", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(1736, 434, 96, 36, "Vol +", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        if(!g_show_cursor && g_header_focus<0) {
            if(g_gfocus==10) stroke_round_rect(1392,430,112,44,10,2,txt,245);
            if(g_gfocus==11) stroke_round_rect(1506,430,112,44,10,2,txt,245);
            if(g_gfocus==7) stroke_round_rect(1632,430,98,44,10,2,txt,245);
            if(g_gfocus==8) stroke_round_rect(1732,430,104,44,10,2,txt,245);
        }
        render_spectrum_only();
        draw_ttf(744,535,"Participantes",25,txt,true);
        const PartyItem *cur_party = nullptr;
        if (current_session[0]) {
            for (int pi = 0; pi < g_party_count; ++pi)
                if (!std::strcmp(g_parties[pi].sid, current_session)) { cur_party = &g_parties[pi]; break; }
        }
        if (g_joining_party && g_live.voice_state != 3) {
            const int dots = static_cast<int>((mono_ms() / 350ULL) % 4ULL);
            char jmsg[64];
            std::snprintf(jmsg, sizeof(jmsg), "Uniéndote al grupo%.*s", dots, "...");
            fill_round_rect(744, 586, 1088, 136, 18, hex(0x13223Cu), 245);
            stroke_round_rect(744, 586, 1088, 136, 18, 2, ac, 210);
            draw_ttf(784, 616, jmsg, 28, txt, true, 1000);
            draw_ttf(784, 662, "Estableciendo conexión de voz segura con el grupo...", 18, dim, false, 1000);
        } else if (current_session[0]) {
            struct RoomMember {
                char name[48];
                char aid[40];
                bool is_me;
                int peer_idx; /* index into g_peers[], or -1 */
            };
            RoomMember rlist[17]{};
            int mtotal = 0;
            if (g_live.online_id[0]) {
                std::snprintf(rlist[mtotal].name, 48, "%s", g_live.online_id);
                std::snprintf(rlist[mtotal].aid, 40, "%s", g_live.account_id);
                rlist[mtotal].is_me = true;
                rlist[mtotal].peer_idx = -1;
                mtotal++;
            }
            int remote_seen = 0;
            if (cur_party) {
                for (int mi = 0; mi < cur_party->member_count && mtotal < 17; ++mi) {
                    if (g_live.online_id[0] && !std::strcmp(cur_party->member_names[mi], g_live.online_id)) continue;
                    std::snprintf(rlist[mtotal].name, 48, "%s", cur_party->member_names[mi]);
                    std::snprintf(rlist[mtotal].aid, 40, "%s", cur_party->member_ids[mi]);
                    rlist[mtotal].is_me = false;
                    rlist[mtotal].peer_idx = (remote_seen < g_peer_count) ? remote_seen : -1;
                    remote_seen++;
                    mtotal++;
                }
            }
            /* If an active audio stream arrived before party member list refreshed, show it cleanly in the grid */
            while (remote_seen < g_peer_count && mtotal < 17) {
                std::snprintf(rlist[mtotal].name, 48, "Participante %d", remote_seen + 1);
                rlist[mtotal].aid[0] = '\0';
                rlist[mtotal].is_me = false;
                rlist[mtotal].peer_idx = remote_seen;
                remote_seen++;
                mtotal++;
            }
            char mhdr[48]; std::snprintf(mhdr,sizeof(mhdr),"En la sala (%d)",mtotal);
            draw_ttf(920,538,mhdr,19,ok,true);
            const int cols = 2, max_rows = 2, vis = max_rows * cols;
            if (g_scroll_p > mtotal - vis) g_scroll_p = mtotal > vis ? mtotal - vis : 0;
            if (g_scroll_p < 0) g_scroll_p = 0;
            for (int k = 0; k < vis && k + g_scroll_p < mtotal; ++k) {
                const int mi = k + g_scroll_p;
                const auto &rm = rlist[mi];
                const int x = 744 + (k % cols) * 548;
                const int y = 576 + (k / cols) * 124;
                const int cw = 528, ch = 112;
                const bool has_peer = (rm.peer_idx >= 0 && rm.peer_idx < g_peer_count);
                const bool self_speaking = rm.is_me && !g_live.muted && (g_live.mic_peak > 450);
                const bool peer_speaking = has_peer && !g_peers[rm.peer_idx].muted && g_peers[rm.peer_idx].speaking;
                const bool speaking = self_speaking || peer_speaking;
                const bool muted_card = rm.is_me ? (g_live.muted != 0) : (has_peer && g_peers[rm.peer_idx].muted != 0);

                RGB card_bg = speaking ? hex(0x163834u) : hex(0x162440u);
                fill_round_rect(x, y, cw, ch, 16, card_bg, 245);
                if (speaking) {
                    stroke_round_rect(x - 2, y - 2, cw + 4, ch + 4, 18, 2, ok, 120);
                    stroke_round_rect(x, y, cw, ch, 16, 3, ok, 255);
                } else {
                    stroke_round_rect(x, y, cw, ch, 16, 1, muted_card ? err : (rm.is_me ? ac : dim), muted_card ? 175 : (rm.is_me ? 150 : 95));
                }
                portrait(rm.name, x + 12, y + 10, 44, rm.aid[0] ? rm.aid : nullptr);
                draw_ttf(x + 68, y + 12, rm.is_me ? "Tú" : rm.name, 22, txt, true, 290);
                if (rm.is_me && rm.name[0]) draw_ttf(x + 114, y + 16, rm.name, 16, dim, false, 230);

                const char *badge_txt = muted_card ? "Silenciado" : speaking ? "Hablando" : (rm.is_me ? "Micrófono" : (has_peer ? "En voz" : "En sala"));
                RGB badge_col = muted_card ? err : speaking ? ok : (has_peer || rm.is_me ? ac : dim);
                int bw = measure_ttf(badge_txt, 14, true) + 28;
                fill_round_rect(x + cw - bw - 14, y + 14, bw, 28, 14, speaking ? hex(0x0E3A2Bu) : hex(0x111C34u), 240);
                stroke_round_rect(x + cw - bw - 14, y + 14, bw, 28, 14, 1, badge_col, speaking ? 235 : 130);
                fill_circle(x + cw - bw - 2, y + 28, 4, badge_col, 255);
                draw_ttf(x + cw - bw + 8, y + 19, badge_txt, 14, speaking ? ok : txt, true);

                if (rm.is_me) {
                    char mlbl[32]; std::snprintf(mlbl, sizeof(mlbl), "Micro: %d%%", g_live.mic_gain_pct);
                    draw_ttf(x + 16, y + 70, mlbl, 19, txt, true, 144);
                    draw_btn_box(x + 166, y + 62, 54, 38, "-", hex(0x233555u), ac, txt);
                    draw_btn_box(x + 228, y + 62, 54, 38, "+", hex(0x233555u), ac, txt);
                    const bool m_off = (g_live.muted || g_live.hw_muted);
                    draw_btn_box(x + 292, y + 62, 220, 38, m_off ? "Activar micro" : "Silenciar micro",
                                 m_off ? green : hex(0x233555u), m_off ? ok : dim, txt);
                } else if (has_peer) {
                    const auto &peer = g_peers[rm.peer_idx];
                    char vlbl[32]; std::snprintf(vlbl, sizeof(vlbl), "Vol: %d%%", peer.vol_pct);
                    draw_ttf(x + 16, y + 70, vlbl, 19, txt, true, 140);
                    draw_btn_box(x + 166, y + 62, 54, 38, "-", hex(0x233555u), dim, txt);
                    draw_btn_box(x + 228, y + 62, 54, 38, "+", hex(0x233555u), dim, txt);
                    draw_btn_box(x + 292, y + 62, 220, 38, peer.muted ? "Activar" : "Silenciar",
                                 peer.muted ? green : hex(0x233555u), peer.muted ? ok : dim, txt);
                    if (!g_show_cursor && g_header_focus < 0 && g_gfocus >= 20) {
                        int gi = g_gfocus - 20;
                        if (gi / 3 == rm.peer_idx) {
                            int a = gi % 3;
                            if (a == 0) stroke_round_rect(x + 162, y + 58, 62, 46, 10, 2, txt, 245);
                            if (a == 1) stroke_round_rect(x + 224, y + 58, 62, 46, 10, 2, txt, 245);
                            if (a == 2) stroke_round_rect(x + 288, y + 58, 228, 46, 10, 2, txt, 245);
                        }
                    }
                } else {
                    draw_ttf(x + 16, y + 72, "Esperando pista de audio...", 16, dim, false, cw - 32);
                }
            }
            if (mtotal > vis)
                draw_scrollbar(1842, 576, 236, mtotal, vis, g_scroll_p, ac);
        } else {
            draw_ttf(744, 622, "Aún no estás en ninguna llamada", 21, mut, true, 1080);
            draw_ttf(744, 668, "Entra en un grupo desde Social o Chats para ver y controlar a los participantes aquí.", 18, dim, false, 1060);
        }
        if (g_voice_err[0]) {
            draw_ttf(744, 882, g_voice_err, 15, err, false, 1090);
        }
        if (current_session[0]) {
            draw_ttf(744, 908, "Aviso: al salir de la app sin pulsar «Salir del grupo», seguirás dentro de la llamada.", 16, gold, true, 1090);
        }
        draw_ps_btn(108,912,'S'); draw_ttf(138,899,"Silenciar micro",21,txt,true);
        draw_ps_btn(386,912,'T'); draw_ttf(416,899,"Silenciar grupo",21,txt,true);
    } else {
        // AJUSTES COMPLETO (1:1 con web)
        draw_card(56, 188, kW - 112, 340, ac, ac2, false);
        draw_ttf(88, 214, "Tema de color", 23, txt, true);
        if(studio::book.active) draw_ttf(313,216,studio::theme().name,21,ac,true,540);
        draw_btn_box(1564,205,272,46,"Mis temas",hex(0x243049),ac,txt);
        draw_ps_btn(1631,228,'T');
        for (int i = 0; i < 8; ++i) {
            int x = 88 + (i % 4) * 438, y = 266 + (i / 4) * 116;
            bool foc = (!g_show_cursor && i == g_sel), act = (i == g_theme && !studio::custom());
            fill_round_rect(x, y, 412, 92, 16, foc ? hex(0x213256u) : hex(0x141F36u), 235);
            if(foc || act) neon_rim(x,y,412,92,16,foc?txt:ac,ac2,foc?250:158);
            else stroke_round_rect(x,y,412,92,16,1,dim,64);
            auto &theme=kThemes[i];
            fill_grad_h(x+282,y+31,100,30,15,theme.c1,theme.c2,230);
            stroke_round_rect(x+282,y+31,100,30,15,1,txt,55);
            draw_ttf(x+26,y+32,theme.name,23,txt,true);
            if(act) fill_circle(x+246,y+46,7,txt,255);
        }

        // Bottom left: Idioma + Notificaciones + Audio/Micrófono
        draw_card(56, 548, 886, 412, ac, ac2, false);
        draw_ttf(88, 568, "Idioma de las pestañas", 20, txt, true);
        for (int i = 0; i < kNumLangs; ++i) {
            int lx = 88 + i * 102;
            draw_btn_box(lx, 602, 90, 36, kLangCodes[i], g_lang == i ? ac : hex(0x1B2742u), g_lang == i ? ac : hex(0xFFFFFFu), txt);
        }
        draw_ttf(88, 652, "Notificaciones", 20, txt, true);
        draw_btn_box(88, 684, 240, 38, g_notifs_enabled ? "Avisos: Activados" : "Avisos: Desactivados",
                     g_notifs_enabled ? green : hex(0x45141Cu), g_notifs_enabled ? ok : err, txt);
        draw_btn_box(340, 684, 240, 38, g_notif_sfx ? "Sonido aviso: Sí" : "Sonido aviso: No",
                     g_notif_sfx ? green : hex(0x45141Cu), g_notif_sfx ? ok : err, txt);
        char durl[48]; std::snprintf(durl, sizeof(durl), "Duración aviso: %ds", g_notif_sec);
        draw_btn_box(592, 684, 240, 38, durl, hex(0x1B2742u), ac, txt);

        draw_ttf(88, 736, "Sonidos y micrófono", 20, txt, true);
        draw_btn_box(88, 768, 210, 40, g_sfx_enabled ? "Sonido: Activado" : "Sonido: Silenciado", g_sfx_enabled ? green : hex(0x45141Cu), g_sfx_enabled ? ok : err, txt);
        draw_btn_box(310, 768, 166, 40, "Probar sonido", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(488, 768, 212, 40, g_music_enabled ? "Música: Activada" : "Música: Silenciada",
                     g_music_enabled ? green : hex(0x45141Cu), g_music_enabled ? ok : err, txt);
#ifdef PLNK_EMBEDDED
        draw_btn_box(712, 768, 204, 40, "Probar micro", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        if(g_live.in_rate){
            char input_label[80];
            std::snprintf(input_label,sizeof(input_label),"Micrófono: %u Hz  %s",g_live.in_rate,
                g_live.hw_muted?"Silenciado":g_live.mic_peak?"Señal":"Sin señal");
            draw_ttf(488,826,input_label,17,g_live.mic_peak?ok:mut,true,420);
        }
#endif
        char vl[48]; std::snprintf(vl, sizeof(vl), "Volumen de voz: %d%%", g_live.volume_pct);
        draw_ttf(88, 824, vl, 19, mut, true);
        draw_btn_box(88, 864, 110, 40, "-10%", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(212, 864, 110, 40, "+10%", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        char mlbl[56]; std::snprintf(mlbl,sizeof(mlbl),"Modo: %s",g_live.audio_mode==0?"En espera":g_live.audio_mode==1?"Eco local":"Puente PSN");
        char olbl[56]; std::snprintf(olbl,sizeof(olbl),"Salida: %s",audio_output_name(selected_audio_output()));
        draw_btn_box(340,864,200,40,mlbl,hex(0x1B2742u),hex(0xFFFFFFu),txt);
        draw_btn_box(552,864,200,40,olbl,hex(0x1B2742u),hex(0xFFFFFFu),txt);

        // Bottom right: Cuenta PSN
        draw_card(966, 548, 898, 412, ac, ac2, false);
        draw_ttf(1000, 578, "Cuenta PSN", 22, txt, true);
#ifdef PLNK_EMBEDDED
        if(!g_live.logged_in && !g_live.can_refresh) {
            const int qr_height=draw_mobile_qr(1648,587,4);
            if(qr_height)draw_ttf(1648,587+qr_height+12,
                plnk_mobile_is_secure()?"Vincular desde el móvil":"Guía en el móvil",16,mut,true,186);
        }
#endif
        char st[96]; std::snprintf(st, sizeof(st), g_live.logged_in ? "Sesión activa: %s" : g_live.can_refresh ? "Recuperando sesión" : "Sin sesión", g_live.online_id[0] ? g_live.online_id : "PSN");
        draw_pill(1000, 622, 460, 42, st, g_live.logged_in ? ok : err, txt, g_live.logged_in != 0);
#ifdef PLNK_EMBEDDED
        if(plnk_daemon_active()){
            draw_ttf(1000,694,"Servicio en segundo plano activo",19,ok,true);
            draw_ttf(1000,727,"Puedes abrir juegos sin cortar la voz · Panel web en :8095",17,mut,true);
        } else if(plnk_internal_active()){
            draw_ttf(1000,694,"Servicio integrado en PS5",19,ok,true);
            char detail[145];
            int mic=plnk_audio_error(1),out=plnk_audio_error(0);
            int storage=plnk_storage_status();
            if(storage<0)std::snprintf(detail,sizeof(detail),"%s",storage==-1?"Error al guardar la sesión en PS5":"Registro local no disponible");
            else if(mic||out) std::snprintf(detail,sizeof(detail),"Audio   ·   Entrada 0x%08X   ·   Salida 0x%08X",unsigned(mic),unsigned(out));
            else if(g_live.logged_in && g_self_av_diag[0]) std::snprintf(detail,sizeof(detail),"Conexión directa, sin PC   ·   %s",g_self_av_diag);
            else std::snprintf(detail,sizeof(detail),"%s",g_live.logged_in?"Conexión directa, sin PC":g_live.can_refresh?"Reconectando con PSN automáticamente":storage==1?"Preferencias restauradas. Vincula tu cuenta una vez.":"Vincula tu cuenta una vez para iniciar automáticamente");
            draw_ttf(1000,727,detail,17,mic||out?err:mut,true);
        } else
#endif
        {
        draw_ttf(1000, 694, "Panel de cuenta desde un dispositivo de tu red local", 16, dim, false);
        draw_ttf(1000, 722, "http://<IP de la PS5>:8095   /   Cuenta", 17, ac, true);
        }
        draw_btn_box(1000, 774, 210, 46, "Revalidar sesión", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(1226, 774, 210, 46, "Introducir código", green, ok, txt);
        draw_btn_box(1452, 774, 180, 46, local_account()?"Cerrar sesión":"Borrar código", hex(0x45141Cu), err, txt);
        if(!g_show_cursor && g_sel>=8 && g_sel<27) {
            auto box=controls[g_sel-8];
            stroke_round_rect(box.x-4,box.y-4,box.w+8,box.h+8,12,2,txt,245);
        }
#ifdef PLNK_EMBEDDED
        char mobile_address[64];
        plnk_mobile_url(mobile_address,sizeof(mobile_address));
        if(mobile_address[0]) {
            draw_ttf(1000,859,mobile_address,17,ac,true);
            char fingerprint[65];
            plnk_mobile_fingerprint(fingerprint,sizeof(fingerprint));
            if(fingerprint[0]) {
                char first[78],second[40];
                std::snprintf(first,sizeof(first),"Certificado SHA-256   %.32s",fingerprint);
                std::snprintf(second,sizeof(second),"%s",fingerprint+32);
                draw_ttf(1000,887,first,16,mut,true);
                draw_ttf(1000,911,second,16,mut,true);
            }
        }
        else if(plnk_mobile_status()<0) {
            char error[80];
            std::snprintf(error,sizeof(error),"Panel móvil · %s · error %d",plnk_mobile_stage(),-plnk_mobile_status());
            draw_ttf(1000,859,error,17,mut,true);
        }
#else
        draw_ttf(1000, 862, "Mantén en privado el código de acceso a tu cuenta.", 14, dim, false);
#endif
    }

    if(vice_city()) {
        fill_round_rect(56,982,1808,62,14,hex(0x0f172au),232);
        stroke_round_rect(56,982,1808,62,14,1,txt,44);
    } else fill_grad_h(56,981,1808,1,0,ac,ac2,132);
    draw_ttf(66,1004,"L1  /  R1     Pestañas           L     Cursor           R     Desplazar",21,mut,true);
    draw_ps_btn(678,1016,'X'); draw_ttf(704,1004,g_tab==1?"Escribir":"Elegir",21,mut,true);
    draw_ps_btn(864,1016,'O'); draw_ttf(890,1004,"Volver",21,mut,true);
    auto hint=g_tab==1?(photo_count?"Derecha · Adjunto   R3 · Llamada":"R3   ·   Buscar llamada o unirse"):g_tab==2?(local_account()?"R3   ·   Exportar registro":"Arriba   ·   Ver pantalla"):g_tab==0 && g_col?"Triángulo   ·   Favorito":g_status_msg;
    int hw=measure_ttf(hint,20,true);
    draw_ttf(hw>780?1072:1852-hw,1005,hint,20,mut,true,780);
    
    // Interactive themed In-App Notification Cards (top-right, glowing countdown bar, NO PS5 debug box inside app!)
    {
        const auto now_n = mono_ms();
        int shown_n = 0;
        for (int i = 0; i < kMaxUiNotifs; ++i) {
            auto &u = g_ui_notifs[i];
            if (!u.active) continue;
            if (now_n >= u.born_ms + u.dur_ms) { u.active = false; continue; }
            const int nw = 520, nh = 84;
            const int nx = kW - 52 - nw;
            const int ny = 108 + shown_n * (nh + 12);
            const RGB accent_c = (u.kind == 1) ? ok : (u.kind == 2) ? err : (u.kind == 3) ? ac : gold;
            const bool has_act = (u.action[0] != '\0' && u.target[0] != '\0');

            fill_round_rect(nx, ny, nw, nh, 16, hex(0x0C152Au), 248);
            neon_rim(nx, ny, nw, nh, 16, ac, ac2, 225);
            fill_round_rect(nx + 10, ny + 14, 5, nh - 34, 3, accent_c, 255);

            const char *title_s = (u.kind == 1) ? "Llamada / Social" : (u.kind == 2) ? "Aviso" : (u.kind == 3) ? "Mensaje PSN" : "PartyLink";
            draw_ttf(nx + 26, ny + 12, title_s, 15, accent_c, true, 220);
            const int msg_max_w = has_act ? (nw - 216) : (nw - 44);
            draw_ttf(nx + 26, ny + 34, u.msg, 19, txt, true, msg_max_w);

            if (has_act) {
                const char *blbl = !std::strcmp(u.action, "join_party") ? "Unirse" :
                                   !std::strcmp(u.action, "open_chat") ? "Contestar" : "Abrir chat";
                const RGB bfill = !std::strcmp(u.action, "join_party") ? green : hex(0x14385Au);
                const RGB bedge = !std::strcmp(u.action, "join_party") ? ok : ac;
                draw_btn_box(nx + nw - 172, ny + 18, 156, 38, blbl, bfill, bedge, txt);
            }

            // Glowing countdown progress bar along bottom edge (shrinks smoothly from 100% to 0%, no numbers!)
            const std::uint64_t rem = (u.born_ms + u.dur_ms > now_n) ? (u.born_ms + u.dur_ms - now_n) : 0ULL;
            const int bar_max = nw - 24;
            int bar_w = u.dur_ms ? static_cast<int>((rem * static_cast<std::uint64_t>(bar_max)) / u.dur_ms) : 0;
            if (bar_w < 0) bar_w = 0;
            if (bar_w > bar_max) bar_w = bar_max;
            fill_round_rect(nx + 12, ny + nh - 12, bar_max, 5, 3, hex(0x1A2744u), 200);
            if (bar_w >= 4) {
                fill_grad_h(nx + 12, ny + nh - 12, bar_w, 5, 3, ac, ac2, 255);
                fill_rect_a(nx + 12, ny + nh - 12, bar_w, 1, hex(0xFFFFFFu), 165);
            }
            ++shown_n;
        }
    }

    // Friend profile modal (with PSN trophies, bio and full social actions)
    if (g_profile_idx >= 0 && g_profile_idx < g_vis_friend_count) {
        const FriendItem &f = g_vis_friends[g_profile_idx];
        fill_rect_a(0, 0, kW, kH, hex(0x000000u), 175);
        draw_card(520,214,880,644,ac,ac2,true,true);
        if(vice_city()) fill_grad_h(544,238,832,148,20,hex(0x391535u),hex(0x23301cu),255);
        else fill_grad_h(544,238,832,148,20,hex(0x0c3454u),hex(0x302165u),255);
        neon_rim(544,238,832,148,20,ac,ac2,155);
        portrait(f.name,574,274,64,f.id);
        fill_circle(629,328,8,f.online?ok:dim,255);
        draw_ttf(662,262,f.name,34,txt,true,540);
        draw_ttf(662,310,f.online?(f.game[0]?f.game:"En línea"):"Desconectado",21,f.online?ok:mut,false,540);
        if (g_prof.loaded && g_prof.is_plus) {
            draw_pill(1224, 266, 128, 34, "PS Plus", gold, gold, true);
        }
        if (g_prof.loaded && g_prof.about[0]) {
            draw_ttf(662, 344, g_prof.about, 17, mut, false, 680);
        }

        // Trophy Summary Section
        draw_ttf(560, 412, "Trofeos PSN", 22, txt, true);
        if (g_prof.loaded && (g_prof.level > 0 || g_prof.plat + g_prof.gold + g_prof.silver + g_prof.bronze > 0)) {
            char lvl_str[64];
            std::snprintf(lvl_str, sizeof(lvl_str), "Nivel %d  (%d%%)", g_prof.level, g_prof.progress);
            draw_pill(1148, 404, 212, 34, lvl_str, ac, txt, true);
            struct TCard { const char *lbl; int val; RGB col; };
            const TCard tc[4] = {
                {"Platino", g_prof.plat, hex(0x7DD3FCu)},
                {"Oro", g_prof.gold, hex(0xFACC15u)},
                {"Plata", g_prof.silver, hex(0xCBD5E1u)},
                {"Bronce", g_prof.bronze, hex(0xF59E0Bu)}
            };
            for (int i = 0; i < 4; ++i) {
                const int tx = 560 + i * 204;
                fill_round_rect(tx, 456, 188, 112, 16, hex(0x111C34u), 245);
                stroke_round_rect(tx, 456, 188, 112, 16, 1, tc[i].col, 160);
                fill_circle(tx + 28, 486, 7, tc[i].col, 255);
                draw_ttf(tx + 44, 475, tc[i].lbl, 19, tc[i].col, true);
                char num[24]; std::snprintf(num, sizeof(num), "%d", tc[i].val);
                draw_ttf(tx + 24, 514, num, 30, txt, true);
            }
        } else {
            fill_round_rect(560, 456, 800, 112, 16, hex(0x111C34u), 230);
            stroke_round_rect(560, 456, 800, 112, 16, 1, dim, 80);
            draw_ttf(590, 500, g_prof.loaded ? "Perfil de trofeos privado u oculto en PSN" : "Cargando información del perfil...", 19, mut, false);
        }

        if (g_profile_confirm != 0) {
            fill_round_rect(560, 606, 800, 196, 16, hex(0x2A1018u), 250);
            stroke_round_rect(560, 606, 800, 196, 16, 2, err, 230);
            char cmsg[140];
            std::snprintf(cmsg, sizeof(cmsg),
                          g_profile_confirm == 1 ? "¿Eliminar a %s de tu lista de amigos?" : "¿Bloquear a %s en PlayStation Network?",
                          f.name);
            draw_ttf(596, 636, cmsg, 24, txt, true, 730);
            draw_ttf(596, 678, "Esta acción se aplicará directamente en tu cuenta PSN.", 18, mut, false);
            draw_btn_box(596, 728, 320, 48, g_profile_confirm == 1 ? "Sí, eliminar (X)" : "Sí, bloquear (X)", hex(0x7F1D1Du), err, txt);
            draw_btn_box(948, 728, 320, 48, "Cancelar (O)", hex(0x1E293Bu), hex(0xFFFFFFu), txt);
        } else {
            // Row 1: Chat, Invitar, Favorito
            draw_btn_box(560, 616, 254, 50, "Chat", hex(0x1B2742u), ac, txt);
            draw_btn_box(833, 616, 254, 50, "Invitar al grupo", green, ok, txt);
            draw_btn_box(1106, 616, 254, 50, f.fav ? "Quitar favorito" : "Añadir favorito",
                         f.fav ? hex(0x3B2F0Bu) : hex(0x1B2742u), f.fav ? gold : dim, f.fav ? gold : txt);
            // Row 2: Eliminar, Bloquear, Cerrar
            draw_btn_box(560, 686, 254, 50, "Eliminar amigo", hex(0x45141Cu), err, txt);
            draw_btn_box(833, 686, 254, 50, "Bloquear", hex(0x380D14u), err, txt);
            draw_btn_box(1106, 686, 254, 50, "Cerrar (O)", hex(0x1E293Bu), hex(0xFFFFFFu), txt);
            draw_ttf(560, 768, "Usa el cursor o la cruceta para elegir una opción · O para cerrar", 17, dim, false);
            if (!g_show_cursor) {
                const int bx[6] = {560, 833, 1106, 560, 833, 1106};
                const int by[6] = {616, 616, 616, 686, 686, 686};
                int b = g_profile_btn < 0 ? 0 : (g_profile_btn > 5 ? 5 : g_profile_btn);
                stroke_round_rect(bx[b] - 4, by[b] - 4, 262, 58, 12, 2, txt, 245);
            }
        }
    }
    // Logout confirm modal
    if (g_confirm_logout) {
        fill_rect_a(0, 0, kW, kH, hex(0x000000u), 160);
        draw_card(660, 400, 600, 250, err, ac2, true,true);
        draw_ttf(704, 438, local_account()?"¿Cerrar sesión en PartyLink?":"¿Borrar el código NPSSO?", 26, txt, true);
        draw_ttf(704, 484, local_account()?"Tendrás que vincular tu cuenta otra vez.":"La sesión actual puede seguir activa.", 17, mut, false);
        draw_btn_box(704, 560, 220, 48, local_account()?"Cerrar sesión (X)":"Borrar (X)", hex(0x45141Cu), err, txt);
        draw_btn_box(996, 560, 220, 48, "Cancelar (O)", hex(0x1E293Bu), hex(0xFFFFFFu), txt);
    }
    // Start / join voice party preview modal
    if (g_confirm_group_idx >= 0 && g_confirm_group_idx < g_vis_group_count) {
        const auto &gr = g_vis_groups[g_confirm_group_idx];
        const int active_pi = find_active_party_for(gr);
        const bool is_join = active_pi >= 0;
        fill_rect_a(0, 0, kW, kH, hex(0x000000u), 175);
        if (is_join) {
            const auto &ap = g_parties[active_pi];
            draw_card(570, 260, 780, 520, ok, ac2, true, true);
            draw_ttf(614, 292, gr.name, 28, txt, true, 480);
            char badge[48]; std::snprintf(badge, sizeof(badge), "VOZ ACTIVA · %d %s", ap.member_count, ap.member_count == 1 ? "persona" : "personas");
            draw_pill(1086, 292, 226, 34, badge, ok, txt, true);
            draw_ttf(614, 336, "Miembros conectados ahora mismo en la llamada:", 18, mut, false);
            int max_show = ap.member_count < 6 ? ap.member_count : 6;
            for (int mi = 0; mi < max_show; ++mi) {
                const int ry = 376 + mi * 50;
                const char *nm = ap.member_names[mi];
                fill_round_rect(614, ry, 692, 44, 12, hex(0x142038u), 240);
                stroke_round_rect(614, ry, 692, 44, 12, 1, ok, 90);
                portrait(nm, 622, ry + 2, 40);
                fill_circle(658, ry + 34, 5, ok, 255);
                draw_ttf(676, ry + 11, nm, 20, txt, true, 260);
                const char *game = "En la llamada";
                for (int fi = 0; fi < g_friend_count; ++fi) {
                    if (!std::strcmp(g_friends[fi].name, nm)) {
                        if (g_friends[fi].game[0]) game = g_friends[fi].game;
                        else if (g_friends[fi].online) game = "En línea";
                        break;
                    }
                }
                int gw = measure_ttf(game, 17, false); if (gw > 330) gw = 330;
                draw_ttf(1290 - gw, ry + 13, game, 17, ac, false, 330);
            }
            if (ap.member_count > 6) {
                char extra[48]; std::snprintf(extra, sizeof(extra), "+ %d participantes más en la sala", ap.member_count - 6);
                draw_ttf(614, 678, extra, 16, dim, false);
            }
            draw_btn_box(614, 704, 340, 50, "Unirse a la llamada  (X)", green, ok, txt);
            draw_btn_box(986, 704, 320, 50, "Cancelar  (O)", hex(0x1E293Bu), hex(0xFFFFFFu), txt);
            if (!g_show_cursor) { int bx = g_confirm_group_btn ? 986 : 614; int bw = g_confirm_group_btn ? 320 : 340; stroke_round_rect(bx - 4, 700, bw + 8, 58, 12, 2, txt, 245); }
        } else {
            draw_card(660, 400, 600, 250, ac, ac2, true, true);
            draw_ttf(704, 438, "¿Iniciar grupo de voz?", 26, txt, true);
            draw_ttf(704, 484, gr.name, 20, ac, true, 510);
            draw_btn_box(704, 560, 220, 48, "Iniciar  (X)", green, ok, txt);
            draw_btn_box(996, 560, 220, 48, "Cancelar  (O)", hex(0x1E293Bu), hex(0xFFFFFFu), txt);
            if (!g_show_cursor) { int b = g_confirm_group_btn ? 1 : 0; int bx = b ? 996 : 704; stroke_round_rect(bx - 4, 556, 228, 56, 12, 2, txt, 245); }
        }
    }
    if(studio::open)studio::studio_draw();
    // Built-in on-screen keyboard modal (with official PSN Stickers picker when writing chat messages)
    if (g_osk_mode != 0) {
        fill_rect_a(0, 0, kW, kH, hex(0x000000u), 185);
        draw_card(440, 240, 1040, 560, ac, ac2, true,true);
        const bool show_stickers = (g_osk_mode == 1 && g_osk_stickers);
        const char *title = show_stickers ? "Stickers de PlayStation" :
                            g_osk_mode == 1 ? "Enviar mensaje" : g_osk_mode == 2 ? "Añadir amigo (onlineId)" : g_osk_mode==4 ? "Nombre del tema" : "Introducir NPSSO de PlayStation";
        draw_ttf(480, 272, title, 24, txt, true);
        if (g_osk_mode == 1) {
            if (!show_stickers) draw_ttf(760, 275, "L1/R1 Cursor · L2 Símb · R2 Mayús", 17, mut, false);
            else draw_ttf(830, 275, "Elige un sticker (X) · O Cerrar", 17, mut, false);
            draw_btn_box(1248, 262, 192, 40, show_stickers ? "Teclado (△)" : "Stickers (△)",
                         show_stickers ? hex(0x1B2742u) : ac, show_stickers ? ac : txt, show_stickers ? txt : hex(0x0B1328u));
        } else {
            draw_ttf(910,275,"L1/R1 Cursor  ·  L2 Símb  ·  R2 Mayús",17,mut,false);
        }
        if (show_stickers) {
            draw_btn_box(480, 316, 210, 36, "Pack 1 (1-12)", g_stk_pack == 0 ? ac : hex(0x1B2742u), g_stk_pack == 0 ? ac : dim, g_stk_pack == 0 ? hex(0x0B1328u) : txt);
            draw_btn_box(704, 316, 210, 36, "Pack 2 (13-25)", g_stk_pack == 1 ? ac : hex(0x1B2742u), g_stk_pack == 1 ? ac : dim, g_stk_pack == 1 ? hex(0x0B1328u) : txt);
            draw_ttf(940, 324, "L1 / R1 Cambiar pack", 16, mut, false);
            const int start_i = (g_stk_pack == 0) ? 0 : 12;
            const int end_i = (g_stk_pack == 0) ? 12 : kStickerCount;
            const int cnt = end_i - start_i;
            for (int k = 0; k < cnt; ++k) {
                const int i = start_i + k;
                const int col = k % 4, row = k / 4;
                const int sx = 480 + col * 244, sy = 366 + row * 104;
                const bool foc = (!g_show_cursor && g_stk_sel == k);
                fill_round_rect(sx, sy, 228, 94, 14, foc ? hex(0x213256u) : hex(0x111C34u), 245);
                stroke_round_rect(sx, sy, 228, 94, 14, foc ? 3 : 1, foc ? ac : dim, foc ? 255 : 95);
                if (g_stk_tex[i].ok && g_stk_tex[i].rgba) {
                    int ix = sx + (228 - g_stk_tex[i].w) / 2;
                    int iy = sy + (94 - g_stk_tex[i].h) / 2;
                    draw_rgba_rounded(ix, iy, g_stk_tex[i].w, g_stk_tex[i].h, 8, g_stk_tex[i].rgba, ac);
                } else {
                    char slbl[24]; std::snprintf(slbl, sizeof(slbl), "Sticker #%02d", i + 1);
                    draw_ttf(sx + 56, sy + 36, slbl, 18, mut, true);
                }
            }
        } else {
            fill_round_rect(480, 318, 960, 54, 12, hex(0x0B1328u), 255);
            stroke_round_rect(480, 318, 960, 54, 12, 1, ac, 180);
            int bl = static_cast<int>(std::strlen(g_osk_buf));
            if (g_osk_pos < 0) g_osk_pos = 0;
            if (g_osk_pos > bl) g_osk_pos = bl;
            char shown[264]{};
            for (int k = 0; k < g_osk_pos; ++k) shown[k] = (g_osk_mode == 3) ? '*' : g_osk_buf[k];
            shown[g_osk_pos] = '|';
            for (int k = g_osk_pos; k < bl; ++k) shown[k + 1] = (g_osk_mode == 3) ? '*' : g_osk_buf[k];
            shown[bl + 1] = '\0';
            int start = 0;
            while (start < g_osk_pos) {
                char pref[264];
                int n = g_osk_pos - start + 1;
                std::memcpy(pref, shown + start, static_cast<std::size_t>(n));
                pref[n] = '\0';
                if (measure_ttf(pref, 21, false) <= 900) break;
                ++start;
            }
            draw_ttf(500,333,shown + start,21,txt,false,920);
            for (int r = 0; r < 4; ++r) {
                const char *row = kOskRows[r]; int len = static_cast<int>(std::strlen(row));
                for (int c = 0; c < len; ++c) {
                    int kx = 510 + c * 90, ky = 402 + r * 68; bool foc = (g_osk_row == r && g_osk_col == c);
                    char kl[2] = {row[c], '\0'};
                    draw_btn_box(kx, ky, 80, 54, kl, foc ? ac : hex(0x1B2742u), foc ? ac : hex(0xFFFFFFu), foc ? hex(0x10182Cu) : txt);
                    if (foc) stroke_round_rect(kx - 3, ky - 3, 86, 60, 12, 3, txt, 255);
                }
            }
            const int r4x[4] = {510, 788, 986, 1224};
            const int r4w[4] = {260, 180, 220, 186};
            draw_btn_box(510, 686, 260, 52, "Espacio", (g_osk_row == 4 && g_osk_col == 0) ? ac : hex(0x1B2742u), (g_osk_row == 4 && g_osk_col == 0) ? ac : hex(0xFFFFFFu), (g_osk_row == 4 && g_osk_col == 0) ? hex(0x10182Cu) : txt);
            draw_btn_box(788, 686, 180, 52, "Borrar", (g_osk_row == 4 && g_osk_col == 1) ? ac : hex(0x1B2742u), (g_osk_row == 4 && g_osk_col == 1) ? ac : hex(0xFFFFFFu), (g_osk_row == 4 && g_osk_col == 1) ? hex(0x10182Cu) : txt);
            draw_btn_box(986, 686, 220, 52, "Enviar (X)", (g_osk_row == 4 && g_osk_col == 2) ? ok : green, ok, txt);
            draw_btn_box(1224, 686, 186, 52, "Cancelar (O)", (g_osk_row == 4 && g_osk_col == 3) ? err : hex(0x1E293Bu), (g_osk_row == 4 && g_osk_col == 3) ? err : hex(0xFFFFFFu), txt);
            if (g_osk_row == 4 && g_osk_col >= 0 && g_osk_col < 4)
                stroke_round_rect(r4x[g_osk_col] - 3, 683, r4w[g_osk_col] + 6, 58, 12, 3, txt, 255);
        }
    }
}

void start_group_idx(int idx) noexcept {
    if (idx < 0 || idx >= g_vis_group_count) return;
    if (current_session[0]) { show_toast("Sal del grupo actual antes de crear otro"); return; }
    fetch_parties(true);
    int active_pi = find_active_party_for(g_vis_groups[idx]);
    if (active_pi >= 0) {
        enter_voice(g_parties[active_pi].sid, true);
        return;
    }
    char b[256],r[512],sid[96]{};
    std::snprintf(b,sizeof(b),"{\"groupId\":\"%s\"}",g_vis_groups[idx].gid);
    if (plnk_http_post("/api/psn/parties/create",b,r,sizeof(r)) || !json_find_str(r,"sessionId",sid,sizeof(sid))) {
        show_toast("No se pudo iniciar el grupo"); return;
    }
    enter_voice(sid,false); fetch_parties(true);
}
void osk_press_key(int r, int c) noexcept {
    int bl = static_cast<int>(std::strlen(g_osk_buf));
    if (g_osk_pos < 0) g_osk_pos = 0;
    if (g_osk_pos > bl) g_osk_pos = bl;
    const int cap = static_cast<int>(g_osk_mode==4 ? sizeof(studio::draft.name)-1 : sizeof(g_osk_buf)-2);
    auto insert_char = [&](char ch) {
        if (bl >= cap) return;
        std::memmove(g_osk_buf + g_osk_pos + 1, g_osk_buf + g_osk_pos, static_cast<std::size_t>(bl - g_osk_pos + 1));
        g_osk_buf[g_osk_pos++] = ch;
    };
    if (r < 4) {
        int len = static_cast<int>(std::strlen(kOskRows[r]));
        if (c >= 0 && c < len) insert_char(kOskRows[r][c]);
    } else if (r == 4) {
        if (c == 0) insert_char(' ');
        else if (c == 1) {
            if (g_osk_pos > 0) {
                std::memmove(g_osk_buf + g_osk_pos - 1, g_osk_buf + g_osk_pos, static_cast<std::size_t>(bl - g_osk_pos + 1));
                --g_osk_pos;
            }
        }
        else if (c == 2) submit_osk();
        else { g_osk_mode = 0; g_osk_stickers = false; g_osk_buf[0] = '\0'; g_osk_pos = 0; }
    }
}

void sign_out_confirmed() noexcept {
    char reply[128];
    g_confirm_logout=false;
#ifdef PLNK_EMBEDDED
    if(plnk_internal_active()){
        if(current_session[0]){show_toast("Sal del grupo antes de cerrar sesión");return;}
        if(plnk_http_post("/api/sign-out","{}",reply,sizeof(reply))){show_toast("No se pudo cerrar la sesión");return;}
        fetch_live(); reload_session=true; show_toast("Sesión cerrada"); return;
    }
#endif
    bool saved=!plnk_http_post("/api/config","{\"npsso\":\"\"}",reply,sizeof(reply)) && !json_find_int(reply,"npsso_set",1);
    show_toast(saved?"Código borrado":"No se pudo borrar el código");
}
void handle_cursor_click(int mx, int my) noexcept {
    // 0. Check interactive top-right notification cards first!
    {
        const auto now_n = mono_ms();
        int shown_n = 0;
        for (int i = 0; i < kMaxUiNotifs; ++i) {
            auto &u = g_ui_notifs[i];
            if (!u.active || now_n >= u.born_ms + u.dur_ms) continue;
            const int nw = 520, nh = 84;
            const int nx = kW - 52 - nw;
            const int ny = 108 + shown_n * (nh + 12);
            if (mx >= nx && mx <= nx + nw && my >= ny && my <= ny + nh) {
                char act[24], tgt[96];
                std::snprintf(act, sizeof(act), "%s", u.action);
                std::snprintf(tgt, sizeof(tgt), "%s", u.target);
                u.active = false;
                if (!std::strcmp(act, "join_party") && tgt[0]) {
                    enter_voice(tgt, true);
                } else if (!std::strcmp(act, "open_chat") && tgt[0]) {
                    int found = -1;
                    for (int g = 0; g < g_vis_group_count; ++g) if (!std::strcmp(g_vis_groups[g].gid, tgt)) { found = g; break; }
                    if (found < 0) {
                        g_show_hidden = true; rebuild_vis_groups();
                        for (int g = 0; g < g_vis_group_count; ++g) if (!std::strcmp(g_vis_groups[g].gid, tgt)) { found = g; break; }
                    }
                    if (found >= 0) {
                        g_tab = 1; g_cur_chat = found; g_scroll_c = found < 10 ? 0 : found - 9;
                        fetch_msgs(found);
                        g_osk_mode = 1; g_osk_stickers = false; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_osk_pos = 0;
                    }
                } else if (!std::strcmp(act, "open_dm") && tgt[0]) {
                    open_dm_with(tgt);
                }
                return;
            }
            ++shown_n;
        }
    }
    if (g_osk_mode != 0) {
        if (g_osk_mode == 1 && mx >= 1248 && mx <= 1440 && my >= 262 && my <= 302) {
            g_osk_stickers = !g_osk_stickers;
            return;
        }
        if (g_osk_mode == 1 && g_osk_stickers) {
            if (my >= 316 && my <= 352) {
                if (mx >= 480 && mx <= 690) { g_stk_pack = 0; g_stk_sel = 0; return; }
                if (mx >= 704 && mx <= 914) { g_stk_pack = 1; g_stk_sel = 0; return; }
            }
            const int start_i = (g_stk_pack == 0) ? 0 : 12;
            const int end_i = (g_stk_pack == 0) ? 12 : kStickerCount;
            const int cnt = end_i - start_i;
            for (int k = 0; k < cnt; ++k) {
                const int col = k % 4, row = k / 4;
                const int sx = 480 + col * 244, sy = 366 + row * 104;
                if (mx >= sx && mx <= sx + 228 && my >= sy && my <= sy + 94) {
                    send_sticker_idx(start_i + k);
                    return;
                }
            }
            return;
        }
        if (mx >= 480 && mx <= 1440 && my >= 318 && my <= 372) {
            int bl = static_cast<int>(std::strlen(g_osk_buf));
            int target_x = mx - 500;
            int best = bl;
            for (int k = 0; k <= bl; ++k) {
                char tmp[264];
                for (int j = 0; j < k; ++j) tmp[j] = (g_osk_mode == 3) ? '*' : g_osk_buf[j];
                tmp[k] = '\0';
                if (measure_ttf(tmp, 21, false) >= target_x) { best = k; break; }
            }
            g_osk_pos = best;
            return;
        }
        if (mx>=510 && mx<1410 && my >= 402 && my < 674) { int r = (my - 402) / 68, c = (mx - 510) / 90; if (r >= 0 && r < 4) osk_press_key(r, c); return; }
        if (my >= 686 && my <= 738) {
            if (mx >= 510 && mx <= 770) osk_press_key(4, 0);
            else if (mx >= 788 && mx <= 968) osk_press_key(4, 1);
            else if (mx >= 986 && mx <= 1206) osk_press_key(4, 2);
            else if (mx >= 1224 && mx <= 1410) osk_press_key(4, 3);
        }
        return;
    }
    if (studio::open) { studio::studio_click(mx, my); return; }
    if (g_confirm_logout) {
        if (my >= 560 && my <= 608) {
            if (mx >= 704 && mx <= 924) { sign_out_confirmed(); return; }
            if (mx >= 996 && mx <= 1216) { g_confirm_logout = false; return; }
        }
        return;
    }
    if (g_profile_idx >= 0 && g_profile_idx < g_vis_friend_count) {
        const FriendItem f = g_vis_friends[g_profile_idx];
        if (g_profile_confirm != 0) {
            if (my >= 728 && my <= 776) {
                if (mx >= 596 && mx <= 916) {
                    int act = g_profile_confirm;
                    g_profile_confirm = 0; g_profile_idx = -1;
                    if (act == 1) remove_friend_by_id(f.id);
                    else block_user_by_id(f.id);
                    return;
                }
                if (mx >= 948 && mx <= 1268) { g_profile_confirm = 0; return; }
            }
            return;
        }
        if (my >= 616 && my <= 666) {
            if (mx >= 560 && mx <= 814) { g_profile_idx = -1; open_dm_with(f.id); return; }
            if (mx >= 833 && mx <= 1087) { g_profile_idx = -1; invite_friend_to_party(f.id); return; }
            if (mx >= 1106 && mx <= 1360) { toggle_friend_fav_by_id(f.id); return; }
        }
        if (my >= 686 && my <= 736) {
            if (mx >= 560 && mx <= 814) { g_profile_confirm = 1; return; }
            if (mx >= 833 && mx <= 1087) { g_profile_confirm = 2; return; }
            if (mx >= 1106 && mx <= 1360) { g_profile_idx = -1; return; }
        }
        return;
    }
    if (g_confirm_group_idx >= 0) {
        const bool is_join = (g_confirm_group_idx < g_vis_group_count && find_active_party_for(g_vis_groups[g_confirm_group_idx]) >= 0);
        if (is_join && my >= 704 && my <= 754) {
            if (mx >= 614 && mx <= 954) { start_group_idx(g_confirm_group_idx); g_confirm_group_idx = -1; return; }
            if (mx >= 986 && mx <= 1306) { g_confirm_group_idx = -1; return; }
        } else if (!is_join && my >= 560 && my <= 608) {
            if (mx >= 704 && mx <= 924) { start_group_idx(g_confirm_group_idx); g_confirm_group_idx = -1; return; }
            if (mx >= 996 && mx <= 1216) { g_confirm_group_idx = -1; return; }
        }
        return;
    }
    if (g_live.daemon_ok && my >= 41 && my <= 77) {
        if (mx >= 1140 && mx <= 1268) { toggle_mute(); return; }
        if (mx >= 1278 && mx <= 1406) { toggle_deaf(); return; }
    }
    if (my >= 32 && my < 86 && mx >= 420 && mx < 1020 && (mx-420)%150<144) {
        int ti = (mx - 420) / 150;
        if (ti >= 0 && ti < 4) { g_tab = ti; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0 && !loaded_group[0]) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } return; }
    }
    if(!g_live.daemon_ok) return;
    if (g_tab == 0) {
        if (mx >= 88 && mx <= 208 && my >= 252 && my <= 286) { show_toast("Actualizando grupos..."); flush_ui_now(); fetch_parties(false, "__fast__"); return; }
        if (current_session[0] && mx >= 218 && mx <= 310 && my >= 252 && my <= 286) {
            leave_current_party(); return;
        }
        if (g_party_count > 0 && mx >= 798 && mx <= 900 && my >= 298 && my < 382 && (my-298)%42<36) {
            int pi = first_party + (my - 298) / 42; if (pi >= 0 && pi < g_party_count) {
                if(current_session[0] && !std::strcmp(current_session,g_parties[pi].sid)) g_tab=2;
                else enter_voice(g_parties[pi].sid,true);
                return;
            }
        }
        if (mx >= 88 && mx <= 184 && my >= 498 && my <= 530) { fetch_favs(); fetch_groups(); return; }
        if (mx >= 194 && mx <= 308 && my >= 498 && my <= 530) { g_show_hidden = !g_show_hidden; g_scroll_g = 0; rebuild_vis_groups(); return; }
        if (mx >= 318 && mx <= 464 && my >= 498 && my <= 530) {
            if(current_session[0]) { show_toast("Sal del grupo actual antes de crear otro"); return; }
            char r[256],sid[96]{};
            if (!plnk_http_post("/api/psn/parties/create","{}",r,sizeof(r)) && json_find_str(r,"sessionId",sid,sizeof(sid))) {
                enter_voice(sid,false); fetch_parties();
            }
            else show_toast("Error creando grupo");
            return;
        }
        if (mx >= 1000 && mx <= 1126 && my >= 244 && my <= 274) { g_only_online = !g_only_online; rebuild_vis_friends(); return; }
        if (mx >= 1136 && mx <= 1250 && my >= 244 && my <= 274) { g_osk_mode = 2; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_show_cursor = false; return; }
        if (mx >= 1736 && mx <= 1830 && my >= 244 && my <= 274) { fetch_favs(); fetch_friends(); return; }
        if (mx >= 88 && mx <= 892 && my >= 548 && my < 944 && (my-548)%132<120) {
            int idx = (my - 548) / 132 + g_scroll_g;
            if (idx >= 0 && idx < g_vis_group_count) {
                int iy = 548 + (idx - g_scroll_g) * 132;
                if (my >= iy + 84 && my <= iy + 114) {
                    if (mx >= 108 && mx <= 148) { const char *gid = g_vis_groups[idx].gid; for (int k = 0; k < g_group_count; ++k) if (std::strcmp(g_groups[k].gid, gid) == 0) g_groups[k].fav ^= 1; save_favs_to_server(); rebuild_vis_groups(); show_toast("Grupo favorito actualizado"); return; }
                    if (mx >= 158 && mx <= 234) { g_cur_chat = idx; g_tab = 1; fetch_msgs(idx); return; }
                    if (mx >= 244 && mx <= 332) { hide_group_by_id(g_vis_groups[idx].gid); return; }
                    if (mx >= 342 && mx <= 430) {
                        if (find_active_party_for(g_vis_groups[idx]) >= 0) { show_toast("Este grupo ya está iniciado. Pulsa Unirse"); return; }
                        g_confirm_group_idx = idx; g_confirm_group_btn = 0; g_mx = 814; g_my = 584; return;
                    }
                    if (mx >= 440 && mx <= 556) {
                        int api = find_active_party_for(g_vis_groups[idx]);
                        if (api < 0) { show_toast("No hay grupo activo. Pulsa Iniciar"); return; }
                        if (current_session[0] && !std::strcmp(current_session, g_parties[api].sid)) { g_tab = 2; g_gfocus = 3; return; }
                        g_confirm_group_idx = idx; g_confirm_group_btn = 0; g_mx = 784; g_my = 729; return;
                    }
                }
                g_confirm_group_idx = idx; g_confirm_group_btn=0;
                if (find_active_party_for(g_vis_groups[idx]) >= 0) { g_mx = 784; g_my = 729; }
                else { g_mx = 814; g_my = 584; }
                return;
            }
        }
        if (mx >= 1000 && mx <= 1818 && my >= 286) {
            int row=(my-290)/81, offset=my-290-row*81;
            if(my<290 || row>=8 || offset>=78 || g_scroll_f+row>=g_vis_friend_count) return;
            int idx=g_scroll_f+row;
            auto &f=g_vis_friends[idx];
            if(offset>=23 && offset<55) {
                if(mx>=1600 && mx<1638) { toggle_friend_fav_by_id(f.id); return; }
                if(mx>=1646 && mx<1718) { open_dm_with(f.id); return; }
                if(mx>=1726 && mx<1806) { invite_friend_to_party(f.id); return; }
            }
            open_friend_profile(idx); return;
        }
    } else if (g_tab == 1) {
        if (mx>=672 && mx<1812) for(int i=0;i<photo_count;++i) {
            if (my>=photos[i].top && my<photos[i].bottom && mx>=photos[i].left && mx<photos[i].right) { open_attachment(photos[i].index); return; }
        }
        if (my >= 246 && my <= 276) {
            if (mx >= 88 && mx <= 214) { g_show_hidden = false; g_scroll_c = 0; g_cur_chat = 0; rebuild_vis_groups(); if (g_vis_group_count > 0) fetch_msgs(0); return; }
            if (mx >= 224 && mx <= 350) { g_show_hidden = true; g_scroll_c = 0; rebuild_vis_groups(); if(g_vis_group_count && !loaded_group[0]) fetch_msgs(g_cur_chat); return; }
        }
        if (mx >= 674 && mx <= 1830 && my >= 886 && my <= 946 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) { g_osk_mode = 1; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_show_cursor = false; return; }
        if (mx >= 1508 && mx <= 1654 && my >= 212 && my <= 250 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
            if (find_active_party_for(g_vis_groups[g_cur_chat]) >= 0) { show_toast("Este grupo ya está iniciado. Pulsa Unirse"); return; }
            g_confirm_group_idx = g_cur_chat; g_confirm_group_btn = 0; g_mx = 814; g_my = 584;
            return;
        }
        if (mx >= 1666 && mx <= 1830 && my >= 212 && my <= 250 && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
            join_or_find_chat_party();
            return;
        }
        if (mx >= 80 && mx <= 572 && my >= 290 && my<910 && (my-290)%62<52) {
            int idx = (my - 290) / 62 + g_scroll_c;
            if (idx >= 0 && idx < g_vis_group_count) {
                if (mx >= 518 && mx <= 564) { const char *gid = g_vis_groups[idx].gid; for (int k = 0; k < g_group_count; ++k) if (std::strcmp(g_groups[k].gid, gid) == 0) g_groups[k].fav ^= 1; save_favs_to_server(); rebuild_vis_groups(); show_toast("Favorito actualizado"); }
                else { g_cur_chat = idx; fetch_msgs(idx); }
            }
        }
    } else if (g_tab == 2) {
        if (current_session[0]) {
            const PartyItem *cur_party = nullptr;
            if (current_session[0]) {
                for (int pi = 0; pi < g_party_count; ++pi)
                    if (!std::strcmp(g_parties[pi].sid, current_session)) { cur_party = &g_parties[pi]; break; }
            }
            int mtotal = 0;
            int slot_peer[17];
            for (int s = 0; s < 17; ++s) slot_peer[s] = -1;
            if (g_live.online_id[0]) slot_peer[mtotal++] = -2;
            int remote_seen = 0;
            if (cur_party) {
                for (int mi = 0; mi < cur_party->member_count && mtotal < 17; ++mi) {
                    if (g_live.online_id[0] && !std::strcmp(cur_party->member_names[mi], g_live.online_id)) continue;
                    slot_peer[mtotal++] = (remote_seen < g_peer_count) ? remote_seen : -1;
                    remote_seen++;
                }
            }
            while (remote_seen < g_peer_count && mtotal < 17) {
                slot_peer[mtotal++] = remote_seen++;
            }
            for (int k = 0; k < 4 && k + g_scroll_p < mtotal; ++k) {
                int pidx = slot_peer[k + g_scroll_p];
                int x = mx - (744 + (k % 2) * 548);
                int y = my - (576 + (k / 2) * 124);
                if (y >= 62 && y < 100) {
                    if (pidx == -2) {
                        if (x >= 166 && x < 220) { step_mic_gain(-10); return; }
                        if (x >= 228 && x < 282) { step_mic_gain(10); return; }
                        if (x >= 292 && x < 512) { toggle_mute(); return; }
                    } else if (pidx >= 0 && pidx < g_peer_count) {
                        if (x >= 166 && x < 220) { adjust_peer(pidx, -10); return; }
                        if (x >= 228 && x < 282) { adjust_peer(pidx, 10); return; }
                        if (x >= 292 && x < 512) { adjust_peer(pidx, 0); return; }
                    }
                }
            }
        }
        if (my>=216 && my<=260) {
            if(current_session[0] && mx>=796 && mx<=984) { leave_current_party(); return; }
            if(mx>=1000 && mx<=1160) { show_toast("Actualizando..."); flush_ui_now(); fetch_parties(false, "__fast__"); sync_session(); stream_index=0; }
            if(mx>=1176 && mx<=1356) {
                int cur_streams = 0;
                for (int pi = 0; pi < g_party_count; ++pi)
                    if (current_session[0] && !std::strcmp(g_parties[pi].sid, current_session)) { cur_streams = g_parties[pi].count; break; }
                if (cur_streams > 1) ++stream_index;
            }
            if(mx>=1372 && mx<=1832 && selected_stream() != nullptr) watch_video();
            return;
        }
        if (my >= 434 && my <= 470) {
            if (mx >= 1396 && mx <= 1500) { step_mic_gain(-10); return; }
            if (mx >= 1510 && mx <= 1614) { step_mic_gain(10); return; }
            if (mx >= 1636 && mx <= 1726) { step_volume(-10); return; }
            if (mx >= 1736 && mx <= 1832) { step_volume(10); return; }
        }
        for (int i = 0; i < 4; ++i) {
            int x = 88 + i * 444;
            if (mx >= x && mx <= x + 420 && my >= 292 && my <= 412) {
                if (i == 0) cycle_mode(); else if (i == 1) cycle_out(); else if (i == 2) toggle_mute();
                else voice_action();
                return;
            }
        }
    } else {
        if(mx>=1564 && mx<1836 && my>=205 && my<251){studio::begin();return;}
        for (int i = 0; i < 8; ++i) {
            int x = 88 + (i % 4) * 438, y = 266 + (i / 4) * 116;
            if (mx >= x && mx <= x + 412 && my >= y && my <= y + 92) { g_sel=i;
                if(!studio::use_builtin(i)){show_toast("No se pudo guardar el tema");return;}
                char t[64]; std::snprintf(t, sizeof(t), "Tema: %s", kThemes[static_cast<std::size_t>(i)].name); show_toast(t); return; }
        }
        if (my >= 602 && my <= 638) for (int i = 0; i < kNumLangs; ++i) {
            int lx = 88 + i * 102; if (mx >= lx && mx <= lx + 90) { g_lang = i; char t[48]; std::snprintf(t, sizeof(t), "Idioma: %s", kLangCodes[i]); show_toast(t); return; }
        }
        if (my >= 684 && my <= 722) {
            if (mx >= 88 && mx <= 328) {
                g_notifs_enabled = !g_notifs_enabled;
                save_notif_settings();
                show_toast(g_notifs_enabled ? "Notificaciones activadas" : "Notificaciones desactivadas");
                return;
            }
            if (mx >= 340 && mx <= 580) {
                g_notif_sfx = !g_notif_sfx;
                save_notif_settings();
                show_toast(g_notif_sfx ? "Sonido en avisos activado" : "Sonido en avisos silenciado");
                return;
            }
            if (mx >= 592 && mx <= 832) {
                g_notif_sec = (g_notif_sec == 3) ? 5 : (g_notif_sec == 5) ? 8 : (g_notif_sec == 8) ? 10 : 3;
                save_notif_settings();
                char dt[48]; std::snprintf(dt, sizeof(dt), "Duración de avisos: %d segundos", g_notif_sec);
                show_toast(dt);
                return;
            }
        }
        if (my >= 768 && my <= 808) {
            if(mx>=88 && mx<=298){
#ifdef PLNK_EMBEDDED
                if(!save_interface_audio(!g_sfx_enabled,g_music_enabled)){show_toast("No se pudo guardar el ajuste");return;}
                ps5_audio_set_sfx_enabled(!g_sfx_enabled && g_notif_sfx);
#endif
                g_sfx_enabled=!g_sfx_enabled;
                sync_notif_settings_to_daemon();
                show_toast(g_sfx_enabled?"Sonidos activados":"Sonidos silenciados");
                return;
            }
            if (mx >= 310 && mx <= 476) { play_ui_chime(); show_toast("Probando sonido..."); return; }
            if(mx>=488 && mx<=700){
#ifdef PLNK_EMBEDDED
                if(!g_music_available){show_toast("Música no disponible");return;}
                if(!save_interface_audio(g_sfx_enabled,!g_music_enabled)){show_toast("No se pudo guardar el ajuste");return;}
#endif
                g_music_enabled=!g_music_enabled;
                show_toast(g_music_enabled?"Música activada":"Música silenciada");
                return;
            }
#ifdef PLNK_EMBEDDED
            if(mx>=712 && mx<=916){
                plnk_audio_probe_mic();
                show_toast("Habla durante la prueba del micrófono");
                return;
            }
#endif
        }
        if (my >= 864 && my <= 904) {
            if (mx >= 88 && mx <= 198) { step_volume(-10); return; }
            if (mx >= 212 && mx <= 322) { step_volume(10); return; }
            if (mx >= 340 && mx <= 540) { cycle_mode(); return; }
            if (mx >= 552 && mx <= 752) { cycle_out(); return; }
        }
        if (my >= 774 && my <= 820) {
            if (mx >= 1000 && mx <= 1210) {
#ifdef PLNK_EMBEDDED
                if(local_account()) {
                    if(!g_live.can_refresh)show_toast("Vincula tu cuenta con Introducir código");
                    else show_toast(plnk_refresh_async()?"Error al renovar":"Comprobando sesión");
                    return;
                }
#endif
                char r[256]; if (plnk_http_post("/api/psn/login", "{}", r, sizeof(r))) { show_toast("No se pudo renovar la sesión"); return; } fetch_live(); reload_session=true; show_toast(g_live.logged_in?"Sesión revalidada":"Comprobando la sesión"); return; }
            if (mx >= 1226 && mx <= 1436) { g_osk_mode = 3; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_show_cursor = false; return; }
            if (mx >= 1452 && mx <= 1632) { g_confirm_logout = true; return; }
        }
    }
}
} // namespace

int main() {
    init_srgb_lut();

    int video = sceVideoOutOpen(0xff, 0, 0, nullptr); if (video < 0) halt("PartyLink: VideoOutOpen failed");
    std::size_t pool = sceKernelGetDirectMemorySize(); std::int64_t phys = 0;
    if (sceKernelAllocateDirectMemory(0, static_cast<std::int64_t>(pool), kMemoryBytes, kMemoryAlign, kMemTypeWcGarlic, &phys) < 0) halt("PartyLink: AllocDirectMemory failed");
    void *mapped = nullptr;
    if (sceKernelMapDirectMemory(&mapped, kMemoryBytes, kMapProt, 0, phys, kMemoryAlign) < 0 || !mapped) halt("PartyLink: MapDirectMemory failed");

    std::uint8_t *fbs[2] = {static_cast<std::uint8_t *>(mapped), static_cast<std::uint8_t *>(mapped) + kFrameBytes};
    g_video_out = video; g_fbs[0] = fbs[0]; g_fbs[1] = fbs[1]; g_flip_cur = 0;
    // Present a small, asset-independent Vice City loading mark before any file I/O.
    for (auto &pixel : g_canvas) pixel = 0x070b19u;
    for (int bar = 0; bar < 7; ++bar) {
        const int half = 10 + (bar < 4 ? bar : 6 - bar) * 9;
        fill_round_rect(kW/2 - 52 + bar*16, kH/2 - half, 8, half*2, 4,
                        lerp_rgb(kThemes[0].c1, kThemes[0].c2, bar, 6), 255);
    }
    blit_full_fb(fbs[0]);
    std::array<VideoBuffer, 2> buffers{{{fbs[0], nullptr, nullptr, nullptr}, {fbs[1], nullptr, nullptr, nullptr}}};
    VideoAttribute attr{}; (void)sceVideoOutSetFlipRate(video, 0);
    sceVideoOutSetBufferAttribute2(&attr, kPixelFormatRgba8Srgb, 0, kW, kH, 0, 0, 0);
    if (sceVideoOutRegisterBuffers2(video, 0, 0, buffers.data(), 2, &attr, 0, nullptr) < 0) halt("PartyLink: RegisterBuffers2 failed");
    if (sceVideoOutSubmitFlip(video, 0, 1, 1) < 0) halt("PartyLink: SubmitFlip failed");
    (void)sceVideoOutWaitVblank(video);

    (void)sceSystemServiceHideSplashScreen();
    auto load_font = [](const char *path, std::uint8_t *&bytes, stbtt_fontinfo &font) {
        std::size_t size = 0;
        bytes = load_file_bytes(path, &size);
        if (!bytes) return false;
        // stb_truetype does not take a length. Check the sfnt directory before using it.
        auto u32 = [&](std::size_t i) {
            return (std::uint32_t(bytes[i]) << 24) | (std::uint32_t(bytes[i+1]) << 16)
                 | (std::uint32_t(bytes[i+2]) << 8) | bytes[i+3];
        };
        bool valid = size >= 12;
        const std::size_t tables = valid ? (bytes[4] << 8) + bytes[5] : 0;
        valid = valid && tables > 0 && tables <= (size - 12) / 16;
        for (std::size_t i = 0; valid && i < tables; ++i) {
            const auto offset = u32(20 + i*16);
            valid = offset <= size && u32(24 + i*16) <= size - offset;
        }
        if (valid && stbtt_InitFont(&font, bytes, 0)) return true;
        std::free(bytes);
        bytes = nullptr;
        return false;
    };
    g_has_reg = load_font("/app0/assets/fonts/font_reg.ttf", g_font_reg_buf, g_font_reg);
    g_has_bold = load_font("/app0/assets/fonts/font_bold.ttf", g_font_bold_buf, g_font_bold);
    if (!g_has_reg && g_has_bold) { g_font_reg = g_font_bold; g_has_reg = true; }
    studio::load();
#ifdef PLNK_EMBEDDED
    load_interface_audio();
#endif
    build_background();
    render_ui();
    blit_full_fb(fbs[1]);
    if (sceVideoOutSubmitFlip(video, 1, 1, 1) < 0) halt("PartyLink: UI flip failed");
    (void)sceVideoOutWaitVblank(video);
    load_avatars("/app0/assets/images/avatars.dat");
    int user_id = 0xff; int uinit = sceUserServiceInitialize(nullptr);
    if (uinit == 0 || uinit == kAlreadyInitialized) (void)sceUserServiceGetInitialUser(&user_id);
    int pad = -1; (void)scePadInit();
    for (int i = 0; i < 20; ++i) { pad = scePadOpen(user_id, 0, 0, nullptr); if (pad >= 0) break; (void)sceKernelUsleep(50000); }
    g_pad_ok = (pad >= 0);
#ifdef PLNK_EMBEDDED
    size_t ambient_bytes=0;
    auto *ambient_data=load_file_bytes("/app0/assets/audio/ambient.pcm",&ambient_bytes);
    if(ambient_data && ambient_bytes>=4 && ambient_bytes%4==0 && ambient_bytes<=5760000){
        g_music_available=true;
        plnk_audio_music_asset(reinterpret_cast<const short *>(ambient_data),ambient_bytes/4);
    }else std::free(ambient_data);
#endif

    load_notif_settings();
    fetch_live();
    sync_notif_settings_to_daemon();
    int startup=0;
    std::uint64_t next_load=mono_ms()+80, next_refresh=0;

#ifdef PLNK_EMBEDDED
    if(g_live.daemon_ok && g_live.can_refresh && !g_live.logged_in && plnk_internal_active()){
        if(!plnk_refresh_async())next_refresh=mono_ms()+60000;
    }
#endif
    std::uint32_t prev_btn = 0; std::uint64_t last_live = 0, last_input = 0, last_retry = mono_ms(), last_bg_task = 0;
    std::uint32_t dpad_hold = 0; std::uint64_t dpad_repeat_at = 0; int dpad_repeat_ms = 180;
    bool touch_active = false; std::uint8_t touch_id = 0; int touch_lx = 0, touch_ly = 0;
    Motion motion; int &flip_idx = g_flip_cur;
    bool ui_dirty = true, spec_dirty = false, cursor_dirty = false, toast_was_on = false;

    for (;;) {
        std::uint64_t now = mono_ms(); bool moving_stick = false;
        bool toast_on = (g_toast_msg[0] && now < g_toast_until);
        if (toast_was_on && !toast_on) ui_dirty = true; toast_was_on = toast_on;

        if (pad >= 0) {
            static RawPadSample last_s{};
            static bool have_pad = false;
            RawPadSample samples[64]; int n = scePadRead(pad, samples, 64);
            if (n > 0) { last_s = samples[n - 1]; have_pad = true; }
            if (have_pad) {
                const RawPadSample &s = last_s;
                std::uint32_t hit = (n > 0) ? (s.buttons & ~prev_btn) : 0u;
                if (n > 0) prev_btn = s.buttons;
                {
                    const std::uint32_t held = s.buttons & (kBtnUp | kBtnDown | kBtnLeft | kBtnRight);
                    const std::uint32_t dir = (held & (held - 1)) ? 0 : held; // single direction only
                    if (dir == 0 || dir != dpad_hold) {
                        dpad_hold = dir;
                        dpad_repeat_ms = 75;
                        dpad_repeat_at = now + 420ULL;
                    } else if (now >= dpad_repeat_at) {
                        hit |= dir;
                        dpad_repeat_at = now + static_cast<std::uint64_t>(dpad_repeat_ms);
                        if (dpad_repeat_ms > 38) dpad_repeat_ms -= 10;
                        if (dpad_repeat_ms < 38) dpad_repeat_ms = 38;
                    }
                }
#ifdef PLNK_EMBEDDED
                constexpr std::uint32_t kSfxBtns = kBtnUp | kBtnRight | kBtnDown | kBtnLeft |
                    kBtnL1 | kBtnR1 | kBtnL2 | kBtnR2 | kBtnTouchPad | kBtnTriangle | kBtnCircle | kBtnCross | kBtnSquare;
                if((hit & kSfxBtns) && g_sfx_enabled) plnk_audio_button();
#endif
                if(movie_path[0]) {
                    if(hit & kBtnCircle) { close_movie(nullptr); ui_dirty=true; }
                    else if(hit & kBtnL2) {
                        if(clip_streaming) seek_clip_stream(-5000);
                        else movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & kBtnR2) {
                        if(clip_streaming) seek_clip_stream(5000);
                        else movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & kBtnLeft) {
                        movie_ui_focus=(movie_ui_focus+6)%7;
                        movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & kBtnRight) {
                        movie_ui_focus=(movie_ui_focus+1)%7;
                        movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & (kBtnUp | kBtnDown)) {
                        movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & kBtnSquare) {
                        movie_muted=!movie_muted;
#ifdef PLNK_EMBEDDED
                        plnk_audio_mute_media(movie_muted);
#endif
                        movie_osd_until=now+4500ULL;
                        movie_osd_dirty=true;
                    } else if(hit & kBtnCross) {
                        if(!movie_paused && now >= movie_osd_until) {
                            movie_osd_until=now+4500ULL;
                            movie_osd_dirty=true;
                        } else {
                            if(movie_ui_focus==0) { if(clip_streaming) seek_clip_stream(-5000); movie_osd_dirty=true; }
                            else if(movie_ui_focus==1 && (clip_streaming || movie_bytes)) {
                                if(!movie_paused) { movie_paused=true; movie_paused_at=now; }
                                else { movie_paused=false; if (now >= movie_paused_at) movie_start += (now - movie_paused_at); }
                                movie_osd_until=now+4500ULL;
                                movie_osd_dirty=true;
                            } else if(movie_ui_focus==2) { if(clip_streaming) seek_clip_stream(5000); movie_osd_dirty=true; }
                            else if(movie_ui_focus==3) {
                                movie_muted=!movie_muted;
#ifdef PLNK_EMBEDDED
                                plnk_audio_mute_media(movie_muted);
#endif
                                movie_osd_until=now+4500ULL;
                                movie_osd_dirty=true;
                            } else if(movie_ui_focus==4) { step_volume(-10); movie_osd_until=now+4500ULL; movie_osd_dirty=true; }
                            else if(movie_ui_focus==5) { step_volume(10); movie_osd_until=now+4500ULL; movie_osd_dirty=true; }
                            else if(movie_ui_focus==6) { close_movie(nullptr); ui_dirty=true; }
                        }
                    }
                    hit=0;
                }
                if(watching && (hit & kBtnCircle)) { stop_video("Visor cerrado"); ui_dirty=true; hit=0; }
                if (!watching && !movie_path[0]) {
                if (photo) {
                    if(hit & (kBtnCircle|kBtnCross)) { free_photo(); g_photo_idx=-1; ui_dirty=true; }
                    else if(hit & (kBtnLeft|kBtnL1)) { step_photo(1); ui_dirty=true; }
                    else if(hit & (kBtnRight|kBtnR1)) { step_photo(-1); ui_dirty=true; }
                    else { (void)sceKernelUsleep(4000); continue; }
                    hit=0;
                }
                int lx = static_cast<int>(s.left_x) - 128, ly = static_cast<int>(s.left_y) - 128;
                auto elapsed = now - last_input;
                float dt = static_cast<float>(elapsed > 50 ? 50 : elapsed) * .001f;
                last_input = now;
                if (motion.move(lx, ly, dt)) {
                    moving_stick = true;
                    if (!g_show_cursor) ui_dirty = true;
                    g_show_cursor = true;
                    g_mx = static_cast<int>(motion.x); g_my = static_cast<int>(motion.y);
                    cursor_dirty = g_mx != g_prev_mx || g_my != g_prev_my;
                }
                // DualSense touchpad as laptop trackpad (verified ScePadTouchData at offset 0x34)
                if (s.touch_data.fingers == 1 || s.touch_data.fingers == 2) {
                    const auto &tp = s.touch_data.touch[0];
                    if (tp.x <= 1920u && tp.y <= 1080u) {
                        if (touch_active && touch_id == tp.id) {
                            const int dx = static_cast<int>(tp.x) - touch_lx;
                            const int dy = static_cast<int>(tp.y) - touch_ly;
                            const int adx = dx < 0 ? -dx : dx;
                            const int ady = dy < 0 ? -dy : dy;
                            if ((adx + ady) >= 2 && adx <= 180 && ady <= 180) {
                                // Smooth laptop-like sensitivity scaling across 1920x1080
                                const float sens = 1.45f;
                                motion.x += static_cast<float>(dx) * sens;
                                motion.y += static_cast<float>(dy) * sens;
                                if (motion.x < 4.0f) motion.x = 4.0f;
                                if (motion.x > 1900.0f) motion.x = 1900.0f;
                                if (motion.y < 4.0f) motion.y = 4.0f;
                                if (motion.y > 1058.0f) motion.y = 1058.0f;
                                moving_stick = true;
                                if (!g_osk_mode || (adx + ady) >= 5) {
                                    if (!g_show_cursor) ui_dirty = true;
                                    g_show_cursor = true;
                                }
                                g_mx = static_cast<int>(motion.x);
                                g_my = static_cast<int>(motion.y);
                                cursor_dirty = (g_mx != g_prev_mx || g_my != g_prev_my);
                            }
                        }
                        touch_active = true;
                        touch_id = tp.id;
                        touch_lx = static_cast<int>(tp.x);
                        touch_ly = static_cast<int>(tp.y);
                    } else {
                        touch_active = false;
                    }
                } else {
                    touch_active = false;
                }
                // Smooth pixel scrolling inside Chats messages panel (zero stepped jumps)
                int ry_raw = static_cast<int>(s.right_y) - 128;
                float ry_str = Motion::strength(static_cast<float>(ry_raw < 0 ? -ry_raw : ry_raw));
                if (g_tab == 1 && ry_str > 0.0f && !g_osk_mode && g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout) {
                    bool over_chats = g_show_cursor ? (g_mx < 626) : (g_col == 0);
                    if (!over_chats) {
                        float delta = (ry_raw < 0 ? 1.0f : -1.0f) * (2.5f + 22.0f * ry_str * ry_str) * (dt * 60.0f);
                        g_chat_scroll_px += delta;
                        if (g_chat_scroll_px < 0.0f) g_chat_scroll_px = 0.0f;
                        ui_dirty = true;
                    }
                }
                int dir = motion.scroll(ry_raw, dt);
                if (dir && !g_osk_mode && g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout) {
                    if (g_tab == 0) {
                        bool over_left = g_show_cursor ? (g_mx < 954) : (g_col == 0);
                        if (over_left && g_show_cursor && g_my<388 && g_party_count>2) { first_party+=dir; if(first_party<0) first_party=0; if(first_party>g_party_count-2) first_party=g_party_count-2; }
                        else if (over_left) { g_scroll_g += dir; if (g_scroll_g < 0) g_scroll_g = 0; if (g_scroll_g > g_vis_group_count - 3) g_scroll_g = g_vis_group_count > 3 ? g_vis_group_count - 3 : 0; }
                        else { g_scroll_f += dir; if (g_scroll_f < 0) g_scroll_f = 0; if (g_scroll_f > g_vis_friend_count - 8) g_scroll_f = g_vis_friend_count > 8 ? g_vis_friend_count - 8 : 0; }
                        ui_dirty = true;
                    } else if (g_tab == 1) {
                        bool over_chats = g_show_cursor ? (g_mx < 626) : (g_col == 0);
                        if (over_chats) { g_scroll_c += dir; if (g_scroll_c < 0) g_scroll_c = 0; if (g_scroll_c > g_vis_group_count - 10) g_scroll_c = g_vis_group_count > 10 ? g_vis_group_count - 10 : 0; ui_dirty = true; }
                    } else if (g_tab == 2) {
                        g_scroll_p += dir;
                        if (g_scroll_p < 0) g_scroll_p = 0;
                        ui_dirty = true;
                    }
                }


                if ((hit & (kBtnUp | kBtnDown | kBtnLeft | kBtnRight)) && g_show_cursor) { g_show_cursor = false; ui_dirty = true; }
                // DualSense physical touchpad click = left mouse click (avoid guessing raw touch coordinates inside reserved0)
                if (hit & kBtnTouchPad) {
                    g_show_cursor = true;
                    if (studio::open && !g_osk_mode) studio::studio_click(g_mx, g_my, false);
                    else handle_cursor_click(g_mx, g_my);
                    ui_dirty = true;
                    hit &= ~kBtnTouchPad;
                }
                static int prev_osk_mode = 0;
                if (g_osk_mode != 0 && prev_osk_mode == 0) {
                    g_osk_pos = static_cast<int>(std::strlen(g_osk_buf));
                }
                prev_osk_mode = g_osk_mode;
                if (g_osk_mode == 1 && (hit & kBtnTriangle)) {
                    g_osk_stickers = !g_osk_stickers;
                    ui_dirty = true;
                }
                if (g_osk_mode == 1 && g_osk_stickers && (hit & (kBtnL1 | kBtnR1))) {
                    g_stk_pack ^= 1;
                    g_stk_sel = 0;
                    ui_dirty = true;
                }
                if (g_osk_mode && !g_osk_stickers && (hit & (kBtnL2|kBtnR2))) {
                    auto next=(hit & kBtnL2)?symbol_keys:upper_keys;
                    kOskRows=kOskRows==next?lower_keys:next;
                    ui_dirty=true;
                }
                if (g_osk_mode && !g_osk_stickers && (hit & (kBtnL1|kBtnR1))) {
                    int bl = static_cast<int>(std::strlen(g_osk_buf));
                    if (g_osk_pos < 0) g_osk_pos = 0;
                    if (g_osk_pos > bl) g_osk_pos = bl;
                    if ((hit & kBtnL1) && g_osk_pos > 0) --g_osk_pos;
                    if ((hit & kBtnR1) && g_osk_pos < bl) ++g_osk_pos;
                    ui_dirty = true;
                }
                if (g_osk_mode && (hit & kBtnCircle)) { g_osk_mode=0; g_osk_stickers=false; g_osk_buf[0]=0; g_osk_pos=0; ui_dirty=true; }
                else if (g_osk_mode != 0 && (hit & (kBtnUp | kBtnDown | kBtnLeft | kBtnRight | kBtnSquare | kBtnCross))) {
                    if (hit & (kBtnUp | kBtnDown | kBtnLeft | kBtnRight)) g_show_cursor = false;
                    if (g_show_cursor && (hit & kBtnCross)) {
                        handle_cursor_click(g_mx, g_my); ui_dirty = true;
                    } else if (g_osk_mode == 1 && g_osk_stickers) {
                        const int start_i = (g_stk_pack == 0) ? 0 : 12;
                        const int cnt = (g_stk_pack == 0) ? 12 : (kStickerCount - 12);
                        if (hit & kBtnUp) { g_stk_sel = (g_stk_sel + cnt - 4) % cnt; ui_dirty = true; }
                        if (hit & kBtnDown) { g_stk_sel = (g_stk_sel + 4) % cnt; ui_dirty = true; }
                        if (hit & kBtnLeft) { g_stk_sel = (g_stk_sel + cnt - 1) % cnt; ui_dirty = true; }
                        if (hit & kBtnRight) { g_stk_sel = (g_stk_sel + 1) % cnt; ui_dirty = true; }
                        if (hit & kBtnCross) { send_sticker_idx(start_i + g_stk_sel); ui_dirty = true; }
                    } else {
                        if (hit & kBtnUp) { g_osk_row = (g_osk_row + 4) % 5; int ml = g_osk_row == 4 ? 4 : static_cast<int>(std::strlen(kOskRows[g_osk_row])); if (g_osk_col >= ml) g_osk_col = ml - 1; ui_dirty = true; }
                        if (hit & kBtnDown) { g_osk_row = (g_osk_row + 1) % 5; int ml = g_osk_row == 4 ? 4 : static_cast<int>(std::strlen(kOskRows[g_osk_row])); if (g_osk_col >= ml) g_osk_col = ml - 1; ui_dirty = true; }
                        if (hit & kBtnLeft) { int ml = g_osk_row == 4 ? 4 : static_cast<int>(std::strlen(kOskRows[g_osk_row])); g_osk_col = (g_osk_col + ml - 1) % ml; ui_dirty = true; }
                        if (hit & kBtnRight) { int ml = g_osk_row == 4 ? 4 : static_cast<int>(std::strlen(kOskRows[g_osk_row])); g_osk_col = (g_osk_col + 1) % ml; ui_dirty = true; }
                        if (hit & kBtnSquare) { osk_press_key(4, 1); ui_dirty = true; }
                        if (hit & kBtnCross) { osk_press_key(g_osk_row, g_osk_col); ui_dirty = true; }
                    }
                } else if (g_osk_mode) { /* keep keyboard modal */ }
                else if (studio::open && !g_osk_mode) {
                    if (g_show_cursor && (hit & kBtnCross)) {
                        studio::studio_click(g_mx, g_my, false);
                        ui_dirty = true;
                    } else if (g_show_cursor && (s.buttons & kBtnCross) && moving_stick) {
                        studio::studio_click(g_mx, g_my, true);
                        ui_dirty = true;
                    } else if (hit) {
                        studio::studio_input(hit);
                        ui_dirty = true;
                    }
                }
                else if (g_show_cursor && (hit & kBtnCross)) { handle_cursor_click(g_mx, g_my); ui_dirty = true; }
                else if (g_confirm_logout) {
                    if (hit & kBtnCross) { sign_out_confirmed(); ui_dirty = true; }
                    else if (hit & kBtnCircle) { g_confirm_logout = false; ui_dirty = true; }
                } else if (g_profile_idx >= 0) {
                    if (g_profile_confirm != 0) {
                        if (hit & kBtnCircle) { g_profile_confirm = 0; ui_dirty = true; }
                        else if ((hit & kBtnCross) && g_profile_idx < g_vis_friend_count) {
                            auto person = g_vis_friends[g_profile_idx];
                            int act = g_profile_confirm;
                            g_profile_confirm = 0; g_profile_idx = -1;
                            if (act == 1) remove_friend_by_id(person.id);
                            else block_user_by_id(person.id);
                            ui_dirty = true;
                        }
                    } else {
                        if (hit & kBtnLeft) { g_profile_btn=(g_profile_btn+5)%6; ui_dirty=true; }
                        else if (hit & kBtnRight) { g_profile_btn=(g_profile_btn+1)%6; ui_dirty=true; }
                        else if (hit & (kBtnUp | kBtnDown)) { g_profile_btn = (g_profile_btn + 3) % 6; ui_dirty = true; }
                        else if (hit & kBtnCircle) { g_profile_idx = -1; ui_dirty = true; }
                        else if ((hit & kBtnCross) && g_profile_idx<g_vis_friend_count) {
                            auto person=g_vis_friends[g_profile_idx]; int btn=g_profile_btn;
                            if(btn==0) { g_profile_idx=-1; open_dm_with(person.id); }
                            else if(btn==1) { g_profile_idx=-1; invite_friend_to_party(person.id); }
                            else if(btn==2) { toggle_friend_fav_by_id(person.id); }
                            else if(btn==3) { g_profile_confirm = 1; }
                            else if(btn==4) { g_profile_confirm = 2; }
                            else { g_profile_idx=-1; }
                            ui_dirty=true;
                        }
                    }
                } else if (g_confirm_group_idx >= 0) {
                    if ((hit & kBtnLeft) || (hit & kBtnRight)) { g_confirm_group_btn ^= 1; ui_dirty = true; }
                    else if (hit & kBtnCross) {
                        int btn=g_confirm_group_btn, idx=g_confirm_group_idx; g_confirm_group_idx = -1;
                        if(btn==0) start_group_idx(idx);
                        ui_dirty = true;
                    }
                    else if (hit & kBtnCircle) { g_confirm_group_idx = -1; ui_dirty = true; }
                } else {
                    if (hit & kBtnCircle) { if(g_header_focus>=0) { g_header_focus=-1; ui_dirty=true; } else { g_tab=0; g_col=g_sel=0; g_header_focus=-1; g_show_cursor=false; ui_dirty=true; } }
                    if (hit & kBtnL1) { g_header_focus=-1; g_tab = (g_tab + 3) % 4; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0 && !loaded_group[0]) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } ui_dirty = true; }
                    if (hit & kBtnR1) { g_header_focus=-1; g_tab = (g_tab + 1) % 4; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0 && !loaded_group[0]) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } ui_dirty = true; }
                    if (hit & kBtnSquare) { toggle_mute(); ui_dirty = true; }
#ifdef PLNK_EMBEDDED
                    if (g_tab == 2 && local_account() && (hit & kBtnR3)) {
                        show_toast(plnk_export_voice_log() == 0 ? "Registro exportado: PartyLink-voz.txt" : "No se pudo exportar el registro");
                        ui_dirty = true;
                    }
#endif
                    auto header_max = [&]() { return g_live.daemon_ok ? 6 : 4; };
                    if (g_header_focus >= 0) {
                        if (hit & kBtnLeft) { g_header_focus = (g_header_focus + header_max() - 1) % header_max(); ui_dirty = true; }
                        if (hit & kBtnRight) { g_header_focus = (g_header_focus + 1) % header_max(); ui_dirty = true; }
                        if (hit & kBtnDown) { g_header_focus = -1; ui_dirty = true; }
                        if (hit & kBtnUp) { ui_dirty = true; }
                        if (hit & kBtnCross) {
                            if (g_header_focus < 4) { g_tab = g_header_focus; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } g_header_focus = -1; }
                            else if (g_header_focus == 4) toggle_mute();
                            else if (g_header_focus == 5) toggle_deaf();
                            ui_dirty = true;
                        }
                    } else if (g_tab == 0) {
                        const int max_actions = g_col ? 4 : 6; // body + ★, Chat, Ocultar, Iniciar, Unirse
                        if (hit & kBtnLeft) {
                            if (g_row_action > 0) g_row_action--;
                            else { g_col ^= 1; g_sel = 0; g_row_action = 0; }
                            ui_dirty = true;
                        } else if (hit & kBtnRight) {
                            if (g_row_action + 1 < max_actions) g_row_action++;
                            else { g_col ^= 1; g_sel = 0; g_row_action = 0; }
                            ui_dirty = true;
                        }
                        if (hit & kBtnUp) { if (g_sel > 0) --g_sel; else g_header_focus = g_tab; ui_dirty = true; }
                        if (hit & kBtnDown) { if (g_sel+1 < (g_col ? g_vis_friend_count : g_vis_group_count)) ++g_sel; ui_dirty = true; }
                        if (hit & (kBtnUp|kBtnDown|kBtnLeft|kBtnRight)) {
                            if(g_row_action>=max_actions) g_row_action=max_actions-1;
                            int &offset = g_col ? g_scroll_f : g_scroll_g;
                            int rows = g_col ? 8 : 3;
                            if (g_sel < offset) offset = g_sel;
                            if (g_sel >= offset+rows) offset = g_sel-rows+1;
                        }
                        if (hit & kBtnTriangle && g_col == 1 && g_sel < g_vis_friend_count) { toggle_friend_fav_by_id(g_vis_friends[g_sel].id); ui_dirty = true; }
                        if (hit & kBtnCross) {
                            if (g_col == 0 && g_sel < g_vis_group_count) {
                                if (g_row_action == 1) { const char *gid=g_vis_groups[g_sel].gid; for(int k=0;k<g_group_count;++k) if(!std::strcmp(g_groups[k].gid,gid)) g_groups[k].fav^=1; save_favs_to_server(); rebuild_vis_groups(); show_toast("Grupo favorito actualizado"); }
                                else if (g_row_action == 2) { g_cur_chat=g_sel; g_tab=1; fetch_msgs(g_sel); }
                                else if (g_row_action == 3) { hide_group_by_id(g_vis_groups[g_sel].gid); }
                                else if (g_row_action == 4) {
                                    if (find_active_party_for(g_vis_groups[g_sel]) >= 0) show_toast("Este grupo ya está iniciado. Pulsa Unirse");
                                    else { g_confirm_group_idx = g_sel; g_confirm_group_btn = 0; }
                                }
                                else if (g_row_action == 5) {
                                    int api = find_active_party_for(g_vis_groups[g_sel]);
                                    if (api < 0) show_toast("No hay grupo activo. Pulsa Iniciar");
                                    else if (current_session[0] && !std::strcmp(current_session, g_parties[api].sid)) { g_tab = 2; g_gfocus = 3; }
                                    else { g_confirm_group_idx = g_sel; g_confirm_group_btn = 0; }
                                }
                                else { g_confirm_group_idx = g_sel; g_confirm_group_btn = 0; }
                            } else if (g_col == 1 && g_sel < g_vis_friend_count) {
                                if (g_row_action == 1) { toggle_friend_fav_by_id(g_vis_friends[g_sel].id); }
                                else if (g_row_action == 2) { open_dm_with(g_vis_friends[g_sel].id); }
                                else if (g_row_action == 3) { invite_friend_to_party(g_vis_friends[g_sel].id); }
                                else { open_friend_profile(g_sel); }
                            } else { fetch_favs(); fetch_friends(); fetch_groups(); }
                            ui_dirty = true;
                        }
                    } else if (g_tab == 1) {
                        if (hit & kBtnR3) { join_or_find_chat_party(); ui_dirty=true; }
                        if ((hit & kBtnRight) && photo_count) { open_attachment(photos[0].index); ui_dirty=true; }
                        if (hit & kBtnUp) { if (g_cur_chat > 0) { --g_cur_chat; chat_fetch_due = now + 180ULL; } else g_header_focus = g_tab; ui_dirty = true; }
                        if (hit & kBtnDown) { if (g_cur_chat + 1 < g_vis_group_count) { ++g_cur_chat; chat_fetch_due = now + 180ULL; } ui_dirty = true; }
                        if (hit & (kBtnUp|kBtnDown)) {
                            if (g_cur_chat < g_scroll_c) g_scroll_c=g_cur_chat;
                            if (g_cur_chat >= g_scroll_c+10) g_scroll_c=g_cur_chat-9;
                        }
                        if (hit & kBtnTriangle && g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) { const char *gid = g_vis_groups[g_cur_chat].gid; for (int k = 0; k < g_group_count; ++k) if (std::strcmp(g_groups[k].gid, gid) == 0) g_groups[k].fav ^= 1; save_favs_to_server(); rebuild_vis_groups(); show_toast("Favorito actualizado"); ui_dirty = true; }
                        if ((hit & kBtnCross) && g_cur_chat>=0 && g_cur_chat<g_vis_group_count) { g_osk_mode = 1; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_show_cursor = false; ui_dirty = true; }
                    } else if (g_tab == 2) {
                        if (hit & kBtnTriangle) { toggle_deaf(); ui_dirty = true; }
                        auto vclamp=[&](){ int pa=g_peer_count*3; if(g_gfocus>=20 && g_gfocus-20>=pa) g_gfocus=pa>0?20:0; };
                        if (hit & kBtnLeft) {
                            if(g_gfocus<=3) g_gfocus=(g_gfocus+3)%4;
                            else if(g_gfocus==4 && current_session[0]) g_gfocus=9;
                            else if(g_gfocus==9) g_gfocus=6;
                            else if(g_gfocus<=6) g_gfocus=4+((g_gfocus-4+2)%3);
                            else if(g_gfocus==10) g_gfocus=8;
                            else if(g_gfocus==11) g_gfocus=10;
                            else if(g_gfocus==7) g_gfocus=11;
                            else if(g_gfocus==8) g_gfocus=7;
                            else { int i=g_gfocus-20; g_gfocus=20+(i%3==0?i+2:i-1); }
                            ui_dirty=true;
                        } else if (hit & kBtnRight) {
                            if(g_gfocus<=3) g_gfocus=(g_gfocus+1)%4;
                            else if(g_gfocus==6 && current_session[0]) g_gfocus=9;
                            else if(g_gfocus==9) g_gfocus=4;
                            else if(g_gfocus<=6) g_gfocus=4+((g_gfocus-4+1)%3);
                            else if(g_gfocus==10) g_gfocus=11;
                            else if(g_gfocus==11) g_gfocus=7;
                            else if(g_gfocus==7) g_gfocus=8;
                            else if(g_gfocus==8) g_gfocus=10;
                            else { int i=g_gfocus-20; g_gfocus=20+(i%3==2?i-2:i+1); }
                            ui_dirty=true;
                        } else if (hit & kBtnUp) {
                            if(g_gfocus>=20) { int col=(g_gfocus-20)%3; g_gfocus=(col==0)?10:(col==1?7:8); }
                            else if(g_gfocus==10) g_gfocus=0;
                            else if(g_gfocus==11) g_gfocus=1;
                            else if(g_gfocus==7) g_gfocus=2;
                            else if(g_gfocus==8) g_gfocus=3;
                            else if(g_gfocus<=3) g_gfocus=4+(g_gfocus<2?0:(g_gfocus==2?1:2));
                            else if(g_gfocus==9) g_header_focus=g_tab;
                            else g_header_focus=g_tab;
                            ui_dirty=true;
                        } else if (hit & kBtnDown) {
                            if(g_gfocus==9) g_gfocus=0;
                            else if(g_gfocus>=4 && g_gfocus<=6) g_gfocus=(g_gfocus==4?0:(g_gfocus==5?1:3));
                            else if(g_gfocus<=3) g_gfocus=(g_gfocus==0?10:(g_gfocus==1?11:(g_gfocus==2?7:8)));
                            else if(g_gfocus==10 || g_gfocus==11 || g_gfocus==7 || g_gfocus==8) { if(g_peer_count>0) g_gfocus=20+((g_gfocus==8)?2:0); }
                            else { int i=g_gfocus-20, row=i/3, col=i%3; if(row+1<g_peer_count) g_gfocus=20+(row+1)*3+col; }
                            ui_dirty=true;
                        }
                        vclamp();
                        if (!watching && (hit & kBtnCross)) {
                            if (g_gfocus == 0) cycle_mode();
                            else if (g_gfocus == 1) cycle_out();
                            else if (g_gfocus == 2) toggle_mute();
                            else if (g_gfocus == 3) voice_action();
                            else if (g_gfocus == 4) { show_toast("Actualizando..."); flush_ui_now(); fetch_parties(false, "__fast__"); sync_session(); stream_index=0; }
                            else if (g_gfocus == 5) {
                                int cur_streams = 0;
                                for (int pi = 0; pi < g_party_count; ++pi)
                                    if (current_session[0] && !std::strcmp(g_parties[pi].sid, current_session)) { cur_streams = g_parties[pi].count; break; }
                                if (cur_streams > 1) ++stream_index;
                            }
                            else if (g_gfocus == 6) { if (selected_stream() != nullptr) watch_video(); }
                            else if (g_gfocus == 9 && current_session[0]) leave_current_party();
                            else if (g_gfocus == 10) step_mic_gain(-10);
                            else if (g_gfocus == 11) step_mic_gain(10);
                            else if (g_gfocus == 7) step_volume(-10);
                            else if (g_gfocus == 8) step_volume(10);
                            else if (g_gfocus >= 20) { int i=g_gfocus-20,p=i/3,a=i%3; if(p<g_peer_count){ if(a==0)adjust_peer(p,-10); else if(a==1)adjust_peer(p,10); else adjust_peer(p,0);} }
                            ui_dirty = true;
                        }
                    } else {
                        if(hit & kBtnTriangle){ studio::begin(); ui_dirty=true; }
                        else if(hit & (kBtnLeft|kBtnRight|kBtnUp|kBtnDown)) {
                            int row=0; constexpr int first[]={0,4,8,13,16,20,24,27}; while(row<5 && g_sel>=first[row+1]) ++row;
                            if((hit&kBtnUp) && row==0) g_header_focus=g_tab;
                            else g_sel=setting_move(g_sel,!!(hit&kBtnRight)-!!(hit&kBtnLeft),!!(hit&kBtnDown)-!!(hit&kBtnUp));
                            ui_dirty=true;
                        }
                        if(!studio::open && (hit & kBtnCross)) {
                            if(g_sel<8) handle_cursor_click(110+438*(g_sel%4),290+116*(g_sel/4));
                            else if(g_sel<27) { auto box=controls[g_sel-8]; handle_cursor_click(box.x+box.w/2,box.y+box.h/2); }
                            ui_dirty=true;
                        }
                    }
                }
            }
        }

        }
        if (chat_fetch_due && g_tab == 1 && !movie_path[0] && !watching && now >= chat_fetch_due) {
            chat_fetch_due = 0;
            if (g_cur_chat >= 0 && g_cur_chat < g_vis_group_count) {
                fetch_msgs(g_cur_chat);
                ui_dirty = true;
            }
        }
        if(movie_path[0]) {
            if(ui_dirty) {
                render_ui(); blit_full_fb(fbs[flip_idx]);
                (void)sceVideoOutSubmitFlip(video, flip_idx, 1, 1); (void)sceVideoOutWaitVblank(video); flip_idx ^= 1;
                ui_dirty=false;
            }
            else if(clip_streaming) {
                for (int pulls = 0; pulls < 2 && !clip_stream_eof && ts_buffered() < 768u * 1024u; ++pulls) {
                    static std::uint8_t sbuf[12u + 65424u];
                    char spath[96]; std::size_t sn = 0;
                    std::snprintf(spath, sizeof(spath), "/api/psn/clip_stream/read?cursor=%llu",
                                  static_cast<unsigned long long>(clip_stream_cursor));
                    if (plnk_http_get_bin(spath, sbuf, sizeof(sbuf), &sn) == 0 && sn >= 12u) {
                        std::uint64_t next_c = 0; std::uint32_t fl = 0;
                        std::memcpy(&next_c, sbuf, 8);
                        std::memcpy(&fl, sbuf + 8, 4);
                        clip_stream_cursor = next_c;
                        if (sn > 12u) {
                            (void)ts_feed(sbuf + 12, sn - 12u);
                            clip_stream_last_rx = now;
                        } else {
                            break;
                        }
                        if (fl & 2u) {
                            send_ui_log("clip_stream_err");
                            close_movie("Error descargando el videoclip"); ui_dirty = true; break;
                        }
                        if (fl & 1u) { clip_stream_eof = true; ts_eof(); break; }
                    } else {
                        break;
                    }
                }
                if (!movie_path[0]) continue;
                if (!clip_stream_started) {
                    now = mono_ms();
                    if (ts_buffered() >= 65536u || clip_stream_eof) {
                        clip_stream_started = true;
                        movie_start = now;
                        movie_osd_until = now + 4500ULL;
                        movie_osd_last_draw = 0;
                        movie_osd_dirty = true;
                    } else if (now >= clip_stream_last_rx && now - clip_stream_last_rx > 15000ULL) {
                        send_ui_log("clip_stream_timeout");
                        close_movie("Tiempo de espera del vídeo agotado"); ui_dirty = true; continue;
                    } else {
                        draw_movie_player_ui(now);
                        movie_osd_last_draw = now;
                        blit_full_fb(fbs[flip_idx]); (void)sceVideoOutSubmitFlip(video, flip_idx, 1, 1);
                        (void)sceVideoOutWaitVblank(video); flip_idx ^= 1;
                        (void)sceKernelUsleep(8000); continue;
                    }
                }
                now = mono_ms();
                if (movie_paused) {
                    if (movie_osd_dirty || now >= movie_osd_last_draw + 150ULL) {
                        draw_movie_player_ui(now);
                        movie_osd_last_draw = now;
                        movie_osd_dirty = false;
                    } else {
                        (void)sceKernelUsleep(8000);
                        continue;
                    }
                } else {
                    const std::uint64_t el_ms = (now >= movie_start) ? (now - movie_start) : 0ULL;
                    int frame = ts_tick(g_canvas, static_cast<std::int64_t>(el_ms));
                    if (frame < 0 || frame == 2 || el_ms > 600000ULL) {
                        if (frame < 0) send_ui_log("clip_stream_decode_err");
                        close_movie(frame < 0 ? "No se pudo reproducir el vídeo" : nullptr); ui_dirty = true; continue;
                    }
                    const bool osd_tick = (now < movie_osd_until) && (movie_osd_dirty || now >= movie_osd_last_draw + 120ULL);
                    if (!frame) {
                        if (osd_tick) {
                            draw_movie_player_ui(now);
                            movie_osd_last_draw = now;
                            movie_osd_dirty = false;
                        } else {
                            (void)sceKernelUsleep(4000);
                            continue;
                        }
                    } else if (now < movie_osd_until) {
                        draw_movie_player_ui(now);
                        movie_osd_last_draw = now;
                        movie_osd_dirty = false;
                    }
                }
            }
            else if(!movie_bytes) {
                std::size_t n=0;
                int ready=media_step(movie_path,32u*1024u*1024u,&movie_bytes,&n);
                if(ready<0 || (ready && movie_begin(movie_bytes,static_cast<int>(n)))) {
                    char msg[128], uilog[220];
                    if(ready<0) {
                        char d[64]=""; plnk_media_diag(d,sizeof(d));
                        char stbuf[512]="", lerr[96]="";
                        if(!std::strncmp(movie_path,"/api/psn/clip/",14) &&
                           plnk_http_get("/api/psn/status",stbuf,sizeof(stbuf))==0) {
                            (void)json_find_str(stbuf,"last_error",lerr,sizeof(lerr));
                        }
                        bool is_clip_err = (!std::strncmp(lerr,"clip:",5) || !std::strncmp(lerr,"Clip",4));
                        if(is_clip_err) std::snprintf(msg,sizeof(msg),"%s",lerr);
                        else if(ready==-1 && d[0]) std::snprintf(msg,sizeof(msg),"Vídeo no disponible (%s)",d);
                        else std::snprintf(msg,sizeof(msg),"%s",media_error_text(ready));
                        std::snprintf(uilog,sizeof(uilog),"movie_fail rc=%d diag='%s' lerr='%s' path=%.64s",ready,d,lerr,movie_path);
                    } else {
                        std::snprintf(msg,sizeof(msg),"Códec no compatible (%zu B)",n);
                        std::snprintf(uilog,sizeof(uilog),"movie_begin_fail bytes=%zu h0=%02x%02x%02x%02x",
                                      n, n>0?movie_bytes[0]:0, n>1?movie_bytes[1]:0, n>2?movie_bytes[2]:0, n>3?movie_bytes[3]:0);
                    }
                    send_ui_log(uilog);
                    close_movie(msg); ui_dirty=true;
                } else if (ready) { movie_start=mono_ms(); movie_paused=false; movie_osd_until=movie_start+4500ULL; }
                else (void)sceKernelUsleep(4000);
                continue;
            } else {
                if(movie_paused) {
                    draw_movie_player_ui(now);
                } else {
                    int frame=movie_tick(g_canvas,static_cast<std::int64_t>(now-movie_start));
                    if(frame<0 || frame==2 || now-movie_start>600000) {
                        close_movie(frame<0?"No se pudo leer el vídeo":nullptr);ui_dirty=true;continue;
                    }
                    if(!frame) { (void)sceKernelUsleep(4000);continue; }
                    if(now < movie_osd_until) draw_movie_player_ui(now);
                }
            }
            blit_full_fb(fbs[flip_idx]); (void)sceVideoOutSubmitFlip(video,flip_idx,1,1);
            (void)sceVideoOutWaitVblank(video); flip_idx^=1;continue;
        }
        if(watching) {
            if(ui_dirty) { render_ui(); ui_dirty=false; }
            else {
                int rc=pump_video();
                if (rc<0 || mono_ms()-video_last>18000) {
                    stop_video(rc<0?"Error al recibir vídeo":"Sin imagen. Comprueba la emisión"); ui_dirty=true; continue;
                }
                if(!rc) { (void)sceKernelUsleep(6000); continue; }
            }
            blit_full_fb(fbs[flip_idx]); (void)sceVideoOutSubmitFlip(video,flip_idx,1,1);
            (void)sceVideoOutWaitVblank(video); flip_idx^=1; continue;
        }
        if (photo && !ui_dirty) { (void)sceKernelUsleep(4000); continue; }
        if(reload_session) {
            startup=0; next_load=now; last_retry=now; reload_session=false;
            ui_dirty=true;
        }
        // The daemon renews expired sessions only on authenticated requests.
        // Use the ordinary read-only party listing, never resubmit a login code.
        if (g_live.daemon_ok && !g_live.logged_in && g_live.can_refresh && now>=next_refresh &&
            !ui_dirty && !moving_stick && !g_osk_mode && !g_confirm_logout) {
            static char response[98304];
#ifdef PLNK_EMBEDDED
            if (plnk_internal_active()) (void)plnk_refresh_async();
            else
#endif
            (void)plnk_http_get("/api/psn/parties",response,sizeof(response));
            next_refresh=mono_ms()+60000;
            last_live=0; // let the normal live-state transition clear stale account data
        }
        if (startup<5 && g_live.daemon_ok && g_live.logged_in && !ui_dirty && !moving_stick && !g_osk_mode &&
            g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout && now>=next_load) {
            switch(startup++) {
                case 0: leave_stale_party_on_startup(); sync_session(); fetch_peer_prefs(); break;
                case 1: fetch_favs(); break;
                case 2: fetch_groups(true); if(g_tab==1 && g_vis_group_count) fetch_msgs(g_cur_chat); break;
                case 3: fetch_friends(true); break;
                case 4: fetch_parties(true, "__all_cached__"); break;
            }
            next_load=mono_ms()+70; ui_dirty=true;
        }
        static std::uint64_t last_parties_poll = 0;
        const bool in_voice_tab = (g_tab == 2 && current_session[0]);
        const std::uint64_t party_poll_ms = in_voice_tab ? 1200u : 2500u;
        if (startup>=5 && !moving_stick && !g_osk_mode && !photo && !watching && !movie_path[0] && g_confirm_group_idx<0 && !g_confirm_logout &&
            g_live.daemon_ok && g_live.logged_in && now-last_parties_poll>=party_poll_ms) {
            last_parties_poll=now;
            /* Always read the background-refreshed cache (0.01ms, ZERO UI freezes on any tab!) */
            if(fetch_parties(true, in_voice_tab ? "__voice_cached__" : "__all_cached__")==PartyRefresh::changed) ui_dirty=true;
        }
        if (startup>=5 && !moving_stick && !g_osk_mode && g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout && g_live.logged_in && (g_friend_count == 0 || g_group_count == 0) && now - last_retry >= 1000u) {
            last_retry = now; fetch_favs(); if (g_friend_count == 0) fetch_friends(true); if (g_group_count == 0) fetch_groups(true);
            if (g_vis_group_count > 0 && !loaded_group[0] && g_tab==1) fetch_msgs(g_cur_chat);
            ui_dirty = true;
        }
        if(g_live.daemon_ok && g_live.logged_in && g_osk_mode==1 && g_osk_stickers && !moving_stick && !ui_dirty) {
            if(load_one_pending_sticker_preview()) ui_dirty=true;
        }
        if(g_live.daemon_ok && g_live.logged_in && !photo && g_tab<=2 && !g_osk_mode && !moving_stick && !ui_dirty) {
            if(g_tab==1 && load_one_pending_thumb()) ui_dirty=true;
            else if(!active_media[0] || !std::strncmp(active_media,"/api/psn/avatar/",16)) {
                if(visible_avatars()) ui_dirty=true;
            }
        }
        if(active_media[0] && (!g_live.daemon_ok || now>=media_deadline ||
            (g_tab>2 && !std::strncmp(active_media,"/api/psn/avatar/",16)) ||
            (g_tab!=1 && !std::strncmp(active_media,"/api/psn/media?",15)) ||
            (g_tab!=1 && !std::strncmp(active_media,"/api/yt/thumb/",14)) ||
            (g_tab!=1 && !(g_osk_mode==1 && g_osk_stickers) && !std::strncmp(active_media,"/api/psn/sticker?",17)))) cancel_media();
        if (g_live.daemon_ok && g_live.logged_in && !moving_stick && !ui_dirty && g_osk_mode == 0 && now - last_bg_task >= 250u) {
            last_bg_task = now;
            if (g_tab==1 && !photo && g_live.daemon_ok && g_live.logged_in && g_confirm_group_idx<0) {
                if(!active_media[0] && now>=next_messages && g_chat_scroll_px<=2.0f && g_cur_chat>=0 && g_cur_chat<g_vis_group_count) {
                    fetch_msgs(g_cur_chat,true); ui_dirty=true;
                }
            }
            else if (g_tab == 2) {
                VoicePeer before[8]; std::memcpy(before,g_peers,sizeof(before)); int count=g_peer_count;
                char prev_err[96]; std::snprintf(prev_err,sizeof(prev_err),"%s",g_voice_err);
                fetch_voice_peers();
                if (count!=g_peer_count || std::memcmp(before,g_peers,sizeof(before)) || std::strcmp(prev_err,g_voice_err)) ui_dirty=true;
            }
        }
        static std::uint64_t last_voice_stats_draw = 0;
        if (now - last_live > 6000u || (!moving_stick && now - last_live >= (!g_live.daemon_ok ? 1500u : g_tab == 2 ? 100u : 2500u))) {
            last_live = now; int om = g_live.audio_mode, omu = g_live.muted, od = g_live.deafened, ov = g_live.voice_state, ovol = g_live.volume_pct, omic = g_live.mic_gain_pct;
            int online=g_live.logged_in, daemon=g_live.daemon_ok, hw=g_live.hw_muted;
            int output=g_live.out_port_type;
            auto old_rate=g_live.in_rate;
            auto old_tx=g_live.tx_pkts, old_tx_errors=g_live.tx_errors, old_rx=g_live.rx_pkts, old_udp=g_live.rx_udp;
            auto old_decoded_from_voice=g_live.rx_decoded;
            bool could_send_voice=g_live.can_send_voice, could_receive_voice=g_live.can_receive_voice;
            const int old_dcep_state=g_live.dcep_state;
            const bool had_decoded_audio=g_live.rx_decoded != 0;
            const bool had_rtp=g_live.rx_rtp != 0;
            fetch_live();
#ifdef PLNK_EMBEDDED
            static int previous_mobile=0;
            static unsigned previous_pair_revision=0;
            if(plnk_internal_active()) plnk_mobile_tick(g_live.logged_in,now);
            const int mobile=plnk_mobile_status();
            const unsigned pair_revision=plnk_mobile_revision();
            if(previous_mobile!=mobile || previous_pair_revision!=pair_revision) ui_dirty=true;
            previous_pair_revision=pair_revision;
            previous_mobile=mobile;
#endif
            if(old_rate!=g_live.in_rate) ui_dirty=true;
#ifdef PLNK_EMBEDDED
            static int old_input_error=0,old_output_error=0,old_service_error=0;
            if(plnk_internal_active() || !g_live.daemon_ok) {
                int mic=plnk_audio_error(1),out=plnk_audio_error(0),local=plnk_service_error();
                if(old_input_error!=mic || old_output_error!=out || old_service_error!=local)ui_dirty=true;
                old_input_error=mic;old_output_error=out;old_service_error=local;
            }
#endif
            if(!g_live.daemon_ok || g_live.voice_state!=3) g_peer_count=0;
            if (g_joining_party) {
                if (g_live.voice_state == 3) {
                    g_joining_party = false;
                    fetch_parties(true, "__voice_cached__");
                    show_toast(plnk_daemon_active() ? "Conectado · Al salir sigues en el grupo (usa Salir del grupo)" : "Conectado al grupo");
                    ui_dirty = true;
                } else if (g_live.voice_state == 4 || now - g_joining_since >= 15000ULL) {
                    g_joining_party = false;
                    show_toast(g_live.psn_diag[0] ? g_live.psn_diag : "No se pudo unir al grupo");
                    ui_dirty = true;
                } else {
                    static std::uint64_t last_join_anim = 0;
                    if (now - last_join_anim >= 350ULL) { last_join_anim = now; ui_dirty = true; }
                }
            }
            if(online!=g_live.logged_in || daemon!=g_live.daemon_ok || hw!=g_live.hw_muted ||
               output!=g_live.out_port_type || reload_session) ui_dirty=true;
            if(g_live.daemon_ok && !daemon) reload_session=true;
            if (om != g_live.audio_mode || omu != g_live.muted || od != g_live.deafened || ov != g_live.voice_state || ovol != g_live.volume_pct || omic != g_live.mic_gain_pct) ui_dirty = true;
            else if (g_tab == 2 && g_live.daemon_ok && g_osk_mode == 0 && g_confirm_group_idx<0 && !g_confirm_logout) {
                static bool prev_self_speaking = false;
                const bool cur_self_speaking = !g_live.muted && (g_live.mic_peak > 450);
                const bool speaking_changed = (cur_self_speaking != prev_self_speaking);
                prev_self_speaking = cur_self_speaking;
                const bool new_voice_state = old_dcep_state != g_live.dcep_state || could_send_voice != g_live.can_send_voice ||
                    could_receive_voice != g_live.can_receive_voice || had_decoded_audio != (g_live.rx_decoded != 0) ||
                    had_rtp != (g_live.rx_rtp != 0) || speaking_changed;
                const bool counters_changed = old_tx != g_live.tx_pkts || old_tx_errors != g_live.tx_errors ||
                    old_rx != g_live.rx_pkts || old_udp != g_live.rx_udp || old_decoded_from_voice != g_live.rx_decoded;
                if (new_voice_state || (counters_changed && now - last_voice_stats_draw >= 500u)) {
                    last_voice_stats_draw = now;
                    ui_dirty = true;
                } else spec_dirty = true;
            }
        }

#ifdef PLNK_EMBEDDED
        // Music and speech have independent gains. Duck during joining as well as an active call.
        static int music_state=-1;
        static uint64_t next_visibility=0;
        static bool foreground_music_ok=false;
        if(now>=next_visibility){
            next_visibility=now+250;
            // SystemService status uses byte 5 for background state. Keep
            // music silent if this firmware returns an unrecognized status.
            alignas(16) unsigned char status[544];
            std::memset(status,0xfa,sizeof status);
            foreground_music_ok=sceSystemServiceGetStatus(status)==0 && status[5]==0 &&
                status[512]==0xfa && status[543]==0xfa;
            g_app_foreground = foreground_music_ok;
        }
        const int in_party=current_session[0] || (g_live.voice_state>=1 && g_live.voice_state<=3);
        const bool media_playing=(movie_path[0] != '\0') || clip_streaming || watching;
        const int requested_music=((g_music_enabled && foreground_music_ok && !media_playing)?1:0)|(in_party?2:0);
        if(music_state!=requested_music){
            music_state=requested_music;
            plnk_audio_music_state(music_state&1,music_state&2);
        }
#endif
        /* Partial-rect 60 FPS update for notification countdown bars (zero full-screen redraw!) */
        static std::uint64_t last_notif_anim = 0;
        static int prev_notif_cnt = 0;
        static std::uint64_t prev_notif_born = 0;
        const int cur_notif_cnt = active_ui_notif_count(now);
        const std::uint64_t cur_notif_born = cur_notif_cnt > 0 ? g_ui_notifs[0].born_ms : 0ULL;
        if (cur_notif_cnt != prev_notif_cnt || cur_notif_born != prev_notif_born) {
            prev_notif_cnt = cur_notif_cnt;
            prev_notif_born = cur_notif_born;
            ui_dirty = true;
        } else if (cur_notif_cnt > 0 && !ui_dirty && now - last_notif_anim >= 33ULL) {
            last_notif_anim = now;
            std::uint8_t *cur_fb = fbs[flip_idx ^ 1];
            const RGB ac = studio::theme().c1, ac2 = studio::theme().c2;
            int shown_n = 0;
            for (int i = 0; i < kMaxUiNotifs; ++i) {
                const auto &u = g_ui_notifs[i];
                if (!u.active) continue;
                const int nw = 520, nh = 84;
                const int nx = kW - 52 - nw;
                const int ny = 108 + shown_n * (nh + 12);
                const std::uint64_t rem = (u.born_ms + u.dur_ms > now) ? (u.born_ms + u.dur_ms - now) : 0ULL;
                const int bar_max = nw - 24;
                int bar_w = u.dur_ms ? static_cast<int>((rem * static_cast<std::uint64_t>(bar_max)) / u.dur_ms) : 0;
                if (bar_w < 0) bar_w = 0;
                if (bar_w > bar_max) bar_w = bar_max;
                fill_rect_a(nx + 12, ny + nh - 13, bar_max, 7, hex(0x0C152Au), 255);
                fill_round_rect(nx + 12, ny + nh - 12, bar_max, 5, 3, hex(0x1A2744u), 200);
                if (bar_w >= 4) {
                    fill_grad_h(nx + 12, ny + nh - 12, bar_w, 5, 3, ac, ac2, 255);
                    fill_rect_a(nx + 12, ny + nh - 12, bar_w, 1, hex(0xFFFFFFu), 165);
                }
                blit_rect_fb(cur_fb, nx + 12, ny + nh - 13, bar_max, 7);
                if (g_show_cursor && g_mx < nx + nw && g_mx + 20 >= nx + 12 &&
                    g_my < ny + nh && g_my + 22 >= ny + nh - 13) {
                    draw_cursor_fb(cur_fb, g_mx, g_my, studio::theme().cursor);
                }
                ++shown_n;
            }
        }
        if(!ui_dirty && ribbon::ready && g_tab==0 && g_live.daemon_ok &&
           !g_osk_mode && !g_confirm_logout && g_confirm_group_idx<0 && g_profile_idx<0 &&
           !photo && !watching && now-ribbon::last>=40){
            ribbon::render(now,false);
            auto fb=fbs[flip_idx^1];
            blit_rect_fb(fb,ribbon::x,ribbon::y,ribbon::w,ribbon::h);
            if(g_show_cursor && !cursor_dirty && g_mx<ribbon::x+ribbon::w && g_mx+20>=ribbon::x &&
               g_my<ribbon::y+ribbon::h && g_my+22>=ribbon::y)
                draw_cursor_fb(fb,g_mx,g_my,studio::theme().cursor);
        }
        if (ui_dirty) {
            ui_dirty = false; spec_dirty = false; cursor_dirty = false;
            render_ui(); blit_full_fb(fbs[flip_idx]);
            if (g_show_cursor) draw_cursor_fb(fbs[flip_idx], g_mx, g_my, studio::theme().cursor);
            g_prev_mx = g_mx; g_prev_my = g_my;
            (void)sceVideoOutSubmitFlip(video, flip_idx, 1, 1); (void)sceVideoOutWaitVblank(video); flip_idx ^= 1;
        } else if (spec_dirty && !cursor_dirty) {
            spec_dirty = false; std::uint8_t *cur_fb = fbs[flip_idx ^ 1];
            render_spectrum_only(); blit_rect_fb(cur_fb, 88, 488, 1744, 16); blit_rect_fb(cur_fb, 88, 532, 610, 314);
            if (g_show_cursor) draw_cursor_fb(cur_fb, g_mx, g_my, studio::theme().cursor);
        } else if (cursor_dirty) {
            cursor_dirty = false; std::uint8_t *cur_fb = fbs[flip_idx ^ 1];
            if (spec_dirty) { render_spectrum_only(); blit_rect_fb(cur_fb,88,488,1744,16); blit_rect_fb(cur_fb,88,532,610,314); spec_dirty=false; }
            blit_rect_fb(cur_fb, g_prev_mx, g_prev_my, 20, 22);
            if (g_show_cursor) draw_cursor_fb(cur_fb, g_mx, g_my, studio::theme().cursor);
            g_prev_mx = g_mx; g_prev_my = g_my;
        } else (void)sceKernelUsleep(4000);
    }
}

