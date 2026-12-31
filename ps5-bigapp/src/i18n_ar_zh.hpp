#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace plnk_i18n {

struct ArForm {
    int base;
    int iso;
    int fin;
    int ini;
    int med;
};

/* Standard Arabic contextual presentation forms (Unicode U+FE80..U+FEFC) */
static constexpr ArForm kArForms[] = {
    {0x0621, 0xFE80, 0xFE80, 0,      0     }, /* HAMZA */
    {0x0622, 0xFE81, 0xFE82, 0,      0     }, /* ALEF MADDA */
    {0x0623, 0xFE83, 0xFE84, 0,      0     }, /* ALEF HAMZA ABOVE */
    {0x0624, 0xFE85, 0xFE86, 0,      0     }, /* WAW HAMZA */
    {0x0625, 0xFE87, 0xFE88, 0,      0     }, /* ALEF HAMZA BELOW */
    {0x0626, 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C}, /* YEH HAMZA */
    {0x0627, 0xFE8D, 0xFE8E, 0,      0     }, /* ALEF */
    {0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92}, /* BEH */
    {0x0629, 0xFE93, 0xFE94, 0,      0     }, /* TEH MARBUTA */
    {0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98}, /* TEH */
    {0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C}, /* THEH */
    {0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0}, /* JEEM */
    {0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4}, /* HAH */
    {0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8}, /* KHAH */
    {0x062F, 0xFEA9, 0xFEAA, 0,      0     }, /* DAL */
    {0x0630, 0xFEAB, 0xFEAC, 0,      0     }, /* THAL */
    {0x0631, 0xFEAD, 0xFEAE, 0,      0     }, /* REH */
    {0x0632, 0xFEAF, 0xFEB0, 0,      0     }, /* ZAIN */
    {0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4}, /* SEEN */
    {0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8}, /* SHEEN */
    {0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC}, /* SAD */
    {0x0636, 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0}, /* DAD */
    {0x0637, 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4}, /* TAH */
    {0x0638, 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8}, /* ZAH */
    {0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC}, /* AIN */
    {0x063A, 0xFECD, 0xFECE, 0xFECF, 0xFED0}, /* GHAIN */
    {0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4}, /* FEH */
    {0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8}, /* QAF */
    {0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC}, /* KAF */
    {0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0}, /* LAM */
    {0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4}, /* MEEM */
    {0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8}, /* NOON */
    {0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC}, /* HEH */
    {0x0648, 0xFEED, 0xFEEE, 0,      0     }, /* WAW */
    {0x0649, 0xFEEF, 0xFEF0, 0,      0     }, /* ALEF MAKSURA */
    {0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4}, /* YEH */
};

static inline const ArForm *find_ar_form(int cp) noexcept {
    for (const auto &f : kArForms) {
        if (f.base == cp) return &f;
    }
    return nullptr;
}

static inline bool is_ar_char(int cp) noexcept {
    return (cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0xFB50 && cp <= 0xFEFF);
}

static inline bool has_arabic_utf8(const char *s) noexcept {
    if (!s) return false;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
    while (*p) {
        if (p[0] >= 0xD8 && p[0] <= 0xDB && p[1]) return true; /* U+0600..U+06FF */
        if (p[0] == 0xEF && p[1] && p[2]) {
            int cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            if (cp >= 0xFB50 && cp <= 0xFEFF) return true;
        }
        ++p;
    }
    return false;
}

static inline int decode_utf8_cp(const char *&p) noexcept {
    auto c = static_cast<unsigned char>(*p);
    if (!c) return 0;
    if (c < 0x80) { ++p; return c; }
    if ((c & 0xE0) == 0xC0 && p[1]) {
        int cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(p[1]) & 0x3F);
        p += 2; return cp;
    }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
        int cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(p[1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(p[2]) & 0x3F);
        p += 3; return cp;
    }
    if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { p += 4; return '?'; }
    ++p; return '?';
}

static inline std::size_t encode_utf8_cp(int cp, char *dst, std::size_t rem) noexcept {
    if (cp < 0x80) {
        if (rem < 1) return 0;
        dst[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800) {
        if (rem < 2) return 0;
        dst[0] = static_cast<char>(0xC0 | (cp >> 6));
        dst[1] = static_cast<char>(0x80 | (cp & 0x3F));
        return 2;
    }
    if (rem < 3) return 0;
    dst[0] = static_cast<char>(0xE0 | (cp >> 12));
    dst[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    dst[2] = static_cast<char>(0x80 | (cp & 0x3F));
    return 3;
}

static inline bool is_ltr_token_char(int cp) noexcept {
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') || cp == ':' || cp == '.' ||
           cp == '/' || cp == '_' || cp == '-' || cp == '%' || cp == '+';
}

/* Shapes Arabic contextual letters + Lam-Alef ligatures and reorders RTL visually while preserving LTR runs */
static inline const char *shape_arabic_rtl(const char *utf8) noexcept {
    if (!has_arabic_utf8(utf8)) return utf8;
    static char s_buf[8][512];
    static int s_idx = 0;
    char *out = s_buf[s_idx];
    s_idx = (s_idx + 1) & 7;

    int raw[256];
    int n = 0;
    const char *p = utf8;
    while (*p && n < 255) {
        int cp = decode_utf8_cp(p);
        if (!cp) break;
        raw[n++] = cp;
    }

    int shaped[256];
    int sn = 0;
    for (int i = 0; i < n && sn < 255; ++i) {
        int cp = raw[i];
        const ArForm *cur = find_ar_form(cp);
        if (!cur) {
            /* Mirror parentheses in RTL context */
            if (cp == '(') cp = ')';
            else if (cp == ')') cp = '(';
            shaped[sn++] = cp;
            continue;
        }
        bool prev_conn = false;
        if (i > 0) {
            const ArForm *pf = find_ar_form(raw[i - 1]);
            if (pf && pf->ini != 0) prev_conn = true;
        }
        /* Lam + Alef ligatures */
        if (cp == 0x0644 && i + 1 < n) {
            int nxt = raw[i + 1];
            int lig_iso = 0, lig_fin = 0;
            if (nxt == 0x0622) { lig_iso = 0xFEF5; lig_fin = 0xFEF6; }
            else if (nxt == 0x0623) { lig_iso = 0xFEF7; lig_fin = 0xFEF8; }
            else if (nxt == 0x0625) { lig_iso = 0xFEF9; lig_fin = 0xFEFA; }
            else if (nxt == 0x0627) { lig_iso = 0xFEFB; lig_fin = 0xFEFC; }
            if (lig_iso) {
                shaped[sn++] = prev_conn ? lig_fin : lig_iso;
                ++i;
                continue;
            }
        }
        bool next_conn = false;
        if (i + 1 < n) {
            const ArForm *nf = find_ar_form(raw[i + 1]);
            if (nf && nf->fin != 0 && cur->ini != 0) next_conn = true;
        }
        int glyph = cur->iso;
        if (prev_conn && next_conn && cur->med) glyph = cur->med;
        else if (prev_conn && cur->fin) glyph = cur->fin;
        else if (next_conn && cur->ini) glyph = cur->ini;
        shaped[sn++] = glyph;
    }

    /* Visual RTL reversal of whole sequence, then re-reverse contiguous LTR runs (numbers, PS5, :8095, etc.) */
    int vis[256];
    for (int i = 0; i < sn; ++i) vis[i] = shaped[sn - 1 - i];
    int i = 0;
    while (i < sn) {
        if (is_ltr_token_char(vis[i])) {
            int j = i;
            while (j < sn && is_ltr_token_char(vis[j])) ++j;
            /* Only flip back if run has at least one alphanumeric */
            bool has_alnum = false;
            for (int k = i; k < j; ++k) {
                int c = vis[k];
                if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                    has_alnum = true; break;
                }
            }
            if (has_alnum && j - i > 1) {
                for (int a = i, b = j - 1; a < b; ++a, --b) {
                    int tmp = vis[a]; vis[a] = vis[b]; vis[b] = tmp;
                }
            }
            i = j;
        } else {
            ++i;
        }
    }

    std::size_t pos = 0;
    for (int k = 0; k < sn && pos + 4 < 512; ++k) {
        pos += encode_utf8_cp(vis[k], out + pos, 511 - pos);
    }
    out[pos] = '\0';
    return out;
}

struct TrArZhRow {
    const char *es;
    const char *ar;
    const char *zh;
};

static const TrArZhRow kTrArZh[] = {
    {"Centro social", "المركز الاجتماعي", "社交中心"},
    {"Grupos de voz", "مجموعات الصوت", "语音频道"},
    {"Mis grupos", "مجموعاتي", "我的群组"},
    {"Amigos", "الأصدقاء", "好友"},
    {"Mensajes", "الرسائل", "消息"},
    {"Sala de voz", "غرفة الصوت", "语音房间"},
    {"Preferencias", "الإعدادات", "设置"},
    {"Micrófono", "الميكروفون", "麦克风"},
    {"Audio", "الصوت", "音频"},
    {"Sin llamada", "لا توجد مكالمة", "未在通话中"},
    {"En llamada", "في مكالمة", "通话中"},
    {"Audio entrante", "الصوت الوارد", "接收音频"},
    {"Actualizar", "تحديث", "刷新"},
    {"Actualizando...", "جاري التحديث...", "刷新中..."},
    {"Ver todos", "عرض الكل", "显示全部"},
    {"Visibles", "المرئية", "可见"},
    {"+ Crear grupo", "+ إنشاء مجموعة", "+ 创建群组"},
    {"En línea", "متصل", "在线"},
    {"Desconectado", "غير متصل", "离线"},
    {"+ Añadir", "+ إضافة", "+ 添加"},
    {"Chat", "الدردشة", "聊天"},
    {"Invitar", "دعوة", "邀请"},
    {"Ocultar", "إخفاء", "隐藏"},
    {"Iniciar", "بدء", "开始"},
    {"Unirse", "انضمام", "加入"},
    {"En curso", "جاري الآن", "进行中"},
    {"Conectando...", "جاري الاتصال...", "连接中..."},
    {"En el grupo", "في المجموعة", "在群组中"},
    {"Buscar llamada", "بحث عن مكالمة", "查找通话"},
    {"Escribe un mensaje...", "اكتب رسالة...", "输入消息..."},
    {"Sin mensajes disponibles", "لا توجد رسائل", "暂无消息"},
    {"Selecciona un chat", "اختر محادثة", "选择一个聊天"},
    {"Chat de voz", "دردشة صوتية", "语音聊天"},
    {"Chat de voz  ·  En grupo", "دردشة صوتية · في المجموعة", "语音聊天 · 群组中"},
    {"Salir", "خروج", "退出"},
    {"Salir del grupo", "مغادرة المجموعة", "离开派对"},
    {"Saliste del grupo", "غادرت المجموعة", "已离开派对"},
    {"Saliendo del grupo...", "جاري المغادرة...", "正在离开..."},
    {"Siguiente", "التالي", "下一个"},
    {"Nadie comparte pantalla", "لا أحد يشارك الشاشة", "无人共享屏幕"},
    {"Ver pantalla", "عرض الشاشة", "查看屏幕"},
    {"Modo de audio", "وضع الصوت", "音频模式"},
    {"Salida de voz", "مخرج الصوت", "语音输出"},
    {"Puente PSN", "جسر PSN", "PSN 桥接"},
    {"En espera", "في الانتظار", "待机"},
    {"Eco local", "صدى محلي", "本地回声"},
    {"Voz del grupo", "صوت المجموعة", "派对语音"},
    {"Mando / Cascos", "يد التحكم / سماعة", "手柄 / 耳机"},
    {"Altavoces TV", "سماعات التلفاز", "电视扬声器"},
    {"Activo", "نشط", "已启用"},
    {"Silenciado", "مكتوم", "已静音"},
    {"Activar", "تفعيل", "启用"},
    {"Activar micro", "تشغيل الميكروفون", "开启麦克风"},
    {"Desconectar", "قطع الاتصال", "断开连接"},
    {"Reconectar", "إعادة الاتصال", "重新连接"},
    {"Buscar grupo", "بحث عن مجموعة", "查找派对"},
    {"Audio entrante decodificado", "الصوت الوارد المفكوك", "已解码接收音频"},
    {"Entrada del micrófono", "مدخل الميكروفون", "麦克风输入"},
    {"Participantes", "المشاركون", "成员"},
    {"Silenciar micro", "كتم الميكروفون", "静音麦克风"},
    {"Silenciar grupo", "كتم المجموعة", "静音派对"},
    {"Silenciar", "كتم", "静音"},
    {"Hablando", "يتحدث", "正在说话"},
    {"En voz", "في الصوت", "语音中"},
    {"En sala", "في الغرفة", "在房间中"},
    {"Tú", "أنت", "你"},
    {"Esperando pista de audio...", "بانتظار مسار الصوت...", "等待音频轨道..."},
    {"Aún no estás en ninguna llamada", "لست في أي مكالمة بعد", "当前未加入任何通话"},
    {"Entra en un grupo desde Social o Chats para ver y controlar a los participantes aquí.", "انضم لمجموعة من الاجتماعي أو الدردشة للتحكم هنا.", "从社交或聊天加入派对即可在此管理成员。"},
    {"Aviso: al salir de la app sin pulsar «Salir del grupo», seguirás dentro de la llamada.", "تنبيه: عند إغلاق التطبيق دون مغادرة المجموعة ستبقى في المكالمة.", "提示：未点击“离开派对”直接退出应用时，通话仍会在后台保持连接。"},
    {"Tema de color", "لون المظهر", "主题配色"},
    {"Mis temas", "مظاهري", "我的主题"},
    {"Idioma de las pestañas", "لغة الواجهة", "界面语言"},
    {"Notificaciones", "الإشعارات", "通知"},
    {"Avisos: Activados", "التنبيهات: مفعلة", "提示：已开启"},
    {"Avisos: Desactivados", "التنبيهات: معطلة", "提示：已关闭"},
    {"Sonido aviso: Sí", "صوت التنبيه: نعم", "提示音：开"},
    {"Sonido aviso: No", "صوت التنبيه: لا", "提示音：关"},
    {"Sonidos y micrófono", "الأصوات والميكروفون", "音效与麦克风"},
    {"Sonido: Activado", "الصوت: مفعل", "音效：开"},
    {"Sonido: Desactivado", "الصوت: معطل", "音效：关"},
    {"Sonido: Silenciado", "الصوت: مكتوم", "音效：静音"},
    {"Probar sonido", "اختبار الصوت", "测试音效"},
    {"Música: Activada", "الموسيقى: مفعلة", "音乐：开"},
    {"Música: Desactivada", "الموسيقى: معطلة", "音乐：关"},
    {"Música: Silenciada", "الموسيقى: مكتومة", "音乐：静音"},
    {"Probar micro", "اختبار الميكروفون", "测试麦克风"},
    {"Cuenta PSN", "حساب PSN", "PSN 账号"},
    {"Servicio en segundo plano activo", "الخدمة في الخلفية نشطة", "后台服务运行中"},
    {"Puedes abrir juegos sin cortar la voz · Panel web en :8095", "يمكنك فتح الألعاب مع استمرار الصوت · لوحة الويب :8095", "可切出玩游戏不中断语音 · 网页控制面板 :8095"},
    {"Revalidar sesión", "تحديث الجلسة", "刷新会话"},
    {"Introducir código", "إدخال الرمز NPSSO", "输入 NPSSO"},
    {"Borrar código", "حذف الرمز", "删除令牌"},
    {"Pestañas", "التبويبات", "标签页"},
    {"Cursor", "المؤشر", "光标"},
    {"Desplazar", "تمرير", "滚动"},
    {"Elegir", "اختيار", "选择"},
    {"Volver", "رجوع", "返回"},
    {"Escribir", "كتابة", "输入"},
    {"Listo", "جاهز", "就绪"},
    {"Derecha · Adjunto   R3 · Llamada", "يمين · مرفق   R3 · مكالمة", "右 · 附件   R3 · 通话"},
    {"Arriba · Ver pantalla", "أعلى · عرض الشاشة", "上 · 查看屏幕"},
    {"Ajuste rápido de voz", "ضبط سريع للصوت", "语音快捷设置"},
    {"Probar FX (Eco)", "اختبار التأثير", "试听变声"},
    {"Probando FX: SÍ", "الاختبار: مفعل", "试听中：开"},
    {"L2 / R2   Página de sonidos", "L2 / R2  صفحة الأصوات", "L2 / R2  音效翻页"},
    {"Parar prueba", "إيقاف الاختبار", "停止试听"},
    {"RNNoise no disponible", "RNNoise غير متاح", "RNNoise 不可用"},
    {"Puerta de ruido", "بوابة الضوضاء", "噪声门"},
    {"Escuchar mi voz", "سماع صوتي", "监听自己声音"},
    {"Dejar de escucharme", "إيقاف سماع صوتي", "停止监听"},
    {"No se pudo ajustar la puerta", "تعذر ضبط بوابة الضوضاء", "无法调整噪声门"},
    {"No se pudo cambiar la escucha", "تعذر تغيير الاستماع", "无法切换监听"},
    {"Mis perfiles", "ملفاتي", "我的预设"},
    {"Efectos", "التأثيرات", "变声效果"},
    {"Restablecer", "إعادة ضبط", "重置"},
    {"Sonidos", "الأصوات", "音效板"},
    {"Sin mando", "لا توجد يد تحكم", "未连接手柄"},
    {"Perfil guardado en Mis perfiles", "تم الحفظ في ملفاتي", "预设已保存至我的预设"},
    {"Guardado. Actualiza Mis perfiles", "تم الحفظ. حدث ملفاتي", "已保存，请刷新我的预设"},
    {"Elige otro nombre para el perfil", "اختر اسما آخر للملف", "请更换预设名称"},
    {"No se pudo guardar el perfil (máximo 16)", "تعذر الحفظ (الحد 16)", "无法保存预设（最多 16 个）"},
    {"No se pudieron actualizar los perfiles", "تعذر تحديث الملفات", "无法刷新预设"},
    {"No se pudo aplicar el perfil", "تعذر تطبيق الملف", "无法应用预设"},
    {"Nombre no válido", "اسم غير صالح", "名称无效"},
    {"Ajusta tu voz y pulsa Guardar perfil para añadirlo aquí.", "اضبط صوتك واضغط حفظ لإضافته هنا.", "调整声音后点击“保存预设”即可添加到此处。"},
    {"R · Desplazar    L1/R1 · Página", "R · تمرير   L1/R1 · صفحة", "R · 滚动   L1/R1 · 翻页"},
    {"R   ·   Desplazar lista", "R · تمرير القائمة", "R · 滚动列表"},
    {"Guardar perfil", "حفظ الملف", "保存预设"},
    {"Reset Normal", "إعادة للطبيعي", "恢复原声"},
    {"Panel de Sonidos", "لوحة الأصوات", "音效面板"},
    {"Oír yo: SÍ", "سماع محلي: نعم", "本地监听：开"},
    {"Oír yo: NO", "سماع محلي: لا", "本地监听：关"},
    {"Parar", "إيقاف", "停止"},
    {"Clip de vídeo", "مقطع فيديو", "视频剪辑"},
    {"Cargando videoclip...", "جاري تحميل الفيديو...", "正在加载视频..."},
    {"Cargando videoclip…", "جاري تحميل الفيديو...", "正在加载视频..."},
    {"Cargando foto...", "جاري تحميل الصورة...", "正在加载图片..."},
    {"Cargando foto…", "جاري تحميل الصورة...", "正在加载图片..."},
    {"Cargando miniatura...", "جاري تحميل المصغرة...", "正在加载缩略图..."},
    {"Enlace de YouTube", "رابط YouTube", "YouTube 链接"},
    {"▶   Pulsa X para reproducir vídeo", "اضغط X لتشغيل الفيديو", "按 X 播放视频"},
    {"Pausa", "إيقاف مؤقت", "暂停"},
    {"Reanudar", "استئناف", "继续"},
    {"Salir (O)", "خروج (O)", "退出 (O)"},
    {"Llamada / Social", "مكالمة / اجتماعي", "通话 / 社交"},
    {"Mensaje nuevo", "رسالة جديدة", "新消息"},
    {"Nuevo mensaje", "رسالة جديدة", "新消息"},
    {"Conectado", "متصل", "已连接"},
    {"Enviar mensaje", "إرسال رسالة", "发送消息"},
    {"Añadir amigo (onlineId)", "إضافة صديق (onlineId)", "添加好友 (onlineId)"},
    {"Nombre del tema", "اسم المظهر", "主题名称"},
    {"Nombre del perfil FX", "اسم ملف الصوت", "变声预设名称"},
    {"Introducir NPSSO de PlayStation", "أدخل رمز NPSSO", "输入 PlayStation NPSSO"},
    {"Espacio", "مسافة", "空格"},
    {"Borrar", "حذف", "删除"},
    {"Enviar (X)", "إرسال (X)", "发送 (X)"},
    {"Cancelar (O)", "إلغاء (O)", "取消 (O)"},
    {"Cancelar  (O)", "إلغاء (O)", "取消 (O)"},
    {"Demonio", "شيطان", "恶魔"},
    {"Ardilla", "سنجاب", "花栗鼠"},
    {"Walkie-Talkie", "لاسلكي", "对讲机"},
    {"Cueva", "كهف", "洞穴"},
    {"Narrador", "مذيع", "播音员"},
    {"Iglesia", "كنيسة", "教堂"},
    {"Personalizado", "مخصص", "自定义"},
    {"Patito", "بطة", "小黄鸭"},
    {"Pedo", "ضرطة", "放屁"},
    {"Censura", "تصفير", "消音哔声"},
    {"Grillos", "صراصير", "蟋蟀"},
    {"Timbre", "جرس الباب", "门铃"},
    {"Aplausos", "تصفيق", "掌声"},
    {"Perfil guardado", "تم حفظ الملف", "预设已保存"},
    {"Actualizaciones", "التحديثات", "检查更新"},
    {"Buscar actualizaciones", "بحث عن تحديثات", "检查更新"},
    {"Comprobando...", "جاري الفحص...", "检查中..."},
    {"Sin conexión con GitHub", "لا يوجد اتصال بـ GitHub", "无法连接 GitHub"},
    {"Nueva versión", "إصدار جديد", "新版本"},
    {"Nueva actualización", "تحديث جديد", "有新更新"},
    {"Hay una nueva actualización", "يوجد تحديث جديد", "发现新版本更新"},
    {"Actualización", "التحديث", "更新"},
    {"Actualización disponible", "تحديث متاح", "发现可用更新"},
    {"Instalar actualización", "تثبيت التحديث", "安装更新"},
    {"Más tarde", "لاحقا", "稍后"},
    {"Descargando y verificando actualización...", "جاري التنزيل والتحقق...", "正在下载并校验更新..."},
    {"Descarga verificada. Cerrando PartyLink para instalar...", "تم التحقق. جاري الإغلاق للتثبيت...", "校验通过，正在准备安装..."},
    {"Espera la notificación de PS5 antes de volver a abrir la app.", "انتظر إشعار PS5 قبل إعادة فتح التطبيق.", "请等待 PS5 通知后再重新打开应用。"},
    {"Novedades de esta versión:", "الجديد في هذا الإصدار:", "本版本更新内容："},
    {"Sin notas de esta versión.", "لا توجد ملاحظات لهذا الإصدار.", "暂无更新说明。"},
    {"No hay actualización verificable.", "لا يوجد تحديث قابل للتحقق.", "无可用校验更新。"},
    {"Sin paquete OTA verificado.", "لا توجد حزمة OTA موثقة.", "无已校验的 OTA 安装包。"},
    {"Error al descargar o verificar eboot.bin.", "خطأ في تنزيل أو تحقق eboot.bin.", "下载或校验 eboot.bin 失败。"},
    {"Error al descargar o verificar partylink.elf.", "خطأ في تنزيل أو تحقق partylink.elf.", "下载或校验 partylink.elf 失败。"},
    {"No se pudo preparar eboot.bin.", "تعذر تجهيز eboot.bin.", "无法准备 eboot.bin。"},
    {"No se pudo preparar partylink.elf.", "تعذر تجهيز partylink.elf.", "无法准备 partylink.elf。"},
    {"No se pudo respaldar eboot.bin.", "تعذر نسخ eboot.bin احتياطيا.", "无法备份 eboot.bin。"},
    {"No se pudo respaldar partylink.elf.", "تعذر نسخ partylink.elf احتياطيا.", "无法备份 partylink.elf。"},
    {"No se pudo reemplazar eboot.bin.", "تعذر استبدال eboot.bin.", "无法替换 eboot.bin。"},
    {"No se pudo reemplazar partylink.elf.", "تعذر استبدال partylink.elf.", "无法替换 partylink.elf。"},
    {"No se pudo iniciar la descarga.", "تعذر بدء التنزيل.", "无法开始下载。"},
    {"No se pudo iniciar la instalación.", "تعذر بدء التثبيت.", "无法开始安装。"},
    {"Sin memoria para aplicar.", "لا توجد ذاكرة كافية.", "内存不足，无法应用更新。"},
    {"Faltan archivos para instalar la actualización.", "ملفات التحديث ناقصة.", "缺少更新安装文件。"},
    {"Ruta de respaldo demasiado larga.", "مسار النسخ الاحتياطي طويل جدا.", "备份路径过长。"},
    {"Rutas de actualización inválidas.", "مسارات التحديث غير صالحة.", "更新路径无效。"},
    {"Error al instalar la actualización.", "فشل تثبيت التحديث.", "安装更新失败。"},
    {"Error de actualización.", "خطأ في التحديث.", "更新错误。"},
    {"No se pudo conectar con el servicio", "تعذر الاتصال بالخدمة", "无法连接到服务"},
    {"Actualización instalada. Vuelve a abrir PartyLink.", "تم تثبيت التحديث. أعد فتح PartyLink.", "更新已安装，请重新打开 PartyLink。"},
    {"Actualización verificada. Lista para instalar.", "تم التحقق من التحديث. جاهز للتثبيت.", "更新校验通过，准备安装。"},
    {"Actualización verificada. Cerrando PartyLink para instalar...", "تم التحقق. جاري الإغلاق للتثبيت...", "校验通过，正在关闭以安装..."},
    {"Instalando actualización...", "جاري تثبيت التحديث...", "正在安装更新..."},
    {"Invitación enviada", "تم إرسال الدعوة", "邀请已发送"},
    {"Iniciando grupo e invitando...", "جاري بدء المجموعة والدعوة...", "正在创建派对并邀请..."},
    {"Grupo iniciado e invitación enviada", "تم بدء المجموعة وإرسال الدعوة", "派对已创建并发送邀请"},
    {"Error al invitar", "فشل إرسال الدعوة", "邀请失败"},
    {"Actualización lista · Cierra PartyLink con el botón PS", "التحديث جاهز · أغلق التطبيق بزر PS", "更新已就绪 · 请按 PS 键关闭应用"},
    {"Pulsa PS → Opciones → Cerrar app y espera el aviso de PS5.", "اضغط PS ثم خيارات ثم إغلاق وانتظر إشعار PS5.", "按 PS 键 -> 选项 -> 关闭应用，等待 PS5 提示。"},
    {"error de actualización", "خطأ في التحديث", "更新错误"},
    {"espera", "انتظر", "请稍候"},
    {"espera un momento", "يرجى الانتظار", "请稍等片刻"},
    {"Sin sesión", "غير مسجل", "未登录"},
    {"Cerrar sesión", "تسجيل الخروج", "退出登录"},
    {"Sin audio", "بدون صوت", "无音频"},
    {"Micro off", "الميكروفون مغلق", "麦克风关"},
    {"Sin servicio", "لا توجد خدمة", "无服务"},
    {"Aviso", "تنبيه", "提示"},
    {"Mensaje PSN", "رسالة PSN", "PSN 消息"},
    {"Mensajes PSN", "رسائل PSN", "PSN 消息"},
    {"Abrir chat", "فتح الدردشة", "打开聊天"},
    {"Trofeos PSN", "جوائز PSN", "PSN 奖杯"},
    {"Grupo PSN", "مجموعة PSN", "PSN 群组"},
    {"Integrado en PS5", "مدمج في PS5", "已集成至 PS5"},
    {"Vincula tu cuenta una vez para iniciar automáticamente", "اربط حسابك مرة واحدة للدخول تلقائيا", "绑定账号一次即可自动登录"},
    {"Iniciando PartyLink", "جاري تشغيل PartyLink", "正在启动 PartyLink"},
    {"Conectando al servicio de la consola. Se reintentará automáticamente.", "جاري الاتصال بخدمة الجهاز تلقائيا.", "正在连接主机服务，将自动重试。"},
    {"Comprueba que PartyLink está activo. Volveremos a intentar la conexión automáticamente.", "تأكد من تشغيل PartyLink. جاري إعادة المحاولة.", "请确认 PartyLink 正在运行，将自动重试。"},
    {"Recuperando tu sesión de PSN…", "جاري استعادة جلسة PSN...", "正在恢复 PSN 会话..."},
    {"Vincula tu cuenta para ver tus grupos.", "اربط حسابك لعرض مجموعاتك.", "绑定账号以查看你的派对。"},
    {"No se han detectado llamadas. Puedes buscarlas desde Chats.", "لم يتم العثور على مكالمات. ابحث في الدردشة.", "未检测到通话，可在聊天中查找。"},
    {"No hay grupos visibles. Prueba a ver todos o crea uno.", "لا توجد مجموعات مرئية. اعرض الكل أو أنشئ مجموعة.", "暂无可见群组，可显示全部或创建新群组。"},
    {"Vincula tu cuenta", "اربط حسابك", "绑定账号"},
    {"1. Escanea el QR con la cámara del móvil.", "1. امسح رمز QR بكاميرا الهاتف.", "1. 用手机相机扫描二维码。"},
    {"3. Pégalo y pulsa Vincular PS5 desde el móvil.", "3. الصقه واضغط ربط PS5 من الهاتف.", "3. 粘贴并在手机上点击绑定 PS5。"},
    {"3. Introdúcelo en Ajustes de PartyLink.", "3. أدخله في إعدادات PartyLink.", "3. 在 PartyLink 设置中输入。"},
    {"Conecta el móvil y la PS5 a la misma red.", "صل الهاتف و PS5 بنفس الشبكة.", "请将手机和 PS5 连接至同一网络。"},
    {"El panel móvil no está disponible", "لوحة الهاتف غير متاحة", "手机面板不可用"},
    {"Preparando el panel móvil…", "جاري تجهيز لوحة الهاتف...", "正在准备手机面板..."},
    {"También puedes vincular desde Ajustes.", "يمكنك الربط أيضا من الإعدادات.", "也可以在设置中绑定。"},
    {"No hay amigos conectados", "لا يوجد أصدقاء متصلون", "暂无在线好友"},
    {"No hay amigos visibles", "لا يوجد أصدقاء مرئيون", "暂无可见好友"},
    {"Error de carga. Vuelve a seleccionar el chat.", "خطأ في التحميل. أعد اختيار الدردشة.", "加载失败，请重新选择聊天。"},
    {"Círculo para cancelar", "زر O للإلغاء", "按 O 取消"},
    {"Círculo para volver", "زر O للرجوع", "按 O 返回"},
    {"Sube tus propios .WAV desde el móvil (:8095)", "ارفع ملفات WAV من هاتفك (:8095)", "通过手机上传自定义 .WAV (:8095)"},
    {"Señal", "إشارة", "有信号"},
    {"Sin señal", "لا توجد إشارة", "无信号"},
    {"Vincular desde el móvil", "الربط من الهاتف", "从手机绑定"},
    {"Guía en el móvil", "دليل الهاتف", "手机指南"},
    {"Panel de cuenta desde un dispositivo de tu red local", "لوحة الحساب من أي جهاز على شبكتك", "通过局域网设备打开账号面板"},
    {"Mantén en privado el código de acceso a tu cuenta.", "حافظ على سرية رمز الدخول لحسابك.", "请妥善保管你的账号令牌，切勿泄露。"},
    {"L1  /  R1     Pestañas           L     Cursor           R     Desplazar", "L1/R1 التبويبات   L المؤشر   R تمرير", "L1/R1 切换标签   L 光标   R 滚动"},
    {"R3   ·   Buscar llamada o unirse", "R3 · بحث عن مكالمة أو انضمام", "R3 · 查找或加入通话"},
    {"Triángulo   ·   Favorito", "مثلث · مفضلة", "三角 · 收藏"},
    {"Perfil de trofeos privado u oculto en PSN", "ملف الجوائز خاص أو مخفي على PSN", "PSN 奖杯资料已设为私密或隐藏"},
    {"Cargando información del perfil...", "جاري تحميل معلومات الملف...", "正在加载个人资料..."},
    {"Esta acción se aplicará directamente en tu cuenta PSN.", "سيتم تطبيق هذا الإجراء مباشرة على حساب PSN.", "此操作将直接应用于你的 PSN 账号。"},
    {"Sí, eliminar (X)", "نعم، حذف (X)", "是，移除 (X)"},
    {"Sí, bloquear (X)", "نعم، حظر (X)", "是，屏蔽 (X)"},
    {"Añadir favorito", "إضافة للمفضلة", "添加收藏"},
    {"Cerrar (O)", "إغلاق (O)", "关闭 (O)"},
    {"Usa el cursor o la cruceta para elegir una opción · O para cerrar", "استخدم المؤشر أو الأسهم للاختيار · O للإغلاق", "使用光标或方向键选择 · 按 O 关闭"},
    {"¿Cerrar sesión en PartyLink?", "تسجيل الخروج من PartyLink؟", "退出 PartyLink 登录？"},
    {"¿Borrar el código NPSSO?", "حذف رمز NPSSO؟", "删除 NPSSO 令牌？"},
    {"Tendrás que vincular tu cuenta otra vez.", "ستحتاج لربط حسابك مجددا.", "你需要重新绑定账号。"},
    {"La sesión actual puede seguir activa.", "قد تبقى الجلسة الحالية نشطة.", "当前会话可能仍保持有效。"},
    {"Cerrar sesión (X)", "تسجيل الخروج (X)", "退出登录 (X)"},
    {"Borrar (X)", "حذف (X)", "删除 (X)"},
    {"¿Iniciar grupo de voz?", "بدء مجموعة صوتية؟", "开始语音派对？"},
    {"L1/R1 Cursor · L2 Símb · R2 Mayús", "L1/R1 مؤشر · L2 رموز · R2 أحرف", "L1/R1 光标 · L2 符号 · R2 大写"},
    {"L1/R1 Cursor  ·  L2 Símb  ·  R2 Mayús", "L1/R1 مؤشر · L2 رموز · R2 أحرف", "L1/R1 光标 · L2 符号 · R2 大写"},
    {"Elige un sticker (X) · O Cerrar", "اختر ملصقا (X) · O إغلاق", "选择贴纸 (X) · O 关闭"},
    {"L1 / R1 Cambiar pack", "L1/R1 تبديل الحزمة", "L1/R1 切换贴纸包"},
    {"No se pudieron consultar las llamadas disponibles", "تعذر فحص المكالمات المتاحة", "无法查询可用通话"},
    {"Sesión PSN caducada (401)", "انتهت جلسة PSN (401)", "PSN 会话已过期 (401)"},
    {"PSN denegó el acceso (403)", "رفض PSN الوصول (403)", "PSN 拒绝访问 (403)"},
    {"PSN devolvió un formato desconocido (415)", "أعاد PSN تنسيقا غير معروف (415)", "PSN 返回未知格式 (415)"},
    {"PSN pidió esperar (429)", "طلب PSN الانتظار (429)", "PSN 请求频繁，请稍候 (429)"},
    {"PSN no devolvió el adjunto (502)", "لم يعد PSN المرفق (502)", "PSN 未返回附件 (502)"},
    {"No se pudo descargar el adjunto", "تعذر تنزيل المرفق", "无法下载附件"},
    {"Espera a que se cargue la foto", "انتظر تحميل الصورة", "请等待图片加载完成"},
    {"No se pudo ampliar la foto", "تعذر تكبير الصورة", "无法放大图片"},
    {"No hay más fotos cargadas", "لا توجد صور أخرى", "没有更多已加载的图片"},
    {"Grupo visible", "تم إظهار المجموعة", "已显示群组"},
    {"Grupo ocultado", "تم إخفاء المجموعة", "已隐藏群组"},
    {"Favorito actualizado", "تم تحديث المفضلة", "收藏已更新"},
    {"Amigo eliminado", "تم حذف الصديق", "已移除好友"},
    {"No se pudo eliminar al amigo", "تعذر حذف الصديق", "无法移除好友"},
    {"Usuario bloqueado en PSN", "تم حظر المستخدم على PSN", "已在 PSN 屏蔽该用户"},
    {"No se pudo bloquear al usuario", "تعذر حظر المستخدم", "无法屏蔽该用户"},
    {"Chat abierto", "تم فتح الدردشة", "聊天已打开"},
    {"No se pudo abrir el chat", "تعذر فتح الدردشة", "无法打开聊天"},
    {"Grupo sin identificador", "مجموعة بدون معرف", "群组缺少 ID"},
    {"Sal del grupo actual antes de cambiar", "غادر المجموعة الحالية قبل التبديل", "请先离开当前派对再切换"},
    {"Uniéndote al grupo...", "جاري الانضمام للمجموعة...", "正在加入派对..."},
    {"No se pudo entrar en el grupo", "تعذر الانضمام للمجموعة", "无法加入派对"},
    {"No se pudo iniciar la voz. Pulsa X para reintentar", "تعذر بدء الصوت. اضغط X للمحاولة", "无法启动语音，按 X 重试"},
    {"Conectado · Al salir sigues en el grupo (usa Salir del grupo)", "متصل · ستبقى في المكالمة عند الخروج", "已连接 · 退出应用后仍保持通话"},
    {"Conexión de voz solicitada", "تم طلب الاتصال الصوتي", "已请求语音连接"},
    {"Llamada disponible. Pulsa R3 o Unirse", "مكالمة متاحة. اضغط R3 أو انضمام", "有可用通话，按 R3 或加入"},
    {"No se detectó una llamada en este chat", "لا توجد مكالمة في هذه الدردشة", "此聊天中未检测到通话"},
    {"No se confirmó el cierre de la pantalla", "لم يتأكد إغلاق الشاشة", "未能确认关闭共享屏幕"},
    {"Entra primero en un grupo de voz", "انضم لمجموعة صوتية أولا", "请先加入语音派对"},
    {"Nadie comparte pantalla en este grupo", "لا أحد يشارك الشاشة هنا", "此派对中无人共享屏幕"},
    {"No se pudo iniciar el visor", "تعذر تشغيل العارض", "无法启动播放器"},
    {"No se pudo abrir la pantalla", "تعذر فتح الشاشة المشتركة", "无法打开共享屏幕"},
    {"No se pudo desconectar", "تعذر قطع الاتصال", "无法断开连接"},
    {"Voz desconectada", "تم قطع الصوت", "语音已断开"},
    {"Elige un grupo para entrar", "اختر مجموعة للانضمام", "请选择要加入的派对"},
    {"No se pudo iniciar el grupo", "تعذر بدء المجموعة", "无法创建派对"},
    {"El grupo gestiona el modo mientras estás en llamada", "تتحكم المجموعة بالوضع أثناء المكالمة", "通话期间由派对管理音频模式"},
    {"Modo: Eco local", "الوضع: صدى محلي", "模式：本地回声"},
    {"No se pudo cambiar el modo", "تعذر تغيير الوضع", "无法切换模式"},
    {"No se pudo cambiar la salida", "تعذر تغيير المخرج", "无法切换输出设备"},
    {"Mensaje enviado", "تم إرسال الرسالة", "消息已发送"},
    {"No se confirmó el envío. Revisa el chat", "لم يتأكد الإرسال. راجع الدردشة", "未确认发送，请检查聊天"},
    {"Error añadiendo amigo", "خطأ في إضافة صديق", "添加好友失败"},
    {"No se pudo guardar el código", "تعذر حفظ الرمز", "无法保存令牌"},
    {"Cuenta PSN vinculada", "تم ربط حساب PSN", "PSN 账号已绑定"},
    {"Comprobando la sesión", "جاري التحقق من الجلسة", "正在检查会话"},
    {"Error vinculando cuenta", "خطأ في ربط الحساب", "绑定账号失败"},
    {"No se pudo enviar el sticker", "تعذر إرسال الملصق", "无法发送贴纸"},
    {"No se pudo ajustar el audio", "تعذر ضبط الصوت", "无法调整音频"},
    {"Sin pistas de voz", "لا توجد مسارات صوتية", "无语音轨道"},
    {"Sin voz entrante", "لا يوجد صوت وارد", "无接收语音"},
    {"Error de voz", "خطأ في الصوت", "语音错误"},
    {"Micrófono silenciado", "تم كتم الميكروفون", "麦克风已静音"},
    {"Sal del grupo actual antes de crear otro", "غادر المجموعة الحالية أولا", "请先离开当前派对再创建"},
    {"Sal del grupo antes de cerrar sesión", "غادر المجموعة قبل تسجيل الخروج", "请先离开派对再退出登录"},
    {"No se pudo cerrar la sesión", "تعذر تسجيل الخروج", "无法退出登录"},
    {"Sesión cerrada", "تم تسجيل الخروج", "已退出登录"},
    {"Código borrado", "تم حذف الرمز", "令牌已删除"},
    {"No se pudo borrar el código", "تعذر حذف الرمز", "无法删除令牌"},
    {"Voz normal", "صوت طبيعي", "正常人声"},
    {"Sonido detenido", "تم إيقاف الصوت", "音效已停止"},
    {"Error creando grupo", "خطأ في إنشاء المجموعة", "创建派对失败"},
    {"Grupo favorito actualizado", "تم تحديث المجموعة المفضلة", "收藏群组已更新"},
    {"Este grupo ya está iniciado. Pulsa Unirse", "المجموعة نشطة بالفعل. اضغط انضمام", "此派对已开始，请点击加入"},
    {"No hay grupo activo. Pulsa Iniciar", "لا توجد مجموعة نشطة. اضغط بدء", "暂无活跃派对，请点击开始"},
    {"No se pudo guardar el tema", "تعذر حفظ المظهر", "无法保存主题"},
    {"Sonido en avisos activado", "تم تفعيل صوت التنبيهات", "通知音效已开启"},
    {"Sonido en avisos silenciado", "تم كتم صوت التنبيهات", "通知音效已静音"},
    {"No se pudo guardar el ajuste", "تعذر حفظ الإعداد", "无法保存设置"},
    {"Sonidos activados", "تم تفعيل الأصوات", "界面音效已开启"},
    {"Sonidos silenciados", "تم كتم الأصوات", "界面音效已静音"},
    {"Música no disponible", "الموسيقى غير متاحة", "背景音乐不可用"},
    {"Música activada", "تم تفعيل الموسيقى", "背景音乐已开启"},
    {"Música silenciada", "تم كتم الموسيقى", "背景音乐已静音"},
    {"Vincula tu cuenta con Introducir código", "اربط حسابك عبر إدخال الرمز", "请通过输入 NPSSO 绑定账号"},
    {"Error al renovar", "خطأ في التحديث", "刷新失败"},
    {"Comprobando sesión", "جاري التحقق من الجلسة", "正在检查会话"},
    {"No se pudo renovar la sesión", "تعذر تجديد الجلسة", "无法刷新会话"},
    {"Sesión revalidada", "تم تجديد الجلسة", "会话已刷新"},
    {"No se pudo exportar el registro", "تعذر تصدير السجل", "无法导出日志"},
    {"Error descargando el videoclip", "خطأ في تنزيل الفيديو", "下载视频失败"},
    {"Tiempo de espera del vídeo agotado", "انتهت مهلة تحميل الفيديو", "视频加载超时"},
    {"No se pudo reproducir el vídeo", "تعذر تشغيل الفيديو", "无法播放视频"},
    {"No se pudo leer el vídeo", "تعذر قراءة الفيديو", "无法读取视频"},
    {"Error al recibir vídeo", "خطأ في استقبال الفيديو", "接收视频失败"},
    {"Sin imagen. Comprueba la emisión", "لا توجد صورة. تحقق من البث", "无画面，请检查直播流"},
    {"Conectado al grupo", "تم الاتصال بالمجموعة", "已加入派对"},
    {"No se pudo unir al grupo", "تعذر الانضمام للمجموعة", "无法加入派对"},
    {"Test de red", "اختبار الشبكة", "网络测试"},
    {"Probando...", "جاري الاختبار...", "测试中..."},
    {"Probando red y DNS...", "جاري فحص الشبكة و DNS...", "正在测试网络与 DNS..."},
    {"Test de red: Todo OK", "اختبار الشبكة: ممتاز", "网络测试：全部正常"},
    {"DNS bloquea APIs de PSN", "DNS يحجب خدمات PSN", "DNS 拦截了 PSN 接口"},
    {"Demonio no responde", "الخدمة لا تستجيب", "后台服务无响应"},
};

static inline const char *lookup_ar_zh(const char *s, int L) noexcept {
    for (const auto &r : kTrArZh) {
        if (!std::strcmp(s, r.es)) return (L == 5) ? r.ar : r.zh;
    }
    static char rbuf[8][256];
    static int ridx = 0;
    char *out = rbuf[ridx];
    ridx = (ridx + 1) & 7;
    int a = 0, b = 0;
    if (const char *pl = std::strstr(s, " en línea de ")) {
        a = std::atoi(s);
        b = std::atoi(pl + std::strlen(" en línea de "));
        std::snprintf(out, 256, (L == 5) ? "%d متصل من %d" : "%d 在线 / 共 %d", a, b); return out;
    }
    if (std::sscanf(s, "Conversaciones (%d / %d)", &a, &b) == 2) {
        std::snprintf(out, 256, (L == 5) ? "المحادثات (%d / %d)" : "会话 (%d / %d)", a, b); return out;
    }
    if (std::sscanf(s, "En la sala (%d)", &a) == 1) {
        std::snprintf(out, 256, (L == 5) ? "في الغرفة (%d)" : "房间成员 (%d)", a); return out;
    }
    if (std::sscanf(s, "%d de %d", &a, &b) == 2) {
        std::snprintf(out, 256, (L == 5) ? "%d من %d" : "%d / %d", a, b); return out;
    }
    if (!std::strncmp(s, "Duración aviso: ", std::strlen("Duración aviso: "))) {
        a = std::atoi(s + std::strlen("Duración aviso: "));
        std::snprintf(out, 256, (L == 5) ? "مدة التنبيه: %ds" : "提示时长：%ds", a); return out;
    }
    if (!std::strncmp(s, "Modo: ", 6)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "الوضع: " : "模式：", lookup_ar_zh(s + 6, L)); return out;
    }
    if (!std::strncmp(s, "Salida: ", 8)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "المخرج: " : "输出：", lookup_ar_zh(s + 8, L)); return out;
    }
    if (!std::strncmp(s, "Tú · ", std::strlen("Tú · "))) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "أنت · " : "你 · ", s + std::strlen("Tú · ")); return out;
    }
    if (std::sscanf(s, "Volumen de voz: %d%%", &a) == 1) {
        std::snprintf(out, 256, (L == 5) ? "مستوى الصوت: %d%%" : "语音音量：%d%%", a); return out;
    }
    if (!std::strncmp(s, "Sesión activa: ", 16)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "جلسة نشطة: " : "当前会话：", s + 16); return out;
    }
    if (!std::strncmp(s, "Tema: ", 6)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "المظهر: " : "主题：", s + 6); return out;
    }
    if (!std::strncmp(s, "Idioma: ", 8)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "اللغة: " : "语言：", s + 8); return out;
    }
    if (!std::strncmp(s, "Nueva versión disponible: ", 27)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "تحديث جديد متاح: " : "发现新版本：", s + 27); return out;
    }
    if (!std::strncmp(s, "Actualizado (", 13)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "محدث (" : "已是最新 (", s + 13); return out;
    }
    if (!std::strncmp(s, "Grupo de ", 9)) {
        std::snprintf(out, 256, "%s%s", (L == 5) ? "مجموعة " : "派对：", s + 9); return out;
    }
    if (const char *pm = std::strstr(s, " más")) {
        size_t pre = static_cast<size_t>(pm - s);
        if (pre < 220) {
            std::snprintf(out, 256, "%.*s%s%s", (int)pre, s, (L == 5) ? " آخرين" : " 更多", pm + 5);
            return out;
        }
    }
    if (const char *pi = std::strstr(s, " ha invitado al círculo a unirse a un grupo.")) {
        size_t pre = static_cast<size_t>(pi - s);
        if (pre < 140) {
            std::snprintf(out, 256, "%.*s%s", (int)pre, s,
                          (L == 5) ? " دعا المجموعة للانضمام إلى مكالمة." : " 邀请群组加入语音派对。");
            return out;
        }
    }
    if (!std::strncmp(s, "¿Eliminar a ", 13)) {
        const char *suf = std::strstr(s + 13, " de tu lista de amigos?");
        if (suf) {
            size_t nlen = static_cast<size_t>(suf - (s + 13));
            std::snprintf(out, 256, (L == 5) ? "حذف %.*s من قائمة الأصدقاء؟" : "确定从好友列表移除 %.*s 吗？", (int)nlen, s + 13);
            return out;
        }
    }
    if (!std::strncmp(s, "¿Bloquear a ", 13)) {
        const char *suf = std::strstr(s + 13, " en PlayStation Network?");
        if (suf) {
            size_t nlen = static_cast<size_t>(suf - (s + 13));
            std::snprintf(out, 256, (L == 5) ? "حظر %.*s على PSN؟" : "确定在 PSN 上屏蔽 %.*s 吗？", (int)nlen, s + 13);
            return out;
        }
    }
    return s;
}

} // namespace plnk_i18n
