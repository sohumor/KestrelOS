/* libgui/undo.c - bounded undo/redo history (see undo.h). */

#include "undo.h"

#include <stdlib.h>
#include <string.h>

void gui_undo_init(gui_undo *u)
{
    if (!u)
        return;
    memset(u, 0, sizeof(*u));
}

static unsigned long snap_cost(const gui_undo_snap *s)
{
    return (unsigned long)s->len + 1UL;
}

static void snap_clear(gui_undo_snap *s)
{
    free(s->text);
    s->text = 0;
    s->len = 0;
    s->cursor_line = 0;
    s->cursor_col = 0;
}

/* Remove the oldest (bottom) entry of one stack. */
static void stack_drop_oldest(gui_undo_snap *st, int *n, unsigned long *bytes)
{
    *bytes -= snap_cost(&st[0]);
    snap_clear(&st[0]);
    memmove(&st[0], &st[1], (unsigned long)(*n - 1) * sizeof(st[0]));
    (*n)--;
}

/* Evict oldest entries until the stack fits both bounds again. The top
 * entry (index *n - 1, the one just pushed or transferred) is never
 * evicted, so a single oversized snapshot simply stays. */
static void stack_evict(gui_undo_snap *st, int *n, unsigned long *bytes)
{
    while (*n > 1 &&
           (*n > GUI_UNDO_MAX_ENTRIES || *bytes > GUI_UNDO_MAX_BYTES))
        stack_drop_oldest(st, n, bytes);
}

static void stack_clear(gui_undo_snap *st, int *n, unsigned long *bytes)
{
    int i;

    for (i = 0; i < *n; i++) {
        *bytes -= snap_cost(&st[i]);
        snap_clear(&st[i]);
    }
    *n = 0;
}

static void stack_push(gui_undo_snap *st, int *n, unsigned long *bytes,
                       char *text, int len, int line, int col)
{
    if (len < 0)
        len = text ? (int)strlen(text) : 0;
    /* Make room for the count bound before writing the new top slot. */
    while (*n >= GUI_UNDO_MAX_ENTRIES && *n > 0)
        stack_drop_oldest(st, n, bytes);
    st[*n].text = text;
    st[*n].len = len;
    st[*n].cursor_line = line;
    st[*n].cursor_col = col;
    (*n)++;
    *bytes += (unsigned long)len + 1UL;
    stack_evict(st, n, bytes);
}

void gui_undo_clear(gui_undo *u)
{
    if (!u)
        return;
    stack_clear(u->undo, &u->undo_n, &u->bytes);
    stack_clear(u->redo, &u->redo_n, &u->bytes);
    u->last_kind = GUI_UNDO_KIND_NONE;
    u->last_line = 0;
    u->last_col = 0;
}

int gui_undo_should_checkpoint(const gui_undo *u, int kind, int line, int col)
{
    if (!u)
        return 1;
    if (kind != u->last_kind)
        return 1;
    if (kind != GUI_UNDO_KIND_TYPE && kind != GUI_UNDO_KIND_SPACE &&
        kind != GUI_UNDO_KIND_ERASE)
        return 1;
    if (line != u->last_line || col != u->last_col)
        return 1;
    return 0;
}

void gui_undo_note_edit(gui_undo *u, int kind, int line, int col)
{
    if (!u)
        return;
    u->last_kind = kind;
    u->last_line = line;
    u->last_col = col;
}

int gui_undo_push(gui_undo *u, char *text, int len, int line, int col)
{
    if (!u || !text)
        return -1;
    /* A fresh edit invalidates everything on the redo stack. */
    stack_clear(u->redo, &u->redo_n, &u->bytes);
    stack_push(u->undo, &u->undo_n, &u->bytes, text, len, line, col);
    return 0;
}

int gui_undo_undo(gui_undo *u, gui_undo_snap cur, gui_undo_snap *out)
{
    if (!u || !out || u->undo_n <= 0)
        return 0;
    stack_push(u->redo, &u->redo_n, &u->bytes,
               cur.text, cur.len, cur.cursor_line, cur.cursor_col);
    *out = u->undo[u->undo_n - 1];
    u->undo[u->undo_n - 1].text = 0;
    u->undo[u->undo_n - 1].len = 0;
    u->undo_n--;
    u->bytes -= snap_cost(out);
    u->last_kind = GUI_UNDO_KIND_NONE;
    return 1;
}

int gui_undo_redo(gui_undo *u, gui_undo_snap cur, gui_undo_snap *out)
{
    if (!u || !out || u->redo_n <= 0)
        return 0;
    stack_push(u->undo, &u->undo_n, &u->bytes,
               cur.text, cur.len, cur.cursor_line, cur.cursor_col);
    *out = u->redo[u->redo_n - 1];
    u->redo[u->redo_n - 1].text = 0;
    u->redo[u->redo_n - 1].len = 0;
    u->redo_n--;
    u->bytes -= snap_cost(out);
    u->last_kind = GUI_UNDO_KIND_NONE;
    return 1;
}

int gui_undo_depth(const gui_undo *u)
{
    return u ? u->undo_n : 0;
}

int gui_undo_redo_depth(const gui_undo *u)
{
    return u ? u->redo_n : 0;
}
