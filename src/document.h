#ifndef MacDown_DOCUMENT_H
#define MacDown_DOCUMENT_H

#include <Windows.h>
#include <TextEdit.h>
#include <Files.h>
#include <Multiverse.h>

#include "file_io.h"

#define kMdScrollWidth 15

/* Undo history: how many steps Edit > Undo can go back. */
#define kUndoLevels 10

/* One undoable change: `oldLen` bytes at offset `at` became `newLen`
   bytes. Holds both, so it can be undone and then redone. */
typedef struct
{
    Handle bytes;   /* the old bytes, then the new ones; NULL if neither */
    short at;
    short oldLen;
    short newLen;
    short selStart; /* selection before the change */
    short selEnd;
    LineEndKind oldLE;
    LineEndKind newLE;
} UndoStep;

typedef struct DocState DocState;
struct DocState
{
    DocState *next; /* linked-list, gDocs is head */
    WindowPtr window;
    TEHandle te;
    ControlHandle vScroll;
    short vRefNum;  /* real volume refNum (never a wdRefNum) */
    long dirID;     /* folder holding the file */
    Str63 fileName; /* empty if !hasFile */
    Boolean hasFile;
    Boolean dirty;
    LineEndKind leKind;
    Boolean styled;       /* Markdown styling on (see PrefsStyleLimitBytes) */
    short dirtyLineStart; /* -1 = clean */
    short dirtyLineEnd;
    long lastDirtyTick;
    short selAnchor;
    /* Undo; see the Undo section of document.c. */
    Handle undoBase;    /* the text as last recorded; NULL = no history */
    short undoBaseLen;
    short undoSelStart; /* selection before the action now under way */
    short undoSelEnd;
    LineEndKind undoLE; /* line endings that go with undoBase */
    Boolean undoArmed;  /* an action has started since undoBase was taken */
    UndoStep undo[kUndoLevels]; /* oldest first */
    short undoCount;
    UndoStep redo[kUndoLevels]; /* steps undone, next to redo last */
    short redoCount;
    Boolean inTypingRun;
};

/* The list of all open documents. */
extern DocState *gDocs;

/* Lifecycle. */
void DocAppInit(void);  /* one-time module init */
DocState *DocNew(void); /* create + show new empty doc */
Boolean DocOpen(short anyWDRefNum, ConstStr255Param name);
Boolean DocOpenFromDir(short vRefNum, long dirID, ConstStr255Param name);
/* Session restore: no alerts if the file is missing or unreadable, and
   Open Recent is left alone. The window gets globalBounds (content rect;
   NULL or empty for the usual cascade) if it's still on screen. Returns
   false if nothing was opened. */
Boolean DocOpenFromDirQuiet(short vRefNum, long dirID, ConstStr255Param name,
                            const Rect *globalBounds);
Boolean DocSave(DocState *doc);
Boolean DocSaveAs(DocState *doc);
Boolean DocPromptSaveIfDirty(DocState *doc); /* true = ok to proceed */
Boolean DocClose(DocState *doc);             /* dispose window + doc; remove from list */
Boolean DocCloseAll(void);                   /* prompt-and-close every doc; false if user cancelled */
/* Quit path: like DocCloseAll, but also records the documents that
   were open (window order) in prefs for session restore. */
Boolean DocCloseAllForQuit(void);

/* File > Revert to Saved: confirm, then reload the file from disk. */
Boolean DocRevert(DocState *doc);

/* The frontmost document window, even when a non-document window
   (Find, Preferences, Browser) is in front of it. NULL if none. */
DocState *DocFrontmost(void);

/* Edit > Find. `flags` is any of these added together. Whole word: a
   match can't be part of a longer word. Backward (DocFindNext only):
   search towards the top. */
enum {
    kFindMatchCase = 1,
    kFindWholeWord = 2,
    kFindBackward  = 4
};

/* DocFindNext selects the next match after the selection (or the one
   before it), wrapping round; false if there's none.
   DocReplaceSelection replaces the selection only if it is a match (one
   undo step). DocReplaceAll returns the number replaced, or -1 if the
   result wouldn't fit in TextEdit's 32K. */
Boolean DocFindNext(DocState *doc, ConstStr255Param pat, short flags);
Boolean DocReplaceSelection(DocState *doc, ConstStr255Param pat,
                            ConstStr255Param repl, short flags);
long    DocReplaceAll(DocState *doc, ConstStr255Param pat,
                      ConstStr255Param repl, short flags);

/* Format > Mac/Unix/Windows: the line endings this document is saved
   with. Marks it dirty; undoable. */
void DocSetLineEnding(DocState *doc, LineEndKind le);

/* Edit > Preferences changed: restyle every open document in a new
   font/size, keeping each window's place in its text. */
void DocSetTextStyle(short fontNum, short size);
/* Edit > Preferences changed the styling limit: turn Markdown styling
   on or off for each open document by its current length. */
void DocApplyStyleLimit(void);

/* Lookup. */
DocState *DocFromWindow(WindowPtr w);
DocState *DocActive(void); /* DocFromWindow(FrontWindow()) */

/* Find an open doc that already maps to (vRefNum, dirID, name).
   Returns NULL if none. Case-insensitive name compare so callers
   matching against HFS catalog data don't have to normalize. */
DocState *DocFindOpenFile(short vRefNum, long dirID, ConstStr255Param name);

/* File > Open Recent submenu. RebuildRecentMenu syncs it with the
   prefs list; DocOpenRecent handles a pick (1-based item number). */
void RebuildRecentMenu(void);
void DocOpenRecent(short menuItem);

/* Windows menu. */
void RebuildWindowsMenu(void);
void DocSelectFromMenu(short menuItem); /* 1-based into dynamic doc items */
void DocCycleWindow(void);              /* send front to back, next comes forward */

/* Headings menu: one item per heading in the frontmost document.
   RebuildHeadingsMenu fills it in (call before MenuSelect);
   DocGoToHeading handles a pick (1-based item number). */
void RebuildHeadingsMenu(void);
void DocGoToHeading(short menuItem);

/* Window plumbing — operate on a given doc. */
void DocResize(DocState *doc);
void DocUpdate(DocState *doc);
void DocActivate(DocState *doc, Boolean active);
void DocClick(DocState *doc, EventRecord *ev);
void DocAdjustScrollbar(DocState *doc);

/* Menu state — enable/disable doc-dependent items. */
void SyncFileMenuEnables(void);

/* Suppress QuickDraw output to `target` for the duration of a block
   of TE work (TESetSelect/TESetStyle/TEInsert/TEDelete all paint into
   their inPort, which we usually want to redraw ourselves afterwards).
   Saves the current port + clip, sets the target as current with an
   empty clip; End() restores everything and disposes the regions. */
typedef struct {
    GrafPtr   savedPort;
    RgnHandle savedClip;
    RgnHandle emptyRgn;
} ClipSuppress;

void BeginClipSuppress(ClipSuppress *cs, GrafPtr target);
void EndClipSuppress(ClipSuppress *cs);

/* Selection / dirty tracking. */
void DocMarkDirty(DocState *doc);
void DocMarkLineDirty(DocState *doc, short pos);
void DocFlushRestyle(DocState *doc);
void DocUpdateTitle(DocState *doc);

/* Commit a structural edit: mark the doc dirty, set the restyle range
   to [dirtyStart, dirtyEnd], force an immediate flush, and resync the
   scrollbar. Replaces the 6-line tail that follows every TE-mutating
   operation (heading toggle, indent, blockquote, duplicate, etc.). */
void DocCommitEdit(DocState *doc, short dirtyStart, short dirtyEnd);

/* Line manipulation. */
void DocMoveLineUp(DocState *doc);
void DocMoveLineDown(DocState *doc);
void DocDuplicateLine(DocState *doc);

/* Heading toggle. `level` is 1..6 to set that level, or 0 to strip
   any existing heading marker. If the line is already at the
   requested level, also strips (toggle behavior). */
void DocToggleHeading(DocState *doc, short level);

/* Symmetric inline-pair wrap (Cmd-B, Cmd-I, Cmd-`). Wraps the
   selection with `n` copies of `ch` on each side. With no selection,
   inserts the pair and parks the caret between. */
void DocWrapPair(DocState *doc, char ch, short n);

/* Toggle "> " on every line that intersects the selection (or the
   current line if there's no selection). Direction is determined by
   the first line: if it's already a blockquote, the prefix is
   removed from each line; otherwise the prefix is added. */
void DocToggleBlockquote(DocState *doc);

/* Cursor helpers. */
short DocOffsetLeft(DocState *doc, short pos);
short DocOffsetRight(DocState *doc, short pos);
short DocOffsetUp(DocState *doc, short pos);
short DocOffsetDown(DocState *doc, short pos);
short DocOffsetWordLeft(DocState *doc, short pos);
short DocOffsetWordRight(DocState *doc, short pos);
short DocLineStartOffset(DocState *doc, short pos);
short DocLineEndOffset(DocState *doc, short pos);
void DocMoveCursorTo(DocState *doc, short newOffset, Boolean extending);

/* Indent / outdent (multi-line aware). */
void DocIndentLine(DocState *doc);
void DocOutdentLine(DocState *doc);

/* Cursor adjustment (I-beam over text area). */
void DocAdjustCursor(void);

/* Undo. */
void DocBeforeAction(DocState *doc);
void DocBeforeTyping(DocState *doc);
void DocBreakTypingRun(DocState *doc);
void DocClearUndo(DocState *doc);
void DocUndo(DocState *doc);
void DocRedo(DocState *doc);

#endif
