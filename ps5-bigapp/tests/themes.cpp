#define PARTY_THEME_PATH "themes-test.bin"
#define main console_main
#include "../src/main.cpp"
#undef main
#include <cassert>

static void legacy_v1_file() {
    studio::BookV1 v1{};
    v1.version=1; v1.base=4; v1.active=1; v1.used=1;
    std::snprintf(v1.slots[0].name,sizeof(v1.slots[0].name),"%s","Legacy");
    v1.slots[0].v[0]=1; v1.slots[0].v[1]=2; v1.slots[0].v[2]=3; v1.slots[0].v[3]=4;
    FILE *f=std::fopen(PARTY_THEME_PATH,"wb");
    assert(f && std::fwrite(&v1,sizeof v1,1,f)==1 && !std::fclose(f));
}

int main() {
    std::remove(PARTY_THEME_PATH);
    assert(g_theme==0 && std::strcmp(kThemes[0].name,"VOID")==0);
    assert(std::strcmp(kThemes[4].name,"VICE CITY")==0);
    assert(std::strcmp(kThemes[5].name,"LIME")==0);

    studio::book=studio::Book{}; g_theme=0;
    studio::load();
    assert(!studio::custom());

    // create + save RGB theme
    studio::begin();
    studio::draft.c[0]=(studio::RGB8){10,20,30};
    studio::draft.c[1]=(studio::RGB8){40,50,60};
    studio::draft.c[2]=(studio::RGB8){70,80,90};
    studio::draft.c[3]=(studio::RGB8){100,110,120};
    std::snprintf(studio::draft.name,sizeof(studio::draft.name),"%s","Noche rosa");
    assert(studio::store(true));
    assert(!studio::open && studio::book.active==1);
    auto eq=[](RGB a, RGB b){ return a.r==b.r && a.g==b.g && a.b==b.b; };
    assert(eq(studio::current().bg, studio::rgb(studio::draft.c[0])));
    assert(eq(studio::current().c1, studio::rgb(studio::draft.c[2])));

    // reopen from disk
    studio::book=studio::Book{}; g_theme=0;
    studio::load();
    assert(studio::book.active==1);
    assert(!std::strcmp(studio::theme().name,"Noche rosa"));
    assert(studio::theme().c2.r==100 && studio::theme().c2.g==110 && studio::theme().c2.b==120);

    // cancel/unsaved edit should not overwrite
    studio::begin();
    studio::draft.c[0]=(studio::RGB8){1,2,3};
    studio::open=false;
    studio::book=studio::Book{}; studio::load();
    assert(studio::theme().bg.r==10 && studio::theme().bg.g==20 && studio::theme().bg.b==30);

    // delete
    studio::begin();
    assert(studio::slot>=0);
    int idx=studio::slot_index(studio::book,studio::slot);
    studio::book.used &= ~(1<<idx);
    if(studio::book.active==idx+1) studio::book.active=0;
    studio::save();
    assert(studio::book.used==0);
    studio::begin();
    assert(studio::slot==-1);

    // legacy v1 migration
    legacy_v1_file();
    studio::book=studio::Book{}; g_theme=0;
    studio::load();
    assert(studio::book.version==2);
    assert(studio::book.active==1);
    assert(!std::strcmp(studio::theme().name,"Legacy"));
    auto eq2=[](RGB a, RGB b){ return a.r==b.r && a.g==b.g && a.b==b.b; };
    assert(eq2(studio::theme().bg, studio::dark[1]));
    assert(eq2(studio::theme().c1, studio::light[3]));

    // corrupt file
    FILE *f=std::fopen(PARTY_THEME_PATH,"wb");
    assert(f && std::fwrite("bad",1,3,f)==3 && !std::fclose(f));
    studio::book=studio::Book{}; g_theme=0;
    studio::load();
    assert(g_theme==0 && !studio::book.active);

    std::puts("PASS themes: default, rgb save, reopen, cancel, delete, legacy v1, corrupt file");
    return 0;
}
