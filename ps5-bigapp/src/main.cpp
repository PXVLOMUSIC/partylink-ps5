/*
 * PartyLink 7.1 - PS5 native interface
 */

#include "http_local.h"
#include "chat_image.h"
#include "motion.hpp"
#include "ota_notes.h"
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
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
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

constexpr int kNumLangs = 7;
constexpr const char *kLangCodes[kNumLangs] = {"ES", "EN", "FR", "DE", "PT", "AR", "ZH"};
constexpr const char *kTabNames[kNumLangs][4] = {
    {"Social", "Chats", "Grupo", "Ajustes"},
    {"Social", "Chats", "Party", "Settings"},
    {"Social", "Chats", "Groupe", "Réglages"},
    {"Sozial", "Chats", "Party", "Optionen"},
    {"Social", "Chats", "Grupo", "Ajustes"},
    {"الاجتماعي", "الدردشة", "المجموعة", "الإعدادات"},
    {"社交", "聊天", "派对", "设置"},
};
int g_lang = 0;
int g_theme = 0;
void build_background() noexcept;
#include "themes.hpp"
#include "i18n_ar_zh.hpp"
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
std::uint8_t *g_font_ar_buf = nullptr, *g_font_zh_buf = nullptr;
stbtt_fontinfo g_font_reg{}, g_font_bold{}, g_font_ar{}, g_font_zh{};
bool g_has_reg = false, g_has_bold = false, g_has_ar = false, g_has_zh = false;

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
    float eff_px = static_cast<float>(px_size);
    if (g_has_ar && ((cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0xFB50 && cp <= 0xFEFF))) { fi = &g_font_ar; eff_px *= 1.24f; }
    else if (g_has_zh && ((cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xFF00 && cp <= 0xFFEF))) fi = &g_font_zh;
    float sc = stbtt_ScaleForPixelHeight(fi, eff_px);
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
void draw_focus_ring(int x, int y, int w, int h, int r, RGB ac) noexcept {
    stroke_round_rect(x - 6, y - 6, w + 12, h + 12, r + 5, 3, ac, 235);
    stroke_round_rect(x - 3, y - 3, w + 6, h + 6, r + 2, 3, hex(0xFFFFFFu), 255);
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
void draw_download_icon(int cx, int cy, RGB c) noexcept {
    /* Vertical shaft */
    draw_line(cx, cy - 8, cx, cy + 2, 1, c);
    /* Arrowhead pointing down */
    draw_line(cx - 5, cy - 2, cx, cy + 3, 1, c);
    draw_line(cx + 5, cy - 2, cx, cy + 3, 1, c);
    /* Bottom tray */
    draw_line(cx - 7, cy + 4, cx - 7, cy + 7, 1, c);
    draw_line(cx - 7, cy + 7, cx + 7, cy + 7, 1, c);
    draw_line(cx + 7, cy + 4, cx + 7, cy + 7, 1, c);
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
// Only shade pixels close to the rim. The large panel interiors stay flat.
void neon_rim(int x,int y,int w,int h,int r,RGB left,RGB right,int power) noexcept {
    power=power/(vice_city()?4:2);
    const int glow=9;
    for(int py=-glow;py<h+glow;++py) {
        int dy=py<r?r-py:py>=h-r?py-h+r+1:0;
        int vert=py<h/2?py:h-1-py;
        for(int px=-glow;px<w+glow;++px) {
            if(vert>glow && px==r+glow+1 && w-r-glow-1>px) px=w-r-glow-1;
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
const char *tr_ui(const char *s) noexcept {
    if (!s || !s[0] || g_lang <= 0 || g_lang >= kNumLangs) return s;
    const int L = g_lang;
    if (L == 5 || L == 6) return plnk_i18n::lookup_ar_zh(s, L);
    struct TrRow { const char *es; const char *en; const char *fr; const char *de; const char *pt; };
    static const TrRow kTr[] = {
        {"Centro social", "Social Hub", "Centre social", "Soziales", "Centro social"},
        {"Grupos de voz", "Voice Parties", "Groupes vocaux", "Sprachpartys", "Grupos de voz"},
        {"Mis grupos", "My Groups", "Mes groupes", "Meine Gruppen", "Meus grupos"},
        {"Amigos", "Friends", "Amis", "Freunde", "Amigos"},
        {"Mensajes", "Messages", "Messages", "Nachrichten", "Mensagens"},
        {"Sala de voz", "Voice Room", "Salon vocal", "Sprachraum", "Sala de voz"},
        {"Preferencias", "Settings", "Préférences", "Einstellungen", "Preferências"},
        {"Micrófono", "Microphone", "Microphone", "Mikrofon", "Microfone"},
        {"Audio", "Audio", "Audio", "Audio", "Áudio"},
        {"Sin llamada", "Not in a call", "Aucun appel", "Kein Anruf", "Sem chamada"},
        {"En llamada", "In call", "En appel", "Im Anruf", "Em chamada"},
        {"Audio entrante", "Incoming audio", "Audio entrant", "Eingehendes Audio", "Áudio recebido"},
        {"Actualizar", "Refresh", "Actualiser", "Aktualisieren", "Atualizar"},
        {"Actualizando...", "Refreshing...", "Actualisation...", "Aktualisiere...", "Atualizando..."},
        {"Ver todos", "Show all", "Tout voir", "Alle anzeigen", "Ver todos"},
        {"Visibles", "Visible", "Visibles", "Sichtbar", "Visíveis"},
        {"+ Crear grupo", "+ New party", "+ Créer groupe", "+ Neue Party", "+ Criar grupo"},
        {"En línea", "Online", "En ligne", "Online", "Online"},
        {"Desconectado", "Offline", "Hors ligne", "Offline", "Offline"},
        {"+ Añadir", "+ Add", "+ Ajouter", "+ Hinzufügen", "+ Adicionar"},
        {"Chat", "Chat", "Chat", "Chat", "Chat"},
        {"Invitar", "Invite", "Inviter", "Einladen", "Convidar"},
        {"Ocultar", "Hide", "Masquer", "Ausblenden", "Ocultar"},
        {"Iniciar", "Start", "Démarrer", "Starten", "Iniciar"},
        {"Unirse", "Join", "Rejoindre", "Beitreten", "Entrar"},
        {"En curso", "In progress", "En cours", "Läuft", "Em andamento"},
        {"Conectando...", "Connecting...", "Connexion...", "Verbinde...", "Conectando..."},
        {"En el grupo", "In Party", "Dans le groupe", "In Party", "No grupo"},
        {"Buscar llamada", "Find party", "Chercher appel", "Party suchen", "Buscar chamada"},
        {"Escribe un mensaje...", "Write a message...", "Écrire un message...", "Nachricht schreiben...", "Escreva uma mensagem..."},
        {"Sin mensajes disponibles", "No messages available", "Aucun message", "Keine Nachrichten", "Sem mensagens"},
        {"Selecciona un chat", "Select a chat", "Sélectionnez un chat", "Chat auswählen", "Selecione um chat"},
        {"Chat de voz", "Voice Chat", "Chat vocal", "Sprachchat", "Chat de voz"},
        {"Chat de voz  ·  En grupo", "Voice Chat  ·  In Party", "Chat vocal  ·  En groupe", "Sprachchat  ·  In Party", "Chat de voz  ·  Em grupo"},
        {"Salir", "Exit", "Quitter", "Beenden", "Sair"},
        {"Salir del grupo", "Leave Party", "Quitter le groupe", "Party verlassen", "Sair do grupo"},
        {"Saliste del grupo", "Left party", "Groupe quitté", "Party verlassen", "Você saiu do grupo"},
        {"Saliendo del grupo...", "Leaving party...", "Sortie du groupe...", "Verlasse Party...", "Saindo do grupo..."},
        {"Siguiente", "Next", "Suivant", "Weiter", "Próximo"},
        {"Nadie comparte pantalla", "No Share Screen", "Pas de partage", "Kein Share Screen", "Sem tela"},
        {"Ver pantalla", "Watch Screen", "Voir écran", "Bildschirm", "Ver tela"},
        {"Modo de audio", "Audio Mode", "Mode audio", "Audiomodus", "Modo de áudio"},
        {"Salida de voz", "Voice Output", "Sortie vocale", "Sprachausgabe", "Saída de voz"},
        {"Puente PSN", "PSN Bridge", "Pont PSN", "PSN-Brücke", "Ponte PSN"},
        {"En espera", "Standby", "En attente", "Bereitschaft", "Em espera"},
        {"Eco local", "Local Echo", "Écho local", "Lokales Echo", "Eco local"},
        {"Voz del grupo", "Party Voice", "Voix du groupe", "Party-Sprache", "Voz do grupo"},
        {"Mando / Cascos", "Headset / Pad", "Casque / Manette", "Headset / Pad", "Fone / Controle"},
        {"Altavoces TV", "TV Speakers", "TV", "TV", "TV"},
        {"Activo", "Active", "Actif", "Aktiv", "Ativo"},
        {"Silenciado", "Muted", "Muet", "Stumm", "Mudo"},
        {"Activar", "Unmute", "Activer", "Ton ein", "Ativar"},
        {"Activar micro", "Unmute Mic", "Activer micro", "Mikro ein", "Ativar micro"},
        {"Desconectar", "Disconnect", "Déconnecter", "Trennen", "Desconectar"},
        {"Reconectar", "Reconnect", "Reconnecter", "Neu verbinden", "Reconectar"},
        {"Buscar grupo", "Find Party", "Chercher groupe", "Party suchen", "Buscar grupo"},
        {"Audio entrante decodificado", "Incoming audio decoded", "Audio entrant décodé", "Eingehendes Audio dekodiert", "Áudio recebido decodificado"},
        {"Entrada del micrófono", "Microphone Input", "Entrée microphone", "Mikrofoneingang", "Entrada do microfone"},
        {"Participantes", "Participants", "Participants", "Teilnehmer", "Participantes"},
        {"Silenciar micro", "Mute Mic", "Couper micro", "Mikro stumm", "Silenciar micro"},
        {"Silenciar grupo", "Deafen Party", "Couper groupe", "Party stumm", "Silenciar grupo"},
        {"Silenciar", "Mute", "Muet", "Stumm", "Silenciar"},
        {"Hablando", "Speaking", "Parle", "Spricht", "Falando"},
        {"En voz", "Voice", "Vocal", "Sprache", "Voz"},
        {"En sala", "In room", "En salon", "Im Raum", "Na sala"},
        {"Tú", "You", "Toi", "Du", "Você"},
        {"Esperando pista de audio...", "Waiting for audio stream...", "Attente flux audio...", "Warte auf Audiostream...", "Aguardando áudio..."},
        {"Aún no estás en ninguna llamada", "Not in any voice party yet", "Pas encore dans un appel", "Noch in keiner Sprachparty", "Ainda não está em chamada"},
        {"Entra en un grupo desde Social o Chats para ver y controlar a los participantes aquí.",
         "Join a party from Social or Chats to control participants here.",
         "Rejoignez un groupe depuis Social ou Chats pour gérer les participants ici.",
         "Tritt einer Party über Soziales oder Chats bei, um Teilnehmer hier zu steuern.",
         "Entre em um grupo por Social ou Chats para controlar os participantes aqui."},
        {"Aviso: al salir de la app sin pulsar «Salir del grupo», seguirás dentro de la llamada.",
         "Note: closing the app without pressing 'Leave Party' keeps you in the call.",
         "Info : quitter l'app sans appuyer sur « Quitter » vous garde dans l'appel.",
         "Hinweis: Ohne 'Party verlassen' bleibst du beim Schließen im Sprachchat.",
         "Aviso: sair do app sem clicar em 'Sair do grupo' mantém você na chamada."},
        {"Tema de color", "Color Theme", "Thème de couleur", "Farbthema", "Tema de cor"},
        {"Mis temas", "My Themes", "Mes thèmes", "Meine Themen", "Meus temas"},
        {"Idioma de las pestañas", "Interface Language", "Langue de l'interface", "Sprache", "Idioma da interface"},
        {"Notificaciones", "Notifications", "Notifications", "Benachrichtigungen", "Notificações"},
        {"Avisos: Activados", "Alerts: On", "Alertes : Oui", "Hinweise: Ein", "Avisos: Ativos"},
        {"Avisos: Desactivados", "Alerts: Off", "Alertes : Non", "Hinweise: Aus", "Avisos: Desligados"},
        {"Sonido aviso: Sí", "Alert Sound: On", "Son alerte : Oui", "Hinweiston: Ein", "Som aviso: Sim"},
        {"Sonido aviso: No", "Alert Sound: Off", "Son alerte : Non", "Hinweiston: Aus", "Som aviso: Não"},
        {"Sonidos y micrófono", "Sounds & Microphone", "Sons et microphone", "Töne & Mikrofon", "Sons e microfone"},
        {"Sonido: Activado", "Sound: On", "Son : Activé", "Ton: Ein", "Som: Ativado"},
        {"Sonido: Desactivado", "Sound: Off", "Son : Désactivé", "Ton: Aus", "Som: Desativado"},
        {"Sonido: Silenciado", "Sound: Muted", "Son : Muet", "Ton: Stumm", "Som: Mudo"},
        {"Probar sonido", "Test Sound", "Tester le son", "Ton testen", "Testar som"},
        {"Música: Activada", "Music: On", "Musique : Oui", "Musik: Ein", "Música: Ativada"},
        {"Música: Desactivada", "Music: Off", "Musique : Non", "Musik: Aus", "Música: Desativada"},
        {"Música: Silenciada", "Music: Muted", "Musique : Muette", "Musik: Stumm", "Música: Muda"},
        {"Probar micro", "Test Mic", "Tester micro", "Mikro testen", "Testar micro"},
        {"Cuenta PSN", "PSN Account", "Compte PSN", "PSN-Konto", "Conta PSN"},
        {"Servicio en segundo plano activo", "Background daemon active", "Service en arrière-plan actif", "Hintergrunddienst aktiv", "Serviço em segundo plano ativo"},
        {"Puedes abrir juegos sin cortar la voz · Panel web en :8095",
         "You can launch games without dropping voice · Web UI on :8095",
         "Lancez des jeux sans couper la voix · Interface web sur :8095",
         "Spiele starten ohne Sprachabbruch · Web-UI auf :8095",
         "Abra jogos sem cortar a voz · Painel web em :8095"},
        {"Revalidar sesión", "Refresh Session", "Actualiser session", "Sitzung erneuern", "Atualizar sessão"},
        {"Introducir código", "Enter NPSSO", "Entrer le code", "Code eingeben", "Inserir código"},
        {"Borrar código", "Clear Code", "Effacer code", "Code löschen", "Apagar código"},
        {"Pestañas", "Tabs", "Onglets", "Tabs", "Abas"},
        {"Cursor", "Cursor", "Curseur", "Cursor", "Cursor"},
        {"Desplazar", "Scroll", "Défiler", "Scrollen", "Rolar"},
        {"Elegir", "Select", "Choisir", "Auswählen", "Escolher"},
        {"Volver", "Back", "Retour", "Zurück", "Voltar"},
        {"Escribir", "Type", "Écrire", "Schreiben", "Escrever"},
        {"Listo", "Ready", "Prêt", "Bereit", "Pronto"},
        {"Derecha · Adjunto   R3 · Llamada", "Right · Media   R3 · Party", "Droite · Média   R3 · Appel", "Rechts · Medien   R3 · Party", "Direita · Mídia   R3 · Chamada"},
        {"Arriba · Ver pantalla", "Up · Watch Screen", "Haut · Voir écran", "Hoch · Bildschirm", "Cima · Ver tela"},
        {"Ajuste rápido de voz", "Quick Voice Tweak", "Réglage vocal rapide", "Schnelle Stimmanpassung", "Ajuste rápido de voz"},
        {"Probar FX (Eco)", "Test FX (Echo)", "Tester FX (Écho)", "FX testen (Echo)", "Testar FX (Eco)"},
        {"Probando FX: SÍ", "Testing FX: ON", "Test FX : OUI", "FX-Test: EIN", "Testando FX: SIM"},
        {"L2 / R2   Página de sonidos","L2 / R2   Sound page","L2 / R2   Page de sons","L2 / R2   Soundseite","L2 / R2   Página de sons"},
        {"Parar prueba","Stop test","Arrêter le test","Test beenden","Parar teste"},
        {"RNNoise no disponible","RNNoise unavailable","RNNoise indisponible","RNNoise nicht verfügbar","RNNoise indisponível"},
        {"Puerta de ruido","Noise gate","Seuil de bruit","Noise Gate","Porta de ruído"},
        {"Escuchar mi voz","Monitor my voice","Écouter ma voix","Stimme testen","Ouvir minha voz"},
        {"Dejar de escucharme","Stop monitoring","Arrêter le retour","Test beenden","Parar retorno"},
        {"No se pudo ajustar la puerta","Cannot change gate","Réglage impossible","Einstellung fehlgeschlagen","Erro ao ajustar"},
        {"No se pudo cambiar la escucha","Cannot change monitoring","Retour indisponible","Test nicht verfügbar","Retorno indisponível"},
        {"Mis perfiles","My profiles","Mes profils","Meine Profile","Meus perfis"},
        {"Efectos","Effects","Effets","Effekte","Efeitos"},
        {"Restablecer","Reset","Réinitialiser","Zurücksetzen","Restaurar"},
        {"Sonidos","Sounds","Sons","Sounds","Sons"},
        {"Sin mando","No controller","Sans manette","Kein Controller","Sem controle"},
        {"Perfil guardado en Mis perfiles","Saved to My profiles","Ajouté à Mes profils","Profil gespeichert","Salvo em Meus perfis"},
        {"Guardado. Actualiza Mis perfiles","Saved. Refresh My profiles","Enregistré. Actualisez Mes profils","Gespeichert. Profile aktualisieren","Salvo. Atualize Meus perfis"},
        {"Elige otro nombre para el perfil","Choose another profile name","Choisissez un autre nom","Anderen Profilnamen wählen","Escolha outro nome"},
        {"No se pudo guardar el perfil (máximo 16)","Cannot save profile (max 16)","Enregistrement impossible (max. 16)","Speichern fehlgeschlagen (max. 16)","Erro ao salvar perfil (máx. 16)"},
        {"No se pudieron actualizar los perfiles","Cannot refresh profiles","Actualisation impossible","Profilaktualisierung fehlgeschlagen","Erro ao atualizar perfis"},
        {"No se pudo aplicar el perfil","Cannot apply profile","Profil non appliqué","Profil nicht angewendet","Erro ao aplicar perfil"},
        {"Nombre no válido","Invalid name","Nom invalide","Ungültiger Name","Nome inválido"},
        {"Ajusta tu voz y pulsa Guardar perfil para añadirlo aquí.","Adjust your voice and choose Save Profile.","Réglez votre voix et sélectionnez Sauvegarder.","Stimme anpassen und Profil speichern wählen.","Ajuste sua voz e escolha Salvar perfil."},
        {"R · Desplazar    L1/R1 · Página","R · Scroll    L1/R1 · Page","R · Défiler    L1/R1 · Page","R · Scrollen    L1/R1 · Seite","R · Rolar    L1/R1 · Página"},
        {"R   ·   Desplazar lista","R   ·   Scroll list","R   ·   Défiler","R   ·   Liste scrollen","R   ·   Rolar lista"},
        {"Guardar perfil", "Save Profile", "Sauvegarder", "Profil speichern", "Salvar perfil"},
        {"Reset Normal", "Reset Normal", "Normal", "Normal", "Normal"},
        {"Panel de Sonidos", "Soundboard", "Boîte à sons", "Soundboard", "Painel de Sons"},
        {"Oír yo: SÍ", "Hear Self: ON", "M'entendre : OUI", "Selbst hören: EIN", "Ouvir eu: SIM"},
        {"Oír yo: NO", "Hear Self: OFF", "M'entendre : NON", "Selbst hören: AUS", "Ouvir eu: NÃO"},
        {"Parar", "Stop", "Stop", "Stopp", "Parar"},
        {"Clip de vídeo", "Video Clip", "Clip vidéo", "Videoclip", "Clipe de vídeo"},
        {"Cargando videoclip...", "Loading video clip...", "Chargement du clip...", "Lade Videoclip...", "Carregando clipe..."},
        {"Cargando foto...", "Loading photo...", "Chargement photo...", "Lade Foto...", "Carregando foto..."},
        {"Cargando foto…", "Loading photo...", "Chargement photo...", "Lade Foto...", "Carregando foto..."},
        {"Cargando miniatura...", "Loading thumbnail...", "Chargement miniature...", "Lade Vorschau...", "Carregando miniatura..."},
        {"Enlace de YouTube", "YouTube Link", "Lien YouTube", "YouTube-Link", "Link do YouTube"},
        {"▶   Pulsa X para reproducir vídeo", "▶   Press X to play video", "▶   Appuyez sur X pour lire", "▶   X zum Abspielen drücken", "▶   Pressione X para reproduzir"},
        {"Pausa", "Pause", "Pause", "Pause", "Pausar"},
        {"Reanudar", "Resume", "Reprendre", "Fortsetzen", "Retomar"},
        {"Salir (O)", "Exit (O)", "Quitter (O)", "Beenden (O)", "Sair (O)"},
        {"Llamada / Social", "Party / Social", "Appel / Social", "Party / Soziales", "Chamada / Social"},
        {"Mensaje nuevo", "New Message", "Nouveau message", "Neue Nachricht", "Nova mensagem"},
        {"Nuevo mensaje", "New Message", "Nouveau message", "Neue Nachricht", "Nova mensagem"},
        {"Conectado", "Connected", "Connecté", "Verbunden", "Conectado"},
        {"Enviar mensaje", "Send message", "Envoyer un message", "Nachricht senden", "Enviar mensagem"},
        {"Añadir amigo (onlineId)", "Add friend (onlineId)", "Ajouter un ami (onlineId)", "Freund hinzufügen (onlineId)", "Adicionar amigo (onlineId)"},
        {"Nombre del tema", "Theme name", "Nom du thème", "Themenname", "Nome do tema"},
        {"Nombre del perfil FX", "Voice FX profile name", "Nom du profil FX", "FX-Profilname", "Nome do perfil FX"},
        {"Introducir NPSSO de PlayStation", "Enter PlayStation NPSSO", "Entrer le NPSSO PlayStation", "PlayStation NPSSO eingeben", "Inserir NPSSO da PlayStation"},
        {"Espacio", "Space", "Espace", "Leer", "Espaço"},
        {"Borrar", "Delete", "Effacer", "Löschen", "Apagar"},
        {"Enviar (X)", "Submit (X)", "Envoyer (X)", "Senden (X)", "Enviar (X)"},
        {"Cancelar (O)", "Cancel (O)", "Annuler (O)", "Abbrechen (O)", "Cancelar (O)"},
        {"Demonio", "Demon", "Démon", "Dämon", "Demônio"},
        {"Ardilla", "Chipmunk", "Écureuil", "Eichhörnchen", "Esquilo"},
        {"Walkie-Talkie", "Walkie-Talkie", "Talkie-Walkie", "Funkgerät", "Walkie-Talkie"},
        {"Cueva", "Cave", "Grotte", "Höhle", "Caverna"},
        {"Narrador", "Announcer", "Narrateur", "Sprecher", "Narrador"},
        {"Iglesia", "Church", "Église", "Kirche", "Igreja"},
        {"Personalizado", "Custom", "Personnalisé", "Benutzerdef.", "Personalizado"},
        {"Patito", "Duck Quack", "Canard", "Ente", "Patinho"},
        {"Pedo", "Fart", "Pet", "Furz", "Pum"},
        {"Censura", "Censor Beep", "Bip censure", "Zensur-Piep", "Censura"},
        {"Grillos", "Crickets", "Grillons", "Grillen", "Grilos"},
        {"Timbre", "Doorbell", "Sonnette", "Türklingel", "Campainha"},
        {"Aplausos", "Applause", "Applaudissements", "Applaus", "Aplausos"},
        {"Perfil guardado", "Profile saved", "Profil sauvegardé", "Profil gespeichert", "Perfil salvo"},
        {"Actualizaciones", "Updates", "Mises à jour", "Updates", "Atualizações"},
        {"Buscar actualizaciones", "Check Updates", "Vérifier MàJ", "Updates prüfen", "Buscar atualizações"},
        {"Comprobando...", "Checking...", "Vérification...", "Prüfe...", "Verificando..."},
        {"Sin conexión con GitHub", "GitHub unreachable", "GitHub inaccessible", "GitHub nicht erreichbar", "Sem conexão com GitHub"},
        {"Nueva versión", "New version", "Nouvelle version", "Neue Version", "Nova versão"},
        {"Nueva actualización", "New update", "Nouvelle MàJ", "Neues Update", "Nova atualização"},
        {"Hay una nueva actualización", "A new update is available", "Une nouvelle MàJ est disponible", "Ein neues Update ist verfügbar", "Há uma nova atualização"},
        {"Actualización", "Update", "MàJ", "Update", "Atualização"},
        {"Actualización disponible", "Update Available", "Mise à jour disponible", "Update verfügbar", "Atualização disponível"},
        {"Instalar actualización", "Install Update", "Installer la MàJ", "Update installieren", "Instalar atualização"},
        {"Más tarde", "Later", "Plus tard", "Später", "Mais tarde"},
        {"Descargando y verificando actualización...", "Downloading & verifying update...", "Téléchargement et vérification...", "Lade & prüfe Update...", "Baixando e verificando atualização..."},
        {"Descarga verificada. Cerrando PartyLink para instalar...", "Verified! Closing PartyLink to install...", "Vérifié ! Fermeture pour installer...", "Geprüft! Schließe PartyLink zur Installation...", "Verificado! Fechando PartyLink para instalar..."},
        {"Espera la notificación de PS5 antes de volver a abrir la app.", "Wait for the PS5 notification before reopening the app.", "Attendez la notification PS5 avant de rouvrir l'app.", "Warte auf die PS5-Meldung vor dem Neustart.", "Aguarde a notificação do PS5 antes de reabrir."},
        {"Novedades de esta versión:", "What's new in this version:", "Nouveautés de cette version :", "Neu in dieser Version:", "Novidades desta versão:"},
        {"Sin notas de esta versión.", "No release notes for this version.", "Aucune note pour cette version.", "Keine Versionshinweise.", "Sem notas desta versão."},
        {"No hay actualización verificable.", "No verifiable update available.", "Aucune mise à jour vérifiable.", "Kein prüfbares Update verfügbar.", "Nenhuma atualização verificável."},
        {"Sin paquete OTA verificado.", "No verified OTA package.", "Aucun paquet OTA vérifié.", "Kein geprüftes OTA-Paket.", "Nenhum pacote OTA verificado."},
        {"Error al descargar o verificar eboot.bin.", "Failed to download or verify eboot.bin.", "Échec du téléchargement ou de la vérification d'eboot.bin.", "eboot.bin konnte nicht geladen oder geprüft werden.", "Falha ao baixar ou verificar eboot.bin."},
        {"Error al descargar o verificar partylink.elf.", "Failed to download or verify partylink.elf.", "Échec du téléchargement ou de la vérification de partylink.elf.", "partylink.elf konnte nicht geladen oder geprüft werden.", "Falha ao baixar ou verificar partylink.elf."},
        {"No se pudo preparar eboot.bin.", "Could not stage eboot.bin.", "Impossible de préparer eboot.bin.", "eboot.bin konnte nicht vorbereitet werden.", "Não foi possível preparar eboot.bin."},
        {"No se pudo preparar partylink.elf.", "Could not stage partylink.elf.", "Impossible de préparer partylink.elf.", "partylink.elf konnte nicht vorbereitet werden.", "Não foi possível preparar partylink.elf."},
        {"No se pudo respaldar eboot.bin.", "Could not back up eboot.bin.", "Impossible de sauvegarder eboot.bin.", "eboot.bin konnte nicht gesichert werden.", "Não foi possível fazer backup de eboot.bin."},
        {"No se pudo respaldar partylink.elf.", "Could not back up partylink.elf.", "Impossible de sauvegarder partylink.elf.", "partylink.elf konnte nicht gesichert werden.", "Não foi possível fazer backup de partylink.elf."},
        {"No se pudo reemplazar eboot.bin.", "Could not replace eboot.bin.", "Impossible de remplacer eboot.bin.", "eboot.bin konnte nicht ersetzt werden.", "Não foi possível substituir eboot.bin."},
        {"No se pudo reemplazar partylink.elf.", "Could not replace partylink.elf.", "Impossible de remplacer partylink.elf.", "partylink.elf konnte nicht ersetzt werden.", "Não foi possível substituir partylink.elf."},
        {"No se pudo iniciar la descarga.", "Could not start the download.", "Impossible de démarrer le téléchargement.", "Download konnte nicht gestartet werden.", "Não foi possível iniciar o download."},
        {"No se pudo iniciar la instalación.", "Could not start the installation.", "Impossible de démarrer l'installation.", "Installation konnte nicht gestartet werden.", "Não foi possível iniciar a instalação."},
        {"Sin memoria para aplicar.", "Not enough memory to apply.", "Mémoire insuffisante pour appliquer.", "Nicht genügend Speicher zum Anwenden.", "Memória insuficiente para aplicar."},
        {"Faltan archivos para instalar la actualización.", "Files required to install the update are missing.", "Fichiers requis pour installer la MàJ manquants.", "Für die Installation erforderliche Dateien fehlen.", "Faltam arquivos para instalar a atualização."},
        {"Ruta de respaldo demasiado larga.", "Backup path is too long.", "Chemin de sauvegarde trop long.", "Sicherungspfad ist zu lang.", "Caminho de backup muito longo."},
        {"Rutas de actualización inválidas.", "Invalid update paths.", "Chemins de mise à jour invalides.", "Ungültige Update-Pfade.", "Caminhos de atualização inválidos."},
        {"Error al instalar la actualización.", "Failed to install the update.", "Échec de l'installation de la MàJ.", "Update konnte nicht installiert werden.", "Falha ao instalar a atualização."},
        {"Error de actualización.", "Update error.", "Erreur de mise à jour.", "Update-Fehler.", "Erro de atualização."},
        {"No se pudo conectar con el servicio", "Could not reach the service", "Impossible de joindre le service", "Dienst nicht erreichbar", "Não foi possível conectar ao serviço"},
        {"Actualización instalada. Vuelve a abrir PartyLink.", "Update installed. Reopen PartyLink.", "MàJ installée. Rouvrez PartyLink.", "Update installiert. PartyLink neu öffnen.", "Atualização instalada. Reabra o PartyLink."},
        {"Actualización verificada. Lista para instalar.", "Update verified. Ready to install.", "Mise à jour vérifiée. Prête à installer.", "Update geprüft. Bereit zur Installation.", "Atualização verificada. Pronta para instalar."},
        {"Actualización verificada. Cerrando PartyLink para instalar...", "Update verified. Closing PartyLink to install...", "MàJ vérifiée. Fermeture de PartyLink pour installer...", "Update geprüft. PartyLink wird zur Installation geschlossen...", "Atualização verificada. Fechando o PartyLink para instalar..."},
        {"Instalando actualización...", "Installing update...", "Installation de la MàJ...", "Update wird installiert...", "Instalando atualização..."},
        {"Invitación enviada", "Invite sent", "Invitation envoyée", "Einladung gesendet", "Convite enviado"},
        {"Iniciando grupo e invitando...", "Starting party & inviting...", "Lancement du groupe et invitation...", "Starte Party & lade ein...", "Iniciando grupo e convidando..."},
        {"Grupo iniciado e invitación enviada", "Party started & invite sent", "Groupe lancé et invitation envoyée", "Party gestartet & Einladung gesendet", "Grupo iniciado e convite enviado"},
        {"Error al invitar", "Failed to invite", "Échec de l'invitation", "Einladung fehlgeschlagen", "Erro ao convidar"},
        {"Actualización lista · Cierra PartyLink con el botón PS", "Update ready · Close PartyLink via the PS button", "MàJ prête · Fermez PartyLink avec la touche PS", "Update bereit · Schließe PartyLink per PS-Taste", "Atualização pronta · Feche o PartyLink pelo botão PS"},
        {"Pulsa PS → Opciones → Cerrar app y espera el aviso de PS5.", "Press PS → Options → Close App and wait for the PS5 notice.", "Appuyez sur PS → Options → Fermer et attendez la notif PS5.", "Drücke PS → Optionen → Schließen und warte auf die PS5-Meldung.", "Pressione PS → Opções → Fechar app e aguarde o aviso do PS5."},
        {"error de actualización", "update error", "erreur de MàJ", "Update-Fehler", "erro de atualização"},
        {"espera", "wait", "attendez", "bitte warten", "aguarde"},
        {"espera un momento", "please wait", "veuillez patienter", "bitte warten", "aguarde um momento"},
        /* Complete 100% UI, toasts, modals & hints coverage */
        {"Sin sesión", "Not signed in", "Non connecté", "Nicht angemeldet", "Sem sessão"},
        {"Cerrar sesión", "Sign out", "Déconnexion", "Abmelden", "Sair da conta"},
        {"Sin audio", "No audio", "Sans audio", "Kein Audio", "Sem áudio"},
        {"Micro off", "Mic off", "Micro off", "Mikro aus", "Micro off"},
        {"Sin servicio", "No service", "Hors service", "Kein Dienst", "Sem serviço"},
        {"Aviso", "Notice", "Avis", "Hinweis", "Aviso"},
        {"Mensaje PSN", "PSN Message", "Message PSN", "PSN-Nachricht", "Mensagem PSN"},
        {"Mensajes PSN", "PSN Messages", "Messages PSN", "PSN-Nachrichten", "Mensagens PSN"},
        {"Abrir chat", "Open chat", "Ouvrir le chat", "Chat öffnen", "Abrir chat"},
        {"Trofeos PSN", "PSN Trophies", "Trophées PSN", "PSN-Trophäen", "Troféus PSN"},
        {"Grupo PSN", "PSN Group", "Groupe PSN", "PSN-Gruppe", "Grupo PSN"},
        {"Integrado en PS5", "Built into PS5", "Intégré à la PS5", "In PS5 integriert", "Integrado no PS5"},
        {"Vincula tu cuenta una vez para iniciar automáticamente", "Link your account once to sign in automatically", "Liez votre compte une fois pour vous connecter automatiquement", "Konto einmal verknüpfen für automatischen Login", "Vincule sua conta uma vez para entrar automaticamente"},
        {"Iniciando PartyLink", "Starting PartyLink", "Démarrage de PartyLink", "PartyLink wird gestartet", "Iniciando PartyLink"},
        {"Conectando al servicio de la consola. Se reintentará automáticamente.", "Connecting to console service. Retrying automatically.", "Connexion au service console. Nouvelle tentative auto.", "Verbinde mit Konsolendienst. Automatischer Neuversuch.", "Conectando ao serviço do console. Tentando novamente."},
        {"Comprueba que PartyLink está activo. Volveremos a intentar la conexión automáticamente.", "Check that PartyLink is running. Retrying connection automatically.", "Vérifiez que PartyLink est actif. Nouvelle tentative auto.", "Prüfe, ob PartyLink aktiv ist. Verbinde erneut...", "Verifique se o PartyLink está ativo. Tentando novamente."},
        {"Recuperando tu sesión de PSN…", "Restoring your PSN session...", "Récupération de votre session PSN...", "PSN-Sitzung wird wiederhergestellt...", "Recuperando sua sessão PSN..."},
        {"Vincula tu cuenta para ver tus grupos.", "Link your account to view your parties.", "Liez votre compte pour voir vos groupes.", "Verknüpfe dein Konto, um Partys zu sehen.", "Vincule sua conta para ver seus grupos."},
        {"No se han detectado llamadas. Puedes buscarlas desde Chats.", "No active calls found. You can check from Chats.", "Aucun appel détecté. Vérifiez depuis Chats.", "Keine Anrufe gefunden. Prüfe unter Chats.", "Nenhuma chamada detectada. Verifique em Chats."},
        {"No hay grupos visibles. Prueba a ver todos o crea uno.", "No visible groups. Try showing all or create one.", "Aucun groupe visible. Affichez tout ou créez-en un.", "Keine sichtbaren Gruppen. Alle zeigen oder neu erstellen.", "Nenhum grupo visível. Mostre todos ou crie um."},
        {"Vincula tu cuenta", "Link your account", "Liez votre compte", "Konto verknüpfen", "Vincule sua conta"},
        {"1. Escanea el QR con la cámara del móvil.", "1. Scan the QR code with your phone camera.", "1. Scannez le QR avec votre téléphone.", "1. Scanne den QR-Code mit dem Handy.", "1. Escaneie o QR com a câmera do celular."},
        {"3. Pégalo y pulsa Vincular PS5 desde el móvil.", "3. Paste it and tap Link PS5 on your phone.", "3. Collez-le et appuyez sur Lier PS5 sur mobile.", "3. Einfügen und auf dem Handy PS5 verknüpfen tippen.", "3. Cole e toque em Vincular PS5 no celular."},
        {"3. Introdúcelo en Ajustes de PartyLink.", "3. Enter it in PartyLink Settings.", "3. Saisissez-le dans les Paramètres de PartyLink.", "3. In den PartyLink-Einstellungen eingeben.", "3. Digite-o nas Configurações do PartyLink."},
        {"Conecta el móvil y la PS5 a la misma red.", "Connect your phone and PS5 to the same network.", "Connectez le mobile et la PS5 au même réseau.", "Verbinde Handy und PS5 mit demselben Netzwerk.", "Conecte o celular e o PS5 na mesma rede."},
        {"El panel móvil no está disponible", "Companion phone UI unavailable", "Interface mobile indisponible", "Handy-Oberfläche nicht verfügbar", "Painel móvel indisponível"},
        {"Preparando el panel móvil…", "Starting companion phone UI...", "Préparation du panneau mobile...", "Starte Handy-Oberfläche...", "Preparando o painel móvel..."},
        {"También puedes vincular desde Ajustes.", "You can also link from Settings.", "Vous pouvez aussi lier depuis Paramètres.", "Du kannst auch über Einstellungen verknüpfen.", "Você também pode vincular em Ajustes."},
        {"No hay amigos conectados", "No friends online", "Aucun ami en ligne", "Keine Freunde online", "Nenhum amigo online"},
        {"No hay amigos visibles", "No visible friends", "Aucun ami visible", "Keine sichtbaren Freunde", "Nenhum amigo visível"},
        {"Error de carga. Vuelve a seleccionar el chat.", "Loading error. Select the chat again.", "Erreur de chargement. Rouvrez le chat.", "Ladefehler. Wähle den Chat erneut.", "Erro ao carregar. Selecione o chat novamente."},
        {"Cargando videoclip…", "Loading video clip...", "Chargement du clip vidéo...", "Videoclip wird geladen...", "Carregando videoclipe..."},
        {"Círculo para cancelar", "Circle to cancel", "Rond pour annuler", "Kreis zum Abbrechen", "Círculo para cancelar"},
        {"Círculo para volver", "Circle to go back", "Rond pour revenir", "Kreis für Zurück", "Círculo para voltar"},
        {"Sube tus propios .WAV desde el móvil (:8095)", "Upload custom .WAV files from your phone (:8095)", "Importez vos .WAV depuis votre mobile (:8095)", "Eigene .WAV-Dateien per Handy hochladen (:8095)", "Envie seus próprios .WAV pelo celular (:8095)"},
        {"Señal", "Signal", "Signal", "Signal", "Sinal"},
        {"Sin señal", "No signal", "Aucun signal", "Kein Signal", "Sem sinal"},
        {"Vincular desde el móvil", "Link from phone", "Lier depuis le mobile", "Per Handy verknüpfen", "Vincular pelo celular"},
        {"Guía en el móvil", "Phone guide", "Guide sur mobile", "Anleitung am Handy", "Guia no celular"},
        {"Panel de cuenta desde un dispositivo de tu red local", "Account panel from any device on your local network", "Panneau de compte depuis votre réseau local", "Kontopanel von einem Gerät im lokalen Netzwerk", "Painel de conta a partir da sua rede local"},
        {"Mantén en privado el código de acceso a tu cuenta.", "Keep your account access token private.", "Gardez votre code d'accès privé.", "Halte deinen Zugangs-Token privat.", "Mantenha o código de acesso da sua conta privado."},
        {"L1  /  R1     Pestañas           L     Cursor           R     Desplazar", "L1  /  R1     Tabs           L     Cursor           R     Scroll", "L1  /  R1     Onglets           L     Curseur           R     Défiler", "L1  /  R1     Reiter           L     Cursor           R     Scrollen", "L1  /  R1     Abas           L     Cursor           R     Rolar"},
        {"R3   ·   Buscar llamada o unirse", "R3   ·   Find or join call", "R3   ·   Chercher ou rejoindre", "R3   ·   Anruf suchen / beitreten", "R3   ·   Buscar ou entrar"},
        {"Triángulo   ·   Favorito", "Triangle   ·   Favorite", "Triangle   ·   Favori", "Dreieck   ·   Favorit", "Triângulo   ·   Favorito"},
        {"Perfil de trofeos privado u oculto en PSN", "Trophy profile is private or hidden on PSN", "Profil de trophées privé ou masqué sur PSN", "Trophäenprofil auf PSN privat oder verborgen", "Perfil de troféus privado ou oculto na PSN"},
        {"Cargando información del perfil...", "Loading profile information...", "Chargement des infos du profil...", "Lade Profilinformationen...", "Carregando informações do perfil..."},
        {"Esta acción se aplicará directamente en tu cuenta PSN.", "This action applies directly to your PSN account.", "Cette action s'applique directement à votre compte PSN.", "Diese Aktion wird direkt auf dein PSN-Konto angewendet.", "Esta ação será aplicada diretamente na sua conta PSN."},
        {"Sí, eliminar (X)", "Yes, remove (X)", "Oui, supprimer (X)", "Ja, entfernen (X)", "Sim, remover (X)"},
        {"Sí, bloquear (X)", "Yes, block (X)", "Oui, bloquer (X)", "Ja, blockieren (X)", "Sim, bloquear (X)"},
        {"Añadir favorito", "Add favorite", "Ajouter aux favoris", "Als Favorit hinzufügen", "Adicionar favorito"},
        {"Cerrar (O)", "Close (O)", "Fermer (O)", "Schließen (O)", "Fechar (O)"},
        {"Usa el cursor o la cruceta para elegir una opción · O para cerrar", "Use cursor or D-pad to pick an option · O to close", "Utilisez le curseur ou la croix · O pour fermer", "Mit Cursor oder Steuerkreuz wählen · O zum Schließen", "Use o cursor ou direcional para escolher · O para fechar"},
        {"¿Cerrar sesión en PartyLink?", "Sign out of PartyLink?", "Se déconnecter de PartyLink ?", "Von PartyLink abmelden?", "Sair da conta no PartyLink?"},
        {"¿Borrar el código NPSSO?", "Delete NPSSO token?", "Supprimer le code NPSSO ?", "NPSSO-Token löschen?", "Apagar o código NPSSO?"},
        {"Tendrás que vincular tu cuenta otra vez.", "You will need to link your account again.", "Vous devrez lier votre compte à nouveau.", "Du musst dein Konto erneut verknüpfen.", "Você precisará vincular sua conta novamente."},
        {"La sesión actual puede seguir activa.", "The current session may remain active.", "La session actuelle peut rester active.", "Die aktuelle Sitzung bleibt evtl. aktiv.", "A sessão atual pode continuar ativa."},
        {"Cerrar sesión (X)", "Sign out (X)", "Déconnexion (X)", "Abmelden (X)", "Sair (X)"},
        {"Borrar (X)", "Delete (X)", "Supprimer (X)", "Löschen (X)", "Apagar (X)"},
        {"Cancelar  (O)", "Cancel  (O)", "Annuler  (O)", "Abbrechen  (O)", "Cancelar  (O)"},
        {"¿Iniciar grupo de voz?", "Start voice party?", "Lancer un groupe vocal ?", "Sprach-Party starten?", "Iniciar grupo de voz?"},
        {"L1/R1 Cursor · L2 Símb · R2 Mayús", "L1/R1 Cursor · L2 Symb · R2 Caps", "L1/R1 Curseur · L2 Symb · R2 Maj", "L1/R1 Cursor · L2 Symb · R2 Groß", "L1/R1 Cursor · L2 Símb · R2 Maiúsc"},
        {"L1/R1 Cursor  ·  L2 Símb  ·  R2 Mayús", "L1/R1 Cursor  ·  L2 Symb  ·  R2 Caps", "L1/R1 Curseur  ·  L2 Symb  ·  R2 Maj", "L1/R1 Cursor  ·  L2 Symb  ·  R2 Groß", "L1/R1 Cursor  ·  L2 Símb  ·  R2 Maiúsc"},
        {"Elige un sticker (X) · O Cerrar", "Pick a sticker (X) · O Close", "Choisissez un sticker (X) · O Fermer", "Sticker wählen (X) · O Schließen", "Escolha um sticker (X) · O Fechar"},
        {"L1 / R1 Cambiar pack", "L1 / R1 Switch pack", "L1 / R1 Changer de pack", "L1 / R1 Paket wechseln", "L1 / R1 Trocar pacote"},
        /* Toasts & status messages */
        {"No se pudieron consultar las llamadas disponibles", "Could not check available calls", "Impossible de vérifier les appels disponibles", "Verfügbare Anrufe konnten nicht geprüft werden", "Não foi possível consultar as chamadas disponíveis"},
        {"Sesión PSN caducada (401)", "PSN session expired (401)", "Session PSN expirée (401)", "PSN-Sitzung abgelaufen (401)", "Sessão PSN expirada (401)"},
        {"PSN denegó el acceso (403)", "PSN denied access (403)", "Accès refusé par PSN (403)", "PSN verweigerte Zugriff (403)", "PSN negou o acesso (403)"},
        {"PSN devolvió un formato desconocido (415)", "PSN returned an unknown format (415)", "Format inconnu renvoyé par PSN (415)", "PSN lieferte unbekanntes Format (415)", "PSN retornou formato desconhecido (415)"},
        {"PSN pidió esperar (429)", "PSN rate-limited request (429)", "Limite PSN atteinte, patientez (429)", "PSN-Rate-Limit erreicht (429)", "PSN pediu para aguardar (429)"},
        {"PSN no devolvió el adjunto (502)", "PSN did not return attachment (502)", "Pièce jointe non renvoyée par PSN (502)", "PSN lieferte keinen Anhang (502)", "PSN não retornou o anexo (502)"},
        {"No se pudo descargar el adjunto", "Could not download attachment", "Impossible de télécharger la pièce jointe", "Anhang konnte nicht geladen werden", "Não foi possível baixar o anexo"},
        {"Espera a que se cargue la foto", "Wait for the photo to load", "Attendez le chargement de la photo", "Warte, bis das Foto geladen ist", "Aguarde a foto carregar"},
        {"No se pudo ampliar la foto", "Could not open full photo", "Impossible d'agrandir la photo", "Foto konnte nicht vergrößert werden", "Não foi possível ampliar a foto"},
        {"No hay más fotos cargadas", "No more loaded photos", "Plus aucune photo chargée", "Keine weiteren Fotos geladen", "Não há mais fotos carregadas"},
        {"Grupo visible", "Group shown", "Groupe affiché", "Gruppe sichtbar", "Grupo visível"},
        {"Grupo ocultado", "Group hidden", "Groupe masqué", "Gruppe ausgeblendet", "Grupo ocultado"},
        {"Favorito actualizado", "Favorite updated", "Favori mis à jour", "Favorit aktualisiert", "Favorito atualizado"},
        {"Amigo eliminado", "Friend removed", "Ami supprimé", "Freund entfernt", "Amigo removido"},
        {"No se pudo eliminar al amigo", "Could not remove friend", "Impossible de supprimer l'ami", "Freund konnte nicht entfernt werden", "Não foi possível remover o amigo"},
        {"Usuario bloqueado en PSN", "User blocked on PSN", "Utilisateur bloqué sur PSN", "Nutzer auf PSN blockiert", "Usuário bloqueado na PSN"},
        {"No se pudo bloquear al usuario", "Could not block user", "Impossible de bloquer l'utilisateur", "Nutzer konnte nicht blockiert werden", "Não foi possível bloquear o usuário"},
        {"Chat abierto", "Chat opened", "Chat ouvert", "Chat geöffnet", "Chat aberto"},
        {"No se pudo abrir el chat", "Could not open chat", "Impossible d'ouvrir le chat", "Chat konnte nicht geöffnet werden", "Não foi possível abrir o chat"},
        {"Saliste del grupo", "Left the party", "Vous avez quitté le groupe", "Party verlassen", "Você saiu do grupo"},
        {"Grupo sin identificador", "Group missing ID", "Groupe sans identifiant", "Gruppe ohne Kennung", "Grupo sem identificador"},
        {"Sal del grupo actual antes de cambiar", "Leave current party before switching", "Quittez le groupe actuel avant de changer", "Aktuelle Party vor dem Wechsel verlassen", "Saia do grupo atual antes de trocar"},
        {"Uniéndote al grupo...", "Joining party...", "Connexion au groupe...", "Trete Party bei...", "Entrando no grupo..."},
        {"No se pudo entrar en el grupo", "Could not join party", "Impossible de rejoindre le groupe", "Beitritt zur Party fehlgeschlagen", "Não foi possível entrar no grupo"},
        {"No se pudo iniciar la voz. Pulsa X para reintentar", "Could not start voice. Press X to retry", "Échec du démarrage vocal. Appuyez sur X", "Sprache konnte nicht gestartet werden. X erneut", "Falha ao iniciar voz. Pressione X para tentar"},
        {"Conectado · Al salir sigues en el grupo (usa Salir del grupo)", "Connected · You stay in party when closing app (use Leave Party)", "Connecté · Vous restez en appel en quittant (utilisez Quitter)", "Verbunden · Du bleibst beim Schließen in der Party", "Conectado · Ao sair você continua na call (use Sair do grupo)"},
        {"Conexión de voz solicitada", "Voice connection requested", "Connexion vocale demandée", "Sprachverbindung angefordert", "Conexão de voz solicitada"},
        {"Llamada disponible. Pulsa R3 o Unirse", "Call available. Press R3 or Join", "Appel disponible. Appuyez sur R3 ou Rejoindre", "Anruf verfügbar. R3 oder Beitreten drücken", "Chamada disponível. Pressione R3 ou Entrar"},
        {"No se detectó una llamada en este chat", "No active call found in this chat", "Aucun appel détecté dans ce chat", "Kein aktiver Anruf in diesem Chat", "Nenhuma chamada detectada neste chat"},
        {"No se confirmó el cierre de la pantalla", "Could not confirm screen close", "Fermeture d'écran non confirmée", "Schließen der Bildschirmfreigabe unbestätigt", "Não foi possível confirmar o fechamento da tela"},
        {"Entra primero en un grupo de voz", "Join a voice party first", "Rejoignez d'abord un groupe vocal", "Tritt zuerst einer Sprach-Party bei", "Entre primeiro em um grupo de voz"},
        {"Nadie comparte pantalla en este grupo", "Nobody is sharing screen in this party", "Personne ne partage d'écran ici", "Niemand teilt den Bildschirm in dieser Party", "Ninguém está compartilhando tela neste grupo"},
        {"No se pudo iniciar el visor", "Could not start viewer", "Impossible de lancer le lecteur", "Viewer konnte nicht gestartet werden", "Não foi possível iniciar o visualizador"},
        {"No se pudo abrir la pantalla", "Could not open shared screen", "Impossible d'ouvrir l'écran partagé", "Bildschirmfreigabe konnte nicht geöffnet werden", "Não foi possível abrir a tela"},
        {"No se pudo desconectar", "Could not disconnect", "Impossible de se déconnecter", "Trennen fehlgeschlagen", "Não foi possível desconectar"},
        {"Voz desconectada", "Voice disconnected", "Voix déconnectée", "Sprache getrennt", "Voz desconectada"},
        {"Elige un grupo para entrar", "Pick a party to join", "Choisissez un groupe à rejoindre", "Wähle eine Party zum Beitreten", "Escolha um grupo para entrar"},
        {"No se pudo iniciar el grupo", "Could not start party", "Impossible de lancer le groupe", "Party konnte nicht gestartet werden", "Não foi possível iniciar o grupo"},
        {"El grupo gestiona el modo mientras estás en llamada", "Party manages audio mode while in call", "Le groupe gère le mode pendant l'appel", "Party verwaltet den Modus während des Anrufs", "O grupo gerencia o modo durante a chamada"},
        {"Modo: Eco local", "Mode: Local echo", "Mode : Écho local", "Modus: Lokales Echo", "Modo: Eco local"},
        {"No se pudo cambiar el modo", "Could not change mode", "Impossible de changer le mode", "Modus konnte nicht geändert werden", "Não foi possível mudar o modo"},
        {"No se pudo cambiar la salida", "Could not change output", "Impossible de changer la sortie", "Ausgabe konnte nicht geändert werden", "Não foi possível mudar a saída"},
        {"Mensaje enviado", "Message sent", "Message envoyé", "Nachricht gesendet", "Mensagem enviada"},
        {"No se confirmó el envío. Revisa el chat", "Send not confirmed. Check the chat", "Envoi non confirmé. Vérifiez le chat", "Senden nicht bestätigt. Chat prüfen", "Envio não confirmado. Verifique o chat"},
        {"Error añadiendo amigo", "Error adding friend", "Erreur lors de l'ajout d'ami", "Fehler beim Hinzufügen", "Erro ao adicionar amigo"},
        {"No se pudo guardar el código", "Could not save token", "Impossible d'enregistrer le code", "Token konnte nicht gespeichert werden", "Não foi possível salvar o código"},
        {"Cuenta PSN vinculada", "PSN account linked", "Compte PSN lié", "PSN-Konto verknüpft", "Conta PSN vinculada"},
        {"Comprobando la sesión", "Checking session", "Vérification de la session", "Prüfe Sitzung", "Verificando a sessão"},
        {"Error vinculando cuenta", "Error linking account", "Erreur de liaison du compte", "Fehler beim Verknüpfen des Kontos", "Erro ao vincular conta"},
        {"No se pudo enviar el sticker", "Could not send sticker", "Impossible d'envoyer le sticker", "Sticker konnte nicht gesendet werden", "Não foi possível enviar o sticker"},
        {"No se pudo ajustar el audio", "Could not adjust audio", "Impossible de régler l'audio", "Audio konnte nicht angepasst werden", "Não foi possível ajustar o áudio"},
        {"Sin pistas de voz", "No voice tracks", "Aucune piste vocale", "Keine Sprachspuren", "Sem faixas de voz"},
        {"Sin voz entrante", "No incoming voice", "Aucune voix entrante", "Keine eingehende Sprache", "Sem voz recebida"},
        {"Error de voz", "Voice error", "Erreur vocale", "Sprachfehler", "Erro de voz"},
        {"Micrófono silenciado", "Microphone muted", "Micro coupé", "Mikrofon stummgeschaltet", "Microfone silenciado"},
        {"Sal del grupo actual antes de crear otro", "Leave current party before creating another", "Quittez le groupe actuel avant d'en créer un autre", "Verlasse die aktuelle Party zuerst", "Saia do grupo atual antes de criar outro"},
        {"Sal del grupo antes de cerrar sesión", "Leave party before signing out", "Quittez le groupe avant de vous déconnecter", "Verlasse die Party vor dem Abmelden", "Saia do grupo antes de desconectar"},
        {"No se pudo cerrar la sesión", "Could not sign out", "Impossible de se déconnecter", "Abmelden fehlgeschlagen", "Não foi possível sair da conta"},
        {"Sesión cerrada", "Signed out", "Déconnecté", "Abgemeldet", "Sessão encerrada"},
        {"Código borrado", "Token deleted", "Code supprimé", "Token gelöscht", "Código apagado"},
        {"No se pudo borrar el código", "Could not delete token", "Impossible de supprimer le code", "Token konnte nicht gelöscht werden", "Não foi possível apagar o código"},
        {"Voz normal", "Normal voice", "Voix normale", "Normale Stimme", "Voz normal"},
        {"Sonido detenido", "Sound stopped", "Son arrêté", "Sound gestoppt", "Som interrompido"},
        {"Error creando grupo", "Error creating party", "Erreur lors de la création du groupe", "Fehler beim Erstellen der Party", "Erro ao criar grupo"},
        {"Grupo favorito actualizado", "Favorite group updated", "Groupe favori mis à jour", "Favoritengruppe aktualisiert", "Grupo favorito atualizado"},
        {"Este grupo ya está iniciado. Pulsa Unirse", "This party is already active. Press Join", "Ce groupe est déjà actif. Appuyez sur Rejoindre", "Diese Party läuft bereits. Drücke Beitreten", "Este grupo já está ativo. Pressione Entrar"},
        {"No hay grupo activo. Pulsa Iniciar", "No active party. Press Start", "Aucun groupe actif. Appuyez sur Lancer", "Keine aktive Party. Drücke Starten", "Nenhum grupo ativo. Pressione Iniciar"},
        {"No se pudo guardar el tema", "Could not save theme", "Impossible d'enregistrer le thème", "Thema konnte nicht gespeichert werden", "Não foi possível salvar o tema"},
        {"Sonido en avisos activado", "Alert sound enabled", "Son des alertes activé", "Hinweiston aktiviert", "Som de avisos ativado"},
        {"Sonido en avisos silenciado", "Alert sound muted", "Son des alertes coupé", "Hinweiston stumm", "Som de avisos silenciado"},
        {"No se pudo guardar el ajuste", "Could not save setting", "Impossible d'enregistrer le réglage", "Einstellung konnte nicht gespeichert werden", "Não foi possível salvar o ajuste"},
        {"Sonidos activados", "UI sounds enabled", "Sons activés", "UI-Töne aktiviert", "Sons ativados"},
        {"Sonidos silenciados", "UI sounds muted", "Sons coupés", "UI-Töne stumm", "Sons silenciados"},
        {"Música no disponible", "Music unavailable", "Musique indisponible", "Musik nicht verfügbar", "Música indisponível"},
        {"Música activada", "Music enabled", "Musique activée", "Musik aktiviert", "Música ativada"},
        {"Música silenciada", "Music muted", "Musique coupée", "Musik stumm", "Música silenciada"},
        {"Vincula tu cuenta con Introducir código", "Link your account via Enter NPSSO", "Liez votre compte via Saisir le code", "Konto über Token eingeben verknüpfen", "Vincule sua conta com Inserir código"},
        {"Error al renovar", "Refresh error", "Erreur de renouvellement", "Aktualisierungsfehler", "Erro ao renovar"},
        {"Comprobando sesión", "Checking session", "Vérification de la session", "Prüfe Sitzung", "Verificando sessão"},
        {"No se pudo renovar la sesión", "Could not refresh session", "Impossible de renouveler la session", "Sitzung konnte nicht erneuert werden", "Não foi possível renovar a sessão"},
        {"Sesión revalidada", "Session refreshed", "Session renouvelée", "Sitzung erneuert", "Sessão renovada"},
        {"No se pudo exportar el registro", "Could not export log", "Impossible d'exporter le journal", "Log konnte nicht exportiert werden", "Não foi possível exportar o registro"},
        {"Error descargando el videoclip", "Error downloading video clip", "Erreur de téléchargement du clip", "Fehler beim Laden des Videoclips", "Erro ao baixar o videoclipe"},
        {"Tiempo de espera del vídeo agotado", "Video load timed out", "Délai d'attente vidéo expiré", "Zeitüberschreitung beim Laden des Videos", "Tempo limite do vídeo esgotado"},
        {"No se pudo reproducir el vídeo", "Could not play video", "Impossible de lire la vidéo", "Video konnte nicht abgespielt werden", "Não foi possível reproduzir o vídeo"},
        {"No se pudo leer el vídeo", "Could not read video", "Impossible de lire le flux vidéo", "Video konnte nicht gelesen werden", "Não foi possível ler o vídeo"},
        {"Error al recibir vídeo", "Error receiving video", "Erreur de réception vidéo", "Fehler beim Videoempfang", "Erro ao receber vídeo"},
        {"Sin imagen. Comprueba la emisión", "No video frame. Check the stream", "Aucune image. Vérifiez la diffusion", "Kein Bild. Prüfe den Stream", "Sem imagem. Verifique a transmissão"},
        {"Conectado al grupo", "Connected to party", "Connecté au groupe", "Mit Party verbunden", "Conectado ao grupo"},
        {"No se pudo unir al grupo", "Could not join party", "Impossible de rejoindre le groupe", "Beitritt fehlgeschlagen", "Não foi possível entrar no grupo"},
        {"Test de red", "Network Test", "Test réseau", "Netzwerktest", "Teste de rede"},
        {"Probando red y DNS...", "Testing network & DNS...", "Test réseau et DNS...", "Prüfe Netzwerk & DNS...", "Testando rede e DNS..."},
        {"Test de red: Todo OK", "Network Test: All OK", "Test réseau : Tout OK", "Netzwerktest: Alles OK", "Teste de rede: Tudo OK"},
        {"DNS bloquea APIs de PSN", "DNS blocks PSN APIs", "Le DNS bloque les API PSN", "DNS blockiert PSN-APIs", "DNS bloqueia APIs da PSN"},
        {"Demonio no responde", "Daemon unreachable", "Démon injoignable", "Daemon nicht erreichbar", "Daemon inacessível"},
    };
    for (const auto &row : kTr) {
        if (!std::strcmp(s, row.es)) {
            return (L == 1) ? row.en : (L == 2) ? row.fr : (L == 3) ? row.de : row.pt;
        }
    }
    /* Dynamic patterns (numbers, counters, notifications, chat invite text) */
    static char rbuf[8][256];
    static int ridx = 0;
    char *out = rbuf[ridx];
    ridx = (ridx + 1) & 7;

    int a = 0, b = 0;
    if (const char *pl = std::strstr(s, " en línea de ")) {
        a = std::atoi(s);
        b = std::atoi(pl + std::strlen(" en línea de "));
        const char *fmt = (L==1) ? "%d online of %d" : (L==2) ? "%d en ligne sur %d" : (L==3) ? "%d online von %d" : "%d online de %d";
        std::snprintf(out, 256, fmt, a, b); return out;
    }
    if (std::sscanf(s, "Conversaciones (%d / %d)", &a, &b) == 2) {
        const char *fmt = (L==1) ? "Conversations (%d / %d)" : (L==2) ? "Conversations (%d / %d)" : (L==3) ? "Chats (%d / %d)" : "Conversas (%d / %d)";
        std::snprintf(out, 256, fmt, a, b); return out;
    }
    if (std::sscanf(s, "En la sala (%d)", &a) == 1) {
        const char *fmt = (L==1) ? "In party (%d)" : (L==2) ? "En salon (%d)" : (L==3) ? "In Party (%d)" : "Na sala (%d)";
        std::snprintf(out, 256, fmt, a); return out;
    }
    if (std::sscanf(s, "%d de %d", &a, &b) == 2) {
        const char *fmt = (L==1) ? "%d of %d" : (L==2) ? "%d sur %d" : (L==3) ? "%d von %d" : "%d de %d";
        std::snprintf(out, 256, fmt, a, b); return out;
    }
    if (!std::strncmp(s, "Duración aviso: ", std::strlen("Duración aviso: "))) {
        a = std::atoi(s + std::strlen("Duración aviso: "));
        const char *fmt = (L==1) ? "Alert duration: %ds" : (L==2) ? "Durée alerte : %ds" : (L==3) ? "Anzeigedauer: %ds" : "Duração aviso: %ds";
        std::snprintf(out, 256, fmt, a); return out;
    }
    if (!std::strncmp(s, "Modo: ", 6)) {
        const char *pfx = (L==1) ? "Mode: " : (L==2) ? "Mode : " : (L==3) ? "Modus: " : "Modo: ";
        std::snprintf(out, 256, "%s%s", pfx, tr_ui(s + 6)); return out;
    }
    if (!std::strncmp(s, "Salida: ", 8)) {
        const char *pfx = (L==1) ? "Output: " : (L==2) ? "Sortie : " : (L==3) ? "Ausgabe: " : "Saída: ";
        std::snprintf(out, 256, "%s%s", pfx, tr_ui(s + 8)); return out;
    }
    if (!std::strncmp(s, "Tú · ", std::strlen("Tú · "))) {
        const char *pfx = (L==1) ? "You · " : (L==2) ? "Toi · " : (L==3) ? "Du · " : "Você · ";
        std::snprintf(out, 256, "%s%s", pfx, s + std::strlen("Tú · ")); return out;
    }
    if (std::sscanf(s, "Volumen de voz: %d%%", &a) == 1) {
        const char *fmt = (L==1) ? "Voice volume: %d%%" : (L==2) ? "Volume vocal : %d%%" : (L==3) ? "Sprachlautstärke: %d%%" : "Volume de voz: %d%%";
        std::snprintf(out, 256, fmt, a); return out;
    }
    if (!std::strncmp(s, "Sesión activa: ", 16)) {
        const char *pfx = (L==1) ? "Active session: " : (L==2) ? "Session active : " : (L==3) ? "Aktive Sitzung: " : "Sessão ativa: ";
        std::snprintf(out, 256, "%s%s", pfx, s + 16); return out;
    }
    if (!std::strncmp(s, "Tema: ", 6)) {
        const char *pfx = (L==1) ? "Theme: " : (L==2) ? "Thème : " : (L==3) ? "Thema: " : "Tema: ";
        std::snprintf(out, 256, "%s%s", pfx, s + 6); return out;
    }
    if (!std::strncmp(s, "Idioma: ", 8)) {
        const char *pfx = (L==1) ? "Language: " : (L==2) ? "Langue : " : (L==3) ? "Sprache: " : "Idioma: ";
        std::snprintf(out, 256, "%s%s", pfx, s + 8); return out;
    }
    if (!std::strncmp(s, "Llamada disponible: ", 20)) {
        const char *pfx = (L==1) ? "Party available: " : (L==2) ? "Appel disponible : " : (L==3) ? "Party verfügbar: " : "Chamada disponível: ";
        std::snprintf(out, 256, "%s%s", pfx, s + 20); return out;
    }
    if (!std::strncmp(s, "Llamada iniciada en ", 20)) {
        const char *pfx = (L==1) ? "Party started in " : (L==2) ? "Appel lancé dans " : (L==3) ? "Party gestartet in " : "Chamada iniciada em ";
        std::snprintf(out, 256, "%s%s", pfx, s + 20); return out;
    }
    if (!std::strncmp(s, "Grupo de ", 9)) {
        const char *pfx = (L==1) ? "Party of " : (L==2) ? "Groupe de " : (L==3) ? "Party von " : "Grupo de ";
        std::snprintf(out, 256, "%s%s", pfx, s + 9); return out;
    }
    if (!std::strncmp(s, "Uniéndote al grupo", 19)) {
        const char *pfx = (L==1) ? "Joining party" : (L==2) ? "Connexion au groupe" : (L==3) ? "Trete Party bei" : "Entrando no grupo";
        std::snprintf(out, 256, "%s%s", pfx, s + 19); return out;
    }
    if (!std::strncmp(s, "Nueva versión disponible: ", 27)) {
        const char *pfx = (L==1) ? "New version available: " : (L==2) ? "Nouvelle version disponible : " : (L==3) ? "Neue Version verfügbar: " : "Nova versão disponível: ";
        std::snprintf(out, 256, "%s%s", pfx, s + 27); return out;
    }
    if (!std::strncmp(s, "Actualizado (", 13)) {
        const char *pfx = (L==1) ? "Up to date (" : (L==2) ? "À jour (" : (L==3) ? "Aktuell (" : "Atualizado (";
        std::snprintf(out, 256, "%s%s", pfx, s + 13); return out;
    }
    if (const char *pm = std::strstr(s, " más")) {
        size_t pre = static_cast<size_t>(pm - s);
        const char *rep = (L==1) ? " more" : (L==2) ? " de plus" : (L==3) ? " mehr" : " mais";
        if (pre < 220) { std::snprintf(out, 256, "%.*s%s%s", (int)pre, s, rep, pm + 5); return out; }
    }
    if (const char *pi = std::strstr(s, " ha invitado al círculo a unirse a un grupo.")) {
        size_t pre = static_cast<size_t>(pi - s);
        const char *rep = (L==1) ? " invited the group to join a party." :
                          (L==2) ? " a invité le groupe à rejoindre une party." :
                          (L==3) ? " hat die Gruppe zu einer Party eingeladen." :
                                   " convidou o grupo para entrar em uma party.";
        if (pre < 140) { std::snprintf(out, 256, "%.*s%s", (int)pre, s, rep); return out; }
    }
    if (!std::strncmp(s, "¿Eliminar a ", 13)) {
        const char *suf = std::strstr(s + 13, " de tu lista de amigos?");
        if (suf) {
            size_t nlen = static_cast<size_t>(suf - (s + 13));
            const char *fmt = (L==1) ? "Remove %.*s from your friends list?" :
                              (L==2) ? "Supprimer %.*s de vos amis ?" :
                              (L==3) ? "%.*s aus deiner Freundesliste entfernen?" :
                                       "Remover %.*s da sua lista de amigos?";
            std::snprintf(out, 256, fmt, (int)nlen, s + 13); return out;
        }
    }
    if (!std::strncmp(s, "¿Bloquear a ", 13)) {
        const char *suf = std::strstr(s + 13, " en PlayStation Network?");
        if (suf) {
            size_t nlen = static_cast<size_t>(suf - (s + 13));
            const char *fmt = (L==1) ? "Block %.*s on PlayStation Network?" :
                              (L==2) ? "Bloquer %.*s sur PlayStation Network ?" :
                              (L==3) ? "%.*s im PlayStation Network blockieren?" :
                                       "Bloquear %.*s na PlayStation Network?";
            std::snprintf(out, 256, fmt, (int)nlen, s + 13); return out;
        }
    }
    return s;
}
void draw_ttf(int x, int y, const char *text, int px_size, RGB c, bool bold, int max_w = 0) noexcept {
    if (!text) return; text = tr_ui(text); text = plnk_i18n::shape_arabic_rtl(text); stbtt_fontinfo *fi = (bold && g_has_bold) ? &g_font_bold : &g_font_reg; if (!g_has_reg && !g_has_bold) return;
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
    if (!text) return 0; text = tr_ui(text); text = plnk_i18n::shape_arabic_rtl(text); int w = 0; const char *p = text;
    while (*p) { int cp = utf8_next(p); if (!cp) break; if (const CachedGlyph *g = get_glyph(cp, px_size, bold ? 1 : 0)) w += g->adv; }
    return w;
}
/* Raw variants for release notes: never pass user/release text through tr_ui. */
void draw_ttf_raw(int x, int y, const char *text, int px_size, RGB c, bool bold, int max_w = 0) noexcept {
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
struct FxSoundItem { char id[48]{}; char label[48]{}; bool custom = false; };
struct FxUiState {
    bool open = false;
    bool enabled = false;
    bool preview = false;
    bool sb_monitor = true;
    char name[32]{"Normal"};
    int pitch = 0, robot_hz = 0, robot_mix = 0, radio = 0, echo_ms = 120, echo_mix = 0, drive = 0, reverb = 0;
    bool rnnoise = false;
    int gate_db = -42;
    int last_gate = -42;
    int sb_vol = 85;
    FxSoundItem sounds[48]{};
    char profiles[16][32]{};
    int profile_count = 0;
    bool personal = false;
    int profile_page = 0, sound_page = 0;
    int sound_count = 0;
};
FxUiState g_fx{};
int g_room_size = 0;
bool fetch_fx_state() noexcept;
int page_count(int n, int size) noexcept { return n > 0 ? 1 + (n-1)/size : 1; }
void step_page(int &page, int delta, int count) noexcept {
    page = (page + count + (delta < 0 ? -1 : 1)) % count;
}
void sound_trigger(std::uint32_t hit) noexcept {
    const auto trigger=hit & (kBtnL2|kBtnR2);
    if (trigger==kBtnL2 || trigger==kBtnR2)
        step_page(g_fx.sound_page,trigger==kBtnL2?-1:1,page_count(g_fx.sound_count,12));
}
int next_gate(int db,int dir) noexcept {
    if (!db) return dir>0 ? -54 : 0;
    int next=db+3*dir;
    return next < -54 ? 0 : next > -30 ? -30 : next;
}

bool g_upd_checked = false;
bool g_upd_avail = false;
bool g_upd_can_ota = false;
bool g_upd_modal = false;
bool g_upd_exit_now = false;
bool g_upd_install_armed = false;
int g_upd_modal_btn = 0;
int g_upd_phase = 0;
char g_upd_latest[64]{"v1.1.1"};
char g_upd_notes[16384]{};
char g_upd_err[128]{};
int g_upd_btn_x = 0, g_upd_btn_w = 0;
constexpr int kUpdMaxNoteLines = 400;
constexpr int kUpdNoteLineLen = 256;
char g_upd_lines[kUpdMaxNoteLines][kUpdNoteLineLen];
int g_upd_line_count = 0;
int g_upd_scroll = 0;
int g_upd_lines_lang = -1;
constexpr const char *kAppVersion = "v1.1.1";

struct UpdCheckResult {
    bool ok = false;
    bool avail = false;
    bool can_ota = false;
    int phase = 0;
    char latest[64]{};
    char err[128]{};
    char notes[16384]{};
};
static bool g_upd_poll_pending = false;
static bool g_upd_poll_show = false;
static std::uint64_t g_upd_poll_next_ms = 0;

static bool g_diag_running = false;
static bool g_diag_done = false;
static int g_diag_elfldr = 0;
static int g_diag_auth = 0;
static int g_diag_psn = 0;
static int g_diag_upd_blocked = 1;
static std::uint64_t g_diag_poll_next_ms = 0;

struct FocusRect { int x, y, w, h; };
FocusRect g_c_targets[64]{};
int g_c_count = 0;
void add_c_target(int x, int y, int w, int h) noexcept {
    if (g_c_count < 64) g_c_targets[g_c_count++] = {x, y, w, h};
}
int move_spatial_focus(int cur, int dx, int dy) noexcept {
    if (g_c_count <= 0) return 0;
    if (cur < 0 || cur >= g_c_count) return 0;
    const auto &a = g_c_targets[cur];
    const int acx = a.x + a.w / 2, acy = a.y + a.h / 2;
    int best = -1, best_score = 0x7FFFFFFF;
    for (int i = 0; i < g_c_count; ++i) {
        if (i == cur) continue;
        const auto &b = g_c_targets[i];
        const int bcx = b.x + b.w / 2, bcy = b.y + b.h / 2;
        const int vx = bcx - acx, vy = bcy - acy;
        if (dx > 0 && vx <= 6) continue;
        if (dx < 0 && vx >= -6) continue;
        if (dy > 0 && vy <= 6) continue;
        if (dy < 0 && vy >= -6) continue;
        int primary = dx ? (vx < 0 ? -vx : vx) : (vy < 0 ? -vy : vy);
        int secondary = dx ? (vy < 0 ? -vy : vy) : (vx < 0 ? -vx : vx);
        int score = primary + secondary * 3;
        if (score < best_score) { best_score = score; best = i; }
    }
    return best;
}
constexpr const char *kFxFactoryNames[8] = {
    "Normal", "Demonio", "Ardilla", "Robot", "Walkie-Talkie", "Cueva", "Narrador", "Iglesia"
};
bool factory_name(const char *name) noexcept {
    for (auto preset : kFxFactoryNames) {
        const char *a = name, *b = preset;
        auto lower = [](char c){ return c >= 'A' && c <= 'Z' ? c + 32 : int(c); };
        while (*a && lower(*a) == lower(*b)) { ++a; ++b; }
        if (!*a && !*b) return true;
    }
    return false;
}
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
    // Deduplicate identical active card OR same action+target (e.g. duplicate party invite from poll + push)
    for (int i = 0; i < kMaxUiNotifs; ++i) {
        if (!g_ui_notifs[i].active || now >= g_ui_notifs[i].born_ms + g_ui_notifs[i].dur_ms) continue;
        bool same_msg = !std::strcmp(g_ui_notifs[i].msg, clean);
        bool same_act = (action && action[0] && target && target[0] &&
                         !std::strcmp(g_ui_notifs[i].action, action) &&
                         !std::strcmp(g_ui_notifs[i].target, target));
        if (same_msg || same_act) {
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
int json_hex4(const char *&p, unsigned &out) noexcept {
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = p[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    p += 4;
    out = v;
    return 1;
}
void json_append_cp(char *out, std::size_t cap, std::size_t &i, unsigned cp) noexcept {
    if (cp == 0) return;
    if (cp < 0x80u) {
        if (i + 1 < cap) out[i++] = static_cast<char>(cp);
    } else if (cp < 0x800u) {
        if (i + 2 < cap) {
            out[i++] = static_cast<char>(0xC0u | (cp >> 6));
            out[i++] = static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    } else if (cp < 0x10000u) {
        if (i + 3 < cap) {
            out[i++] = static_cast<char>(0xE0u | (cp >> 12));
            out[i++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            out[i++] = static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    } else {
        if (i + 4 < cap) {
            out[i++] = static_cast<char>(0xF0u | (cp >> 18));
            out[i++] = static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
            out[i++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            out[i++] = static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    }
}
int json_find_str(const char *j, const char *k, char *out, std::size_t cap) noexcept {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!j || !k) return 0;
    char pat[64];
    std::snprintf(pat, sizeof(pat), "\"%s\"", k);
    const char *search = j;
    while (const char *hit = std::strstr(search, pat)) {
        const char *p = hit + std::strlen(pat);
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (*p != ':') { search = hit + 1; continue; }
        ++p;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (*p != '"') { search = hit + 1; continue; }
        ++p;
        std::size_t i = 0;
        while (*p && *p != '"') {
            unsigned cp = 0;
            if (*p != '\\') {
                unsigned char ch = static_cast<unsigned char>(*p++);
                if (ch < 0x20u) return 0;
                if (i + 1 < cap) out[i++] = static_cast<char>(ch);
                continue;
            }
            ++p;
            if (!*p) return 0;
            char esc = *p++;
            if (esc == '"') cp = '"';
            else if (esc == '\\') cp = '\\';
            else if (esc == '/') cp = '/';
            else if (esc == 'b') cp = '\b';
            else if (esc == 'f') cp = '\f';
            else if (esc == 'n') cp = '\n';
            else if (esc == 'r') cp = '\r';
            else if (esc == 't') cp = '\t';
            else if (esc == 'u') {
                unsigned hi = 0;
                if (!json_hex4(p, hi)) return 0;
                if (hi >= 0xD800u && hi <= 0xDBFFu) {
                    if (p[0] != '\\' || p[1] != 'u') return 0;
                    p += 2;
                    unsigned lo = 0;
                    if (!json_hex4(p, lo) || lo < 0xDC00u || lo > 0xDFFFu) return 0;
                    cp = 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (hi >= 0xDC00u && hi <= 0xDFFFu) {
                    return 0;
                } else {
                    cp = hi;
                }
            } else {
                return 0;
            }
            json_append_cp(out, cap, i, cp);
        }
        if (*p != '"') return 0;
        out[i] = '\0';
        return 1;
    }
    return 0;
}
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
    g_fx.rnnoise=json_find_int(buf,"rnnoise",g_fx.rnnoise?1:0)!=0;
    g_fx.preview=json_find_int(buf,"fx_preview",g_fx.preview?1:0)!=0;
    g_fx.gate_db=json_find_int(buf,"gate_db",g_fx.gate_db);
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
        // A missing second field clears json_find_str's destination. Stop at the first valid ID.
        m.resource_video=!m.is_img && detail("\"videoMessageDetail\":","resourceId",m.res_id,sizeof(m.res_id));
        m.video=m.resource_video || (!m.is_img && detail("\"videoMessageDetail\":","ugcId",m.res_id,sizeof(m.res_id)));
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
    if (!path || !*path || std::strlen(path)>=sizeof(active_media)) return -1;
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
            if(diag[0] && hrc==-1) std::snprintf(slot.err,sizeof(slot.err),"No se pudo descargar (%.39s)",diag);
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
    if (!aid || !aid[0]) return;
    if (!current_session[0]) {
        /* Auto-start: if a 1-on-1 group with this friend already exists, start/join it;
           otherwise create a new party and send the invite right away. */
        show_toast("Iniciando grupo e invitando...");
        flush_ui_now();
        const char *fname = "";
        for (int i = 0; i < g_friend_count; ++i) {
            if (!std::strcmp(g_friends[i].id, aid)) { fname = g_friends[i].name; break; }
        }
        const GroupItem *solo = nullptr;
        if (fname[0]) {
            for (int i = 0; i < g_group_count; ++i) {
                const auto &gr = g_groups[i];
                if (gr.member_count > 0 && gr.member_count <= 2 &&
                    (!std::strcmp(gr.name, fname) || std::strstr(gr.members_preview, fname) != nullptr)) {
                    solo = &gr;
                    break;
                }
            }
        }
        char b[256], r[512], sid[96]{};
        bool created_with_group = false;
        if (solo) {
            int api = find_active_party_for(*solo);
            if (api >= 0) {
                enter_voice(g_parties[api].sid, true);
                play_ui_chime();
                return;
            }
            std::snprintf(b, sizeof(b), "{\"groupId\":\"%s\",\"groupName\":\"%s\"}", solo->gid, solo->name);
            created_with_group = true;
        } else {
            std::snprintf(b, sizeof(b), "{\"invitee_account_id\":\"%s\"}", aid);
        }
        if (plnk_http_post("/api/psn/parties/create", b, r, sizeof(r)) != 0 ||
            !json_find_str(r, "sessionId", sid, sizeof(sid)) || !sid[0]) {
            show_toast("No se pudo iniciar el grupo");
            return;
        }
        if (created_with_group) {
            /* Also ensure direct invite to this friend succeeds */
            char ib[256], ir[128];
            std::snprintf(ib, sizeof(ib), "{\"sessionId\":\"%s\",\"accountId\":\"%s\"}", sid, aid);
            (void)plnk_http_post("/api/psn/parties/invite", ib, ir, sizeof(ir));
        }
        enter_voice(sid, false);
        play_ui_chime();
        show_toast("Grupo iniciado e invitación enviada");
        return;
    }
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
    return route==0?"Altavoces TV":"Mando / Cascos";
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
    const int next=(selected_audio_output()==0)?2:0;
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
    if (mode == 5) {
        if (g_osk_buf[0]) {
            char b[160], r[128], escaped[64];
            if (factory_name(g_osk_buf) || !g_osk_buf[std::strspn(g_osk_buf," ")] ||
                !escape_chat_text(g_osk_buf,escaped,sizeof(escaped))) {
                g_osk_mode = 5;
                show_toast("Elige otro nombre para el perfil");
                return;
            }
            // The service snapshots the current DSP parameters, including reverb.
            std::snprintf(b, sizeof(b), "{\"name\":\"%s\",\"enabled\":1}", escaped);
            if (plnk_http_post("/api/fx/profile/save", b, r, sizeof(r)) || !std::strstr(r,"\"ok\":true")) {
                g_osk_mode = 5;
                show_toast("No se pudo guardar el perfil (máximo 16)");
                return;
            }
            g_fx.personal = true;
            bool found = false;
            if (fetch_fx_state()) {
                for (int i=0; i<g_fx.profile_count; ++i)
                    if (!std::strcmp(g_fx.profiles[i],g_fx.name)) { g_fx.profile_page=i/8; found=true; break; }
            }
            show_toast(found ? "Perfil guardado en Mis perfiles" : "Guardado. Actualiza Mis perfiles");
        }
        g_osk_buf[0] = 0;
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
bool fetch_fx_state() noexcept {
    static char st[16384];
    st[0] = 0;
    if (plnk_http_get("/api/fx/state", st, sizeof(st))) return false;
    const char *presets = std::strstr(st, "\"presets\":[");
    const char *sounds = std::strstr(st, "\"sounds\":[");
    if (!presets || !sounds || presets >= sounds || !std::strstr(sounds, "]}")) return false;
    g_fx.profile_count = 0;
    while (g_fx.profile_count < 16) {
        const char *start = std::strchr(presets, '{');
        if (!start || start >= sounds) break;
        const char *end = std::strchr(start, '}');
        if (!end || end >= sounds) break;
        presets = end + 1;
        char item[384];
        auto len = static_cast<std::size_t>(presets - start);
        if (len >= sizeof(item)) continue;
        std::memcpy(item, start, len); item[len] = 0;
        if (json_find_int(item, "custom", 0) &&
            json_find_str(item,"name",g_fx.profiles[g_fx.profile_count],32))
            ++g_fx.profile_count;
    }
    if (g_fx.profile_page >= page_count(g_fx.profile_count,8)) g_fx.profile_page = 0;
    g_fx.enabled = json_find_int(st, "enabled", 0) != 0;
    g_fx.rnnoise=json_find_int(st,"rnnoise",0)!=0;
    g_fx.preview = json_find_int(st, "preview", 0) != 0;
    g_fx.gate_db=json_find_int(st,"gate_db",-42);
    g_fx.sb_vol = json_find_int(st, "sb_vol", 85);
    g_fx.sb_monitor = json_find_int(st, "sb_monitor", 1) != 0;
    g_fx.pitch = json_find_int(st, "pitch", 0);
    g_fx.robot_hz = json_find_int(st, "robot_hz", 0);
    g_fx.robot_mix = json_find_int(st, "robot_mix", 0);
    g_fx.radio = json_find_int(st, "radio", 0);
    g_fx.echo_ms = json_find_int(st, "echo_ms", 120);
    g_fx.echo_mix = json_find_int(st, "echo_mix", 0);
    g_fx.drive = json_find_int(st, "drive", 0);
    g_fx.reverb = json_find_int(st, "reverb", 0);
    (void)json_find_str(st, "name", g_fx.name, sizeof(g_fx.name));
    g_fx.sound_count = 0;
    const char *sp = std::strstr(st, "\"sounds\":[");
    if (sp) {
        sp += 10;
        while (g_fx.sound_count < 48) {
            const char *o1 = std::strchr(sp, '{');
            if (!o1) break;
            const char *o2 = std::strchr(o1, '}');
            if (!o2) break;
            char seg[256];
            std::size_t sl = static_cast<std::size_t>(o2 - o1 + 1);
            if (sl >= sizeof(seg)) sl = sizeof(seg) - 1;
            std::memcpy(seg, o1, sl); seg[sl] = '\0';
            auto &it = g_fx.sounds[g_fx.sound_count];
            if (json_find_str(seg, "id", it.id, sizeof(it.id)) && json_find_str(seg, "label", it.label, sizeof(it.label))) {
                it.custom = json_find_int(seg, "custom", 0) != 0;
                g_fx.sound_count++;
            }
            sp = o2 + 1;
        }
    }
    if (g_fx.sound_page >= page_count(g_fx.sound_count,12)) g_fx.sound_page = 0;
    return true;
}
void ota_push_note_line(const char *s, int len) noexcept {
    if (g_upd_line_count >= kUpdMaxNoteLines) return;
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) --len;
    while (len > 0 && (*s == ' ' || *s == '\t')) { ++s; --len; }
    if (len > kUpdNoteLineLen - 1) len = kUpdNoteLineLen - 1;
    if (len > 0) std::memcpy(g_upd_lines[g_upd_line_count], s, static_cast<std::size_t>(len));
    g_upd_lines[g_upd_line_count][len] = '\0';
    ++g_upd_line_count;
}
void ota_wrap_note_line(const char *line, int len) noexcept {
    if (len <= 0) { ota_push_note_line("", 0); return; }
    const char *p = line;
    const char *end = line + len;
    while (p < end && g_upd_line_count < kUpdMaxNoteLines) {
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        if (p >= end) break;
        const char *q = p;
        int width = 0;
        const char *fit_end = p;
        const char *space_end = nullptr;
        while (q < end) {
            const char *cp_start = q;
            int cp = utf8_next(q);
            if (!cp) { q = cp_start + 1; continue; }
            const CachedGlyph *g = get_glyph(cp, 19, 0);
            int adv = g ? g->adv : 0;
            if (width + adv > 920 && fit_end > p) break;
            width += adv;
            fit_end = q;
            if (cp == ' ' || cp == '\t') space_end = q;
        }
        const char *brk = fit_end;
        if (q < end && space_end && space_end > p && space_end <= fit_end) brk = space_end;
        if (brk <= p) brk = (q > p) ? q : end;
        ota_push_note_line(p, static_cast<int>(brk - p));
        p = brk;
    }
}
void ota_build_notes_from(const char *p, const char *limit) noexcept {
    while (p < limit && g_upd_line_count < kUpdMaxNoteLines) {
        const char *line_start = p;
        const char *line_end = p;
        while (line_end < limit && *line_end != '\n') ++line_end;
        const char *next = (line_end < limit && *line_end == '\n') ? line_end + 1 : line_end;
        if (line_end > line_start && line_end[-1] == '\r') --line_end;
        ota_wrap_note_line(line_start, static_cast<int>(line_end - line_start));
        p = next;
    }
}
void ota_build_note_lines() noexcept {
    g_upd_line_count = 0;
    g_upd_scroll = 0;
    g_upd_lines_lang = g_lang;
    const char *notes_end = g_upd_notes + std::strlen(g_upd_notes);
    const char *start = nullptr;
    const char *end = nullptr;
    if (ota_find_lang_section(g_upd_notes, kLangCodes[g_lang], &start, &end)) {
        ota_build_notes_from(start, end);
        if (g_upd_line_count == 0) {
            /* Selected language section is empty: show the full notes instead. */
            g_upd_line_count = 0;
            ota_build_notes_from(g_upd_notes, notes_end);
        }
    } else {
        ota_build_notes_from(g_upd_notes, notes_end);
    }
}
static void apply_update_check_result(const UpdCheckResult &r, bool show_result) noexcept {
    if (!r.ok) {
        if (show_result) show_toast("Sin conexión con GitHub");
        return;
    }
    g_upd_checked = true;
    g_upd_avail = r.avail;
    g_upd_can_ota = r.can_ota;
    g_upd_phase = r.phase;
    std::snprintf(g_upd_latest, sizeof(g_upd_latest), "%s", r.latest);
    std::snprintf(g_upd_err, sizeof(g_upd_err), "%s", r.err);
    std::snprintf(g_upd_notes, sizeof(g_upd_notes), "%s", r.notes);
    if (g_upd_phase == 3) g_upd_exit_now = true;
    if (g_upd_phase == -1 || g_upd_phase == 0) g_upd_install_armed = false;
    ota_build_note_lines();
    if (g_upd_avail) {
        if (show_result) {
            g_upd_modal = true;
            g_upd_modal_btn = 0;
        } else {
            /* Notify only; never force install. User chooses from the notice. */
            push_inapp_notif(1, "Hay una nueva actualización", "open_update", "update", true);
        }
    } else if (show_result) {
        char msg[64];
        std::snprintf(msg, sizeof(msg), "Actualizado (%s)", kAppVersion);
        show_toast(msg);
    }
}

/* Non-blocking <1 ms poll against daemon's async update checker (ZERO pthreads in BigApp!) */
static bool poll_github_update_async(bool force, bool show_result) noexcept {
    static char s_rep[65536];
    static UpdCheckResult s_tmp{};
    if (!g_live.daemon_ok) {
        g_upd_poll_pending = false;
        if (show_result) show_toast("Sin conexión con GitHub");
        return false;
    }
    s_rep[0] = '\0';
    const char *path = force ? "/api/update/check?async=1&force=1" : "/api/update/check?async=1";
    if (plnk_http_get(path, s_rep, sizeof(s_rep)) != 0) {
        g_upd_poll_pending = false;
        if (show_result) show_toast("Sin conexión con GitHub");
        return false;
    }
    if (json_find_int(s_rep, "checking", 0) != 0) {
        g_upd_poll_pending = true;
        g_upd_poll_show = g_upd_poll_show || show_result;
        g_upd_poll_next_ms = mono_ms() + 500ULL;
        return false;
    }
    g_upd_poll_pending = false;
    const bool show = g_upd_poll_show || show_result;
    g_upd_poll_show = false;
    std::memset(&s_tmp, 0, sizeof(s_tmp));
    if (std::strstr(s_rep, "\"ok\":true")) {
        s_tmp.ok = true;
        s_tmp.avail = json_find_int(s_rep, "update_available", 0) != 0;
        s_tmp.can_ota = json_find_int(s_rep, "can_ota", 0) != 0;
        s_tmp.phase = json_find_int(s_rep, "phase", 0);
        (void)json_find_str(s_rep, "latest", s_tmp.latest, sizeof(s_tmp.latest));
        (void)json_find_str(s_rep, "err", s_tmp.err, sizeof(s_tmp.err));
        (void)json_find_str(s_rep, "notes", s_tmp.notes, sizeof(s_tmp.notes));
    } else {
        s_tmp.ok = false;
    }
    apply_update_check_result(s_tmp, show);
    return true;
}

static void request_github_update_check(bool force, bool show_result) noexcept {
    if (!g_live.daemon_ok) {
        if (show_result) show_toast("Sin conexión con GitHub");
        return;
    }
    if (show_result) g_upd_poll_show = true;
    (void)poll_github_update_async(force, show_result);
}

static bool poll_net_diag(bool run_now) noexcept {
    char rep[512]{};
    if (!g_live.daemon_ok) {
        g_diag_running = false;
        if (run_now) show_toast("Demonio no responde");
        return false;
    }
    const char *path = run_now ? "/api/net/diag?async=1&run=1" : "/api/net/diag?async=1";
    if (plnk_http_get(path, rep, sizeof(rep)) != 0) {
        g_diag_running = false;
        if (run_now) show_toast("Demonio no responde");
        return false;
    }
    if (json_find_int(rep, "running", 0) != 0) {
        g_diag_running = true;
        g_diag_poll_next_ms = mono_ms() + 450ULL;
        return false;
    }
    g_diag_running = false;
    if (json_find_int(rep, "done", 0) != 0) {
        g_diag_done = true;
        g_diag_elfldr = json_find_int(rep, "elfldr", 0);
        g_diag_auth = json_find_int(rep, "auth", 0);
        g_diag_psn = json_find_int(rep, "psn", 0);
        g_diag_upd_blocked = json_find_int(rep, "upd_blocked", 1);
        if (g_diag_auth && g_diag_psn) show_toast("Test de red: Todo OK");
        else show_toast("DNS bloquea APIs de PSN");
        return true;
    }
    return false;
}

void start_ota_install() noexcept {
    if (!g_live.daemon_ok || g_upd_phase == 1 || g_upd_phase == 3) return;
    char rep[256]{};
    if (plnk_http_post("/api/update/install", "{}", rep, sizeof(rep)) == 0) {
        int ph = json_find_int(rep, "phase", 1);
        if (ph < 1 || ph > 3) ph = 1;
        g_upd_phase = ph;
        g_upd_err[0] = '\0';
        g_upd_install_armed = true;
        if (ph == 3) g_upd_exit_now = true;
    } else {
        char svc_err[128]{};
        if (json_find_str(rep, "error", svc_err, sizeof(svc_err)) && svc_err[0]) {
            std::snprintf(g_upd_err, sizeof(g_upd_err), "%s", svc_err);
        } else {
            std::snprintf(g_upd_err, sizeof(g_upd_err), "No se pudo conectar con el servicio");
        }
        g_upd_phase = -1;
        g_upd_install_armed = false;
    }
}
void poll_ota_status() noexcept {
    if (!g_live.daemon_ok) return;
    static int s_status_fail = 0;
    if (g_upd_phase == 1) {
        char rep[512]{};
        if (plnk_http_get("/api/update/status", rep, sizeof(rep)) != 0) {
            if (++s_status_fail >= 8) {
                s_status_fail = 0;
                g_upd_phase = -1;
                g_upd_install_armed = false;
                std::snprintf(g_upd_err, sizeof(g_upd_err), "No se pudo conectar con el servicio");
            }
            return;
        }
        s_status_fail = 0;
        int ph = json_find_int(rep, "phase", g_upd_phase);
        char err[128]{};
        if (json_find_str(rep, "err", err, sizeof(err)) && err[0]) {
            std::snprintf(g_upd_err, sizeof(g_upd_err), "%s", err);
        } else if (ph != -1) {
            g_upd_err[0] = '\0';
        }
        g_upd_phase = ph;
        if (g_upd_phase == -1 || g_upd_phase == 0) g_upd_install_armed = false;
    }
    if (g_upd_phase == 2 && g_upd_install_armed) {
        char rep[256]{};
        if (plnk_http_post("/api/update/apply", "{}", rep, sizeof(rep)) == 0) {
            g_upd_phase = 3;
            g_upd_err[0] = '\0';
            g_upd_exit_now = true;
        } else {
            char svc_err[128]{};
            if (json_find_str(rep, "error", svc_err, sizeof(svc_err)) && svc_err[0]) {
                std::snprintf(g_upd_err, sizeof(g_upd_err), "%s", svc_err);
            } else {
                std::snprintf(g_upd_err, sizeof(g_upd_err), "No se pudo iniciar la instalación.");
            }
            g_upd_phase = -1;
            g_upd_install_armed = false;
        }
    }
}
void render_spectrum_only() noexcept {
    /* Never draw over any active modal! */
    if (g_osk_mode != 0 || studio::open || g_profile_idx >= 0 || g_confirm_group_idx >= 0 || g_confirm_logout || g_upd_modal) return;
    /* Compact inline microphone meter inside the Cockpit top bar (x=412, y=148, w=132, h=14) */
    const RGB ok = hex(0x22C55Eu), err = hex(0xF43F5Eu);
    fill_round_rect(412, 148, 132, 14, 7, hex(0x16223Cu), 255);
    int peak = g_live.mic_peak < 0 ? 0 : g_live.mic_peak > 32767 ? 32767 : g_live.mic_peak;
    int fill_w = (g_live.muted || g_live.hw_muted) ? 0 : (peak * 132) / 14000;
    if (fill_w > 132) fill_w = 132;
    if (fill_w > 4) fill_round_rect(412, 148, fill_w, 14, 7, (fill_w > 110) ? err : ok, 255);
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
constexpr SettingsTarget group_filters[]={{84,643,208,36},{304,643,332,36},{648,643,52,36},{712,643,52,36}};
constexpr SettingsTarget settings_filters[]={{88,911,246,36},{346,911,432,36},{790,911,56,36},{858,911,58,36}};
constexpr SettingsTarget controls[]={
    {88,602,90,36},{190,602,90,36},{292,602,90,36},{394,602,90,36},{496,602,90,36},{598,602,90,36},{700,602,90,36},
    {88,684,240,38},{340,684,240,38},{592,684,240,38},
    {88,768,210,40},{310,768,166,40},{488,768,212,40},{712,768,204,40},
    {88,864,110,40},{212,864,110,40},{340,864,200,40},{552,864,200,40},
    settings_filters[0],settings_filters[1],settings_filters[2],settings_filters[3],
    {1000,774,210,46},{1226,774,210,46},{1452,774,180,46},{1646,774,190,46},{1646,834,190,42}
};
constexpr int setting_count=8+sizeof(controls)/sizeof(controls[0]);
constexpr int logout_index=setting_count-3;
int setting_move(int sel,int dx,int dy) noexcept {
    constexpr int first[]={0,4,8,15,18,22,26,30,setting_count};
    auto allowed=[&](int v){ return v!=logout_index; }; // logout excluded from D-pad
    if(sel<0 || sel>=setting_count || !allowed(sel)) sel=0;
    for(int tries=0;tries<32;++tries){
        int row=0; while(row<7 && sel>=first[row+1]) ++row;
        int count=first[row+1]-first[row], col=sel-first[row];
        if(dx) sel=first[row]+(col+count+dx)%count;
        else {
            row=(row+8+dy)%8;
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
// Group controls occupy the full top row. Use the footer for the newest
// notification and give actionable invitations priority over confirmations.
int group_notice(std::uint64_t now) noexcept {
    int newest=-1;
    for (int i=0;i<kMaxUiNotifs;++i) {
        const auto &u=g_ui_notifs[i];
        if (!u.active || now>=u.born_ms+u.dur_ms) continue;
        if (u.action[0] && u.target[0]) return i;
        if (newest<0) newest=i;
    }
    return newest;
}
FocusRect notice_bounds(int row) noexcept {
    if (g_tab==2) return {kW-52-506,972,506,84};
    // Keep all three notifications inside the title band, above the controls.
    return {kW-56-440-row*452,104,440,80};
}
void draw_filters(bool group, RGB ac, RGB txt, RGB dim, RGB green, RGB ok) noexcept {
    const auto *boxes=group?group_filters:settings_filters;
    char gate[80];
    if (g_fx.gate_db) std::snprintf(gate,sizeof(gate),"%s  %d dB",tr_ui("Puerta de ruido"),g_fx.gate_db);
    else std::snprintf(gate,sizeof(gate),"%s  OFF",tr_ui("Puerta de ruido"));
    const char *names[]={g_fx.rnnoise?"RNNoise  ON":"RNNoise  OFF",gate,"-","+"};
    for (int i=0;i<4;i++) {
        const auto &b=boxes[i];
        bool active=i==0?g_fx.rnnoise:i==1 && g_fx.gate_db;
        draw_btn_box(b.x,b.y,b.w,b.h,names[i],active?green:hex(0x1B2742u),active?ok:i<2?dim:ac,txt);
        if(group) add_c_target(b.x,b.y,b.w,b.h);
    }
}
bool set_fx_control(const char *key,int value) noexcept {
    char body[64],reply[128];
    std::snprintf(body,sizeof(body),"{\"%s\":%d}",key,value);
    return !plnk_http_post("/api/fx/params",body,reply,sizeof(reply)) && fetch_fx_state();
}
void toggle_mic_preview() noexcept {
    const bool next=!g_fx.preview;
    if (!set_fx_control("preview",next) || g_fx.preview!=next)
        show_toast("No se pudo cambiar la escucha");
    else if (next && (g_live.muted || g_live.hw_muted)) show_toast("Micrófono silenciado");
}
bool filter_click(int mx,int my,bool group) noexcept {
    const auto *boxes=group?group_filters:settings_filters;
    for (int i=0;i<4;++i) {
        const auto &b=boxes[i];
        if (mx<b.x || mx>=b.x+b.w || my<b.y || my>=b.y+b.h) continue;
        if (i==0) {
            const bool next=!g_fx.rnnoise;
            if (!set_fx_control("rnnoise",next) || g_fx.rnnoise!=next) show_toast("RNNoise no disponible");
        } else {
            if (g_fx.gate_db) g_fx.last_gate=g_fx.gate_db;
            const int db=i==1 ? (g_fx.gate_db?0:g_fx.last_gate) : next_gate(g_fx.gate_db,i==2?-1:1);
            if (db!=g_fx.gate_db && (!set_fx_control("gate_db",db) || g_fx.gate_db!=db))
                show_toast("No se pudo ajustar la puerta");
        }
        return true;
    }
    return false;
}
#include "studio_ui.hpp"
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
        if(!g_show_cursor && g_header_focus==i) draw_focus_ring(x,32,144,54,27,ac);
        draw_ttf(x+(144-measure_ttf(name,25,true))/2,46,name,25,g_tab==i?(vice_city()?hex(0x171b2bu):txt):mut,true);
    }
    bool muted=g_live.muted || g_live.hw_muted;
    draw_btn_box(1140,41,128,36,muted?"Micro off":"Micrófono",muted?hex(0x591e30u):hex(0x1b2742u),dim,txt);
    draw_btn_box(1278,41,128,36,g_live.deafened?"Sin audio":"Audio",g_live.deafened?hex(0x591e30u):hex(0x1b2742u),dim,txt);
    if(!g_show_cursor && g_header_focus==4) draw_focus_ring(1140,41,128,36,10,ac);
    if(!g_show_cursor && g_header_focus==5) draw_focus_ring(1278,41,128,36,10,ac);
    auto user=g_live.daemon_ok && g_live.logged_in && g_live.online_id[0]?g_live.online_id:"Sin sesión";
    int name_w=measure_ttf(user,24,true); if(name_w>334)name_w=334;
    const int avatar_left = g_live.logged_in ? (1802 - name_w) : (1838 - name_w);
    if (g_live.daemon_ok) {
        const int box_sz = 38;
        int bx = avatar_left - box_sz - 14;
        if (bx < 1418) bx = 1418;
        const int by = 40;
        g_upd_btn_x = bx;
        g_upd_btn_w = box_sz;
        if (g_upd_avail) {
            const RGB y_glow = hex(0xFACC15u), y_bright = hex(0xFEF08Au), y_bg = hex(0x3B2B07u);
            neon_rim(bx, by, box_sz, box_sz, 11, y_glow, y_bright, 220);
            fill_round_rect(bx, by, box_sz, box_sz, 11, y_bg, 245);
            stroke_round_rect(bx, by, box_sz, box_sz, 11, 2, y_glow, 255);
            draw_download_icon(bx + box_sz / 2, by + box_sz / 2, y_bright);
            /* Glowing notification dot at top-right corner */
            fill_circle(bx + box_sz - 3, by + 3, 6, y_glow, 255);
            fill_circle(bx + box_sz - 3, by + 3, 3, hex(0xFFFFFFu), 240);

            /* Non-overlapping notification text pill to the left of the download icon */
            const int avail_w = bx - 1418 - 10;
            const char *ulbl = "Nueva actualización";
            int lw = measure_ttf(ulbl, 15, true);
            if (lw + 32 > avail_w) { ulbl = "Actualización"; lw = measure_ttf(ulbl, 15, true); }
            if (lw + 30 <= avail_w) {
                const int pw = lw + 30, ph = 30;
                const int px = bx - pw - 10, py = 44;
                fill_round_rect(px, py, pw, ph, 15, y_bg, 238);
                stroke_round_rect(px, py, pw, ph, 15, 1, y_glow, 230);
                fill_circle(px + 12, py + ph / 2, 4, y_glow, 255);
                draw_ttf(px + 22, py + 7, ulbl, 15, y_bright, true, lw + 4);
                g_upd_btn_x = px;
                g_upd_btn_w = (bx + box_sz) - px;
            }
        } else {
            fill_round_rect(bx, by, box_sz, box_sz, 11, hex(0x162036u), 220);
            stroke_round_rect(bx, by, box_sz, box_sz, 11, 1, hex(0x475569u), 150);
            draw_download_icon(bx + box_sz / 2, by + box_sz / 2, hex(0x64748Bu));
        }
        if (!g_show_cursor && g_header_focus == 6 && g_upd_btn_w > 0) {
            draw_focus_ring(g_upd_btn_x, by, g_upd_btn_w, box_sz, 12, g_upd_avail ? hex(0xFACC15u) : ac);
        }
    } else {
        g_upd_btn_x = 0; g_upd_btn_w = 0;
    }
    if(g_live.logged_in) {
        const int ax=1802-name_w;
        portrait(user,ax,39,40,g_live.account_id[0]?g_live.account_id:nullptr);
        fill_circle(ax+34,73,7,g_live.daemon_ok?ok:err,255);
    } else {
        fill_circle(1838-name_w,59,6,g_live.daemon_ok && g_live.logged_in?ok:err,255);
    }
    draw_ttf(1856-name_w,46,user,24,txt,true,334);
    const char *titles[]={"Centro social","Mensajes","Sala de voz","Preferencias"};
    const bool compact_group = g_tab == 2 && g_live.daemon_ok;
    if (!compact_group) draw_ttf(60,108,titles[g_tab],50,txt,true);
    if (!compact_group && !active_ui_notif_count(mono_ms())) {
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
        static bool s_fx_loaded = false;
        static std::uint64_t retry_fx = 0;
        if (!s_fx_loaded && g_live.daemon_ok && mono_ms()>=retry_fx) {
            s_fx_loaded=fetch_fx_state();
            retry_fx=mono_ms()+5000;
        }

        /* 1. Compact single-row top control bar (replaces 4 giant cards + giant spectrum!) */
        g_c_count = 0;
        g_room_size = 0;
        if (!current_session[0]) g_scroll_p = 0;
        draw_card(56, 118, kW - 112, 74, ac, ac2, true);
        const bool in_call = (current_session[0] != '\0');
        const bool voice_ok = (g_live.voice_state == 3 && g_live.audio_mode == 2);
        fill_circle(84, 155, 7, voice_ok ? ok : in_call ? ac : dim, 255);
        const char *st_lbl = g_live.voice_state==4 ? "Error de voz" :
            voice_ok ? (g_live.can_receive_voice ? "En llamada" : voice_label()) :
            in_call ? "Conectando..." : "Sin llamada";
        draw_ttf(102, 141, g_pad_ok ? st_lbl : "Sin mando", 19, txt, true, 182);
        draw_ttf(292, 144, "Micrófono", 16, mut, false, 112);
        render_spectrum_only();

        auto *stream = selected_stream();
        const char *os_short = (selected_audio_output() == 0) ? "Altavoces TV" : "Mando / Cascos";
        draw_btn_box(562, 133, 196, 44, os_short, hex(0x162440u), dim, txt); add_c_target(562, 133, 196, 44);
        char vbtn[28]; std::snprintf(vbtn, sizeof(vbtn), "Vol %d%%", g_live.volume_pct);
        draw_ttf(772, 143, vbtn, 18, txt, true, 96);
        draw_btn_box(874, 135, 42, 40, "-", hex(0x1B2742u), dim, txt); add_c_target(874, 135, 42, 40);
        draw_btn_box(922, 135, 42, 40, "+", hex(0x1B2742u), dim, txt); add_c_target(922, 135, 42, 40);
        char mbtn[28]; std::snprintf(mbtn, sizeof(mbtn), "Mic %d%%", g_live.mic_gain_pct);
        draw_ttf(978, 143, mbtn, 18, txt, true, 96);
        draw_btn_box(1080, 135, 42, 40, "-", hex(0x1B2742u), ac, txt); add_c_target(1080, 135, 42, 40);
        draw_btn_box(1128, 135, 42, 40, "+", hex(0x1B2742u), ac, txt); add_c_target(1128, 135, 42, 40);

        draw_btn_box(1188, 133, 210, 44, stream ? "Ver pantalla" : "Nadie comparte pantalla",
                     stream ? green : hex(0x121928u), stream ? ok : hex(0x2B364Du), stream ? txt : hex(0x5B6982u));
        if (stream) add_c_target(1188, 133, 210, 44);
        draw_btn_box(1412, 133, 176, 44, "Actualizar", hex(0x1B2742u), dim, txt); add_c_target(1412, 133, 176, 44);
        if (in_call) {
            draw_btn_box(1602, 133, 240, 44, "Salir del grupo", hex(0x45141Cu), err, txt);
        } else {
            draw_btn_box(1602, 133, 240, 44, "Buscar grupo", hex(0x0E4A6Bu), ac, txt);
        }
        add_c_target(1602, 133, 240, 44);

        /* 2. Left column (x=56..792): Participants + Quick Live Voice Tweak */
        draw_card(56, 210, 736, 750, ac, ac2, false);
        draw_ttf(84, 232, "Participantes", 25, txt, true);
        const PartyItem *cur_party = nullptr;
        if (in_call) {
            for (int pi = 0; pi < g_party_count; ++pi)
                if (!std::strcmp(g_parties[pi].sid, current_session)) { cur_party = &g_parties[pi]; break; }
        }
        if (g_joining_party && g_live.voice_state != 3) {
            const int dots = static_cast<int>((mono_ms() / 350ULL) % 4ULL);
            char jmsg[64]; std::snprintf(jmsg, sizeof(jmsg), "Uniéndote al grupo%.*s", dots, "...");
            fill_round_rect(84, 282, 680, 120, 16, hex(0x13223Cu), 245);
            stroke_round_rect(84, 282, 680, 120, 16, 2, ac, 210);
            draw_ttf(112, 314, jmsg, 26, txt, true, 620);
        } else if (in_call) {
            struct RoomMember { char name[64]; char aid[64]; bool is_me; int peer_idx; };
            RoomMember rlist[17]{};
            int mtotal = 0;
            if (g_live.online_id[0]) {
                std::snprintf(rlist[mtotal].name, 64, "%s", g_live.online_id);
                std::snprintf(rlist[mtotal].aid, 64, "%s", g_live.account_id);
                rlist[mtotal].is_me = true; rlist[mtotal].peer_idx = -1; mtotal++;
            }
            int remote_seen = 0;
            if (cur_party) {
                for (int mi = 0; mi < cur_party->member_count && mtotal < 17; ++mi) {
                    if (g_live.online_id[0] && !std::strcmp(cur_party->member_names[mi], g_live.online_id)) continue;
                    std::snprintf(rlist[mtotal].name, 64, "%s", cur_party->member_names[mi]);
                    std::snprintf(rlist[mtotal].aid, 64, "%s", cur_party->member_ids[mi]);
                    rlist[mtotal].is_me = false;
                    rlist[mtotal].peer_idx = (remote_seen < g_peer_count) ? remote_seen : -1;
                    remote_seen++; mtotal++;
                }
            }
            while (remote_seen < g_peer_count && mtotal < 17) {
                std::snprintf(rlist[mtotal].name, 64, "Participante %d", remote_seen + 1);
                rlist[mtotal].aid[0] = '\0'; rlist[mtotal].is_me = false; rlist[mtotal].peer_idx = remote_seen++; mtotal++;
            }
            char mhdr[48]; std::snprintf(mhdr, sizeof(mhdr), "En la sala (%d)", mtotal);
            draw_ttf(280, 236, mhdr, 19, ok, true);
            g_room_size = mtotal;
            const int vis = 3;
            if (g_scroll_p > mtotal - vis) g_scroll_p = mtotal > vis ? mtotal - vis : 0;
            if (g_scroll_p < 0) g_scroll_p = 0;
            if (mtotal > vis) {
                char range[40];
                std::snprintf(range,sizeof(range),"%d–%d / %d",g_scroll_p+1,g_scroll_p+vis,mtotal);
                draw_ttf(502,236,range,18,mut,true,136);
                draw_scrollbar(774,278,330,mtotal,vis,g_scroll_p,ac);
                for (int i=0;i<2;++i) {
                    int x=650+i*60;
                    draw_btn_box(x,228,54,38,i?">":"<",hex(0x1B2742u),dim,txt);
                    add_c_target(x,228,54,38);
                }
            }
            for (int k = 0; k < vis && k + g_scroll_p < mtotal; ++k) {
                const auto &rm = rlist[k + g_scroll_p];
                const int x = 84, y = 278 + k * 114, cw = 680, ch = 102;
                const bool has_peer = (rm.peer_idx >= 0 && rm.peer_idx < g_peer_count);
                const bool self_speaking = rm.is_me && !g_live.muted && (g_live.mic_peak > 450);
                const bool peer_speaking = has_peer && !g_peers[rm.peer_idx].muted && g_peers[rm.peer_idx].speaking;
                const bool speaking = self_speaking || peer_speaking;
                const bool muted_card = rm.is_me ? (g_live.muted != 0) : (has_peer && g_peers[rm.peer_idx].muted != 0);

                fill_round_rect(x, y, cw, ch, 14, speaking ? hex(0x163834u) : hex(0x162440u), 245);
                stroke_round_rect(x, y, cw, ch, 14, speaking ? 3 : 1, speaking ? ok : muted_card ? err : (rm.is_me ? ac : dim), speaking ? 255 : 150);
                portrait(rm.name, x + 12, y + 12, 46, rm.aid[0] ? rm.aid : nullptr);
                draw_ttf(x + 70, y + 14, rm.is_me ? "Tú" : rm.name, 22, txt, true, 320);
                if (rm.is_me && rm.name[0]) draw_ttf(x + 124, y + 18, rm.name, 16, dim, false, 240);

                const char *badge_txt = muted_card ? "Silenciado" : speaking ? "Hablando" : (rm.is_me ? "Micrófono" : (has_peer ? "En voz" : "En sala"));
                RGB badge_col = muted_card ? err : speaking ? ok : (has_peer || rm.is_me ? ac : dim);
                int bw = measure_ttf(badge_txt, 14, true) + 26;
                fill_round_rect(x + cw - bw - 14, y + 14, bw, 26, 13, speaking ? hex(0x0E3A2Bu) : hex(0x111C34u), 240);
                stroke_round_rect(x + cw - bw - 14, y + 14, bw, 26, 13, 1, badge_col, speaking ? 235 : 130);
                draw_ttf(x + cw - bw - 2, y + 18, badge_txt, 14, speaking ? ok : txt, true);

                if (rm.is_me) {
                    char mlbl[32]; std::snprintf(mlbl, sizeof(mlbl), "Micro: %d%%", g_live.mic_gain_pct);
                    draw_ttf(x + 70, y + 60, mlbl, 18, mut, true, 160);
                    draw_btn_box(x + 390, y + 54, 48, 36, "-", hex(0x233555u), ac, txt); add_c_target(x + 390, y + 54, 48, 36);
                    draw_btn_box(x + 446, y + 54, 48, 36, "+", hex(0x233555u), ac, txt); add_c_target(x + 446, y + 54, 48, 36);
                    const bool m_off = (g_live.muted || g_live.hw_muted);
                    draw_btn_box(x + 504, y + 54, 162, 36, m_off ? "Activar micro" : "Silenciar micro",
                                 m_off ? green : hex(0x233555u), m_off ? ok : dim, txt);
                    add_c_target(x + 504, y + 54, 162, 36);
                } else if (has_peer) {
                    const auto &peer = g_peers[rm.peer_idx];
                    char vlbl[32]; std::snprintf(vlbl, sizeof(vlbl), "Vol: %d%%", peer.vol_pct);
                    draw_ttf(x + 70, y + 60, vlbl, 18, mut, true, 160);
                    draw_btn_box(x + 390, y + 54, 48, 36, "-", hex(0x233555u), dim, txt); add_c_target(x + 390, y + 54, 48, 36);
                    draw_btn_box(x + 446, y + 54, 48, 36, "+", hex(0x233555u), dim, txt); add_c_target(x + 446, y + 54, 48, 36);
                    draw_btn_box(x + 504, y + 54, 162, 36, peer.muted ? "Activar" : "Silenciar",
                                 peer.muted ? green : hex(0x233555u), peer.muted ? ok : dim, txt);
                    add_c_target(x + 504, y + 54, 162, 36);
                } else {
                    draw_ttf(x + 70, y + 62, "Esperando pista de audio...", 16, dim, false, 400);
                }
            }
        } else {
            draw_ttf(84, 300, "Aún no estás en ninguna llamada", 21, mut, true, 660);
            draw_ttf(84, 340, "Entra en un grupo desde Social o Chats para ver y controlar a los participantes aquí.", 17, dim, false, 660);
        }

        /* Quick Live Voice Tweak inside left panel */
        fill_rect_a(84, 636, 680, 1, mut, 45);
        draw_filters(true,ac,txt,dim,green,ok);
        struct QFx { const char *l; char v[24]; };
        QFx qfx[4]{};
        qfx[0].l = "Pitch";  std::snprintf(qfx[0].v, sizeof(qfx[0].v), "%+.1f st", g_fx.pitch / 100.0f);
        qfx[1].l = "Reverb"; std::snprintf(qfx[1].v, sizeof(qfx[1].v), "%d%%", g_fx.reverb);
        qfx[2].l = "Radio";  std::snprintf(qfx[2].v, sizeof(qfx[2].v), "%d%%", g_fx.radio);
        qfx[3].l = "Eco";    std::snprintf(qfx[3].v, sizeof(qfx[3].v), "%d%%", g_fx.echo_mix);
        for (int i = 0; i < 4; ++i) {
            int qx = 84 + (i % 2) * 348, qy = 686 + (i / 2) * 58;
            fill_round_rect(qx, qy, 332, 46, 10, hex(0x111C34u), 235);
            char lb[48]; std::snprintf(lb, sizeof(lb), "%s: %s", qfx[i].l, qfx[i].v);
            draw_ttf(qx + 14, qy + 13, lb, 17, txt, true, 200);
            draw_btn_box(qx + 224, qy + 6, 44, 34, "-", hex(0x1B2742u), dim, txt); add_c_target(qx + 224, qy + 6, 44, 34);
            draw_btn_box(qx + 276, qy + 6, 44, 34, "+", hex(0x1B2742u), dim, txt); add_c_target(qx + 276, qy + 6, 44, 34);
        }
        draw_btn_box(84, 814, 332, 46, g_fx.preview ? "Dejar de escucharme" : "Escuchar mi voz",
                     g_fx.preview ? green : hex(0x1B2742u), g_fx.preview ? ok : dim, txt);
        add_c_target(84, 814, 332, 46);
        draw_btn_box(432, 814, 332, 46, "Guardar perfil", hex(0x241A46u), ac2, txt);
        add_c_target(432, 814, 332, 46);
        draw_ttf(84, 878, "Aviso: al salir de la app sin pulsar «Salir del grupo», seguirás dentro de la llamada.", 15, gold, true, 680);
        draw_ps_btn(104, 926, 'S'); draw_ttf(132, 914, "Silenciar micro", 18, txt, true);
        draw_ps_btn(384, 926, 'T'); draw_ttf(412, 914, "Silenciar grupo", 18, txt, true);

        /* 3. Right column (x=816..1864): Voice Changer Presets + Integrated 12-Pad Soundboard */
        draw_card(816, 210, 1048, 750, ac2, ac, true);
        char label[64];
        std::snprintf(label,sizeof(label),"%s (%d)",tr_ui("Mis perfiles"),g_fx.profile_count);
        for (int i=0;i<2;++i) {
            int x=846+i*202;
            bool selected = g_fx.personal == (i==1);
            draw_btn_box(x,228,190,38,i?label:"Efectos",selected?ac:hex(0x141F36u),selected?ac:dim,selected?hex(0x0B1328u):txt);
            add_c_target(x,228,190,38);
        }
        draw_ttf(1260,236,g_fx.name,18,ac,true,212);
        if (g_fx.personal && g_fx.profile_count>8) {
            draw_ttf(1538,236,g_fx.profile_page?"2/2":"1/2",17,mut,true);
            for (int i=0;i<2;++i) {
                int x=1480+i*116;
                draw_btn_box(x,228,48,38,i?">":"<",hex(0x1B2742u),dim,txt);
                add_c_target(x,228,48,38);
            }
        }
        draw_btn_box(1660,228,174,38,"Restablecer",hex(0x1E293Bu),dim,txt);
        add_c_target(1660,228,174,38);
        if (g_fx.personal && !g_fx.profile_count)
            draw_ttf(846,308,"Ajusta tu voz y pulsa Guardar perfil para añadirlo aquí.",19,mut,false,980);
        for (int i=0;i<8;++i) {
            int idx=g_fx.profile_page*8+i;
            if (g_fx.personal && idx>=g_fx.profile_count) break;
            const char *name=g_fx.personal?g_fx.profiles[idx]:kFxFactoryNames[i];
            int px=846+(i%4)*250, py=280+(i/4)*56;
            bool act=!std::strcmp(g_fx.name,name);
            draw_btn_box(px,py,236,44,name,act?ac:hex(0x141F36u),act?ac:dim,act?hex(0x0B1328u):txt);
            add_c_target(px,py,236,44);
        }

        fill_rect_a(846, 404, 988, 1, mut, 45);
        draw_ttf(846,422,"Sonidos",25,ac2,true);
        int sound_pages=page_count(g_fx.sound_count,12);
        if (sound_pages>1) {
            std::snprintf(label,sizeof(label),"%d/%d",g_fx.sound_page+1,sound_pages);
            draw_ttf(1054,428,label,17,mut,true);
            for (int i=0;i<2;++i) {
                int x=992+i*116;
                draw_btn_box(x,420,48,36,i?"R2":"L2",hex(0x1B2742u),dim,txt);
                add_c_target(x,420,48,36);
            }
        }
        char sbv_s[28]; std::snprintf(sbv_s, sizeof(sbv_s), "Vol %d%%", g_fx.sb_vol);
        draw_ttf(1180, 428, sbv_s, 17, mut, true);
        draw_btn_box(1264, 420, 42, 36, "-", hex(0x1B2742u), dim, txt); add_c_target(1264, 420, 42, 36);
        draw_btn_box(1312, 420, 42, 36, "+", hex(0x1B2742u), dim, txt); add_c_target(1312, 420, 42, 36);
        draw_btn_box(1370, 420, 168, 36, g_fx.sb_monitor ? "Oír yo: SÍ" : "Oír yo: NO",
                     g_fx.sb_monitor ? green : hex(0x1B2742u), g_fx.sb_monitor ? ok : dim, txt);
        add_c_target(1370, 420, 168, 36);
        draw_btn_box(1552, 420, 128, 36, "Parar", hex(0x45141Cu), err, txt); add_c_target(1552, 420, 128, 36);
        draw_btn_box(1694, 420, 140, 36, "Actualizar", hex(0x1B2742u), dim, txt); add_c_target(1694, 420, 140, 36);

        const int first_pad = g_fx.sound_page * 12;
        int max_pads = g_fx.sound_count - first_pad;
        if (max_pads > 12) max_pads = 12;
        for (int i = 0; i < max_pads; ++i) {
            int sx = 846 + (i % 3) * 334, sy = 476 + (i / 3) * 114;
            draw_btn_box(sx, sy, 318, 96, g_fx.sounds[first_pad+i].label,
                         g_fx.sounds[first_pad+i].custom ? hex(0x1D2246u) : hex(0x141F36u),
                         g_fx.sounds[first_pad+i].custom ? ac2 : ac, txt);
            add_c_target(sx, sy, 318, 96);
        }
        if (max_pads == 0) {
            draw_ttf(846, 510, "Sube tus propios .WAV desde el móvil (:8095)", 19, mut, false);
        }
        if (!g_show_cursor && g_header_focus < 0 && g_c_count > 0) {
            if (g_gfocus < 0 || g_gfocus >= g_c_count) g_gfocus = 0;
            const auto &ft = g_c_targets[g_gfocus];
            draw_focus_ring(ft.x, ft.y, ft.w, ft.h, 12, ac);
        }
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
        draw_btn_box(712,768,204,40,g_fx.preview?"Parar prueba":"Probar micro",
                     g_fx.preview?green:hex(0x1B2742u),g_fx.preview?ok:dim,txt);
        draw_filters(false,ac,txt,dim,green,ok);
#ifdef PLNK_EMBEDDED
        if(g_live.in_rate){
            char mic_lbl[40], input_label[96];
            std::snprintf(mic_lbl,sizeof(mic_lbl),"%s",tr_ui("Micrófono"));
            std::snprintf(input_label,sizeof(input_label),"%s: %u Hz  %s",mic_lbl,g_live.in_rate,
                tr_ui(g_live.hw_muted?"Silenciado":g_live.mic_peak?"Señal":"Sin señal"));
            draw_ttf(488,826,input_label,17,g_live.mic_peak?ok:mut,true,420);
        }
#endif
        char vl[48]; std::snprintf(vl, sizeof(vl), "Volumen de voz: %d%%", g_live.volume_pct);
        draw_ttf(88, 824, vl, 19, mut, true);
        draw_btn_box(88, 864, 110, 40, "-10%", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        draw_btn_box(212, 864, 110, 40, "+10%", hex(0x1B2742u), hex(0xFFFFFFu), txt);
        char mlbl[56]; std::snprintf(mlbl,sizeof(mlbl),"Modo: %s",g_fx.preview && !current_session[0]?"Prueba FX":g_live.audio_mode==0?"En espera":g_live.audio_mode==1?"Eco local":"Puente PSN");
        char olbl[56]; std::snprintf(olbl,sizeof(olbl),"Salida: %s",audio_output_name(selected_audio_output()));
        draw_btn_box(340,864,200,40,mlbl,hex(0x1B2742u),hex(0xFFFFFFu),txt);
        draw_btn_box(552,864,200,40,olbl,hex(0x1B2742u),hex(0xFFFFFFu),txt);

        // Bottom right: Cuenta PSN
        draw_card(966, 548, 898, 412, ac, ac2, false);
        draw_ttf(1000, 578, "Cuenta PSN", 22, txt, true);
        {
            char vbadge[96];
            if (g_upd_avail) std::snprintf(vbadge, sizeof(vbadge), "%s  ->  %s", kAppVersion, g_upd_latest);
            else std::snprintf(vbadge, sizeof(vbadge), "%s", kAppVersion);
            draw_ttf(1180, 582, vbadge, 18, g_upd_avail ? ok : dim, true, 430);
        }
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
        draw_btn_box(1646, 774, 190, 46, g_upd_avail ? "Nueva versión" : "Actualizaciones",
                     g_upd_avail ? green : hex(0x1B2742u), g_upd_avail ? ok : ac, txt);
        draw_btn_box(1646, 834, 190, 42, g_diag_running ? "Probando..." : "Test de red",
                     hex(0x1B2742u), g_diag_done ? ((g_diag_auth && g_diag_psn) ? ok : err) : ac, txt);
        if (g_diag_running) {
            draw_ttf(1000, 844, "Probando red y DNS...", 16, ac, true, 630);
        } else if (g_diag_done) {
            char dline[160];
            std::snprintf(dline, sizeof(dline), "elfldr:%s · Auth:%s · PSN:%s · UpdDNS:%s",
                          g_diag_elfldr ? "OK" : "OFF",
                          g_diag_auth ? "OK" : "ERR",
                          g_diag_psn ? "OK" : "ERR",
                          g_diag_upd_blocked ? "BLK" : "OPEN");
            draw_ttf(1000, 844, dline, 16, (g_diag_auth && g_diag_psn) ? ok : err, true, 630);
        }
        if(!g_show_cursor && g_header_focus < 0 && g_sel>=8 && g_sel<setting_count) {
            auto box=controls[g_sel-8];
            draw_focus_ring(box.x,box.y,box.w,box.h,10,ac);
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
    auto hint=g_tab==1?(photo_count?"Derecha · Adjunto   R3 · Llamada":"R3   ·   Buscar llamada o unirse"):g_tab==2?(local_account()?"R3   ·   Exportar registro":""):g_tab==0 && g_col?"Triángulo   ·   Favorito":g_status_msg;
    if (g_tab==2) draw_ttf(1008,1005,"L2 / R2   Página de sonidos",20,mut,true,344);
    int hw=measure_ttf(hint,20,true);
    if (g_tab!=2 || group_notice(mono_ms())<0) draw_ttf(hw>780?1072:1852-hw,1005,hint,20,mut,true,780);
    
    // Interactive themed In-App Notification Cards (top-right, glowing countdown bar, NO PS5 debug box inside app!)
    {
        const auto now_n = mono_ms();
        int shown_n = 0;
        for (int i = 0; i < kMaxUiNotifs; ++i) {
            auto &u = g_ui_notifs[i];
            if (!u.active) continue;
            if (now_n >= u.born_ms + u.dur_ms) { u.active = false; continue; }
            if (g_tab==2 && i!=group_notice(now_n)) continue;
            const auto [nx,ny,nw,nh]=notice_bounds(shown_n);
            const RGB accent_c = (u.kind == 1) ? ok : (u.kind == 2) ? err : (u.kind == 3) ? ac : gold;
            const bool has_act = (u.action[0] != '\0' && (u.target[0] != '\0' || !std::strcmp(u.action, "open_update")));

            fill_round_rect(nx, ny, nw, nh, 16, hex(0x0C152Au), 248);
            neon_rim(nx, ny, nw, nh, 16, ac, ac2, 225);
            fill_round_rect(nx + 10, ny + 14, 5, nh - 34, 3, accent_c, 255);

            const char *title_s = (u.kind == 1) ? "Llamada / Social" : (u.kind == 2) ? "Aviso" : (u.kind == 3) ? "Mensaje PSN" : "PartyLink";
            draw_ttf(nx + 26, ny + 12, title_s, 15, accent_c, true, 220);
            const int msg_max_w = has_act ? (nw - 216) : (nw - 44);
            draw_ttf(nx + 26, ny + 34, u.msg, 19, txt, true, msg_max_w);

            if (has_act) {
                const char *blbl = !std::strcmp(u.action, "join_party") ? "Unirse" :
                                   !std::strcmp(u.action, "open_chat") ? "Contestar" :
                                   !std::strcmp(u.action, "open_update") ? "Ver" : "Abrir chat";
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
                draw_focus_ring(bx[b], by[b], 254, 50, 10, ac);
            }
        }
    }
    // Optional GitHub OTA Update Modal (never forces update; shows translated patch notes!)
    if (g_upd_modal) {
        fill_rect_a(0, 0, kW, kH, hex(0x000000u), 178);
        const RGB y_glow = hex(0xFACC15u);
        draw_card(440, 170, 1040, 740, y_glow, ac, true, true);
        draw_download_icon(492, 224, y_glow);
        draw_ttf(522, 206, "Actualización disponible", 32, txt, true, 516);
        char vhdr[96]; std::snprintf(vhdr, sizeof(vhdr), "%s  ->  %s", kAppVersion, g_upd_latest);
        const int version_w=measure_ttf(vhdr,24,true);
        draw_ttf(version_w>380?1056:1436-version_w,214,vhdr,24,ok,true,380);
        fill_rect_a(480, 264, 960, 1, mut, 55);
        draw_ttf(480, 282, "Novedades de esta versión:", 21, y_glow, true);

        /* Select active language section [ES]/[EN]/[FR]/[DE]/[PT] if present, else show full notes */
        if (g_upd_lines_lang != g_lang) ota_build_note_lines();
        constexpr int kUpdVisibleLines = 15;
        constexpr int kUpdLineH = 27;
        const int max_scroll = g_upd_line_count > kUpdVisibleLines ? g_upd_line_count - kUpdVisibleLines : 0;
        if (g_upd_scroll > max_scroll) g_upd_scroll = max_scroll;
        if (g_upd_scroll < 0) g_upd_scroll = 0;
        if (g_upd_line_count > kUpdVisibleLines) draw_ttf(1170, 284, "R · Desplazar    L1/R1 · Página", 16, mut, false, 260);
        if (g_upd_line_count == 0) {
            draw_ttf(492, 324, "Sin notas de esta versión.", 20, txt, false, 916);
        }
        for (int k = 0; k < kUpdVisibleLines && k + g_upd_scroll < g_upd_line_count; ++k) {
            const char *ln = g_upd_lines[k + g_upd_scroll];
            if (ln[0]) draw_ttf_raw(492, 324 + k * kUpdLineH, ln, 19, txt, false, 920);
        }
        draw_scrollbar(1424, 326, 404, g_upd_line_count, kUpdVisibleLines, g_upd_scroll, ac);

        const bool upd_armed_busy = g_upd_install_armed && (g_upd_phase == 1 || g_upd_phase == 2 || g_upd_phase == 3);
        const bool upd_bg_download = !g_upd_install_armed && g_upd_phase == 1;
        const bool upd_show_actions = g_upd_phase != 3 && !upd_armed_busy;
        if (g_upd_phase == 1) {
            draw_ttf(480, 770, "Descargando y verificando actualización...", 22, y_glow, true);
        } else if (g_upd_phase == 2 && g_upd_install_armed) {
            draw_ttf(480, 756, "Actualización verificada. Cerrando PartyLink para instalar...", 22, ok, true);
            draw_ttf(480, 790, "Espera la notificación de PS5 antes de volver a abrir la app.", 19, txt, false);
        } else if (g_upd_phase == 2) {
            draw_ttf(480, 770, "Actualización verificada. Lista para instalar.", 22, ok, true);
        } else if (g_upd_phase == 3) {
            draw_ttf(480, 756, "Actualización lista · Cierra PartyLink con el botón PS", 22, ok, true);
            draw_ttf(480, 790, "Pulsa PS → Opciones → Cerrar app y espera el aviso de PS5.", 19, txt, false);
        } else if (g_upd_phase < 0) {
            draw_ttf(480, 770, g_upd_err[0] ? g_upd_err : "Sin conexión con GitHub", 21, err, true, 960);
        }

        if (upd_show_actions && upd_bg_download) {
            draw_btn_box(480, 826, 260, 52, "Más tarde", hex(0x1E293Bu), ac, txt);
            if (!g_show_cursor) draw_focus_ring(480, 826, 260, 52, 12, ac);
        } else if (upd_show_actions) {
            if (g_upd_can_ota) {
                draw_btn_box(480, 826, 360, 52, "Instalar actualización", green, ok, txt);
                draw_btn_box(864, 826, 260, 52, "Más tarde", hex(0x1E293Bu), dim, txt);
                if (!g_show_cursor) {
                    if (g_upd_modal_btn == 0) draw_focus_ring(480, 826, 360, 52, 12, ok);
                    else draw_focus_ring(864, 826, 260, 52, 12, ac);
                }
            } else {
                draw_btn_box(480, 826, 260, 52, "Más tarde", hex(0x1E293Bu), ac, txt);
                if (!g_show_cursor) draw_focus_ring(480, 826, 260, 52, 12, ac);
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
                            g_osk_mode == 1 ? "Enviar mensaje" : g_osk_mode == 2 ? "Añadir amigo (onlineId)" : g_osk_mode == 4 ? "Nombre del tema" : g_osk_mode == 5 ? "Nombre del perfil FX" : "Introducir NPSSO de PlayStation";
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
    char b[384],r[512],sid[96]{};
    std::snprintf(b,sizeof(b),"{\"groupId\":\"%s\",\"groupName\":\"%s\"}",g_vis_groups[idx].gid,g_vis_groups[idx].name);
    if (plnk_http_post("/api/psn/parties/create",b,r,sizeof(r)) || !json_find_str(r,"sessionId",sid,sizeof(sid))) {
        show_toast("No se pudo iniciar el grupo"); return;
    }
    enter_voice(sid,false); fetch_parties(true);
}
void osk_press_key(int r, int c) noexcept {
    int bl = static_cast<int>(std::strlen(g_osk_buf));
    if (g_osk_pos < 0) g_osk_pos = 0;
    if (g_osk_pos > bl) g_osk_pos = bl;
    const int cap = static_cast<int>(g_osk_mode==5 ? 31 : g_osk_mode==4 ? sizeof(studio::draft.name)-1 : sizeof(g_osk_buf)-2);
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
    // Modal controls take precedence over notifications behind them.
    if (!g_upd_modal && !g_osk_mode && !studio::open && g_profile_idx<0 && !g_confirm_logout && g_confirm_group_idx<0) {
        const auto now_n = mono_ms();
        int shown_n = 0;
        for (int i = 0; i < kMaxUiNotifs; ++i) {
            auto &u = g_ui_notifs[i];
            if (!u.active || now_n >= u.born_ms + u.dur_ms) continue;
            if (g_tab==2 && i!=group_notice(now_n)) continue;
            const auto [nx,ny,nw,nh]=notice_bounds(shown_n);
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
                } else if (!std::strcmp(act, "open_update")) {
                    g_tab = 3;
                    g_upd_modal = true;
                    g_upd_modal_btn = 0;
                }
                return;
            }
            ++shown_n;
        }
    }
    if (g_fx.open) {
        char rep[256]{};
        auto post_fx = [&](const char *body) {
            (void)plnk_http_post("/api/fx/params", body, rep, sizeof(rep));
        };
        auto sync_fx_params = [&]() {
            char b[256];
            g_fx.enabled = (g_fx.pitch != 0 || g_fx.robot_mix != 0 || g_fx.radio != 0 || g_fx.echo_mix != 0 || g_fx.drive != 0);
            std::snprintf(g_fx.name, sizeof(g_fx.name), "%s", g_fx.enabled ? "Personalizado" : "Normal");
            std::snprintf(b, sizeof(b),
                "{\"enabled\":%d,\"name\":\"%s\",\"pitch\":%d,\"robot_hz\":%d,\"robot_mix\":%d,"
                "\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d}",
                g_fx.enabled ? 1 : 0, g_fx.name, g_fx.pitch, g_fx.robot_hz, g_fx.robot_mix,
                g_fx.radio, g_fx.echo_ms, g_fx.echo_mix, g_fx.drive);
            post_fx(b);
        };
        if (mx >= 1560 && mx <= 1710 && my >= 148 && my <= 190) { g_fx.open = false; return; }
        for (int i = 0; i < 8; ++i) {
            int bx = 210 + (i % 2) * 356, by = 276 + (i / 2) * 56;
            if (mx >= bx && mx <= bx + 340 && my >= by && my <= by + 44) {
                char b[96]; std::snprintf(b, sizeof(b), "{\"preset\":\"%s\"}", kFxFactoryNames[i]);
                post_fx(b);
                char st[8192]{};
                if (!plnk_http_get("/api/fx/state", st, sizeof(st))) {
                    g_fx.enabled = json_find_int(st, "enabled", 0) != 0;
                    g_fx.pitch = json_find_int(st, "pitch", 0);
                    g_fx.robot_hz = json_find_int(st, "robot_hz", 0);
                    g_fx.robot_mix = json_find_int(st, "robot_mix", 0);
                    g_fx.radio = json_find_int(st, "radio", 0);
                    g_fx.echo_ms = json_find_int(st, "echo_ms", 120);
                    g_fx.echo_mix = json_find_int(st, "echo_mix", 0);
                    g_fx.drive = json_find_int(st, "drive", 0);
                    std::snprintf(g_fx.name, sizeof(g_fx.name), "%s", kFxFactoryNames[i]);
                }
                show_toast(kFxFactoryNames[i]);
                return;
            }
        }
        if (my >= 510 && my <= 554) {
            if (mx >= 210 && mx <= 550) {
                toggle_mic_preview();
                return;
            }
            if (mx >= 566 && mx <= 906) {
                post_fx("{\"preset\":\"Normal\"}");
                g_fx.enabled = false; g_fx.pitch = g_fx.robot_hz = g_fx.robot_mix = g_fx.radio = g_fx.echo_mix = g_fx.drive = 0;
                std::snprintf(g_fx.name, sizeof(g_fx.name), "Normal");
                show_toast("Voz normal");
                return;
            }
        }
        for (int i = 0; i < 5; ++i) {
            int ry = 616 + i * 62;
            if (my >= ry + 6 && my <= ry + 44) {
                int dir = 0;
                if (mx >= 688 && mx <= 782) dir = -1;
                else if (mx >= 796 && mx <= 890) dir = 1;
                if (dir != 0) {
                    if (i == 0) { g_fx.pitch += dir * 100; if (g_fx.pitch < -1200) g_fx.pitch = -1200; if (g_fx.pitch > 1200) g_fx.pitch = 1200; }
                    else if (i == 1) { g_fx.robot_hz += dir * 15; if (g_fx.robot_hz < 0) g_fx.robot_hz = 0; if (g_fx.robot_hz > 200) g_fx.robot_hz = 200; g_fx.robot_mix = g_fx.robot_hz > 0 ? 75 : 0; }
                    else if (i == 2) { g_fx.radio += dir * 15; if (g_fx.radio < 0) g_fx.radio = 0; if (g_fx.radio > 100) g_fx.radio = 100; }
                    else if (i == 3) { g_fx.echo_mix += dir * 15; if (g_fx.echo_mix < 0) g_fx.echo_mix = 0; if (g_fx.echo_mix > 100) g_fx.echo_mix = 100; }
                    else if (i == 4) { g_fx.drive += dir * 15; if (g_fx.drive < 0) g_fx.drive = 0; if (g_fx.drive > 100) g_fx.drive = 100; }
                    sync_fx_params();
                    return;
                }
            }
        }
        if (my >= 268 && my <= 306) {
            if (mx >= 1062 && mx <= 1134) { g_fx.sb_vol = g_fx.sb_vol > 10 ? g_fx.sb_vol - 10 : 0; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_vol\":%d}", g_fx.sb_vol); post_fx(b); return; }
            if (mx >= 1144 && mx <= 1216) { g_fx.sb_vol = g_fx.sb_vol < 190 ? g_fx.sb_vol + 10 : 200; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_vol\":%d}", g_fx.sb_vol); post_fx(b); return; }
            if (mx >= 1232 && mx <= 1452) { g_fx.sb_monitor = !g_fx.sb_monitor; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_monitor\":%d}", g_fx.sb_monitor ? 1 : 0); post_fx(b); return; }
            if (mx >= 1468 && mx <= 1710) { (void)plnk_http_post("/api/fx/sound/stop", "{}", rep, sizeof(rep)); show_toast("Sonido detenido"); return; }
        }
        int max_show = g_fx.sound_count < 16 ? g_fx.sound_count : 16;
        for (int i = 0; i < max_show; ++i) {
            int sx = 952 + (i % 2) * 384, sy = 326 + (i / 2) * 74;
            if (mx >= sx && mx <= sx + 368 && my >= sy && my <= sy + 60) {
                char b[96]; std::snprintf(b, sizeof(b), "{\"id\":\"%s\"}", g_fx.sounds[i].id);
                (void)plnk_http_post("/api/fx/sound/play", b, rep, sizeof(rep));
                show_toast(g_fx.sounds[i].label);
                return;
            }
        }
        return;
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
    if (g_upd_modal) {
        const bool armed_busy = g_upd_install_armed && (g_upd_phase == 1 || g_upd_phase == 2 || g_upd_phase == 3);
        const bool show_actions = g_upd_phase != 3 && !armed_busy;
        if (show_actions && my >= 826 && my <= 878) {
            if (g_upd_phase == 1) {
                if (mx >= 480 && mx <= 740) { g_upd_modal = false; return; }
            } else if (g_upd_can_ota) {
                if (mx >= 480 && mx <= 840) { start_ota_install(); return; }
                if (mx >= 864 && mx <= 1124) { g_upd_modal = false; return; }
            } else if (mx >= 480 && mx <= 740) {
                g_upd_modal = false;
                return;
            }
        }
        return;
    }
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
    if (g_live.daemon_ok && my >= 36 && my <= 82) {
        if (mx >= 1140 && mx <= 1268) { toggle_mute(); return; }
        if (mx >= 1278 && mx <= 1406) { toggle_deaf(); return; }
        if (g_upd_btn_w > 0 && mx >= g_upd_btn_x && mx <= g_upd_btn_x + g_upd_btn_w) {
            show_toast("Comprobando...");
            flush_ui_now();
            request_github_update_check(true, true);
            return;
        }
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
        char rep[256]{};
        auto post_fx = [&](const char *body) { (void)plnk_http_post("/api/fx/params", body, rep, sizeof(rep)); };
        auto sync_fx = [&]() {
            char b[256];
            g_fx.enabled = (g_fx.pitch != 0 || g_fx.robot_mix != 0 || g_fx.radio != 0 || g_fx.echo_mix != 0 || g_fx.drive != 0 || g_fx.reverb != 0);
            std::snprintf(g_fx.name, sizeof(g_fx.name), "%s", g_fx.enabled ? "Personalizado" : "Normal");
            std::snprintf(b, sizeof(b),
                "{\"enabled\":%d,\"name\":\"%s\",\"pitch\":%d,\"robot_hz\":%d,\"robot_mix\":%d,"
                "\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d,\"reverb\":%d}",
                g_fx.enabled ? 1 : 0, g_fx.name, g_fx.pitch, g_fx.robot_hz, g_fx.robot_mix,
                g_fx.radio, g_fx.echo_ms, g_fx.echo_mix, g_fx.drive, g_fx.reverb);
            post_fx(b);
        };

        /* 1. Top compact control bar (y=133..177) */
        if (my >= 130 && my <= 180) {
            if (mx >= 562 && mx <= 758) { cycle_out(); return; }
            if (mx >= 874 && mx <= 916) { step_volume(-10); return; }
            if (mx >= 922 && mx <= 964) { step_volume(10); return; }
            if (mx >= 1080 && mx <= 1122) { step_mic_gain(-10); return; }
            if (mx >= 1128 && mx <= 1170) { step_mic_gain(10); return; }
            if (mx >= 1188 && mx <= 1398 && selected_stream() != nullptr) { watch_video(); return; }
            if (mx >= 1412 && mx <= 1588) { show_toast("Actualizando..."); flush_ui_now(); fetch_parties(false, "__fast__"); sync_session(); fetch_fx_state(); stream_index = 0; return; }
            if (mx >= 1602 && mx <= 1842) {
                if (current_session[0]) leave_current_party();
                else voice_action();
                return;
            }
        }

        if (g_room_size>3 && my>=228 && my<266 && mx>=650 && mx<764) {
            if (mx<704 && g_scroll_p>0) --g_scroll_p;
            if (mx>=710 && g_scroll_p<g_room_size-3) ++g_scroll_p;
            return;
        }
        /* 2. Left panel: Participants (3 rows: y=278 + k*114) */
        if (current_session[0] && mx >= 84 && mx <= 764 && my >= 278 && my < 620) {
            const PartyItem *cur_party = nullptr;
            for (int pi = 0; pi < g_party_count; ++pi)
                if (!std::strcmp(g_parties[pi].sid, current_session)) { cur_party = &g_parties[pi]; break; }
            int mtotal = 0, slot_peer[17];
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
            while (remote_seen < g_peer_count && mtotal < 17) slot_peer[mtotal++] = remote_seen++;
            for (int k = 0; k < 3 && k + g_scroll_p < mtotal; ++k) {
                int y0 = 278 + k * 114;
                if (my >= y0 + 54 && my <= y0 + 90) {
                    int pidx = slot_peer[k + g_scroll_p];
                    int rx = mx - 84;
                    if (pidx == -2) {
                        if (rx >= 390 && rx <= 438) { step_mic_gain(-10); return; }
                        if (rx >= 446 && rx <= 494) { step_mic_gain(10); return; }
                        if (rx >= 504 && rx <= 666) { toggle_mute(); return; }
                    } else if (pidx >= 0 && pidx < g_peer_count) {
                        if (rx >= 390 && rx <= 438) { adjust_peer(pidx, -10); return; }
                        if (rx >= 446 && rx <= 494) { adjust_peer(pidx, 10); return; }
                        if (rx >= 504 && rx <= 666) { adjust_peer(pidx, 0); return; }
                    }
                }
            }
        }

        if (filter_click(mx,my,true)) return;
        /* 3. Left panel bottom: Quick Live Voice Tweak + Test FX + Save Profile */
        for (int i = 0; i < 4; ++i) {
            int qx = 84 + (i % 2) * 348, qy = 686 + (i / 2) * 58;
            if (my >= qy + 6 && my <= qy + 40) {
                int dir = 0;
                if (mx >= qx + 224 && mx <= qx + 268) dir = -1;
                else if (mx >= qx + 276 && mx <= qx + 320) dir = 1;
                if (dir != 0) {
                    if (i == 0) { g_fx.pitch += dir * 100; if (g_fx.pitch < -1200) g_fx.pitch = -1200; if (g_fx.pitch > 1200) g_fx.pitch = 1200; }
                    else if (i == 1) { g_fx.reverb += dir * 15; if (g_fx.reverb < 0) g_fx.reverb = 0; if (g_fx.reverb > 100) g_fx.reverb = 100; }
                    else if (i == 2) { g_fx.radio += dir * 15; if (g_fx.radio < 0) g_fx.radio = 0; if (g_fx.radio > 100) g_fx.radio = 100; }
                    else if (i == 3) { g_fx.echo_mix += dir * 15; if (g_fx.echo_mix < 0) g_fx.echo_mix = 0; if (g_fx.echo_mix > 100) g_fx.echo_mix = 100; }
                    sync_fx();
                    return;
                }
            }
        }
        if (my >= 814 && my <= 860) {
            if (mx >= 84 && mx <= 416) {
                toggle_mic_preview();
                return;
            }
            if (mx >= 432 && mx <= 764) {
                g_osk_mode = 5; g_osk_row = 1; g_osk_col = 0; g_osk_buf[0] = '\0'; g_osk_pos = 0; g_show_cursor = false;
                return;
            }
        }

        if (my>=228 && my<266) {
            if (mx>=846 && mx<1036) { g_fx.personal=false; return; }
            if (mx>=1048 && mx<1238) {
                g_fx.personal=true;
                if (!fetch_fx_state()) show_toast("No se pudieron actualizar los perfiles");
                return;
            }
            if (g_fx.personal && g_fx.profile_count>8 &&
                ((mx>=1480 && mx<1528)||(mx>=1596 && mx<1644))) {
                step_page(g_fx.profile_page,mx<1528?-1:1,2);
                return;
            }
        }
        const char *chosen = nullptr;
        if (mx>=1660 && mx<1834 && my>=228 && my<266) chosen="Normal";
        for (int i=0;i<8;++i) {
            int px=846+(i%4)*250, py=280+(i/4)*56;
            if (mx<px || mx>=px+236 || my<py || my>=py+44) continue;
            int idx=g_fx.profile_page*8+i;
            if (!g_fx.personal) chosen=kFxFactoryNames[i];
            else if (idx<g_fx.profile_count) chosen=g_fx.profiles[idx];
        }
        if (chosen) {
            char name[32], escaped[64], b[96];
            std::snprintf(name,sizeof(name),"%s",chosen);
            if (!escape_chat_text(name,escaped,sizeof(escaped))) { show_toast("Nombre no válido"); return; }
            std::snprintf(b,sizeof(b),"{\"preset\":\"%s\"}",escaped);
            if (plnk_http_post("/api/fx/params",b,rep,sizeof(rep)) || !fetch_fx_state() ||
                std::strcmp(name,g_fx.name)) show_toast("No se pudo aplicar el perfil");
            else show_toast(name);
            return;
        }

        if (my>=420 && my<456 && ((mx>=992 && mx<1040)||(mx>=1108 && mx<1156))) {
            step_page(g_fx.sound_page,mx<1040?-1:1,page_count(g_fx.sound_count,12));
            return;
        }
        /* 5. Right panel bottom: Soundboard controls + 12 big sound pads */
        if (my >= 420 && my <= 456) {
            if (mx >= 1264 && mx <= 1306) { g_fx.sb_vol = g_fx.sb_vol > 10 ? g_fx.sb_vol - 10 : 0; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_vol\":%d}", g_fx.sb_vol); post_fx(b); return; }
            if (mx >= 1312 && mx <= 1354) { g_fx.sb_vol = g_fx.sb_vol < 190 ? g_fx.sb_vol + 10 : 200; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_vol\":%d}", g_fx.sb_vol); post_fx(b); return; }
            if (mx >= 1370 && mx <= 1538) { g_fx.sb_monitor = !g_fx.sb_monitor; char b[48]; std::snprintf(b, sizeof(b), "{\"sb_monitor\":%d}", g_fx.sb_monitor ? 1 : 0); post_fx(b); return; }
            if (mx >= 1552 && mx <= 1680) { (void)plnk_http_post("/api/fx/sound/stop", "{}", rep, sizeof(rep)); return; }
            if (mx >= 1694 && mx <= 1834) { fetch_fx_state(); show_toast("Actualizando..."); return; }
        }
        const int first_pad = g_fx.sound_page * 12;
        int max_pads = g_fx.sound_count - first_pad;
        if (max_pads > 12) max_pads = 12;
        for (int i = 0; i < max_pads; ++i) {
            int sx = 846 + (i % 3) * 334, sy = 476 + (i / 3) * 114;
            if (mx >= sx && mx <= sx + 318 && my >= sy && my <= sy + 96) {
                char b[96]; std::snprintf(b, sizeof(b), "{\"id\":\"%s\"}", g_fx.sounds[first_pad+i].id);
                (void)plnk_http_post("/api/fx/sound/play", b, rep, sizeof(rep));
                show_toast(g_fx.sounds[first_pad+i].label);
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
            if(mx>=712 && mx<=916){toggle_mic_preview();return;}
        }
        if (filter_click(mx,my,false)) return;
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
            if (mx >= 1646 && mx <= 1836) { show_toast("Comprobando..."); flush_ui_now(); request_github_update_check(true, true); return; }
        }
        if (my >= 834 && my <= 876 && mx >= 1646 && mx <= 1836) {
            show_toast("Probando red y DNS...");
            flush_ui_now();
            (void)poll_net_diag(true);
            return;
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
    g_has_ar = load_font("/app0/assets/fonts/font_ar.ttf", g_font_ar_buf, g_font_ar);
    g_has_zh = load_font("/app0/assets/fonts/font_zh.ttf", g_font_zh_buf, g_font_zh);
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
                if (!g_upd_modal && !studio::open && g_tab == 1 && ry_str > 0.0f && !g_osk_mode && g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout) {
                    bool over_chats = g_show_cursor ? (g_mx < 626) : (g_col == 0);
                    if (!over_chats) {
                        float delta = (ry_raw < 0 ? 1.0f : -1.0f) * (2.5f + 22.0f * ry_str * ry_str) * (dt * 60.0f);
                        g_chat_scroll_px += delta;
                        if (g_chat_scroll_px < 0.0f) g_chat_scroll_px = 0.0f;
                        ui_dirty = true;
                    }
                }
                int dir = motion.scroll(ry_raw, dt);
                if (dir && g_upd_modal && !g_osk_mode) {
                    const int last = g_upd_line_count > 15 ? g_upd_line_count-15 : 0;
                    g_upd_scroll += dir;
                    if (g_upd_scroll < 0) g_upd_scroll = 0;
                    if (g_upd_scroll > last) g_upd_scroll = last;
                    ui_dirty = true;
                }
                if (dir && !g_upd_modal && !studio::open && !g_osk_mode && g_profile_idx<0 && g_confirm_group_idx<0 && !g_confirm_logout) {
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
                        if (g_show_cursor && g_mx>=816 && g_my>=210 && g_my<404) {
                            if (g_fx.personal && g_fx.profile_count>8) g_fx.profile_page=dir>0?1:0;
                        } else if (g_show_cursor && g_mx>=816 && g_my>=404) {
                            int pages=page_count(g_fx.sound_count,12);
                            if (dir>0 && g_fx.sound_page+1<pages) ++g_fx.sound_page;
                            if (dir<0 && g_fx.sound_page>0) --g_fx.sound_page;
                        } else {
                            g_scroll_p+=dir;
                            if (g_scroll_p>g_room_size-3) g_scroll_p=g_room_size-3;
                            if (g_scroll_p<0) g_scroll_p=0;
                        }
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
                else if (g_upd_modal) {
                    constexpr int kVisNotes = 15;
                    const int max_note_scroll = g_upd_line_count > kVisNotes ? g_upd_line_count - kVisNotes : 0;
                    if (hit & (kBtnUp | kBtnDown | kBtnL1 | kBtnR1)) {
                        if (hit & kBtnUp) --g_upd_scroll;
                        if (hit & kBtnDown) ++g_upd_scroll;
                        if (hit & kBtnL1) g_upd_scroll -= kVisNotes;
                        if (hit & kBtnR1) g_upd_scroll += kVisNotes;
                        if (g_upd_scroll > max_note_scroll) g_upd_scroll = max_note_scroll;
                        if (g_upd_scroll < 0) g_upd_scroll = 0;
                        ui_dirty = true;
                    } else {
                        const bool armed_busy = g_upd_install_armed && (g_upd_phase == 1 || g_upd_phase == 2 || g_upd_phase == 3);
                        const bool show_actions = g_upd_phase != 3 && !armed_busy;
                        if (show_actions && g_upd_phase == 1) {
                            if (hit & (kBtnCross | kBtnCircle)) { g_upd_modal = false; ui_dirty = true; }
                        } else if (show_actions) {
                            if (hit & (kBtnLeft | kBtnRight)) { if (g_upd_can_ota) g_upd_modal_btn ^= 1; ui_dirty = true; }
                            else if (hit & kBtnCircle) { g_upd_modal = false; ui_dirty = true; }
                            else if (hit & kBtnCross) {
                                if (g_upd_can_ota && g_upd_modal_btn == 0) start_ota_install();
                                else g_upd_modal = false;
                                ui_dirty = true;
                            }
                        }
                    }
                }
                else if (g_confirm_logout) {
                    if (hit & kBtnCross) { sign_out_confirmed(); ui_dirty = true; }
                    else if (hit & kBtnCircle) { g_confirm_logout = false; ui_dirty = true; }
                } else if (g_fx.open) {
                    if (hit & kBtnCircle) { g_fx.open = false; ui_dirty = true; }
                    else if (hit & kBtnCross) { handle_cursor_click(g_mx, g_my); ui_dirty = true; }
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
                    if (g_tab==2 && !watching && !movie_path[0] && (hit&(kBtnL2|kBtnR2)) && !(hit&(kBtnL1|kBtnR1))) {
                        sound_trigger(hit);
                        ui_dirty=true;
                    }
                    if (hit & kBtnL1) { g_header_focus=-1; g_tab = (g_tab + 3) % 4; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0 && !loaded_group[0]) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } ui_dirty = true; }
                    if (hit & kBtnR1) { g_header_focus=-1; g_tab = (g_tab + 1) % 4; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0 && !loaded_group[0]) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } ui_dirty = true; }
                    if (hit & kBtnSquare) { toggle_mute(); ui_dirty = true; }
#ifdef PLNK_EMBEDDED
                    if (g_tab == 2 && local_account() && (hit & kBtnR3)) {
                        show_toast(plnk_export_voice_log() == 0 ? "Registro exportado: PartyLink-voz.txt" : "No se pudo exportar el registro");
                        ui_dirty = true;
                    }
#endif
                    auto header_max = [&]() { return g_live.daemon_ok ? 7 : 4; };
                    if (g_header_focus >= 0) {
                        if (hit & kBtnLeft) { g_header_focus = (g_header_focus + header_max() - 1) % header_max(); ui_dirty = true; }
                        if (hit & kBtnRight) { g_header_focus = (g_header_focus + 1) % header_max(); ui_dirty = true; }
                        if (hit & kBtnDown) { g_header_focus = -1; ui_dirty = true; }
                        if (hit & kBtnUp) { ui_dirty = true; }
                        if (hit & kBtnCross) {
                            if (g_header_focus < 4) { g_tab = g_header_focus; g_sel = 0; g_col = 0; if (g_tab==3) g_sel=g_theme; if (g_tab == 1 && g_vis_group_count > 0) { g_scroll_c=g_cur_chat<10?0:g_cur_chat-9; fetch_msgs(g_cur_chat); } g_header_focus = -1; }
                            else if (g_header_focus == 4) toggle_mute();
                            else if (g_header_focus == 5) toggle_deaf();
                            else if (g_header_focus == 6) { show_toast("Comprobando..."); flush_ui_now(); request_github_update_check(true, true); }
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
                        if (g_c_count > 0 && (g_gfocus < 0 || g_gfocus >= g_c_count)) g_gfocus = 0;
                        if (hit & kBtnLeft) {
                            int nx = move_spatial_focus(g_gfocus, -1, 0);
                            if (nx >= 0) g_gfocus = nx;
                            ui_dirty = true;
                        } else if (hit & kBtnRight) {
                            int nx = move_spatial_focus(g_gfocus, 1, 0);
                            if (nx >= 0) g_gfocus = nx;
                            ui_dirty = true;
                        } else if (hit & kBtnUp) {
                            int nx = move_spatial_focus(g_gfocus, 0, -1);
                            if (nx >= 0) g_gfocus = nx;
                            else g_header_focus = g_tab;
                            ui_dirty = true;
                        } else if (hit & kBtnDown) {
                            int nx = move_spatial_focus(g_gfocus, 0, 1);
                            if (nx >= 0) g_gfocus = nx;
                            ui_dirty = true;
                        }
                        if (!watching && (hit & kBtnCross) && g_c_count > 0 && g_gfocus >= 0 && g_gfocus < g_c_count) {
                            const auto &ft = g_c_targets[g_gfocus];
                            handle_cursor_click(ft.x + ft.w / 2, ft.y + ft.h / 2);
                            ui_dirty = true;
                        }
                    } else {
                        if(hit & kBtnTriangle){ studio::begin(); ui_dirty=true; }
                        else if(hit & (kBtnLeft|kBtnRight|kBtnUp|kBtnDown)) {
                            if((hit&kBtnUp) && g_sel<4) g_header_focus=g_tab;
                            else g_sel=setting_move(g_sel,!!(hit&kBtnRight)-!!(hit&kBtnLeft),!!(hit&kBtnDown)-!!(hit&kBtnUp));
                            ui_dirty=true;
                        }
                        if(!studio::open && (hit & kBtnCross)) {
                            if(g_sel<8) handle_cursor_click(110+438*(g_sel%4),290+116*(g_sel/4));
                            else if(g_sel<setting_count) { auto box=controls[g_sel-8]; handle_cursor_click(box.x+box.w/2,box.y+box.h/2); }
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
                    char msg[128], uilog[288];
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
        if (now - last_live > 6000u || (!moving_stick && now - last_live >= (!g_live.daemon_ok ? 1500u : (g_tab == 2 ? 100u : (g_upd_phase == 3 ? 400u : 2500u))))) {
            const bool prev_monitor=g_fx.preview, prev_rn=g_fx.rnnoise;
            const int prev_gate=g_fx.gate_db;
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
            {
                static bool s_boot_upd_done = false;
                static std::uint64_t s_boot_at = 0;
                if (!s_boot_at) s_boot_at = now;
                if (!s_boot_upd_done && g_live.daemon_ok && now - s_boot_at >= 4500ULL) {
                    s_boot_upd_done = true;
                    request_github_update_check(false, false);
                    ui_dirty = true;
                }
                if (g_upd_poll_pending && now >= g_upd_poll_next_ms) {
                    if (poll_github_update_async(false, false)) ui_dirty = true;
                }
                if (g_diag_running && now >= g_diag_poll_next_ms) {
                    if (poll_net_diag(false)) ui_dirty = true;
                }
                if (g_upd_modal && (g_upd_phase == 1 || (g_upd_phase == 2 && g_upd_install_armed))) {
                    static std::uint64_t s_last_ota_poll = 0;
                    if (now - s_last_ota_poll >= 400ULL) {
                        s_last_ota_poll = now;
                        int prev_ph = g_upd_phase;
                        poll_ota_status();
                        if (g_upd_phase != prev_ph) ui_dirty = true;
                    }
                }
            }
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
            if ((g_tab==2 || g_tab==3) && (prev_rn!=g_fx.rnnoise || prev_monitor!=g_fx.preview || prev_gate!=g_fx.gate_db)) ui_dirty=true;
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
                if (g_tab==2 && i!=group_notice(now)) continue;
                const auto [nx,ny,nw,nh]=notice_bounds(shown_n);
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
           !g_upd_modal && !studio::open &&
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
            render_spectrum_only(); blit_rect_fb(cur_fb, 410, 146, 136, 18);
            if (g_show_cursor) draw_cursor_fb(cur_fb, g_mx, g_my, studio::theme().cursor);
        } else if (cursor_dirty) {
            cursor_dirty = false; std::uint8_t *cur_fb = fbs[flip_idx ^ 1];
            if (spec_dirty) { render_spectrum_only(); blit_rect_fb(cur_fb, 410, 146, 136, 18); spec_dirty = false; }
            blit_rect_fb(cur_fb, g_prev_mx, g_prev_my, 20, 22);
            if (g_show_cursor) draw_cursor_fb(cur_fb, g_mx, g_my, studio::theme().cursor);
            g_prev_mx = g_mx; g_prev_my = g_my;
        } else (void)sceKernelUsleep(4000);
    }
}
