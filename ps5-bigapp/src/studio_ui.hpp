#pragma once
namespace studio {

static void draw_box(int x,int y,int w,int h,RGB fill,RGB edge,unsigned a=255) noexcept {
    fill_round_rect(x,y,w,h,12,fill,a);
    stroke_round_rect(x,y,w,h,12,1,edge,120);
}

static void draw_slider(int x,int y,int w,int h,RGB left_c,RGB right_c,unsigned char val,bool sel,RGB hi) noexcept {
    fill_grad_h(x,y,w,h,h/2,left_c,right_c,255);
    stroke_round_rect(x,y,w,h,h/2,sel?2:1,sel?hex(0xffffffu):hex(0x334155u),sel?240:140);
    int tx = x + ((w - h) * static_cast<int>(val)) / 255 + h / 2;
    fill_circle(tx, y + h / 2, h / 2 + 4, hex(0x0b1224u), 240);
    fill_circle(tx, y + h / 2, h / 2 + 1, sel ? hi : hex(0xffffffu), 255);
}

static void studio_draw() noexcept {
    const auto t = kThemes[g_theme < 8 ? g_theme : 0];
    const RGB panel = hex(0x101a34), edge = hex(0x2d4468), txt = hex(0xf3f7ff), mut = hex(0x9aaccc);
    fill_rect_a(0,0,kW,kH,hex(0x000000),165);
    draw_card(240,94,1440,892,t.c1,t.c2,true,true);
    draw_ttf(292,126,"Mis temas",36,txt,true);
    draw_ttf(292,172,"Pincha en las barras de color o mantén X y desliza con el cursor · Paleta rápida a la derecha.",19,mut,false);

    // Saved custom slots (top-right)
    draw_ttf(1200,136,"Guardados",18,mut,true);
    for(int i=0;i<8;++i) {
        const int x=1200+(i%4)*108, y=168+(i/4)*54;
        const bool used=book.used&(1<<i);
        const bool active=book.active==i+1;
        const int cur_idx=slot>=0?slot_index(book,slot):-1;
        const bool selected=used && cur_idx==i;
        draw_box(x,y,96,42,used?panel:hex(0x0b1224),selected?t.c2:active?t.c1:edge,used?255:120);
        draw_ttf(x+14,y+10,names[i],18,used?txt:mut,true);
    }
    char info[64]; std::snprintf(info,sizeof(info),"%d / 8 guardados",used_count(book));
    draw_ttf(1200,282,info,17,mut,false);
    if(failed) draw_ttf(1200,308,"Error guardando en /download0",17,hex(0xff9a9a),false);

    // Live color swatches (quick pick for active target row 0..4)
    const int tgt = (row < 5) ? row : 2;
    draw_ttf(1200,348,"Paleta rápida (para fila activa)",17,mut,true);
    constexpr std::uint32_t palette[12] = {
        0x070B19u, 0x11192Bu, 0x38BDF8u, 0x6366F1u,
        0xA855F7u, 0xEC4899u, 0xEF4444u, 0xF97316u,
        0xEAB308u, 0x22C55Eu, 0x14B8A6u, 0xF8FAFCu
    };
    for(int i=0;i<12;++i) {
        const int sx = 1200 + (i % 4) * 108;
        const int sy = 380 + (i / 4) * 56;
        fill_round_rect(sx, sy, 96, 42, 12, hex(palette[i]), 255);
        stroke_round_rect(sx, sy, 96, 42, 12, 1, hex(0xffffffu), 90);
    }

    // 5 Editable color targets (Fondo, Paneles, Principal, Secundario, Puntero) with smooth RGB sliders
    for(int i=0;i<5;++i) {
        const int y=224+i*88;
        const bool rfoc=(row==i);
        draw_ttf(292,y+22,labels[i],22,rfoc?txt:mut,true);
        const RGB8 c=draft.c[i];
        draw_box(436,y+10,138,50,hex(0x0b1224),rfoc?t.c1:edge);
        fill_round_rect(444,y+17,36,36,10,rgb(c),255);
        stroke_round_rect(444,y+17,36,36,10,1,hex(0xffffff),80);
        char hexv[16]; std::snprintf(hexv,sizeof(hexv),"#%02X%02X%02X",c.r,c.g,c.b);
        draw_ttf(488,y+26,hexv,16,txt,true);

        const int sx=600, sw=480, sh=16;
        draw_ttf(sx-20,y+2,"R",14,hex(0xf87171u),true);
        draw_slider(sx,y+2,sw,sh,{0,c.g,c.b},{255,c.g,c.b},c.r,rfoc && channel==0,t.c1);
        char rv[8]; std::snprintf(rv,sizeof(rv),"%3u",(unsigned)c.r);
        draw_ttf(sx+sw+14,y+1,rv,15,rfoc && channel==0?txt:mut,true);

        draw_ttf(sx-20,y+26,"G",14,hex(0x4ade80u),true);
        draw_slider(sx,y+26,sw,sh,{c.r,0,c.b},{c.r,255,c.b},c.g,rfoc && channel==1,t.c1);
        char gv[8]; std::snprintf(gv,sizeof(gv),"%3u",(unsigned)c.g);
        draw_ttf(sx+sw+14,y+25,gv,15,rfoc && channel==1?txt:mut,true);

        draw_ttf(sx-20,y+50,"B",14,hex(0x60a5fau),true);
        draw_slider(sx,y+50,sw,sh,{c.r,c.g,0},{c.r,c.g,255},c.b,rfoc && channel==2,t.c1);
        char bv[8]; std::snprintf(bv,sizeof(bv),"%3u",(unsigned)c.b);
        draw_ttf(sx+sw+14,y+49,bv,15,rfoc && channel==2?txt:mut,true);
    }

    // Preview strip (including live cursor preview!)
    fill_round_rect(1200, 566, 424, 128, 16, rgb(draft.c[0]), 255);
    stroke_round_rect(1200, 566, 424, 128, 16, 2, rgb(draft.c[2]), 220);
    fill_round_rect(1224, 590, 200, 78, 12, rgb(draft.c[1]), 255);
    stroke_round_rect(1224, 590, 200, 78, 12, 1, rgb(draft.c[3]), 200);
    draw_ttf(1248, 616, "Vista previa", 20, txt, true);
    fill_grad_h(1444, 594, 156, 36, 18, rgb(draft.c[2]), rgb(draft.c[3]), 255);
    fill_round_rect(1444, 640, 156, 30, 15, hex(0x0b1224u), 230);
    stroke_round_rect(1444, 640, 156, 30, 15, 1, rgb(draft.c[4]), 220);
    fill_circle(1464, 655, 7, rgb(draft.c[4]), 255);
    draw_ttf(1480, 646, "Puntero", 15, txt, true);

    // Name input
    draw_ttf(292,690,"Nombre",22,txt,true);
    draw_box(436,678,684,50,hex(0x0b1224),row==5?t.c2:edge);
    draw_ttf(458,690,draft.name[0]?draft.name:"(sin nombre)",21,draft.name[0]?txt:mut,false);

    // Action buttons
    draw_box(292,764,220,54,hex(0x163a28),row==6?t.c1:hex(0x34d399)); draw_ttf(356,778,"Guardar",22,txt,true);
    draw_box(536,764,220,54,hex(0x1d2538),row==7?t.c1:edge); draw_ttf(600,778,"Cancelar",22,txt,true);
    const bool can_delete=slot>=0 && (book.used&(1<<(slot_index(book,slot))));
    if(can_delete) { draw_box(780,764,220,54,hex(0x45141c),row==8?t.c2:hex(0xf87171)); draw_ttf(846,778,"Eliminar",22,txt,true); }

    if(confirm_delete) {
        draw_box(292,838,860,80,hex(0x2a1010),hex(0xff8a8a));
        draw_ttf(320,852,"Se borrará este tema. Pulsa X para confirmar.",20,hex(0xffd6d6),false);
        draw_ttf(320,882,"Pulsa O para cancelar.",18,mut,false);
    } else {
        draw_ttf(292,856,"Pincha o arrastra con X en cualquier barra   ·   Paleta rápida   ·   L1/R1: canal   ·   O: cerrar",18,mut,false);
    }
    (void)tgt;
}

static void studio_click(int mx, int my, bool drag_only=false) noexcept {
    if(confirm_delete) {
        if(!drag_only) confirm_delete = false;
        return;
    }
    // Color row & RGB slider clicks / drags
    for(int i=0;i<5;++i) {
        const int y=224+i*88;
        if(!drag_only && mx >= 436 && mx <= 574 && my >= y+10 && my <= y+60) { row = i; return; }
        const int sx=600, sw=480;
        if(mx >= sx - 10 && mx <= sx + sw + 10) {
            int val = ((mx - sx) * 255) / sw;
            if(val < 0) val = 0; if(val > 255) val = 255;
            if(my >= y-2 && my <= y+20) { row = i; channel = 0; draft.c[i].r = static_cast<unsigned char>(val); return; }
            if(my >= y+22 && my <= y+44) { row = i; channel = 1; draft.c[i].g = static_cast<unsigned char>(val); return; }
            if(my >= y+46 && my <= y+70) { row = i; channel = 2; draft.c[i].b = static_cast<unsigned char>(val); return; }
        }
    }
    if(drag_only) return;
    // Quick palette clicks
    constexpr std::uint32_t palette[12] = {
        0x070B19u, 0x11192Bu, 0x38BDF8u, 0x6366F1u,
        0xA855F7u, 0xEC4899u, 0xEF4444u, 0xF97316u,
        0xEAB308u, 0x22C55Eu, 0x14B8A6u, 0xF8FAFCu
    };
    const int tgt = (row < 5) ? row : 2;
    for(int i=0;i<12;++i) {
        const int sx = 1200 + (i % 4) * 108;
        const int sy = 380 + (i / 4) * 56;
        if(mx >= sx && mx <= sx + 96 && my >= sy && my <= sy + 42) {
            RGB p = hex(palette[i]);
            draft.c[tgt] = {p.r, p.g, p.b};
            return;
        }
    }
    // Saved slots
    for(int i=0;i<8;++i) {
        const int x=1200+(i%4)*108, y=168+(i/4)*54;
        if(mx >= x && mx <= x+96 && my >= y && my <= y+42 && (book.used & (1<<i))) {
            int idx = 0;
            for(int k=0;k<i;++k) if(book.used & (1<<k)) ++idx;
            slot = idx;
            draft = book.slots[i];
            return;
        }
    }
    // Name input
    if(mx >= 436 && mx <= 1120 && my >= 678 && my <= 728) {
        row = 5; g_osk_mode = 4; g_osk_row = 1; g_osk_col = 0;
        std::snprintf(g_osk_buf, sizeof(g_osk_buf), "%s", draft.name);
        return;
    }
    // Buttons
    if(my >= 764 && my <= 818) {
        if(mx >= 292 && mx <= 512) { if(store(true)) open = false; return; }
        if(mx >= 536 && mx <= 756) { open = false; failed = false; return; }
        const bool can_delete = slot>=0 && (book.used&(1<<(slot_index(book,slot))));
        if(can_delete && mx >= 780 && mx <= 1000) { confirm_delete = true; return; }
    }
}

static void studio_input(std::uint32_t hit) noexcept {
    if(confirm_delete) {
        if(hit&kBtnCross) {
            int idx=slot_index(book,slot);
            if(idx>=0) {
                book.used &= ~(1<<idx);
                if(book.active==idx+1) book.active=0;
                save();
                begin();
            }
            confirm_delete=false;
        } else if(hit&(kBtnCircle|kBtnSquare|kBtnTriangle)) confirm_delete=false;
        return;
    }
    const int max_row = (slot>=0 && (book.used&(1<<(slot_index(book,slot))))) ? 8 : 7;
    if(hit&kBtnCircle) { open=false; failed=false; return; }
    if(hit&kBtnL1) { if(row<5) channel=(channel+2)%3; return; }
    if(hit&kBtnR1) { if(row<5) channel=(channel+1)%3; return; }
    if(hit&kBtnUp) { row=(row+max_row)%(max_row+1); return; }
    if(hit&kBtnDown) { row=(row+1)%(max_row+1); return; }
    if(row<5 && (hit&(kBtnLeft|kBtnRight))) {
        unsigned char *v = (&draft.c[row].r)+channel;
        int delta = (hit&kBtnRight)?8:-8;
        int nv = (int)*v + delta;
        if(nv<0) nv=0; if(nv>255) nv=255;
        *v=(unsigned char)nv;
        return;
    }
    if(hit&kBtnCross) {
        if(row<5) { channel=(channel+1)%3; return; }
        if(row==5) { g_osk_mode=4; g_osk_row=1; g_osk_col=0; std::snprintf(g_osk_buf,sizeof(g_osk_buf),"%s",draft.name); return; }
        if(row==6) { if(store(true)) open=false; return; }
        if(row==7) { open=false; failed=false; return; }
        if(row==8) confirm_delete=true;
    }
}
}
