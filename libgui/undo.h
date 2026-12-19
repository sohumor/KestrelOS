#pragma once

/* libgui/undo.h - bounded undo/redo history for text documents.
 *
 * The module is deliberately document-agnostic: callers hand it whole-document
 * snapshots (text plus the cursor position that produced them) and it keeps
 * two bounded stacks. Consecutive edits of the same kind at the position the
 * previous edit left the cursor on coalesce into one undo step, so a run of
 * typing or a run of backspaces stays a single step while a kind change,
 * a cursor jump, or a structural edit (BLOCK) always starts a new one.
 *
 * Snapshots are owned by the stacks: gui_undo_push takes ownership of the
 * malloc'd text it is given, and gui_undo_undo/gui_undo_redo transfer
 * ownership of the supplied current snapshot onto the opposite stack while
 * handing the caller the popped snapshot. Everything is released by
 * gui_undo_clear (or by the next gui_undo_push, which empties redo).
 */

#ifdef __cplusplus
extern "C" {
#endif

#define GUI_UNDO_MAX_ENTRIES 64
#define GUI_UNDO_MAX_BYTES   (8u << 20)

enum {
    GUI_UNDO_KIND_NONE = 0,
    GUI_UNDO_KIND_TYPE,
    GUI_UNDO_KIND_SPACE,
    GUI_UNDO_KIND_ERASE,
    GUI_UNDO_KIND_BLOCK
};

typedef struct gui_undo_snap {
    char *text;          /* owned by whichever stack holds the snapshot */
    int len;
    int cursor_line;
    int cursor_col;
} gui_undo_snap;

typedef struct gui_undo gui_undo;

struct gui_undo {
    gui_undo_snap undo[GUI_UNDO_MAX_ENTRIES];
    gui_undo_snap redo[GUI_UNDO_MAX_ENTRIES];
    int undo_n;
    int redo_n;
    unsigned long bytes; /* sum of len + 1 over both stacks */
    int last_kind;
    int last_line;
    int last_col;
};

void gui_undo_init(gui_undo *u);
void gui_undo_clear(gui_undo *u);

/* 0 only when this edit continues the previous one: same coalescable kind
 * (TYPE, SPACE or ERASE) starting exactly where note_edit left the cursor.
 * BLOCK and NONE always checkpoint. */
int gui_undo_should_checkpoint(const gui_undo *u, int kind, int line, int col);
void gui_undo_note_edit(gui_undo *u, int kind, int line, int col);

/* Records the PRE-edit document. Takes ownership of text (NULL -> -1 and
 * nothing is recorded), empties the redo stack, then evicts oldest undo
 * entries until both bounds hold; the entry just pushed is never evicted. */
int gui_undo_push(gui_undo *u, char *text, int len, int line, int col);

/* Moves one step. On success the caller's cur snapshot is consumed by the
 * opposite stack and *out receives the popped snapshot (ownership transfers
 * to the caller); on an empty stack 0 is returned and cur stays the
 * caller's. */
int gui_undo_undo(gui_undo *u, gui_undo_snap cur, gui_undo_snap *out);
int gui_undo_redo(gui_undo *u, gui_undo_snap cur, gui_undo_snap *out);

int gui_undo_depth(const gui_undo *u);
int gui_undo_redo_depth(const gui_undo *u);

#ifdef __cplusplus
}
#endif
