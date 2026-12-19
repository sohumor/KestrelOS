#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "undo.h"

#define EXPECT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "gui undo test failed at line %d: %s\n", \
                __LINE__, #x); \
        return 1; \
    } \
} while (0)

static gui_undo_snap snap_of(const char *text, int line, int col)
{
    gui_undo_snap s;

    s.text = text ? strdup(text) : 0;
    s.len = text ? (int)strlen(text) : 0;
    s.cursor_line = line;
    s.cursor_col = col;
    return s;
}

static void snap_release(gui_undo_snap *s)
{
    free(s->text);
    s->text = 0;
    s->len = 0;
}

static int snap_is(const gui_undo_snap *s, const char *text,
                   int line, int col)
{
    return s->text && strcmp(s->text, text) == 0 && s->len == (int)strlen(text) &&
           s->cursor_line == line && s->cursor_col == col;
}

static int test_coalescing(void)
{
    gui_undo u;

    gui_undo_init(&u);

    /* Nothing recorded yet: any kind checkpoints. */
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 0, 0) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_BLOCK, 0, 0) == 1);

    /* TYPE continues only at the exact spot note_edit recorded. */
    gui_undo_note_edit(&u, GUI_UNDO_KIND_TYPE, 0, 3);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 0, 3) == 0);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 0, 4) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 1, 3) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_SPACE, 0, 3) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_ERASE, 0, 3) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_BLOCK, 0, 3) == 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_NONE, 0, 3) == 1);

    /* SPACE and ERASE coalesce the same way. */
    gui_undo_note_edit(&u, GUI_UNDO_KIND_SPACE, 2, 7);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_SPACE, 2, 7) == 0);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 2, 7) == 1);
    gui_undo_note_edit(&u, GUI_UNDO_KIND_ERASE, 4, 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_ERASE, 4, 1) == 0);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_ERASE, 4, 2) == 1);

    /* A cursor jump breaks the run even with the same kind. */
    gui_undo_note_edit(&u, GUI_UNDO_KIND_TYPE, 0, 5);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 3, 5) == 1);

    /* NULL history always checkpoints. */
    EXPECT(gui_undo_should_checkpoint(0, GUI_UNDO_KIND_TYPE, 0, 0) == 1);
    return 0;
}

static int test_round_trip(void)
{
    gui_undo u;
    gui_undo_snap cur, out;
    int i;

    gui_undo_init(&u);

    /* Typing "abc def" with run coalescing leaves three pre-edit
     * snapshots on the undo stack: "", "abc" and "abc ". */
    EXPECT(gui_undo_push(&u, strdup(""), 0, 0, 0) == 0);
    EXPECT(gui_undo_push(&u, strdup("abc"), 3, 0, 3) == 0);
    EXPECT(gui_undo_push(&u, strdup("abc "), 4, 0, 4) == 0);

    EXPECT(gui_undo_depth(&u) == 3);
    EXPECT(gui_undo_redo_depth(&u) == 0);

    /* Undo restores each pre-edit snapshot exactly, cursor included. */
    cur = snap_of("abc def", 0, 7);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "abc ", 0, 4));
    snap_release(&out);
    EXPECT(gui_undo_depth(&u) == 2);
    EXPECT(gui_undo_redo_depth(&u) == 1);

    cur = snap_of("abc ", 0, 4);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "abc", 0, 3));
    snap_release(&out);

    cur = snap_of("abc", 0, 3);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "", 0, 0));
    snap_release(&out);
    EXPECT(gui_undo_depth(&u) == 0);

    /* Empty undo stack: 0 and cur stays the caller's. */
    cur = snap_of("abc", 1, 2);
    EXPECT(gui_undo_undo(&u, cur, &out) == 0);
    EXPECT(snap_is(&cur, "abc", 1, 2));
    snap_release(&cur);

    /* Redo walks back up the same snapshots. */
    cur = snap_of("", 0, 0);
    EXPECT(gui_undo_redo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "abc", 0, 3));
    snap_release(&out);
    cur = snap_of("abc", 0, 3);
    EXPECT(gui_undo_redo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "abc ", 0, 4));
    snap_release(&out);
    cur = snap_of("abc ", 0, 4);
    EXPECT(gui_undo_redo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "abc def", 0, 7));
    snap_release(&out);
    EXPECT(gui_undo_redo_depth(&u) == 0);

    /* Empty redo stack: 0 and cur stays the caller's. */
    cur = snap_of("abc def", 0, 7);
    EXPECT(gui_undo_redo(&u, cur, &out) == 0);
    EXPECT(snap_is(&cur, "abc def", 0, 7));
    snap_release(&cur);

    /* undo after a completed redo cycle still has the entries. */
    for (i = 0; i < 3; i++) {
        cur = snap_of("x", i, i);
        EXPECT(gui_undo_undo(&u, cur, &out) == 1);
        snap_release(&out);
    }
    EXPECT(gui_undo_depth(&u) == 0);
    gui_undo_clear(&u);
    return 0;
}

static int test_push_clears_redo(void)
{
    gui_undo u;
    gui_undo_snap cur, out;

    gui_undo_init(&u);
    EXPECT(gui_undo_push(&u, strdup("one"), 3, 0, 0) == 0);
    cur = snap_of("two", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    snap_release(&out);
    EXPECT(gui_undo_redo_depth(&u) == 1);

    /* A fresh edit drops the redo chain. */
    EXPECT(gui_undo_push(&u, strdup("two!"), 4, 0, 0) == 0);
    EXPECT(gui_undo_redo_depth(&u) == 0);
    EXPECT(gui_undo_depth(&u) == 1);

    cur = snap_of("three", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "two!", 0, 0));
    snap_release(&out);
    EXPECT(gui_undo_depth(&u) == 0);
    gui_undo_clear(&u);
    return 0;
}

static int test_entry_cap(void)
{
    gui_undo u;
    gui_undo_snap cur, out;
    int i;
    char buf[32];

    gui_undo_init(&u);
    for (i = 0; i < GUI_UNDO_MAX_ENTRIES + 1; i++) {
        snprintf(buf, sizeof(buf), "snap-%d", i);
        EXPECT(gui_undo_push(&u, strdup(buf), (int)strlen(buf), 0, 0) == 0);
    }
    EXPECT(gui_undo_depth(&u) == GUI_UNDO_MAX_ENTRIES);

    /* The oldest entry was evicted; the newest is on top. */
    for (i = 0; i < GUI_UNDO_MAX_ENTRIES; i++) {
        cur = snap_of("cur", 0, 0);
        EXPECT(gui_undo_undo(&u, cur, &out) == 1);
        if (i == GUI_UNDO_MAX_ENTRIES - 1) {
            EXPECT(snap_is(&out, "snap-1", 0, 0));
        } else {
            snprintf(buf, sizeof(buf), "snap-%d",
                     GUI_UNDO_MAX_ENTRIES - i);
            EXPECT(snap_is(&out, buf, 0, 0));
        }
        snap_release(&out);
    }
    EXPECT(gui_undo_depth(&u) == 0);
    gui_undo_clear(&u);
    return 0;
}

static int test_byte_cap(void)
{
    gui_undo u;
    gui_undo_snap cur, out;
    char *big;

    gui_undo_init(&u);

    /* Each big snapshot costs a bit over half the byte budget, so two of
     * them plus the small entries exceed GUI_UNDO_MAX_BYTES and eviction
     * must drop the oldest entries while keeping the newest. */
    big = (char *)malloc(GUI_UNDO_MAX_BYTES / 2 + 16);
    EXPECT(big != 0);
    memset(big, 'x', GUI_UNDO_MAX_BYTES / 2 + 15);
    big[GUI_UNDO_MAX_BYTES / 2 + 15] = '\0';

    EXPECT(gui_undo_push(&u, strdup("small-1"), 7, 0, 0) == 0);
    EXPECT(gui_undo_push(&u, big, GUI_UNDO_MAX_BYTES / 2 + 15, 0, 0) == 0);
    EXPECT(gui_undo_push(&u, strdup("small-2"), 7, 0, 0) == 0);
    EXPECT(gui_undo_depth(&u) == 3);

    {
        char *big2 = (char *)malloc(GUI_UNDO_MAX_BYTES / 2 + 16);
        EXPECT(big2 != 0);
        memset(big2, 'y', GUI_UNDO_MAX_BYTES / 2 + 15);
        big2[GUI_UNDO_MAX_BYTES / 2 + 15] = '\0';
        EXPECT(gui_undo_push(&u, big2, GUI_UNDO_MAX_BYTES / 2 + 15, 0, 0) == 0);
    }

    /* small-1 and the first big snapshot were evicted oldest-first; the
     * just-pushed 'y' document is still on top. */
    EXPECT(gui_undo_depth(&u) == 2);
    cur = snap_of("cur", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(out.len == GUI_UNDO_MAX_BYTES / 2 + 15);
    EXPECT(out.text[0] == 'y');
    snap_release(&out);
    cur = snap_of("cur2", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    EXPECT(snap_is(&out, "small-2", 0, 0));
    snap_release(&out);
    EXPECT(gui_undo_depth(&u) == 0);
    /* big/big2 ownership moved into the history; eviction already freed
     * the first one, gui_undo_clear releases the rest. */
    gui_undo_clear(&u);
    return 0;
}

static int test_clear_and_null(void)
{
    gui_undo u;
    gui_undo_snap cur, out;

    gui_undo_init(&u);

    /* NULL push records nothing and keeps prior state. */
    EXPECT(gui_undo_push(&u, 0, 5, 0, 0) == -1);
    EXPECT(gui_undo_depth(&u) == 0);
    {
        char *orphan = strdup("x");
        EXPECT(gui_undo_push(0, orphan, 1, 0, 0) == -1);
        free(orphan); /* rejected pushes leave ownership with the caller */
    }

    EXPECT(gui_undo_push(&u, strdup("doc"), 3, 0, 0) == 0);
    cur = snap_of("doc2", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 1);
    snap_release(&out);
    EXPECT(gui_undo_redo_depth(&u) == 1);

    /* clear releases every snapshot on both stacks (ASan checks leaks). */
    gui_undo_clear(&u);
    EXPECT(gui_undo_depth(&u) == 0);
    EXPECT(gui_undo_redo_depth(&u) == 0);

    /* Operations on a cleared/empty history are safe no-ops. */
    cur = snap_of("z", 0, 0);
    EXPECT(gui_undo_undo(&u, cur, &out) == 0);
    EXPECT(gui_undo_redo(&u, cur, &out) == 0);
    EXPECT(snap_is(&cur, "z", 0, 0));
    snap_release(&cur);
    gui_undo_note_edit(&u, GUI_UNDO_KIND_TYPE, 0, 1);
    EXPECT(gui_undo_should_checkpoint(&u, GUI_UNDO_KIND_TYPE, 0, 1) == 0);
    return 0;
}

int main(void)
{
    if (test_coalescing() || test_round_trip() || test_push_clears_redo() ||
        test_entry_cap() || test_byte_cap() || test_clear_and_null())
        return 1;
    puts("gui undo: coalescing, round trips, caps, redo invalidation and cleanup passed");
    return 0;
}
