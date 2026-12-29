#pragma once
#include <cstdio>
#include <cstring>
// Theme Book v3: stores 5 24-bit RGB colors per slot (Fondo, Paneles, Principal, Secundario, Puntero).
namespace studio {
constexpr RGB dark[]={hex(0x040608),hex(0x101523),hex(0x101f2b),hex(0x102620),hex(0x282318),hex(0x2a181e),hex(0x221933),hex(0x22252c)};
constexpr RGB light[]={hex(0xbcc9dd),hex(0x98b1ff),hex(0x85d7ec),hex(0x88deba),hex(0xd0df95),hex(0xffcb8d),hex(0xff9797),hex(0xf39cc9),hex(0xc8abff),hex(0xf4f5ff)};
constexpr int slots=8;
struct RGB8 { unsigned char r,g,b; };
struct Slot { RGB8 c[5]{}; char name[25]{}; };
struct Book { unsigned char version=3, base=0, active=0, used=0; Slot slots[studio::slots]{}; };
struct SlotV2 { RGB8 c[4]{}; char name[25]{}; };
struct BookV2 { unsigned char version=2, base=0, active=0, used=0; SlotV2 slots[studio::slots]{}; };
struct SlotV1 { unsigned char v[4]; char name[25]; };
struct BookV1 { unsigned char version=1, base=0, active=0, used=0; SlotV1 slots[studio::slots]{}; };
Book book;
Slot draft;
bool open=false, failed=false, confirm_delete=false;
int row=0,slot=0,channel=0;
constexpr const char *names[]={"Tema 1","Tema 2","Tema 3","Tema 4","Tema 5","Tema 6","Tema 7","Tema 8"};
constexpr const char *labels[]={"Fondo","Paneles","Principal","Secundario","Puntero"};
#ifndef PARTY_THEME_PATH
#define PARTY_THEME_PATH "/download0/PartyLink.themes"
#endif
static inline RGB8 rgb8(RGB c){ return {c.r,c.g,c.b}; }
static inline RGB rgb(const RGB8 &c){ return RGB{c.r,c.g,c.b}; }
static inline bool valid_name(const char (&name)[25]){ return std::memchr(name,0,sizeof name)!=nullptr; }
static inline void sanitize_name(char (&name)[25]){
    if(valid_name(name)) return;
    std::memset(name,0,sizeof name);
}
bool valid(const Book &b){
    if(b.version!=3||b.base>=8||b.active>slots||(b.active && !(b.used&(1<<(b.active-1)))))return false;
    for(const auto &s:b.slots) if(!valid_name(s.name)) return false;
    return true;
}
static inline Slot from_v2(const SlotV2 &s){
    Slot out{};
    std::snprintf(out.name,sizeof(out.name),"%s",s.name);
    sanitize_name(out.name);
    for(int i=0;i<4;++i) out.c[i]=s.c[i];
    out.c[4]=s.c[2]; /* default cursor = Principal */
    return out;
}
static inline Slot from_v1(const SlotV1 &s){
    Slot out{};
    std::snprintf(out.name,sizeof(out.name),"%s",s.name);
    sanitize_name(out.name);
    out.c[0]=rgb8(dark[s.v[0]<8?s.v[0]:0]);
    out.c[1]=rgb8(dark[s.v[1]<8?s.v[1]:0]);
    out.c[2]=rgb8(light[s.v[2]<10?s.v[2]:0]);
    out.c[3]=rgb8(light[s.v[3]<10?s.v[3]:0]);
    out.c[4]=out.c[2];
    return out;
}
int used_count(const Book &b){int n=0; for(int i=0;i<slots;i++) n+=!!(b.used&(1<<i)); return n;}
int slot_index(const Book &b,int visible){int seen=0;for(int i=0;i<slots;i++) if((b.used&(1<<i)) && seen++==visible) return i; return -1;}
inline const char *base_name() noexcept { return kThemes[book.base<8?book.base:0].name; }
struct Active { const char *name; RGB c1,c2,bg,panel,cursor; };
Active theme() noexcept {
    if(book.active && (book.used&(1<<(book.active-1)))) {
        const auto &s=book.slots[book.active-1];
        return {s.name[0]?s.name:names[book.active-1],rgb(s.c[2]),rgb(s.c[3]),rgb(s.c[0]),rgb(s.c[1]),rgb(s.c[4])};
    }
    auto &t=kThemes[book.base<8?book.base:0]; return {t.name,t.c1,t.c2,dark[0],dark[1],t.c1};
}
bool custom() noexcept { return book.active!=0; }
void save() {
    failed=true;
    char path[] = PARTY_THEME_PATH ".tmp";
    auto *f=std::fopen(path,"wb");
    if(!f) return;
    const bool ok=std::fwrite(&book,sizeof book,1,f)==1 && !std::fflush(f) && !std::fclose(f);
    if(!ok) { if(f) std::fclose(f); std::remove(path); return; }
    if(std::rename(path,PARTY_THEME_PATH)) { std::remove(path); return; }
    failed=false;
}
void load() {
    book=Book{};
    if(auto *f=std::fopen(PARTY_THEME_PATH,"rb")) {
        unsigned char version=0;
        if(std::fread(&version,1,1,f)==1) {
            std::rewind(f);
            if(version==3) {
                Book v3{};
                if(std::fread(&v3,sizeof v3,1,f)==1 && valid(v3)) book=v3;
            } else if(version==2) {
                BookV2 v2{};
                if(std::fread(&v2,sizeof v2,1,f)==1 && v2.version==2 && v2.base<8 && v2.active<=slots && (!v2.active || (v2.used&(1<<(v2.active-1))))) {
                    book=Book{}; book.version=3; book.base=v2.base; book.active=v2.active; book.used=v2.used;
                    for(int i=0;i<slots;++i) book.slots[i]=from_v2(v2.slots[i]);
                }
            } else if(version==1) {
                BookV1 v1{};
                if(std::fread(&v1,sizeof v1,1,f)==1 && v1.version==1 && v1.base<8 && v1.active<=slots && (!v1.active || (v1.used&(1<<(v1.active-1))))) {
                    bool ok=true;
                    for(const auto &s:v1.slots) { if(!std::memchr(s.name,0,sizeof s.name)) { ok=false; break; } for(int i=0;i<4;i++) if(s.v[i]>=(i<2?8:10)) { ok=false; break; } }
                    if(ok) {
                        book=Book{}; book.version=3; book.base=v1.base; book.active=v1.active; book.used=v1.used;
                        for(int i=0;i<slots;++i) book.slots[i]=from_v1(v1.slots[i]);
                    }
                }
            }
        }
        std::fclose(f);
    }
    ::g_theme=book.base;
}
bool apply(int base,bool keep=true) noexcept {
    const int previous=::g_theme;
    book.base=(unsigned char)base;
    if(!keep) book.active=0;
    save();
    if(failed) { book.base=(unsigned char)previous; return false; }
    ::g_theme=base;
    build_background();
    return true;
}
bool use_builtin(int base) noexcept {
    if(open) return true;
    if(base<0 || base>=8) return false;
    return apply(base,false);
}
void begin() {
    const int n=used_count(book);
    open=true; row=0; slot=n?0:-1; channel=0; confirm_delete=false;
    if(slot>=0) draft=book.slots[slot_index(book,slot)];
    else { draft=Slot{}; std::snprintf(draft.name,sizeof draft.name,"%s",names[0]); draft.c[0]=rgb8(dark[0]); draft.c[1]=rgb8(dark[1]); draft.c[2]=rgb8(light[0]); draft.c[3]=rgb8(light[8]); draft.c[4]=rgb8(light[2]); }
}
bool store(bool select) noexcept {
    int idx=slot>=0?slot_index(book,slot):-1;
    if(idx<0) { for(idx=0;idx<slots && (book.used&(1<<idx));++idx) {} if(idx==slots){failed=true;return false;} }
    book.slots[idx]=draft; book.used|=1<<idx;
    if(select) book.active=(unsigned char)(idx+1);
    save();
    if(failed) return false;
    ::g_theme=book.base;
    if(select) build_background();
    return true;
}
inline Active current() noexcept { return theme(); }
}
