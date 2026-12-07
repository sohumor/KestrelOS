/* libgui: userspace Talon drag-and-drop transport.
 *
 * A drag source owns the pointer grab already provided by the compositor,
 * publishes its payload as a typed Talon parcel, and tells the desktop shell
 * when the gesture starts, finishes, or is cancelled. The shell is the only
 * drop dispatcher: targets trust Drop messages only when the sender is the
 * process that owns svc://desktop.
 */

#include "gui.h"

#include <stdio.h>
#include <string.h>

static int dnd_parcel = -1;
static uint32_t dnd_ptype;

static int dnd_send_desktop(const char *verb, const char *payload, uint32_t len)
{
    int h;
    long rc;

    h = slip_connect(GUI_DND_DESKTOP_SERVICE);
    if (h < 0)
        return -1;
    rc = slip_send(h, K_SLIP_KREC, verb, payload, len);
    (void)slip_close(h);
    return rc >= 0 ? 0 : -1;
}

int gui_dnd_begin(uint32_t ptype, const char *mime, const char *label,
                  const void *data, uint32_t size)
{
    char payload[96];
    int id;

    if (!data || size == 0 || ptype == K_PARCEL_NONE ||
        ptype > K_PARCEL_IMAGE)
        return -1;
    if (dnd_parcel >= 0)
        (void)gui_dnd_cancel();

    id = parcel_put(ptype, mime, label, data, size);
    if (id < 0)
        return -1;
    if (gui_dnd_pack_begin(payload, sizeof(payload), (uint32_t)id,
                           ptype) != 0)
        return -1;
    if (dnd_send_desktop(GUI_DND_VERB_BEGIN, payload,
                         (uint32_t)strlen(payload)) != 0)
        return -1;

    dnd_parcel = id;
    dnd_ptype = ptype;
    return 0;
}

int gui_dnd_begin_text(const char *text, int len, const char *label)
{
    if (!text)
        return -1;
    if (len < 0)
        len = (int)strlen(text);
    if (len <= 0)
        return -1;
    return gui_dnd_begin(K_PARCEL_TEXT, "text/plain",
                         label ? label : "Text selection",
                         text, (uint32_t)len);
}

static int gui_dnd_finish(const char *verb)
{
    char payload[96];
    int rc;

    if (dnd_parcel < 0)
        return -1;
    if (gui_dnd_pack_begin(payload, sizeof(payload), (uint32_t)dnd_parcel,
                           dnd_ptype) != 0) {
        dnd_parcel = -1;
        return -1;
    }
    rc = dnd_send_desktop(verb, payload, (uint32_t)strlen(payload));
    dnd_parcel = -1;
    dnd_ptype = K_PARCEL_NONE;
    return rc;
}

int gui_dnd_end(void)
{
    return gui_dnd_finish(GUI_DND_VERB_END);
}

int gui_dnd_cancel(void)
{
    return gui_dnd_finish(GUI_DND_VERB_CANCEL);
}

int gui_dnd_active(void)
{
    return dnd_parcel >= 0;
}

int gui_dnd_bind_target(void)
{
    char name[K_SLIP_NAME_MAX];

    if (gui_dnd_service_name(name, sizeof(name), getpid()) != 0)
        return -1;
    return slip_bind(name, GUI_DND_TARGET_SCHEMA, K_SLIP_FLAG_SAME_UID);
}

int gui_dnd_sender_is_desktop(int sender_pid)
{
    struct k_slip_port_info info;
    int i;

    if (sender_pid <= 0)
        return 0;
    for (i = 0; i < K_SLIP_MAX_PORTS; i++) {
        if (slip_list(i, &info) != 0)
            break;
        info.name[sizeof(info.name) - 1] = '\0';
        if (!strcmp(info.name, GUI_DND_DESKTOP_SERVICE))
            return info.owner_pid == sender_pid;
    }
    return 0;
}
