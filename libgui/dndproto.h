#pragma once

/* Talon drag-and-drop wire protocol helpers.
 *
 * The payload is a tiny typed @krec record carried in a Slipstream message.
 * Parcels are transferred by reference (parcel id), never inlined into the
 * message, so large payloads keep one owner and one representation: Talon.
 * These helpers are pure and shared by the shell, drag sources, drop targets,
 * and host tests.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define GUI_DND_DESKTOP_SERVICE "svc://desktop"
#define GUI_DND_SERVICE_PREFIX  "svc://dnd/"

#define GUI_DND_VERB_BEGIN  "dnd-begin"
#define GUI_DND_VERB_END    "dnd-end"
#define GUI_DND_VERB_CANCEL "dnd-cancel"
#define GUI_DND_VERB_DROP   "dnd-drop"

#define GUI_DND_BEGIN_HEADER "@krec parcel:int ptype:int\n"
#define GUI_DND_DROP_HEADER  "@krec parcel:int wid:int x:int y:int\n"
#define GUI_DND_TARGET_SCHEMA "@krec parcel:int wid:int x:int y:int"

static inline int gui_dnd_pack_begin(char *out, size_t cap,
                                     uint32_t parcel, uint32_t ptype)
{
    int n;

    if (!out || cap == 0)
        return -1;
    n = snprintf(out, cap, GUI_DND_BEGIN_HEADER "%u\t%u\n",
                 (unsigned)parcel, (unsigned)ptype);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static inline int gui_dnd_pack_drop(char *out, size_t cap,
                                    uint32_t parcel, uint32_t wid,
                                    int32_t x, int32_t y)
{
    int n;

    if (!out || cap == 0)
        return -1;
    n = snprintf(out, cap, GUI_DND_DROP_HEADER "%u\t%u\t%d\t%d\n",
                 (unsigned)parcel, (unsigned)wid, (int)x, (int)y);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static inline int gui_dnd_service_name(char *out, size_t cap, int pid)
{
    int n;

    if (!out || cap == 0 || pid <= 0)
        return -1;
    n = snprintf(out, cap, GUI_DND_SERVICE_PREFIX "%d", pid);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static inline int gui_dnd_parse_u32_field(const char **pp, uint32_t *out)
{
    const char *p = *pp;
    uint32_t v = 0;
    int digits = 0;

    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p - '0');
        if (v > (UINT32_MAX - digit) / 10U)
            return -1;
        v = v * 10U + digit;
        digits++;
        p++;
    }
    if (!digits)
        return -1;
    *out = v;
    *pp = p;
    return 0;
}

static inline int gui_dnd_parse_i32_field(const char **pp, int32_t *out)
{
    const char *p = *pp;
    int neg = 0;
    uint32_t mag = 0;

    if (*p == '-') {
        neg = 1;
        p++;
    }
    *pp = p;
    if (gui_dnd_parse_u32_field(pp, &mag) != 0)
        return -1;
    if (!neg && mag > 2147483647U)
        return -1;
    if (neg && mag > 2147483648U)
        return -1;
    if (neg)
        *out = mag == 2147483648U ? INT32_MIN : -(int32_t)mag;
    else
        *out = (int32_t)mag;
    return 0;
}

static inline int gui_dnd_parse_tail(const char *p)
{
    if (*p == '\n')
        p++;
    return *p == '\0' ? 0 : -1;
}

static inline int gui_dnd_parse_begin(const char *buf,
                                      uint32_t *parcel, uint32_t *ptype)
{
    const size_t hdr_len = sizeof(GUI_DND_BEGIN_HEADER) - 1;
    const char *p;

    if (!buf || !parcel || !ptype ||
        strncmp(buf, GUI_DND_BEGIN_HEADER, hdr_len) != 0)
        return -1;
    p = buf + hdr_len;
    if (gui_dnd_parse_u32_field(&p, parcel) != 0 || *p != '\t')
        return -1;
    p++;
    if (gui_dnd_parse_u32_field(&p, ptype) != 0)
        return -1;
    return gui_dnd_parse_tail(p);
}

static inline int gui_dnd_parse_drop(const char *buf,
                                     uint32_t *parcel, uint32_t *wid,
                                     int32_t *x, int32_t *y)
{
    const size_t hdr_len = sizeof(GUI_DND_DROP_HEADER) - 1;
    const char *p;

    if (!buf || !parcel || !wid || !x || !y ||
        strncmp(buf, GUI_DND_DROP_HEADER, hdr_len) != 0)
        return -1;
    p = buf + hdr_len;
    if (gui_dnd_parse_u32_field(&p, parcel) != 0 || *p != '\t')
        return -1;
    p++;
    if (gui_dnd_parse_u32_field(&p, wid) != 0 || *p != '\t')
        return -1;
    p++;
    if (gui_dnd_parse_i32_field(&p, x) != 0 || *p != '\t')
        return -1;
    p++;
    if (gui_dnd_parse_i32_field(&p, y) != 0)
        return -1;
    return gui_dnd_parse_tail(p);
}
