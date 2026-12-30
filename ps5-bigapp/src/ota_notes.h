#ifndef PARTYLINK_OTA_NOTES_H
#define PARTYLINK_OTA_NOTES_H

#include <stddef.h>

/*
 * Return 1 if notes contains a line-start [XX] section for lang_code (exactly
 * two characters, e.g. "EN"), setting start/end output pointers to the body range.
 * The range ends at the next line-start [XX] marker or at the end of notes.
 * Returns 0 (and leaves outputs untouched) when no such section exists.
 */
static inline int ota_is_lang_marker_line(const char *notes, const char *p) {
    if (p != notes && p[-1] != '\n') return 0;
    if (p[0] != '[') return 0;
    if (p[1] < 'A' || p[1] > 'Z') return 0;
    if (p[2] < 'A' || p[2] > 'Z') return 0;
    return p[3] == ']';
}

static inline int ota_find_lang_section(const char *notes, const char *lang_code,
                                        const char **start, const char **end) {
    if (!notes || !lang_code || lang_code[0] == '\0' || lang_code[1] == '\0' ||
        lang_code[2] != '\0') {
        return 0;
    }
    const char *found = NULL;
    for (const char *p = notes; *p; ++p) {
        if (*p != '[') continue;
        if (!ota_is_lang_marker_line(notes, p)) continue;
        if (p[1] == lang_code[0] && p[2] == lang_code[1]) {
            found = p;
            break;
        }
    }
    if (!found) return 0;
    const char *body = found + 4;
    while (*body == '\n' || *body == '\r' || *body == ' ' || *body == '\t') ++body;
    const char *section_end = body;
    const char *line = body;
    for (;;) {
        if (ota_is_lang_marker_line(notes, line)) {
            section_end = line;
            break;
        }
        const char *nl = line;
        while (*nl && *nl != '\n') ++nl;
        if (!*nl) {
            section_end = nl;
            break;
        }
        line = nl + 1;
    }
    if (start) *start = body;
    if (end) *end = section_end;
    return 1;
}

#endif /* PARTYLINK_OTA_NOTES_H */
