#include "document.h"

#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <TextEdit.h>
#include <Memory.h>
#include <Resources.h>
#include <Sound.h>
#include <Dialogs.h>
#include <StandardFile.h>
#include <Devices.h>
#include <ToolUtils.h>
#include <Events.h>
#include <Multiverse.h>

#include "markdown.h"
#include "browser.h"
#include "pstr.h"
#include "file_io.h"
#include "prefs.h"
#include "winbounds.h"

#define kWindowID 128
#define kSaveChangesALRT 129
#define kErrStrListID 128
#define kErrCantOpen 1
#define kErrTooBig 2
#define kErrFolded 3
#define kErrCantSave 4
#define kErrCantCreate 5
#define kErrTooManyDocs 6

#define kMaxOpenDocs 8
/* Smallest document window (matches the grow limits in main.c). */
#define kDocMinW 200
#define kDocMinH 100

/* Session restore: the frame the next DocNew window should get instead
   of the next cascade position. */
static Rect    gNextBounds;
static Boolean gHaveNextBounds = false;

#define kUndoMenuID 130
#define kUndoMenuItem 1
#define kRedoMenuItem 2
#define kErrRecentMissing 7
#define kFileMenuID 129
#define kFileMenuOpenRecent 3
#define kFileMenuClose    5
#define kFileMenuCloseAll 6
#define kFileMenuSave     7
#define kFileMenuSaveAs   8
#define kFileMenuRevert   9
#define kRevertALRT       134
#define kRecentMenuID 134
#define kWindowsMenuID 132
#define kWindowsMenuStaticItems 3 /* Next, Browser, separator */
#define kHeadingsMenuID 135

DocState *gDocs = NULL;

/* ---- forward decls ---- */
static pascal void ScrollAction(ControlHandle ctl, short part);
static void ComputeTERects(WindowPtr w, Rect *destR, Rect *viewR);
static void ShowError(short stringIndex);
static void SyncUndoMenu(DocState *doc);
void SyncFileMenuEnables(void);
static void YieldOnce(void);
static void ClearDocText(DocState *doc);
static DocState *FindEmptyUntitledDoc(void);
static void NoteRecentFile(short vRefNum, long dirID, ConstStr255Param name);

/* ---- helpers ---- */

/* Double-buffered redraw. The flicker during live restyle comes from
   the EraseRect+TEUpdate sequence painting two distinct frames to
   the screen. Drawing into an offscreen GrafPort and CopyBits'ing
   the result eliminates the gap -- the screen jumps from "old text"
   straight to "new text" with no flash of empty white in between. */
typedef struct {
    GrafPort port;
    BitMap   bm;
    Ptr      bits;
    Boolean  active;
} OffscreenBuf;

static OffscreenBuf gOffscreen;

/* Begin offscreen drawing into a buffer matching `r` (window coords).
   On success: current port is the offscreen, already cleared to white
   and clipped to `r`. Caller should draw, then call OffscreenCopyAndEnd.
   On failure: returns false; current port is unchanged. */
static Boolean OffscreenBegin(const Rect *r)
{
    GrafPtr savedPort;
    short width  = r->right  - r->left;
    short height = r->bottom - r->top;
    short rowBytes;
    long  pixSize;

    if (gOffscreen.active) return false;
    if (width <= 0 || height <= 0) return false;

    /* rowBytes must be a multiple of 2; round up to 16-bit. */
    rowBytes = ((width + 15) >> 4) << 1;
    pixSize  = (long)rowBytes * (long)height;
    if (pixSize <= 0) return false;

    gOffscreen.bits = NewPtrClear(pixSize);
    if (gOffscreen.bits == NULL) return false;

    gOffscreen.bm.baseAddr = gOffscreen.bits;
    gOffscreen.bm.rowBytes = rowBytes;
    gOffscreen.bm.bounds   = *r;

    GetPort(&savedPort);
    OpenPort(&gOffscreen.port);
    SetPortBits(&gOffscreen.bm);
    gOffscreen.port.portRect = *r;
    ClipRect(r);
    EraseRect(r);
    /* Leave offscreen port as the current port for the caller's draws. */
    (void)savedPort;
    gOffscreen.active = true;
    return true;
}

/* Copy the offscreen buffer to `dest` at the original rect, then
   tear down the offscreen port. */
static void OffscreenCopyAndEnd(GrafPtr dest, const Rect *r)
{
    if (!gOffscreen.active) return;
    SetPort(dest);
    CopyBits(&gOffscreen.bm, &dest->portBits, r, r, srcCopy, NULL);
    ClosePort(&gOffscreen.port);
    DisposePtr(gOffscreen.bits);
    gOffscreen.bits   = NULL;
    gOffscreen.active = false;
}

static void ShowError(short stringIndex)
{
    Handle h = GetResource('STR#', kErrStrListID);
    Str255 s;
    if (h == NULL)
        return;
    GetIndString(s, kErrStrListID, stringIndex);
    if (s[0] == 0)
        return;
    ParamText(s, "\p", "\p", "\p");
    StopAlert(128, NULL);
}

static void YieldOnce(void)
{
    EventRecord ev;
    EventAvail(0, &ev);
}

/* Close / Save / Save As require an active document; grey them out
   when there are none open so Cmd-W / Cmd-S also no-op. */
void SyncFileMenuEnables(void)
{
    MenuHandle m = GetMenuHandle(kFileMenuID);
    Boolean haveDoc;
    if (m == NULL)
        return;
    haveDoc = (DocActive() != NULL);
    if (haveDoc)
    {
        EnableItem(m, kFileMenuClose);
        EnableItem(m, kFileMenuSave);
        EnableItem(m, kFileMenuSaveAs);
    }
    else
    {
        DisableItem(m, kFileMenuClose);
        DisableItem(m, kFileMenuSave);
        DisableItem(m, kFileMenuSaveAs);
    }
    if (gDocs != NULL)
        EnableItem(m, kFileMenuCloseAll);
    else
        DisableItem(m, kFileMenuCloseAll);
    {
        DocState *d = DocActive();
        if (d != NULL && d->hasFile && d->dirty)
            EnableItem(m, kFileMenuRevert);
        else
            DisableItem(m, kFileMenuRevert);
    }
}

void BeginClipSuppress(ClipSuppress *cs, GrafPtr target)
{
    GetPort(&cs->savedPort);
    SetPort(target);
    cs->savedClip = NewRgn();
    cs->emptyRgn  = NewRgn();
    GetClip(cs->savedClip);
    SetClip(cs->emptyRgn);
}

void EndClipSuppress(ClipSuppress *cs)
{
    SetClip(cs->savedClip);
    DisposeRgn(cs->savedClip);
    DisposeRgn(cs->emptyRgn);
    SetPort(cs->savedPort);
}

void DocCommitEdit(DocState *doc, short dirtyStart, short dirtyEnd)
{
    DocMarkDirty(doc);
    doc->dirtyLineStart = dirtyStart;
    doc->dirtyLineEnd   = dirtyEnd;
    doc->lastDirtyTick  = TickCount() - 1000;
    DocFlushRestyle(doc);
    DocAdjustScrollbar(doc);

    /* Force a full update event. Callers do clip-suppressed TE edits,
       which means TE never drew the new text. DocFlushRestyle's own
       offscreen redraw is skipped when no styles changed (common for
       plain text), so we'd be left with stale pixels. One InvalRect at
       the end of every commit is the cheapest reliable fix. */
    SetPort(doc->window);
    InvalRect(&doc->window->portRect);
}

static void ComputeTERects(WindowPtr w, Rect *destR, Rect *viewR)
{
    Rect r = w->portRect;
    r.right -= kMdScrollWidth;
    r.bottom -= kMdScrollWidth;
    InsetRect(&r, 4, 4);
    *destR = r;
    *viewR = r;
}

/* Cached uniform line height (definition lives further down). */
static short sCachedLineHeight = 0;   /* see LineHeight() */
static short LineHeight(TEHandle te);
static short LineIndexForOffset(DocState *doc, short offset);

/* ---- Active-doc tracking via scroll-action UPP context ----

   The scroll-bar action proc has a fixed signature (ctl, part) and no
   user data — we recover the doc from the control's owning window. */
static pascal void ScrollAction(ControlHandle ctl, short part)
{
    DocState *doc;
    WindowPtr w;
    short delta = 0;
    short lineH;
    short newVal;
    short oldVal;
    if (part == 0)
        return;
    w = (**ctl).contrlOwner;
    doc = DocFromWindow(w);
    if (doc == NULL)
        return;
    /* (**te).lineHeight is -1 for a TEStyleNew (variable height marker),
       so we'd previously fall back to a wrong literal. The true uniform
       line height is cached in LineHeight(). */
    lineH = LineHeight(doc->te);
    switch (part)
    {
    case inUpButton:
        delta = -lineH;
        break;
    case inDownButton:
        delta = lineH;
        break;
    case inPageUp:
        delta = -((**doc->te).viewRect.bottom - (**doc->te).viewRect.top);
        break;
    case inPageDown:
        delta = ((**doc->te).viewRect.bottom - (**doc->te).viewRect.top);
        break;
    default:
        return;
    }
    oldVal = GetControlValue(ctl);
    newVal = oldVal + delta;
    if (newVal < GetControlMinimum(ctl))
        newVal = GetControlMinimum(ctl);
    if (newVal > GetControlMaximum(ctl))
        newVal = GetControlMaximum(ctl);
    SetControlValue(ctl, newVal);
    TEScroll(0, oldVal - newVal, doc->te);
}

/* ---- lookup ---- */

DocState *DocFromWindow(WindowPtr w)
{
    DocState *d;
    if (w == NULL)
        return NULL;
    for (d = gDocs; d != NULL; d = d->next)
    {
        if (d->window == w)
            return d;
    }
    return NULL;
}

DocState *DocActive(void)
{
    return DocFromWindow(FrontWindow());
}

/* ---- lifecycle ---- */

void DocAppInit(void)
{
    gDocs = NULL;
    SyncFileMenuEnables();
}

/* Create a new untitled document with its own window. Returns NULL if
   memory or window creation fails. */
DocState *DocNew(void)
{
    DocState *doc;
    WindowPtr w;
    Rect destR, viewR;
    Rect ctlR;
    short count;

    /* Count open docs and refuse if at the limit. */
    count = 0;
    for (doc = gDocs; doc != NULL; doc = doc->next) count++;
    if (count >= kMaxOpenDocs) {
        ShowError(kErrTooManyDocs);
        return NULL;
    }

    doc = (DocState *)NewPtrClear(sizeof(DocState));
    if (doc == NULL)
        return NULL;
    doc->leKind = PrefsGetNewLineEnding();
    doc->styled = (PrefsStyleLimitBytes() > 0);
    doc->dirtyLineStart = -1;
    doc->dirtyLineEnd = -1;

    /* Cascade: each new window steps 20px down and right from a fixed
       origin just below the menu bar. A static counter wraps when the
       next position would push the window off-screen, giving a clean
       diagonal pattern that doesn't depend on where the user has
       dragged existing windows. */
    {
        static short sCascade = 0;
        short baseH = 20;
        short baseV = GetMBarHeight() + 20;
        short step  = 20;
        short posH, posV;

        posH = baseH + sCascade * step;
        posV = baseV + sCascade * step;
        sCascade = (sCascade + 1) % 5;

        w = GetNewWindow(kWindowID, NULL, (WindowPtr)-1L);
        if (w == NULL)
        {
            DisposePtr((Ptr)doc);
            return NULL;
        }
        MoveWindow(w, posH, posV, false);
        if (gHaveNextBounds
            && WindowBoundsUsable(&gNextBounds, kDocMinW, kDocMinH))
            WindowApplyBounds(w, &gNextBounds);
        gHaveNextBounds = false;
    }

    SetPort(w);
    doc->window = w;
    SetWRefCon(w, (long)doc);

    /* TEStyleNew takes its initial style from the port. */
    TextFont(MdBaseFont());
    TextSize(MdBaseSize());
    ComputeTERects(w, &destR, &viewR);
    doc->te = TEStyleNew(&destR, &viewR);
    TEAutoView(true, doc->te);

    ctlR.top = -1;
    ctlR.left = w->portRect.right - kMdScrollWidth;
    ctlR.right = w->portRect.right + 1;
    ctlR.bottom = w->portRect.bottom - 14;
    doc->vScroll = NewControl(w, &ctlR, "\p", true, 0, 0, 0,
                              scrollBarProc, 0);

    /* Push onto list head. */
    doc->next = gDocs;
    gDocs = doc;

    DocAdjustScrollbar(doc);
    DocUpdateTitle(doc);

    ShowWindow(w);
    SelectWindow(w);

    /* Force a full initial paint right now. The updateEvt path is
       unreliable for the front-most just-created window (the events
       seem to coalesce or get clipped against a not-yet-settled
       visRgn), so draw the chrome explicitly and only rely on
       updateEvt for the text area. */
    SetPort(w);
    {
        Rect r = w->portRect;
        EraseRect(&r);
    }
    DrawControls(w);
    DrawGrowIcon(w);
    TEUpdate(&w->portRect, doc->te);
    /* And still invalidate so any later re-draw round is clean. */
    InvalRect(&w->portRect);
    RebuildWindowsMenu();
    SyncFileMenuEnables();
    return doc;
}

/* If there's a single untitled, empty, clean doc already open, return
   it so Open can reuse it instead of stacking a window. */
static DocState *FindEmptyUntitledDoc(void)
{
    DocState *d;
    for (d = gDocs; d != NULL; d = d->next)
    {
        if (!d->hasFile && !d->dirty && (**d->te).teLength == 0)
            return d;
    }
    return NULL;
}

/* Tear down a document without asking about unsaved changes. */
static void DocDispose(DocState *doc)
{
    DocState **link;

    /* Remove from list. */
    for (link = &gDocs; *link != NULL; link = &(*link)->next)
    {
        if (*link == doc)
        {
            *link = doc->next;
            break;
        }
    }

    DocClearUndo(doc);
    if (doc->te)
        TEDispose(doc->te);
    if (doc->window)
        DisposeWindow(doc->window);
    DisposePtr((Ptr)doc);
    RebuildWindowsMenu();
    SyncFileMenuEnables();
}

Boolean DocClose(DocState *doc)
{
    if (doc == NULL)
        return true;
    if (!DocPromptSaveIfDirty(doc))
        return false;
    DocDispose(doc);
    return true;
}

/* The frontmost document window (document windows are always visible,
   so walking from FrontWindow covers them all). */
DocState *DocFrontmost(void)
{
    WindowPeek w = (WindowPeek)FrontWindow();
    while (w != NULL)
    {
        DocState *d = DocFromWindow((WindowPtr)w);
        if (d != NULL)
            return d;
        w = w->nextWindow;
    }
    return NULL;
}

Boolean DocCloseAllForQuit(void)
{
    short vRefs[kPrefsMaxOpenDocs];
    long  dirIDs[kPrefsMaxOpenDocs];
    Str63 names[kPrefsMaxOpenDocs];
    Rect  bounds[kPrefsMaxOpenDocs];
    short n = 0;
    short i;
    DocState *doc;

    /* Front to back, so the save prompts come up in window order. Each
       doc is recorded after its prompt, so an untitled doc saved in
       response to "Save changes?" is remembered too. */
    while ((doc = DocFrontmost()) != NULL)
    {
        if (!DocPromptSaveIfDirty(doc))
            return false;   /* quit cancelled: keep the old session */
        if (doc->hasFile && n < kPrefsMaxOpenDocs)
        {
            vRefs[n]  = doc->vRefNum;
            dirIDs[n] = doc->dirID;
            PStrCopy(names[n], doc->fileName);
            if (!WindowGlobalBounds(doc->window, &bounds[n]))
                SetRect(&bounds[n], 0, 0, 0, 0);
            n++;
        }
        DocDispose(doc);
    }

    /* Stored back to front: reopening in order restores the stacking. */
    PrefsOpenDocsClear();
    for (i = n - 1; i >= 0; i--)
        PrefsOpenDocsAdd(vRefs[i], dirIDs[i], names[i], &bounds[i]);
    return true;
}

Boolean DocCloseAll(void)
{
    while (gDocs != NULL)
    {
        DocState *next = gDocs->next;
        if (!DocClose(gDocs))
            return false;
        (void)next; /* gDocs already advanced via DocClose's list-removal */
    }
    return true;
}

/* ---- title ---- */

void DocUpdateTitle(DocState *doc)
{
    Str255 title;
    short i, n;
    const unsigned char *src;
    const unsigned char *fallback = (const unsigned char *)"\puntitled";

    src = doc->hasFile ? (const unsigned char *)doc->fileName : fallback;

    title[0] = 0;
    if (doc->dirty)
    {
        title[++title[0]] = 0xA5;
        title[++title[0]] = ' ';
    }
    n = src[0];
    /* "notes.md" shows as "notes". */
    if (doc->hasFile && n > 3 && src[n - 2] == '.'
        && (src[n - 1] | 0x20) == 'm' && (src[n] | 0x20) == 'd')
        n -= 3;
    for (i = 1; i <= n; i++)
        title[++title[0]] = src[i];

    SetWTitle(doc->window, title);
    RebuildWindowsMenu();
}

/* ---- new/open/save/close ---- */

static void ClearDocText(DocState *doc)
{
    TESetText("", 0, doc->te);
    doc->dirty = false;
    doc->dirtyLineStart = doc->dirtyLineEnd = -1;
}

/* quiet: session restore -- no alerts for files that can't be read,
   and don't reshuffle Open Recent. */
static Boolean DocOpenAt(short vRefNum, long dirID, ConstStr255Param name,
                         Boolean quiet)
{
    Handle data = NULL;
    LineEndKind le;
    long folded = 0;
    OSErr err;
    long len;
    short i;
    DocState *doc;
    Boolean reusedEmpty;
    CursHandle watch;

    /* Reading + restyling a long file can take seconds on real hardware.
       Show the watch cursor for the duration so the app doesn't look
       hung. Restored via InitCursor on every exit path. */
    watch = GetCursor(watchCursor);
    if (watch) SetCursor(*watch);

    err = FileIOReadDoc(vRefNum, dirID, name, &data, &le, &folded);
    if (err == -1)
    {
        InitCursor();
        if (!quiet)
            ShowError(kErrTooBig);
        return false;
    }
    if (err != noErr)
    {
        InitCursor();
        if (!quiet)
            ShowError(kErrCantOpen);
        return false;
    }

    len = GetHandleSize(data);
    if (len > kMdMaxFileBytes)
    {
        DisposeHandle(data);
        InitCursor();
        if (!quiet)
            ShowError(kErrTooBig);
        return false;
    }

    doc = FindEmptyUntitledDoc();
    reusedEmpty = (doc != NULL);
    if (!reusedEmpty)
    {
        doc = DocNew();
        if (doc == NULL)
        {
            DisposeHandle(data);
            InitCursor();
            return false;
        }
    }

    ClearDocText(doc);
    HLock(data);
    TESetText(*data, len, doc->te);
    HUnlock(data);
    DisposeHandle(data);

    doc->hasFile = true;
    doc->vRefNum = vRefNum;
    doc->dirID = dirID;
    PStrCopy(doc->fileName, name);
    doc->leKind = le;
    doc->dirty = false;
    DocClearUndo(doc);

    doc->styled = (len < PrefsStyleLimitBytes());
    MdStyleAll(doc->te, doc->styled);
    TESetSelect(0, 0, doc->te);
    doc->selAnchor = 0;

    DocUpdateTitle(doc);
    DocAdjustScrollbar(doc);
    ShowWindow(doc->window);
    SelectWindow(doc->window);
    InvalRect(&doc->window->portRect);

    InitCursor();

    if (!quiet)
        NoteRecentFile(vRefNum, dirID, name);

    if (folded > 0)
        ShowError(kErrFolded);
    return true;
}

/* ---- File > Open Recent ---- */

/* Record a successfully opened/saved file at the top of Open Recent. */
static void NoteRecentFile(short vRefNum, long dirID, ConstStr255Param name)
{
    PrefsRecentAdd(vRefNum, dirID, name);
    RebuildRecentMenu();
}

/* One item per recent file (newest first), a separator, Clear Menu.
   Item text is set with SetMenuItemText so names containing menu
   metacharacters ( ; / ( - ^ ! < ) show up literally. The File menu's
   Open Recent item is greyed out when the list is empty. */
void RebuildRecentMenu(void)
{
    MenuHandle m = GetMenuHandle(kRecentMenuID);
    MenuHandle fileMenu = GetMenuHandle(kFileMenuID);
    short count = PrefsRecentCount();
    short i;

    if (m == NULL)
        return;
    for (i = CountMItems(m); i > 0; i--)
        DeleteMenuItem(m, i);

    for (i = 0; i < count; i++)
    {
        Str255 name;
        PrefsRecentName(i, name);
        AppendMenu(m, "\px");
        SetMenuItemText(m, i + 1, name);
    }
    if (count > 0)
        AppendMenu(m, "\p(-");
    AppendMenu(m, "\pClear Menu");

    if (fileMenu != NULL)
    {
        if (count > 0)
            EnableItem(fileMenu, kFileMenuOpenRecent);
        else
            DisableItem(fileMenu, kFileMenuOpenRecent);
    }
}

void DocOpenRecent(short menuItem)
{
    short count = PrefsRecentCount();
    short vRef;
    long  dirID;
    Str255 name;

    if (menuItem >= 1 && menuItem <= count)
    {
        if (PrefsRecentGet(menuItem - 1, &vRef, &dirID, name)
            && FileIOFileExists(vRef, dirID, name))
        {
            DocOpenFromDir(vRef, dirID, name);
        }
        else
        {
            /* Volume not mounted, folder gone, or file deleted/renamed. */
            PrefsRecentRemove(menuItem - 1);
            RebuildRecentMenu();
            ShowError(kErrRecentMissing);
        }
        return;
    }

    /* Last item is always Clear Menu. */
    if (menuItem == CountMItems(GetMenuHandle(kRecentMenuID)))
    {
        PrefsRecentClear();
        RebuildRecentMenu();
    }
}

/* Take any folder ref (a wdRefNum from Standard File / AppFile, or
   even a plain volume ref) and own it before opening the document. */
/* Find an open doc that already maps to the same (real volume,
   dirID, name) -- so re-opening the same file just raises the
   existing window instead of creating a duplicate. Case-insensitive
   filename compare so callers coming from different code paths
   (HFS is case-preserving but case-insensitive) all match. */
DocState *DocFindOpenFile(short vRefNum, long dirID, ConstStr255Param name)
{
    DocState *d;
    for (d = gDocs; d != NULL; d = d->next) {
        short i;
        Boolean equal;
        if (!d->hasFile) continue;
        if (d->vRefNum != vRefNum || d->dirID != dirID) continue;
        if (d->fileName[0] != name[0]) continue;
        equal = true;
        for (i = 1; i <= name[0]; i++) {
            unsigned char a = (unsigned char)d->fileName[i];
            unsigned char b = (unsigned char)name[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) { equal = false; break; }
        }
        if (equal) return d;
    }
    return NULL;
}

static Boolean OpenFromDir(short vRefNum, long dirID, ConstStr255Param name,
                           Boolean quiet)
{
    /* If the file is already open in another window, just raise that
       window -- don't create a duplicate. */
    DocState *existing = DocFindOpenFile(vRefNum, dirID, name);
    if (existing) { SelectWindow(existing->window); return true; }
    return DocOpenAt(vRefNum, dirID, name, quiet);
}

/* Standard File / AppFiles hand us a wdRefNum: resolve it to the real
   (volume, dirID) immediately -- we never keep wdRefNums around. */
Boolean DocOpen(short anyWDRefNum, ConstStr255Param name)
{
    short vRef;
    long  dirID;
    if (FileIOResolveWD(anyWDRefNum, &vRef, &dirID) != noErr)
    {
        ShowError(kErrCantOpen);
        return false;
    }
    return OpenFromDir(vRef, dirID, name, false);
}

Boolean DocOpenFromDir(short vRefNum, long dirID, ConstStr255Param name)
{
    return OpenFromDir(vRefNum, dirID, name, false);
}

Boolean DocOpenFromDirQuiet(short vRefNum, long dirID, ConstStr255Param name,
                            const Rect *globalBounds)
{
    Boolean ok;
    if (!FileIOFileExists(vRefNum, dirID, name))
        return false;
    if (globalBounds != NULL && !EmptyRect(globalBounds)) {
        gNextBounds = *globalBounds;
        gHaveNextBounds = true;
    }
    ok = OpenFromDir(vRefNum, dirID, name, true);
    gHaveNextBounds = false;   /* unused if it reused a window or failed */
    return ok;
}

Boolean DocSave(DocState *doc)
{
    OSErr err;
    Handle copy;
    long len;

    if (doc == NULL)
        return false;
    if (!doc->hasFile)
        return DocSaveAs(doc);

    len = (**doc->te).teLength;

    copy = NewHandle(len);
    if (copy == NULL)
    {
        ShowError(kErrCantSave);
        return false;
    }
    HLock(copy);
    if (len > 0)
    {
        CharsHandle ch = TEGetText(doc->te);
        HLock((Handle)ch);
        BlockMoveData(*ch, *copy, len);
        HUnlock((Handle)ch);
    }

    err = FileIOWriteDoc(doc->vRefNum, doc->dirID, doc->fileName, *copy, len,
                         doc->leKind);

    HUnlock(copy);
    DisposeHandle(copy);

    if (err != noErr)
    {
        ShowError(kErrCantSave);
        return false;
    }

    FileIOSetTypeAndCreator(doc->vRefNum, doc->dirID, doc->fileName,
                            'TEXT', 'MDED');
    doc->dirty = false;
    /* Save is a checkpoint — next keystroke begins a new typing burst
       so undo doesn't quietly reach back across the save. */
    doc->inTypingRun = false;
    DocUpdateTitle(doc);
    return true;
}

Boolean DocSaveAs(DocState *doc)
{
    SFReply reply;
    Str63 suggestion;
    Point where;
    short i;
    GrafPtr savedPort;

    if (doc == NULL)
        return false;

    {
        char *p = (char *)&reply;
        for (i = 0; i < (short)sizeof(SFReply); i++)
            p[i] = 0;
    }

    if (doc->hasFile)
        PStrCopy(suggestion, doc->fileName);
    else
        PStrCopy(suggestion, "\puntitled.md");

    GetPort(&savedPort);
    SetPort(doc->window);
    InitCursor();

    /* Default the Save dialog to the browser's folder if it's visible,
       so the user can drop new files alongside whatever they're
       browsing. SFPutFile reads the starting location from the LM
       globals SFSaveDisk (negated vRefNum) and CurDirStore (dirID). */
    {
        short bvRef;
        long  bDirID;
        if (BrowserCurrentFolder(&bvRef, &bDirID)) {
            LMSetSFSaveDisk(-bvRef);
            LMSetCurDirStore(bDirID);
        }
    }

    where.h = 80;
    where.v = 60;
    SFPutFile(where, "\pSave document as:", suggestion, NULL, &reply);

    SetPort(savedPort);
    YieldOnce();

    if (!reply.good)
        return false;

    /* Standard File's wdRefNum is only good for now: keep the real
       (volume, dirID) instead. */
    {
        short vRef;
        long  dirID;
        if (FileIOResolveWD(reply.vRefNum, &vRef, &dirID) != noErr)
        {
            ShowError(kErrCantSave);
            return false;
        }
        doc->vRefNum = vRef;
        doc->dirID   = dirID;
    }

    PStrCopy(doc->fileName, reply.fName);
    doc->hasFile = true;

    if (!DocSave(doc))
        return false;
    NoteRecentFile(doc->vRefNum, doc->dirID, doc->fileName);
    return true;
}

Boolean DocPromptSaveIfDirty(DocState *doc)
{
    short item;
    if (doc == NULL)
        return true;
    if (!doc->dirty)
        return true;
    InitCursor();
    SelectWindow(doc->window); /* so the alert appears in front of THIS doc */
    item = CautionAlert(kSaveChangesALRT, NULL);
    switch (item)
    {
    case 1:
        return DocSave(doc);
    case 2:
        return true;
    case 3:
    default:
        return false;
    }
}

/* ---- window plumbing ---- */

/* Reflow anchors. Line breaks move when the width or font changes, so
   remember the first character of the top visible line (plus any
   sub-line pixel offset) rather than a line number or pixel value,
   then scroll back to it after TECalText. */
static short TopAnchor(DocState *doc, short lh, long *outRemainder)
{
    TEHandle te = doc->te;
    short nLines = (**te).nLines;
    long scrolled = (long)(**te).viewRect.top - (long)(**te).destRect.top;

    *outRemainder = 0;
    if (lh > 0 && scrolled > 0 && nLines > 0)
    {
        long topLine = scrolled / lh;
        if (topLine > nLines - 1)
            topLine = nLines - 1;
        *outRemainder = scrolled - topLine * lh;
        return (**te).lineStarts[topLine];
    }
    return 0;
}

/* After TECalText: scroll so `topOffset`'s line is at the top again.
   destRect.top/bottom must hold their unscrolled values on entry. */
static void ScrollToAnchor(DocState *doc, short topOffset, long remainder)
{
    TEHandle te = doc->te;
    short lh = LineHeight(te);
    Rect viewR = (**te).viewRect;
    long newScroll = 0, maxScroll;

    if (topOffset > 0 || remainder > 0)
    {
        newScroll = (long)LineIndexForOffset(doc, topOffset) * lh + remainder;
        maxScroll = (long)(**te).nLines * lh - (viewR.bottom - viewR.top);
        if (newScroll > maxScroll)
            newScroll = maxScroll;
        if (newScroll < 0)
            newScroll = 0;
        if (newScroll > 32767L)
            newScroll = 32767L;
    }
    (**te).destRect.top    -= (short)newScroll;
    (**te).destRect.bottom -= (short)newScroll;
}

void DocResize(DocState *doc)
{
    Rect destR, viewR;
    WindowPtr w = doc->window;
    GrafPtr savedPort;
    short topOffset;
    long remainder;
    if (!w)
        return;

    GetPort(&savedPort);
    SetPort(w);

    EraseRect(&w->portRect);
    MoveControl(doc->vScroll, w->portRect.right - kMdScrollWidth, -1);
    SizeControl(doc->vScroll, kMdScrollWidth + 1, w->portRect.bottom - 14);

    topOffset = TopAnchor(doc, LineHeight(doc->te), &remainder);
    ComputeTERects(w, &destR, &viewR);
    (**doc->te).destRect = destR;
    (**doc->te).viewRect = viewR;
    TECalText(doc->te);
    ScrollToAnchor(doc, topOffset, remainder);

    DocAdjustScrollbar(doc);
    InvalRect(&w->portRect);

    SetPort(savedPort);
}

/* Re-run the style pass on one document (font, size and/or Markdown
   styling changed), keeping its selection and its place. oldLineH is
   the line height before a font change, or 0 if the font is the same. */
static void RestyleDocument(DocState *doc, short oldLineH)
{
    Boolean reflow = (oldLineH > 0);
    TEHandle te = doc->te;
    GrafPtr savedPort;
    short selStart = (**te).selStart, selEnd = (**te).selEnd;
    short topOffset = 0;
    long remainder = 0;
    Rect destR, viewR;

    GetPort(&savedPort);
    SetPort(doc->window);
    if (reflow)
        topOffset = TopAnchor(doc, oldLineH, &remainder);

    doc->dirtyLineStart = doc->dirtyLineEnd = -1;
    MdStyleAll(te, doc->styled);
    TESetSelect(selStart, selEnd, te);

    if (reflow)
    {
        TextFont(MdBaseFont());
        TextSize(MdBaseSize());
        ComputeTERects(doc->window, &destR, &viewR);
        (**te).destRect = destR;
        (**te).viewRect = viewR;
        TECalText(te);
        ScrollToAnchor(doc, topOffset, 0);   /* old remainder is in old pixels */
    }

    DocAdjustScrollbar(doc);
    EraseRect(&doc->window->portRect);
    InvalRect(&doc->window->portRect);
    SetPort(savedPort);
}

void DocSetLineEnding(DocState *doc, LineEndKind le)
{
    if (doc == NULL || doc->leKind == le)
        return;
    DocBeforeAction(doc);   /* the undo snapshot records leKind too */
    doc->leKind = le;
    DocMarkDirty(doc);
}

void DocSetTextStyle(short fontNum, short size)
{
    DocState *d;
    short oldLineH;
    if (fontNum == MdBaseFont() && size == MdBaseSize())
        return;
    /* Every document shares one line height, so measure the old one
       before switching (all anchors are taken in old pixels). */
    oldLineH = (gDocs != NULL) ? LineHeight(gDocs->te) : 0;
    MdSetBaseStyle(fontNum, size);
    sCachedLineHeight = 0;
    for (d = gDocs; d != NULL; d = d->next)
        RestyleDocument(d, oldLineH);
}

void DocApplyStyleLimit(void)
{
    DocState *d;
    long limit = PrefsStyleLimitBytes();
    for (d = gDocs; d != NULL; d = d->next)
    {
        Boolean want = ((long)(**d->te).teLength < limit);
        if (want != d->styled)
        {
            d->styled = want;
            RestyleDocument(d, 0);
        }
    }
}

void DocUpdate(DocState *doc)
{
    WindowPtr w = doc->window;
    Rect viewR;
    GrafPtr savedPort;

    GetPort(&savedPort);
    SetPort(w);

    BeginUpdate(w);
    viewR = (**doc->te).viewRect;
    {
        Rect strip;
        strip = w->portRect;
        strip.left = viewR.right;
        EraseRect(&strip);
        strip = w->portRect;
        strip.top = viewR.bottom;
        EraseRect(&strip);
    }
    /* Erase the view rect before TEUpdate so any stale glyphs (left over
       from an undo or other large content change) are cleared. The
       BeginUpdate clip keeps the cost proportional to the dirty region. */
    EraseRect(&viewR);
    DrawControls(w);
    DrawGrowIcon(w);
    TEUpdate(&w->portRect, doc->te);
    EndUpdate(w);

    SetPort(savedPort);
}

void DocActivate(DocState *doc, Boolean active)
{
    GrafPtr savedPort;
    GetPort(&savedPort);
    SetPort(doc->window);

    if (active)
    {
        TEActivate(doc->te);
        ShowControl(doc->vScroll);
        /* The Undo and Redo items are global but the history is
           per-doc; sync them to the now-frontmost doc. */
        SyncUndoMenu(doc);
    }
    else
    {
        TEDeactivate(doc->te);
        HideControl(doc->vScroll);
    }
    /* Switching windows always ends the current typing burst, so the
       next keystroke after coming back starts a fresh undo snapshot. */
    doc->inTypingRun = false;
    DrawGrowIcon(doc->window);
    RebuildWindowsMenu();
    SyncFileMenuEnables();

    SetPort(savedPort);
}

void DocClick(DocState *doc, EventRecord *ev)
{
    WindowPtr w = doc->window;
    Point local = ev->where;
    short part;
    ControlHandle ctl;

    SetPort(w);
    GlobalToLocal(&local);

    part = FindControl(local, w, &ctl);
    if (part != 0 && ctl == doc->vScroll)
    {
        if (part == inThumb)
        {
            short oldVal = GetControlValue(ctl);
            TrackControl(ctl, local, NULL);
            TEScroll(0, oldVal - GetControlValue(ctl), doc->te);
        }
        else
        {
            TrackControl(ctl, local, NewControlActionProc(ScrollAction));
        }
        return;
    }

    {
        Rect viewR = (**doc->te).viewRect;
        if (PtInRect(local, &viewR))
        {
            Boolean extend = (ev->modifiers & shiftKey) != 0;
            TEClick(local, extend, doc->te);
            if (!extend)
                doc->selAnchor = (**doc->te).selStart;
            /* Repositioning the caret ends the current typing burst —
               otherwise typing after a click extends the previous burst
               and Cmd-Z reaches back too far. */
            doc->inTypingRun = false;
        }
    }
}

void DocAdjustScrollbar(DocState *doc)
{
    short nLines, viewH, max, curVal;

    if (!doc->te || !doc->vScroll)
        return;

    /* Total height was O(nLines) via TEGetHeight on every keystroke,
       making typing in a long doc sluggish. Since every style we apply
       is size 12 (see MdRestyleLine), line height is uniform and total
       height is just nLines * lineHeight -- O(1). */
    nLines = (**doc->te).nLines;
    viewH = (**doc->te).viewRect.bottom - (**doc->te).viewRect.top;
    {
        /* Do the math in long: a few thousand short lines overflow a
           short, which wrapped negative and pinned the scrollbar at 0
           (unscrollable) on long documents. Control values are shorts,
           so clamp. */
        long total = (long)nLines * (long)LineHeight(doc->te);
        long lmax = total - (long)viewH;
        if (lmax < 0)
            lmax = 0;
        if (lmax > 32767L)
            lmax = 32767L;
        max = (short)lmax;
    }
    SetControlMaximum(doc->vScroll, max);

    curVal = (**doc->te).viewRect.top - (**doc->te).destRect.top;
    if (curVal < 0)
        curVal = 0;
    if (curVal > max)
        curVal = max;
    SetControlValue(doc->vScroll, curVal);

    HiliteControl(doc->vScroll, (max == 0) ? 255 : 0);
}

/* ---- Windows menu ---- */

/* Rebuild the "Windows" menu after the static items (Next / Previous /
   separator). One menu item per open document, in the order they appear
   in gDocs (newest first). Check-marks the front window. */
void RebuildWindowsMenu(void)
{
    MenuHandle m = GetMenuHandle(kWindowsMenuID);
    DocState *d;
    short itemIdx;
    short total;
    WindowPtr front;

    if (m == NULL)
        return;

    /* Strip dynamic items. */
    total = CountMItems(m);
    while (total > kWindowsMenuStaticItems)
    {
        DeleteMenuItem(m, total);
        total--;
    }

    /* No docs: leave the menu with just the static items. */
    if (gDocs == NULL)
        return;

    front = FrontWindow();
    itemIdx = kWindowsMenuStaticItems;
    for (d = gDocs; d != NULL; d = d->next)
    {
        Str255 itemText;
        Str255 title;
        short j;

        GetWTitle(d->window, title);

        /* AppendMenu treats metacharacters like '/', ';', '(', '-' as
           syntax. Build the item text with AppendMenu("\px") then
           SetMenuItemText to bypass parsing. */
        AppendMenu(m, "\px");
        itemIdx++;

        itemText[0] = title[0];
        for (j = 1; j <= title[0]; j++)
            itemText[j] = title[j];
        SetMenuItemText(m, itemIdx, itemText);

        SetItemMark(m, itemIdx, (d->window == front) ? (short)checkMark : (short)noMark);
    }
}

void DocSelectFromMenu(short menuItem)
{
    DocState *d = gDocs;
    short idx = 1;
    while (d != NULL && idx < menuItem)
    {
        d = d->next;
        idx++;
    }
    if (d == NULL)
        return;
    SelectWindow(d->window);
}

void DocCycleWindow(void)
{
    WindowPtr front;
    WindowPtr w;
    WindowPtr target = NULL;

    if (gDocs == NULL || gDocs->next == NULL)
        return; /* 0 or 1 docs */

    front = FrontWindow();
    if (DocFromWindow(front) == NULL)
        return;

    /* Send front to the back; the next MacDown window comes forward. */
    SendBehind(front, NULL);
    w = FrontWindow();
    while (w != NULL && DocFromWindow(w) == NULL)
    {
        w = (WindowPtr)((WindowPeek)w)->nextWindow;
    }
    target = w;

    if (target != NULL && target != front)
        SelectWindow(target);
    RebuildWindowsMenu();
}

/* ---- Headings menu ----

   One item per heading in the frontmost document, indented by level,
   with a check mark on the section the caret is in. Picking one puts
   the caret on that line and scrolls it to the top of the window.
   Rebuilt each time the menu bar is clicked. */

#define kMaxHeadings     100
#define kHeadingTitleMax 48   /* longer titles end in an ellipsis */

static short     gHeadingOffs[kMaxHeadings];   /* line start of each */
static char      gHeadingLevel[kMaxHeadings];  /* 1..6 */
static short     gHeadingCount = 0;
static DocState *gHeadingDoc = NULL;

/* ``` or ~~~ opening or closing a fenced code block: returns the fence
   character, or 0. */
static char FenceChar(const char *line, short len)
{
    short i = 0;
    while (i < len && i < 3 && line[i] == ' ')
        i++;
    if (i + 3 <= len && (line[i] == '`' || line[i] == '~')
        && line[i + 1] == line[i] && line[i + 2] == line[i])
        return line[i];
    return 0;
}

/* The title inside a heading line: past the #s, and without trailing
   spaces or a closing run of #s ("## Title ##"). */
static void HeadingTitleBounds(const char *line, short len,
                               short *outStart, short *outEnd)
{
    short s = 0, e = len, t;
    while (s < len && line[s] == ' ')
        s++;
    while (s < len && line[s] == '#')
        s++;
    while (s < len && (line[s] == ' ' || line[s] == '\t'))
        s++;
    while (e > s && (line[e - 1] == ' ' || line[e - 1] == '\t'))
        e--;
    t = e;
    while (t > s && line[t - 1] == '#')
        t--;
    if (t < e && (t == s || line[t - 1] == ' '))
    {
        e = t;
        while (e > s && line[e - 1] == ' ')
            e--;
    }
    *outStart = s;
    *outEnd = e;
}

/* Fill gHeadingOffs / gHeadingLevel from the document. Lines inside a
   fenced code block aren't headings (a "# comment" in a shell snippet),
   and neither is a heading with no title. */
static void CollectHeadings(DocState *doc)
{
    TEHandle te = doc->te;
    short len = (**te).teLength, ls = 0;
    CharsHandle ch = TEGetText(te);
    const char *text;
    char fence = 0;

    gHeadingCount = 0;
    HLock((Handle)ch);
    text = *ch;
    while (ls < len && gHeadingCount < kMaxHeadings)
    {
        short le = ls;
        char f;
        while (le < len && text[le] != '\r')
            le++;
        f = FenceChar(text + ls, le - ls);
        if (f != 0)
        {
            if (fence == 0)
                fence = f;
            else if (f == fence)
                fence = 0;
        }
        else if (fence == 0)
        {
            MdLineKind kind = MdClassifyLine(text + ls, le - ls);
            if (kind >= kLine_H1 && kind <= kLine_H6)
            {
                short s, e;
                HeadingTitleBounds(text + ls, le - ls, &s, &e);
                if (e > s)
                {
                    gHeadingOffs[gHeadingCount] = ls;
                    gHeadingLevel[gHeadingCount] = (char)(kind - kLine_H1 + 1);
                    gHeadingCount++;
                }
            }
        }
        ls = le + 1;
    }
    HUnlock((Handle)ch);
}

void RebuildHeadingsMenu(void)
{
    MenuHandle m = GetMenuHandle(kHeadingsMenuID);
    DocState *doc = DocFrontmost();
    short i, n, minLevel = 6, current = -1, caret, teLen;

    if (m == NULL)
        return;
    for (n = CountMItems(m); n > 0; n--)
        DeleteMenuItem(m, n);

    gHeadingDoc = doc;
    gHeadingCount = 0;
    if (doc != NULL)
        CollectHeadings(doc);
    if (gHeadingCount == 0)
    {
        AppendMenu(m, "\pNo Headings");
        DisableItem(m, 1);
        return;
    }
    EnableItem(m, 1);

    caret = (**doc->te).selStart;
    teLen = (**doc->te).teLength;
    for (i = 0; i < gHeadingCount; i++)
    {
        if (gHeadingLevel[i] < minLevel)
            minLevel = gHeadingLevel[i];
        if (gHeadingOffs[i] <= caret)
            current = i;
    }

    for (i = 0; i < gHeadingCount; i++)
    {
        Str255 item;
        /* Fetched each time round: adding a menu item can move memory. */
        const char *text = *TEGetText(doc->te);
        short ls = gHeadingOffs[i], le = ls, s, e, k;
        short indent = 2 * (gHeadingLevel[i] - minLevel);

        while (le < teLen && text[le] != '\r')
            le++;
        HeadingTitleBounds(text + ls, le - ls, &s, &e);

        n = 0;
        for (k = 0; k < indent; k++)
            item[++n] = ' ';
        /* An item whose text starts with "-" would draw as a divider. */
        if (indent == 0 && text[ls + s] == '-')
            item[++n] = ' ';
        for (k = s; k < e && k - s < kHeadingTitleMax; k++)
        {
            unsigned char c = (unsigned char)text[ls + k];
            item[++n] = (c < 0x20) ? ' ' : c;
        }
        if (k < e)
            item[++n] = 0xC9;   /* ellipsis */
        item[0] = (unsigned char)n;

        /* Set the text separately so AppendMenu doesn't read ( ; ^ ! <
           and / in a title as item syntax. */
        AppendMenu(m, "\px");
        SetMenuItemText(m, i + 1, item);
        if (i == current)
            SetItemMark(m, i + 1, (short)checkMark);
    }
}

void DocGoToHeading(short menuItem)
{
    DocState *doc = gHeadingDoc;
    short idx = menuItem - 1, off, lh;
    long want, maxScroll, cur;
    Rect viewR;
    GrafPtr savedPort;

    if (doc == NULL || doc != DocFrontmost()
        || idx < 0 || idx >= gHeadingCount)
        return;
    off = gHeadingOffs[idx];
    if (off > (**doc->te).teLength)
        return;

    /* The document may be behind the Find or Preferences window. */
    if (FrontWindow() != doc->window)
        SelectWindow(doc->window);

    GetPort(&savedPort);
    SetPort(doc->window);
    DocBreakTypingRun(doc);
    TESetSelect(off, off, doc->te);
    doc->selAnchor = off;

    /* Heading at the top of the window, or as near as the text allows. */
    lh = LineHeight(doc->te);
    viewR = (**doc->te).viewRect;
    want = (long)LineIndexForOffset(doc, off) * lh;
    maxScroll = (long)(**doc->te).nLines * lh - (viewR.bottom - viewR.top);
    if (want > maxScroll)
        want = maxScroll;
    if (want < 0)
        want = 0;
    cur = (long)viewR.top - (long)(**doc->te).destRect.top;
    if (want != cur)
        TEScroll(0, (short)(cur - want), doc->te);
    DocAdjustScrollbar(doc);
    SetPort(savedPort);
}

/* ---- dirty tracking ---- */

void DocMarkDirty(DocState *doc)
{
    if (!doc->dirty)
    {
        doc->dirty = true;
        DocUpdateTitle(doc);
    }
    doc->lastDirtyTick = TickCount();
}

void DocMarkLineDirty(DocState *doc, short pos)
{
    short lineStart, lineEnd, col, lineLen;
    CharsHandle ch;
    char *text;
    MdLineKind kind;
    Boolean hasEmphasis = false;
    short i;

    MdFindLineBounds(doc->te, pos, &lineStart, &lineEnd);

    col = pos - lineStart;
    if (col > 7)
    {
        short ilen = lineEnd - lineStart;
        CharsHandle hCh = TEGetText(doc->te);
        char *t;
        Boolean hasEmph = false;
        short j;
        HLock((Handle)hCh);
        t = *hCh + lineStart;
        for (j = 0; j < ilen; j++)
        {
            if (t[j] == '*' || t[j] == '_')
            {
                hasEmph = true;
                break;
            }
        }
        HUnlock((Handle)hCh);
        if (!hasEmph)
            return;
    }

    lineLen = lineEnd - lineStart;
    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch + lineStart;

    kind = MdClassifyLine(text, lineLen);

    if (kind == kLine_Plain)
    {
        for (i = 0; i < lineLen; i++)
        {
            if (text[i] == '*' || text[i] == '_')
            {
                hasEmphasis = true;
                break;
            }
        }
        if (!hasEmphasis)
        {
            TextStyle current;
            short lh, fa;
            HUnlock((Handle)ch);
            TEGetStyle(lineStart, &current, &lh, &fa, doc->te);
            if (current.tsFace == 0 && current.tsSize == MdBaseSize()
                && current.tsFont == MdBaseFont())
                return;
            HLock((Handle)ch);
        }
    }

    HUnlock((Handle)ch);

    if (doc->dirtyLineStart < 0)
    {
        doc->dirtyLineStart = lineStart;
        doc->dirtyLineEnd = lineEnd;
    }
    else
    {
        if (lineStart < doc->dirtyLineStart)
            doc->dirtyLineStart = lineStart;
        if (lineEnd > doc->dirtyLineEnd)
            doc->dirtyLineEnd = lineEnd;
    }
}

/* ---- restyling on idle ---- */

/* Cached line height (uniform across all docs because every run is the
   base font and size). Set on first use; reset by DocSetTextStyle.
   Measured from the font rather than TEGetHeight so an empty document
   still reports the new font's height. */
static short LineHeight(TEHandle te)
{
    if (sCachedLineHeight == 0)
    {
        GrafPtr saved, port = (**te).inPort;
        short f, z;
        Style face;
        FontInfo fi;
        GetPort(&saved);
        SetPort(port);
        f = port->txFont; z = port->txSize; face = port->txFace;
        TextFont(MdBaseFont());
        TextSize(MdBaseSize());
        TextFace(0);
        GetFontInfo(&fi);
        TextFont(f); TextSize(z); TextFace(face);
        SetPort(saved);
        sCachedLineHeight = fi.ascent + fi.descent + fi.leading;
        if (sCachedLineHeight <= 0)
            sCachedLineHeight = TEGetHeight(1, 0, te);
    }
    return sCachedLineHeight;
}

static short LineIndexForOffset(DocState *doc, short offset)
{
    short n = (**doc->te).nLines;
    short i;
    if (n <= 0)
        return 0;
    for (i = 0; i < n; i++)
    {
        if ((**doc->te).lineStarts[i + 1] > offset)
            return i;
    }
    return n - 1;
}

void DocFlushRestyle(DocState *doc)
{
    short start, end, lineStart, lineEnd;
    short startLineIdx;
    CharsHandle ch;
    char *text;
    GrafPtr savedPort;
    RgnHandle savedClip;
    RgnHandle emptyRgn;
    Rect drawRect;
    Rect viewR;
    short topY;

    if (doc->dirtyLineStart < 0)
        return;

    {
        short teLen = (**doc->te).teLength;
        if (doc->dirtyLineStart > teLen)
            doc->dirtyLineStart = teLen;
        if (doc->dirtyLineEnd > teLen)
            doc->dirtyLineEnd = teLen;
    }

    /* Renumber any ordered list that overlaps the dirty range. Lists
       whose numbers already match the expected sequence are a no-op;
       the call only writes when a delete or insert disturbed them.
       This is the "delete" half of smart-renumber -- the insert half
       is triggered explicitly from HandleReturnKey. Done before the
       restyle pass so the restyled lines see the correct text.

       Always restore the TE selection after the call, even when the
       totals cancel to zero: individual TEDelete/TEInsert pairs leave
       the caret parked on the last-edited digit run otherwise. */
    {
        short selStart = (**doc->te).selStart;
        short selEnd   = (**doc->te).selEnd;
        short origStart = selStart, origEnd = selEnd;
        short anchor    = doc->selAnchor;
        Boolean anchorEqStart = (anchor == origStart);
        Boolean anchorEqEnd   = (anchor == origEnd);
        long  delta;

        delta = MdRenumberOrderedList(doc->te, doc->dirtyLineStart,
                                      &selStart, &selEnd);
        if (delta != 0) {
            short teLen = (**doc->te).teLength;
            doc->dirtyLineEnd += (short)delta;
            if (doc->dirtyLineEnd > teLen)   doc->dirtyLineEnd = teLen;
            if (doc->dirtyLineEnd < doc->dirtyLineStart)
                doc->dirtyLineEnd = doc->dirtyLineStart;
        }
        TESetSelect(selStart, selEnd, doc->te);
        if      (anchorEqStart) doc->selAnchor = selStart;
        else if (anchorEqEnd)   doc->selAnchor = selEnd;
        else                    doc->selAnchor = selStart;
    }

    start = doc->dirtyLineStart;
    end = doc->dirtyLineEnd;
    doc->dirtyLineStart = doc->dirtyLineEnd = -1;

    if (!doc->styled)
        return;   /* plain text: list renumbering only */

    startLineIdx = LineIndexForOffset(doc, start);

    GetPort(&savedPort);
    SetPort(doc->window);

    savedClip = NewRgn();
    emptyRgn = NewRgn();
    GetClip(savedClip);
    SetClip(emptyRgn);

    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch;

    lineStart = start;
    while (lineStart > 0 && text[lineStart - 1] != '\r')
        lineStart--;

    while (lineStart <= end)
    {
        short teLen = (**doc->te).teLength;
        lineEnd = lineStart;
        while (lineEnd < teLen && text[lineEnd] != '\r')
            lineEnd++;

        HUnlock((Handle)ch);
        MdRestyleLine(doc->te, lineStart, lineEnd);
        HLock((Handle)ch);
        text = *ch;

        if (lineEnd >= teLen)
            break;
        lineStart = lineEnd + 1;
    }

    HUnlock((Handle)ch);

    /* No TECalText: the restyler only changes faces, and every run is
       the base size, so line heights never shift. */

    SetClip(savedClip);
    DisposeRgn(savedClip);
    DisposeRgn(emptyRgn);

    /* If the restyle pass touched no styles (typical case for typing
       inside a plain paragraph), there's nothing to repaint -- TEKey
       already drew the new glyph into the window. Skip the offscreen
       allocation, TEUpdate, and CopyBits entirely. */
    if (MdConsumeStyleChanges() == 0) {
        SetPort(savedPort);
        return;
    }

    viewR = (**doc->te).viewRect;

    {
        short lh = LineHeight(doc->te);
        short endLineIdx = LineIndexForOffset(doc, end);
        short destTop = (**doc->te).destRect.top;
        short bottomY;

        topY = destTop + (short)((long)startLineIdx * lh);
        bottomY = destTop + (short)((long)(endLineIdx + 1) * lh);

        drawRect.top = topY;
        drawRect.bottom = bottomY;

        if (drawRect.top < viewR.top) drawRect.top = viewR.top;
        if (drawRect.top > viewR.bottom) drawRect.top = viewR.bottom;
        if (drawRect.bottom > viewR.bottom) drawRect.bottom = viewR.bottom;
        if (drawRect.bottom < drawRect.top) drawRect.bottom = drawRect.top;
    }

    drawRect.left = viewR.left;
    drawRect.right = viewR.right;

    if (drawRect.bottom > drawRect.top)
    {
        if (OffscreenBegin(&drawRect)) {
            /* TE saves the GrafPort it was created in (TERec.inPort)
               and draws directly into THAT port -- ignoring the
               current port. Retarget inPort to the offscreen for the
               update, then restore so future events still hit the
               window. */
            GrafPtr origInPort = (**doc->te).inPort;
            (**doc->te).inPort = &gOffscreen.port;
            TEUpdate(&drawRect, doc->te);
            (**doc->te).inPort = origInPort;
            OffscreenCopyAndEnd(doc->window, &drawRect);
        } else {
            /* No memory for offscreen -- fall back to direct draw. */
            EraseRect(&drawRect);
            TEUpdate(&drawRect, doc->te);
        }
    }

    SetPort(savedPort);
}

/* ---- Option-Up / Option-Down line move ---- */

static void MoveLine(DocState *doc, Boolean down)
{
    short pos;
    short curStart, curEnd, otherStart, otherEnd;
    short curLen, otherLen, selOffsetInLine;
    short teLen = (**doc->te).teLength;
    short rangeStart, rangeEnd, newSel;
    CharsHandle ch;
    char *text;
    Handle buf;
    ClipSuppress cs;

    DocBeforeAction(doc);
    pos = (**doc->te).selStart;

    MdFindLineBounds(doc->te, pos, &curStart, &curEnd);

    if (down)
    {
        if (curEnd >= teLen)
            return;
        MdFindLineBounds(doc->te, curEnd + 1, &otherStart, &otherEnd);
    }
    else
    {
        if (curStart == 0)
            return;
        MdFindLineBounds(doc->te, curStart - 1, &otherStart, &otherEnd);
    }

    curLen = curEnd - curStart;
    otherLen = otherEnd - otherStart;
    selOffsetInLine = pos - curStart;
    if (selOffsetInLine > curLen)
        selOffsetInLine = curLen;

    buf = NewHandle((long)curLen + 1 + (long)otherLen);
    if (buf == NULL)
        return;
    HLock(buf);

    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch;

    if (down)
    {
        BlockMoveData(text + otherStart, *buf, otherLen);
        (*buf)[otherLen] = '\r';
        BlockMoveData(text + curStart, *buf + otherLen + 1, curLen);
        rangeStart = curStart;
        rangeEnd = otherEnd;
        newSel = curStart + otherLen + 1 + selOffsetInLine;
    }
    else
    {
        BlockMoveData(text + curStart, *buf, curLen);
        (*buf)[curLen] = '\r';
        BlockMoveData(text + otherStart, *buf + curLen + 1, otherLen);
        rangeStart = otherStart;
        rangeEnd = curEnd;
        newSel = otherStart + selOffsetInLine;
    }

    HUnlock((Handle)ch);

    BeginClipSuppress(&cs, doc->window);

    TESetSelect(rangeStart, rangeEnd, doc->te);
    TEDelete(doc->te);
    TEInsert(*buf, curLen + 1 + otherLen, doc->te);
    TESetSelect(newSel, newSel, doc->te);

    EndClipSuppress(&cs);

    HUnlock(buf);
    DisposeHandle(buf);

    DocCommitEdit(doc, rangeStart, rangeStart + curLen + 1 + otherLen);
}

void DocMoveLineUp(DocState *doc) { MoveLine(doc, false); }
void DocMoveLineDown(DocState *doc) { MoveLine(doc, true); }

/* Insert a copy of the current line below it. Cursor moves to the
   duplicate at the same column. */
void DocDuplicateLine(DocState *doc)
{
    short selStart, selEnd, firstLineStart, lastLineEnd;
    short rangeLen, newSelStart, newSelEnd;
    Handle buf;
    ClipSuppress cs;

    DocBeforeAction(doc);
    selStart = (**doc->te).selStart;
    selEnd   = (**doc->te).selEnd;

    /* Expand to full lines covering the selection (or current line). */
    {
        short dummy;
        MdFindLineBounds(doc->te, selStart, &firstLineStart, &dummy);
        if (selEnd > selStart)
            MdFindLineBounds(doc->te, selEnd - 1, &dummy, &lastLineEnd);
        else
            lastLineEnd = dummy;
    }

    rangeLen = lastLineEnd - firstLineStart;

    buf = NewHandle((long)rangeLen + 1);
    if (buf == NULL)
        return;
    HLock(buf);
    (*buf)[0] = '\r';
    if (rangeLen > 0)
    {
        CharsHandle ch = TEGetText(doc->te);
        HLock((Handle)ch);
        BlockMoveData(*ch + firstLineStart, *buf + 1, rangeLen);
        HUnlock((Handle)ch);
    }

    BeginClipSuppress(&cs, doc->window);

    TESetSelect(lastLineEnd, lastLineEnd, doc->te);
    TEInsert(*buf, rangeLen + 1, doc->te);

    EndClipSuppress(&cs);

    HUnlock(buf);
    DisposeHandle(buf);

    /* Place cursor/selection on the duplicated copy. */
    newSelStart = lastLineEnd + 1 + (selStart - firstLineStart);
    newSelEnd   = lastLineEnd + 1 + (selEnd   - firstLineStart);
    TESetSelect(newSelStart, newSelEnd, doc->te);
    doc->selAnchor = newSelStart;

    DocCommitEdit(doc, firstLineStart, (**doc->te).teLength);

}

/* ---- Heading toggle ---- */

void DocToggleHeading(DocState *doc, short level)
{
    short selStart, selEnd, lineStart, lineEnd;
    short markerStart, markerEnd, currentLevel;
    short oldPrefixLen, newPrefixLen;
    short targetLevel;
    short i;
    char newPrefix[8];
    CharsHandle ch;
    char *text;
    short newSelStart, newSelEnd;
    ClipSuppress cs;

    if (level < 0 || level > 6) return;
    DocBeforeAction(doc);

    selStart = (**doc->te).selStart;
    selEnd   = (**doc->te).selEnd;
    MdFindLineBounds(doc->te, selStart, &lineStart, &lineEnd);

    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch;

    /* Detect current heading level on this line. */
    i = lineStart;
    while (i < lineEnd && i < lineStart + 3 && text[i] == ' ') i++;
    markerStart = i;
    currentLevel = 0;
    {
        short hashes = 0;
        while (i < lineEnd && text[i] == '#' && hashes < 7) { hashes++; i++; }
        if (hashes >= 1 && hashes <= 6 && i < lineEnd && text[i] == ' ') {
            currentLevel = hashes;
            markerEnd = markerStart + hashes + 1;   /* include the space */
        } else {
            markerEnd = markerStart;
        }
    }
    HUnlock((Handle)ch);

    /* Toggle: same level requested as already on the line -> strip. */
    targetLevel = (level == currentLevel) ? 0 : level;

    newPrefixLen = 0;
    if (targetLevel > 0) {
        short k;
        for (k = 0; k < targetLevel; k++) newPrefix[newPrefixLen++] = '#';
        newPrefix[newPrefixLen++] = ' ';
    }
    oldPrefixLen = markerEnd - markerStart;

    /* If the marker is unchanged, nothing to do. */
    if (newPrefixLen == oldPrefixLen) {
        Boolean same = true;
        if (newPrefixLen > 0) {
            short k;
            HLock((Handle)ch);
            for (k = 0; k < newPrefixLen; k++) {
                if ((*ch)[markerStart + k] != newPrefix[k]) { same = false; break; }
            }
            HUnlock((Handle)ch);
        }
        if (same) return;
    }

    /* Adjust the selection to follow the replacement. */
    {
        short delta = newPrefixLen - oldPrefixLen;
        newSelStart = selStart;
        newSelEnd   = selEnd;
        if (selStart >= markerEnd) newSelStart = selStart + delta;
        else if (selStart > markerStart) newSelStart = markerStart + newPrefixLen;
        if (selEnd >= markerEnd) newSelEnd = selEnd + delta;
        else if (selEnd > markerStart) newSelEnd = markerStart + newPrefixLen;
        if (newSelStart < markerStart) newSelStart = markerStart;
        if (newSelEnd < newSelStart)   newSelEnd   = newSelStart;
    }

    BeginClipSuppress(&cs, doc->window);

    TESetSelect(markerStart, markerEnd, doc->te);
    if (oldPrefixLen > 0) TEDelete(doc->te);
    if (newPrefixLen > 0) TEInsert(newPrefix, newPrefixLen, doc->te);

    TESetSelect(newSelStart, newSelEnd, doc->te);
    doc->selAnchor = newSelStart;

    EndClipSuppress(&cs);

    DocCommitEdit(doc, lineStart, lineEnd + (newPrefixLen - oldPrefixLen));
}

/* ---- Symmetric pair wrap / toggle (Cmd-B, Cmd-I, Cmd-`) ---- */

/* True if the n bytes starting at `start` are all `ch`. */
static Boolean BytesAreAll(TEHandle te, short start, short count, char ch)
{
    CharsHandle h;
    short i;
    Boolean ok = true;
    if (count <= 0) return false;
    if (start < 0 || start + count > (**te).teLength) return false;
    h = TEGetText(te);
    HLock((Handle)h);
    for (i = 0; i < count; i++) {
        if ((*h)[start + i] != ch) { ok = false; break; }
    }
    HUnlock((Handle)h);
    return ok;
}

/* True if position p is exactly `ch` and neither its immediate
   neighbor is `ch` -- used to distinguish a lone `*` (italic) from a
   `**` run (bold) when n==1. */
static Boolean ByteIs(TEHandle te, short p, char ch)
{
    CharsHandle h;
    Boolean ok;
    if (p < 0 || p >= (**te).teLength) return false;
    h = TEGetText(te);
    HLock((Handle)h);
    ok = ((*h)[p] == ch);
    HUnlock((Handle)h);
    return ok;
}

void DocWrapPair(DocState *doc, char ch, short n)
{
    short selStart = (**doc->te).selStart;
    short selEnd   = (**doc->te).selEnd;
    short i;
    char  pair[8];
    Boolean wrappedInside  = false;   /* selection includes markers */
    Boolean wrappedOutside = false;   /* markers sit just outside selection */
    ClipSuppress cs;
    short cursor;
    short lineStart, lineEnd;

    if (n < 1 || n > 4) return;
    for (i = 0; i < n; i++) pair[i] = ch;

    /* Toggle detection -- only when a non-empty selection exists. */
    if (selStart != selEnd) {
        /* Inside: [**bold**] selection, strip the inner markers. */
        if (selEnd - selStart >= 2 * n
            && BytesAreAll(doc->te, selStart,         n, ch)
            && BytesAreAll(doc->te, selEnd - n,       n, ch))
        {
            wrappedInside = true;
            /* For n=1 italic, make sure we didn't match a `**` run. */
            if (n == 1) {
                if (ByteIs(doc->te, selStart + 1, ch)) wrappedInside = false;
                if (ByteIs(doc->te, selEnd   - 2, ch)) wrappedInside = false;
            }
        }
        /* Outside: **|bold|** -- selection holds the content, markers
           sit right next to it. Strip them and keep content selected. */
        if (!wrappedInside
            && BytesAreAll(doc->te, selStart - n,     n, ch)
            && BytesAreAll(doc->te, selEnd,           n, ch))
        {
            wrappedOutside = true;
            if (n == 1) {
                if (ByteIs(doc->te, selStart - 2, ch)) wrappedOutside = false;
                if (ByteIs(doc->te, selEnd   + 1, ch)) wrappedOutside = false;
            }
        }
    }

    DocBeforeAction(doc);

    BeginClipSuppress(&cs, doc->window);

    if (wrappedInside) {
        /* Delete the trailing markers first so positions for the head
           markers don't shift. */
        TESetSelect(selEnd - n, selEnd, doc->te);
        TEDelete(doc->te);
        TESetSelect(selStart, selStart + n, doc->te);
        TEDelete(doc->te);
        TESetSelect(selStart, selEnd - 2 * n, doc->te);
        doc->selAnchor = selStart;
        cursor = selStart;
    } else if (wrappedOutside) {
        TESetSelect(selEnd, selEnd + n, doc->te);
        TEDelete(doc->te);
        TESetSelect(selStart - n, selStart, doc->te);
        TEDelete(doc->te);
        TESetSelect(selStart - n, selEnd - n, doc->te);
        doc->selAnchor = selStart - n;
        cursor = selStart - n;
    } else if (selStart == selEnd) {
        /* Empty selection: insert "<pair><pair>" and park between. */
        TESetSelect(selStart, selStart, doc->te);
        TEInsert(pair, n, doc->te);
        TEInsert(pair, n, doc->te);
        TESetSelect(selStart + n, selStart + n, doc->te);
        doc->selAnchor = selStart + n;
        cursor = selStart + n;
    } else {
        /* Plain wrap -- markers added on both sides, content reselected. */
        TESetSelect(selEnd, selEnd, doc->te);
        TEInsert(pair, n, doc->te);
        TESetSelect(selStart, selStart, doc->te);
        TEInsert(pair, n, doc->te);
        TESetSelect(selStart + n, selEnd + n, doc->te);
        doc->selAnchor = selStart + n;
        cursor = selStart + n;
    }

    EndClipSuppress(&cs);

    MdFindLineBounds(doc->te, cursor, &lineStart, &lineEnd);
    DocCommitEdit(doc, lineStart, lineEnd);
}

/* ---- Cursor movement helpers ---- */

static Boolean IsWordCharDoc(char c)
{
    unsigned char u = (unsigned char)c;
    return (u >= '0' && u <= '9') ||
           (u >= 'A' && u <= 'Z') ||
           (u >= 'a' && u <= 'z') ||
           u >= 0x80;
}

short DocOffsetLeft(DocState *doc, short pos)
{
    (void)doc;
    return (pos > 0) ? pos - 1 : 0;
}

short DocOffsetRight(DocState *doc, short pos)
{
    short teLen = (**doc->te).teLength;
    return (pos < teLen) ? pos + 1 : teLen;
}

short DocOffsetUp(DocState *doc, short pos)
{
    short lineStart, lineEnd, prevLineStart, prevLineEnd, col, prevLen;
    MdFindLineBounds(doc->te, pos, &lineStart, &lineEnd);
    if (lineStart == 0)
        return 0;
    col = pos - lineStart;
    MdFindLineBounds(doc->te, lineStart - 1, &prevLineStart, &prevLineEnd);
    prevLen = prevLineEnd - prevLineStart;
    return prevLineStart + ((col < prevLen) ? col : prevLen);
}

short DocOffsetDown(DocState *doc, short pos)
{
    short lineStart, lineEnd, nextLineStart, nextLineEnd, col, nextLen;
    short teLen = (**doc->te).teLength;
    MdFindLineBounds(doc->te, pos, &lineStart, &lineEnd);
    if (lineEnd >= teLen)
        return teLen;
    col = pos - lineStart;
    MdFindLineBounds(doc->te, lineEnd + 1, &nextLineStart, &nextLineEnd);
    nextLen = nextLineEnd - nextLineStart;
    return nextLineStart + ((col < nextLen) ? col : nextLen);
}

short DocOffsetWordRight(DocState *doc, short pos)
{
    short teLen = (**doc->te).teLength;
    short lineEnd = DocLineEndOffset(doc, pos);
    CharsHandle ch;
    char *text;

    if (pos == lineEnd)
        return (pos < teLen) ? pos + 1 : teLen;

    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch;

    while (pos < lineEnd && !IsWordCharDoc(text[pos]))
        pos++;
    if (pos == lineEnd)
    {
        HUnlock((Handle)ch);
        return pos;
    }
    while (pos < lineEnd && IsWordCharDoc(text[pos]))
        pos++;

    HUnlock((Handle)ch);
    return pos;
}

short DocOffsetWordLeft(DocState *doc, short pos)
{
    short lineStart = DocLineStartOffset(doc, pos);
    CharsHandle ch;
    char *text;

    if (pos == lineStart)
        return (pos > 0) ? pos - 1 : 0;

    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    text = *ch;

    while (pos > lineStart && !IsWordCharDoc(text[pos - 1]))
        pos--;
    if (pos == lineStart)
    {
        HUnlock((Handle)ch);
        return pos;
    }
    while (pos > lineStart && IsWordCharDoc(text[pos - 1]))
        pos--;

    HUnlock((Handle)ch);
    return pos;
}

short DocLineStartOffset(DocState *doc, short pos)
{
    short lineStart, lineEnd;
    MdFindLineBounds(doc->te, pos, &lineStart, &lineEnd);
    return lineStart;
}

short DocLineEndOffset(DocState *doc, short pos)
{
    short lineStart, lineEnd;
    MdFindLineBounds(doc->te, pos, &lineStart, &lineEnd);
    return lineEnd;
}

void DocMoveCursorTo(DocState *doc, short newOffset, Boolean extending)
{
    short teLen = (**doc->te).teLength;
    if (newOffset < 0)
        newOffset = 0;
    if (newOffset > teLen)
        newOffset = teLen;

    if (extending)
    {
        short anchor = doc->selAnchor;
        short lo = (anchor < newOffset) ? anchor : newOffset;
        short hi = (anchor > newOffset) ? anchor : newOffset;
        TESetSelect(lo, hi, doc->te);
    }
    else
    {
        TESetSelect(newOffset, newOffset, doc->te);
        doc->selAnchor = newOffset;
    }
    TESelView(doc->te);
    DocAdjustScrollbar(doc);
}

/* ---- Indent / Outdent ---- */

static void IndentRange(DocState *doc, Boolean indent)
{
    short selStart, selEnd;
    Boolean isSelection;
    short firstLs, firstLe, lastLs, lastLe;
    short endProbe, firstLineStart, lastLineEnd;
    short pos;
    short totalDelta = 0;
    short newStart, newEnd;
    ClipSuppress cs;

    DocBeforeAction(doc);
    selStart = (**doc->te).selStart;
    selEnd = (**doc->te).selEnd;
    isSelection = (selStart != selEnd);

    MdFindLineBounds(doc->te, selStart, &firstLs, &firstLe);
    endProbe = isSelection ? ((selEnd > selStart) ? selEnd - 1 : selEnd) : selStart;
    MdFindLineBounds(doc->te, endProbe, &lastLs, &lastLe);

    firstLineStart = firstLs;
    lastLineEnd = lastLe;

    BeginClipSuppress(&cs, doc->window);

    pos = lastLs;
    for (;;)
    {
        if (indent)
        {
            char tab = '\t';
            TESetSelect(pos, pos, doc->te);
            TEInsert(&tab, 1, doc->te);
            totalDelta++;
        }
        else
        {
            CharsHandle ch = TEGetText(doc->te);
            char c0;
            HLock((Handle)ch);
            c0 = (*ch)[pos];
            HUnlock((Handle)ch);
            if (c0 == '\t' || c0 == ' ')
            {
                TESetSelect(pos, pos + 1, doc->te);
                TEDelete(doc->te);
                totalDelta--;
            }
        }

        if (pos == firstLineStart)
            break;
        {
            short prevLs, prevLe;
            MdFindLineBounds(doc->te, pos - 1, &prevLs, &prevLe);
            pos = prevLs;
        }
    }

    EndClipSuppress(&cs);

    if (totalDelta == 0)
    {
        SysBeep(1);
        return;
    }

    if (isSelection)
    {
        newStart = firstLineStart;
        newEnd = selEnd + totalDelta;
    }
    else if (indent)
    {
        newStart = selStart + 1;
        newEnd = newStart;
    }
    else
    {
        newStart = (selStart > firstLineStart) ? selStart - 1 : firstLineStart;
        newEnd = newStart;
    }
    if (newStart < 0)
        newStart = 0;
    if (newEnd < firstLineStart)
        newEnd = firstLineStart;

    TESetSelect(newStart, newEnd, doc->te);
    doc->selAnchor = newStart;

    DocCommitEdit(doc, firstLineStart, lastLineEnd + totalDelta);
}

void DocIndentLine(DocState *doc) { IndentRange(doc, true); }
void DocOutdentLine(DocState *doc) { IndentRange(doc, false); }

/* ---- Toggle blockquote ---- */

void DocToggleBlockquote(DocState *doc)
{
    short selStart, selEnd;
    Boolean isSelection;
    short firstLs, firstLe, lastLs, lastLe;
    short firstLineStart, lastLineEnd;
    short endProbe;
    short pos;
    short totalDelta = 0;
    short newStart, newEnd;
    Boolean addQuote;
    ClipSuppress cs;

    DocBeforeAction(doc);
    selStart = (**doc->te).selStart;
    selEnd   = (**doc->te).selEnd;
    isSelection = (selStart != selEnd);

    MdFindLineBounds(doc->te, selStart, &firstLs, &firstLe);
    endProbe = isSelection ? ((selEnd > selStart) ? selEnd - 1 : selEnd) : selStart;
    MdFindLineBounds(doc->te, endProbe, &lastLs, &lastLe);

    firstLineStart = firstLs;
    lastLineEnd    = lastLe;

    /* Direction follows the FIRST line: blockquote -> strip from all,
       non-quote -> add to all. Makes the result uniform across a
       mixed selection. */
    {
        CharsHandle ch = TEGetText(doc->te);
        Boolean firstIsQuote = false;
        short i;
        HLock((Handle)ch);
        i = firstLs;
        while (i < firstLe && i < firstLs + 3 && (*ch)[i] == ' ') i++;
        if (i < firstLe && (*ch)[i] == '>') firstIsQuote = true;
        HUnlock((Handle)ch);
        addQuote = !firstIsQuote;
    }

    BeginClipSuppress(&cs, doc->window);

    /* Walk lines back to front so earlier line positions stay valid. */
    pos = lastLs;
    for (;;) {
        if (addQuote) {
            TESetSelect(pos, pos, doc->te);
            TEInsert("> ", 2, doc->te);
            totalDelta += 2;
        } else {
            CharsHandle ch = TEGetText(doc->te);
            short i, removeStart, removeLen;
            short ls, le;
            MdFindLineBounds(doc->te, pos, &ls, &le);
            HLock((Handle)ch);
            i = pos;
            while (i < le && i < pos + 3 && (*ch)[i] == ' ') i++;
            removeStart = i;
            removeLen = 0;
            if (i < le && (*ch)[i] == '>') {
                removeLen = 1;
                i++;
                if (i < le && (*ch)[i] == ' ') removeLen++;
            }
            HUnlock((Handle)ch);
            if (removeLen > 0) {
                TESetSelect(removeStart, removeStart + removeLen, doc->te);
                TEDelete(doc->te);
                totalDelta -= removeLen;
            }
        }

        if (pos == firstLineStart) break;
        {
            short prevLs, prevLe;
            MdFindLineBounds(doc->te, pos - 1, &prevLs, &prevLe);
            pos = prevLs;
        }
    }

    EndClipSuppress(&cs);

    if (isSelection) {
        newStart = firstLineStart;
        newEnd   = selEnd + totalDelta;
    } else {
        /* No selection: shift the single caret position by however
           much we added/removed on its line. */
        newStart = selStart + (addQuote ? 2 : totalDelta);
        if (newStart < firstLineStart) newStart = firstLineStart;
        newEnd = newStart;
    }
    if (newStart < 0)        newStart = 0;
    if (newEnd < newStart)   newEnd   = newStart;

    TESetSelect(newStart, newEnd, doc->te);
    doc->selAnchor = newStart;

    DocCommitEdit(doc, firstLineStart, lastLineEnd + totalDelta);
}

/* ---- I-beam cursor ---- */

void DocAdjustCursor(void)
{
    DocState *doc = DocActive();
    Point mouse;
    GrafPtr savedPort;
    WindowPtr w;
    Rect viewR;
    CursHandle iBeam;

    if (doc == NULL || doc->window == NULL)
    {
        InitCursor();
        return;
    }
    w = doc->window;
    GetPort(&savedPort);
    SetPort(w);
    GetMouse(&mouse);
    viewR = (**doc->te).viewRect;
    if (PtInRect(mouse, &viewR))
    {
        iBeam = GetCursor(iBeamCursor);
        if (iBeam)
            SetCursor(*iBeam);
        else
            InitCursor();
    }
    else
    {
        InitCursor();
    }
    SetPort(savedPort);
}

/* ---- Undo ----

   Up to kUndoLevels steps per document. A step is the difference
   between the text before and after an action or typing burst: where
   they differ, and the bytes there in each. That is a few bytes for
   typing, where a copy of the text per step would cost up to 32K.

   Nothing has to report what it changed. undoBase is a copy of the text
   as of the last time the history was brought up to date; comparing it
   with the text finds the change. DocBeforeAction / DocBeforeTyping do
   that before each new action, and Undo and Redo before they start, so
   the steps always lead back from the text as it is now. That holds
   even for a change no one announced (the idle-time list renumbering),
   which becomes part of the step it follows or a step of its own. */

/* Most bytes of old and new text kept in a document's undo steps. Older
   steps are dropped to stay under it; the newest is kept regardless. */
#define kUndoMaxBytes (32L * 1024L)

static void SyncUndoMenu(DocState *doc)
{
    MenuHandle m = GetMenuHandle(kUndoMenuID);
    if (m == NULL)
        return;
    if (doc->undoCount > 0 || doc->undoArmed)
        EnableItem(m, kUndoMenuItem);
    else
        DisableItem(m, kUndoMenuItem);
    if (doc->redoCount > 0)
        EnableItem(m, kRedoMenuItem);
    else
        DisableItem(m, kRedoMenuItem);
}

static void DropOldestStep(UndoStep *stack, short *count)
{
    short i;
    if (*count <= 0)
        return;
    if (stack[0].bytes != NULL)
        DisposeHandle(stack[0].bytes);
    for (i = 1; i < *count; i++)
        stack[i - 1] = stack[i];
    (*count)--;
}

static void ClearSteps(UndoStep *stack, short *count)
{
    while (*count > 0)
    {
        (*count)--;
        if (stack[*count].bytes != NULL)
            DisposeHandle(stack[*count].bytes);
    }
}

static void PushStep(UndoStep *stack, short *count, const UndoStep *step)
{
    if (*count == kUndoLevels)
        DropOldestStep(stack, count);
    stack[(*count)++] = *step;
}

/* Bytes a and b have in common at the front, up to max. Both start at
   an even address (they are handles), so compare a long at a time: this
   runs over the whole text at the start of every typed word. */
static long CommonPrefix(const unsigned char *a, const unsigned char *b,
                         long max)
{
    long n = 0;
    while (n + 4 <= max
           && *(const unsigned long *)(a + n) == *(const unsigned long *)(b + n))
        n += 4;
    while (n < max && a[n] == b[n])
        n++;
    return n;
}

/* Bytes in common at the back; aEnd and bEnd point just past the ends.
   A 68000 can't read a long at an odd address, so go a long at a time
   only if the two ends can be brought to even addresses together. */
static long CommonSuffix(const unsigned char *aEnd, const unsigned char *bEnd,
                         long max)
{
    long n = 0;
    if ((((unsigned long)aEnd ^ (unsigned long)bEnd) & 1) == 0)
    {
        if (((unsigned long)aEnd & 1) && max > 0 && aEnd[-1] == bEnd[-1])
            n = 1;
        if ((((unsigned long)aEnd - n) & 1) == 0)
            while (n + 4 <= max
                   && *(const unsigned long *)(aEnd - n - 4)
                      == *(const unsigned long *)(bEnd - n - 4))
                n += 4;
    }
    while (n < max && aEnd[-1 - n] == bEnd[-1 - n])
        n++;
    return n;
}

static Handle SnapshotText(DocState *doc, short *outLen)
{
    short len = (**doc->te).teLength;
    Handle h = NewHandle(len);
    if (h == NULL)
        return NULL;
    if (len > 0)
        BlockMoveData(*TEGetText(doc->te), *h, len);
    if (outLen)
        *outLen = len;
    return h;
}

/* Bring the history up to date: if the text (or the line endings) no
   longer match undoBase, push the difference as a step and empty the
   redo stack, then make undoBase match again. If memory runs out the
   history is given up, oldest steps first, rather than left wrong. */
static void UndoRecord(DocState *doc)
{
    TEHandle te = doc->te;
    long curLen, baseLen, max, pre, suf, oldMid, newMid;
    const unsigned char *base, *cur;

    if (doc->undoBase == NULL)
        return;
    curLen = (**te).teLength;
    baseLen = doc->undoBaseLen;
    max = (curLen < baseLen) ? curLen : baseLen;
    base = (const unsigned char *)*doc->undoBase;
    cur = (const unsigned char *)*TEGetText(te);
    pre = CommonPrefix(base, cur, max);
    suf = CommonSuffix(base + baseLen, cur + curLen, max - pre);
    oldMid = baseLen - pre - suf;
    newMid = curLen - pre - suf;
    if (oldMid == 0 && newMid == 0 && doc->undoLE == doc->leKind)
        return;

    ClearSteps(doc->redo, &doc->redoCount);
    {
        UndoStep step;
        Boolean ok = true;

        step.bytes = NULL;
        if (oldMid + newMid > 0)
        {
            step.bytes = NewHandle(oldMid + newMid);
            while (step.bytes == NULL && doc->undoCount > 0)
            {
                DropOldestStep(doc->undo, &doc->undoCount);
                step.bytes = NewHandle(oldMid + newMid);
            }
            if (step.bytes != NULL)
            {
                /* NewHandle may have moved things: look both up again. */
                BlockMoveData(*doc->undoBase + pre, *step.bytes, oldMid);
                BlockMoveData(*TEGetText(te) + pre, *step.bytes + oldMid,
                              newMid);
            }
            else
                ok = false;   /* this change is lost, and with it the
                                 way back to anything older (all gone) */
        }
        if (ok)
        {
            long total = 0;
            short i;
            step.at = (short)pre;
            step.oldLen = (short)oldMid;
            step.newLen = (short)newMid;
            step.selStart = doc->undoSelStart;
            step.selEnd = doc->undoSelEnd;
            step.oldLE = doc->undoLE;
            step.newLE = doc->leKind;
            PushStep(doc->undo, &doc->undoCount, &step);
            for (i = 0; i < doc->undoCount; i++)
                total += (long)doc->undo[i].oldLen + doc->undo[i].newLen;
            while (doc->undoCount > 1 && total > kUndoMaxBytes)
            {
                total -= (long)doc->undo[0].oldLen + doc->undo[0].newLen;
                DropOldestStep(doc->undo, &doc->undoCount);
            }
        }
    }

    SetHandleSize(doc->undoBase, curLen);
    while (MemError() != noErr && doc->undoCount > 0)
    {
        DropOldestStep(doc->undo, &doc->undoCount);
        SetHandleSize(doc->undoBase, curLen);
    }
    if (MemError() != noErr)
    {
        DisposeHandle(doc->undoBase);
        doc->undoBase = NULL;
        return;
    }
    BlockMoveData(*TEGetText(te), *doc->undoBase, curLen);
    doc->undoBaseLen = (short)curLen;
    doc->undoLE = doc->leKind;
}

/* An action is about to change the document. */
static void SaveUndoSnapshot(DocState *doc)
{
    UndoRecord(doc);
    if (doc->undoBase == NULL)
    {
        /* First edit, or memory ran out last time: start afresh. */
        ClearSteps(doc->undo, &doc->undoCount);
        doc->undoBase = SnapshotText(doc, &doc->undoBaseLen);
        doc->undoLE = doc->leKind;
    }
    ClearSteps(doc->redo, &doc->redoCount);
    doc->undoSelStart = (**doc->te).selStart;
    doc->undoSelEnd = (**doc->te).selEnd;
    doc->undoArmed = (doc->undoBase != NULL);
    SyncUndoMenu(doc);
}

void DocBeforeAction(DocState *doc)
{
    SaveUndoSnapshot(doc);
    doc->inTypingRun = false;
}
void DocBeforeTyping(DocState *doc)
{
    if (!doc->inTypingRun)
    {
        SaveUndoSnapshot(doc);
        doc->inTypingRun = true;
    }
}
void DocBreakTypingRun(DocState *doc) { doc->inTypingRun = false; }

void DocClearUndo(DocState *doc)
{
    ClearSteps(doc->undo, &doc->undoCount);
    ClearSteps(doc->redo, &doc->redoCount);
    if (doc->undoBase)
    {
        DisposeHandle(doc->undoBase);
        doc->undoBase = NULL;
    }
    doc->undoArmed = false;
    doc->inTypingRun = false;
    SyncUndoMenu(doc);
}

/* Undo `step` (or do it again): swap its bytes into undoBase, which
   matches the text, and give TextEdit the result. False, with nothing
   changed, if there's no memory for it. */
static Boolean ApplyStep(DocState *doc, const UndoStep *step, Boolean redo)
{
    short rmLen = redo ? step->oldLen : step->newLen;
    short insLen = redo ? step->newLen : step->oldLen;
    long insOff = redo ? step->oldLen : 0;
    long baseLen = doc->undoBaseLen;
    long newLen = baseLen - rmLen + insLen;
    Handle base = doc->undoBase;
    short selStart, selEnd;
    ClipSuppress cs;

    if (newLen > baseLen)
    {
        SetHandleSize(base, newLen);
        if (MemError() != noErr)
            return false;
    }
    BlockMoveData(*base + step->at + rmLen, *base + step->at + insLen,
                  baseLen - step->at - rmLen);
    if (insLen > 0)
        BlockMoveData(*step->bytes + insOff, *base + step->at, insLen);
    if (newLen < baseLen)
        SetHandleSize(base, newLen);
    doc->undoBaseLen = (short)newLen;

    /* Undo puts the selection back as it was before the change; redo
       leaves the caret after the text it put back. */
    if (redo)
        selStart = selEnd = step->at + step->newLen;
    else
    {
        selStart = step->selStart;
        selEnd = step->selEnd;
    }

    BeginClipSuppress(&cs, doc->window);
    HLock(base);
    TESetText(*base, newLen, doc->te);
    HUnlock(base);
    TESetSelect(selStart, selEnd, doc->te);
    doc->selAnchor = selStart;
    doc->leKind = redo ? step->newLE : step->oldLE;
    doc->undoLE = doc->leKind;
    doc->undoSelStart = selStart;
    doc->undoSelEnd = selEnd;
    /* The whole text is restyled here; a restyle left over from before
       would also renumber lists, changing the text behind our back. */
    doc->dirtyLineStart = doc->dirtyLineEnd = -1;
    MdStyleAll(doc->te, doc->styled);
    TESelView(doc->te);   /* show where the change was */
    EndClipSuppress(&cs);

    doc->inTypingRun = false;
    doc->dirty = true;
    DocUpdateTitle(doc);
    DocAdjustScrollbar(doc);

    /* Wipe the view region so removed glyphs don't leave ghosts; the
       chrome will repaint from the InvalRect-scheduled updateEvt. */
    {
        GrafPtr savedPort;
        Rect viewR = (**doc->te).viewRect;
        GetPort(&savedPort);
        SetPort(doc->window);
        EraseRect(&viewR);
        TEUpdate(&viewR, doc->te);
        InvalRect(&doc->window->portRect);
        SetPort(savedPort);
    }
    return true;
}

static void UndoOrRedo(DocState *doc, Boolean redo)
{
    UndoStep *from, *to;
    short *fromCount, *toCount;
    UndoStep step;

    if (doc == NULL)
    {
        SysBeep(1);
        return;
    }
    /* Whatever has been typed since the last step is the newest one.
       (Recording it empties the redo stack, so Redo then has nothing.) */
    UndoRecord(doc);
    doc->undoArmed = false;

    from = redo ? doc->redo : doc->undo;
    fromCount = redo ? &doc->redoCount : &doc->undoCount;
    to = redo ? doc->undo : doc->redo;
    toCount = redo ? &doc->undoCount : &doc->redoCount;

    if (doc->undoBase == NULL)
    {
        ClearSteps(doc->undo, &doc->undoCount);
        ClearSteps(doc->redo, &doc->redoCount);
    }
    if (*fromCount == 0)
    {
        SysBeep(1);
        SyncUndoMenu(doc);
        return;
    }
    step = from[*fromCount - 1];
    if ((long)step.at + (redo ? step.oldLen : step.newLen) > doc->undoBaseLen)
    {
        /* Doesn't fit the text: the history is wrong. Can't happen, but
           applying it would write outside the text. */
        DocClearUndo(doc);
        SysBeep(1);
        return;
    }
    if (!ApplyStep(doc, &step, redo))
    {
        SysBeep(1);
        SyncUndoMenu(doc);
        return;
    }
    (*fromCount)--;
    PushStep(to, toCount, &step);
    SyncUndoMenu(doc);
}

void DocUndo(DocState *doc) { UndoOrRedo(doc, false); }
void DocRedo(DocState *doc) { UndoOrRedo(doc, true); }

/* ---- File > Revert to Saved ---- */

Boolean DocRevert(DocState *doc)
{
    Handle data = NULL;
    LineEndKind le;
    long folded = 0, len;
    OSErr err;
    short topOffset;
    long remainder;
    Rect destR, viewR;
    GrafPtr savedPort;
    RgnHandle savedClip, emptyRgn;

    if (doc == NULL || !doc->hasFile)
        return false;

    ParamText(doc->fileName, "\p", "\p", "\p");
    InitCursor();
    if (CautionAlert(kRevertALRT, NULL) != 1)
        return false;

    err = FileIOReadDoc(doc->vRefNum, doc->dirID, doc->fileName,
                        &data, &le, &folded);
    if (err != noErr)
    {
        ShowError(err == -1 ? kErrTooBig : kErrCantOpen);
        return false;
    }
    len = GetHandleSize(data);
    if (len > kMdMaxFileBytes)
    {
        DisposeHandle(data);
        ShowError(kErrTooBig);
        return false;
    }

    GetPort(&savedPort);
    SetPort(doc->window);
    savedClip = NewRgn();
    emptyRgn = NewRgn();
    GetClip(savedClip);
    SetClip(emptyRgn);

    /* Stay at about the same place in the text. */
    topOffset = TopAnchor(doc, LineHeight(doc->te), &remainder);

    HLock(data);
    TESetText(*data, len, doc->te);
    HUnlock(data);
    DisposeHandle(data);

    doc->leKind = le;
    doc->dirty = false;
    doc->dirtyLineStart = doc->dirtyLineEnd = -1;
    DocClearUndo(doc);
    doc->styled = (len < PrefsStyleLimitBytes());
    MdStyleAll(doc->te, doc->styled);
    TESetSelect(0, 0, doc->te);
    doc->selAnchor = 0;

    ComputeTERects(doc->window, &destR, &viewR);
    (**doc->te).destRect = destR;
    (**doc->te).viewRect = viewR;
    TECalText(doc->te);
    if (topOffset > (short)len)
        topOffset = (short)len;
    ScrollToAnchor(doc, topOffset, remainder);

    SetClip(savedClip);
    DisposeRgn(savedClip);
    DisposeRgn(emptyRgn);

    DocUpdateTitle(doc);
    DocAdjustScrollbar(doc);
    EraseRect(&doc->window->portRect);
    InvalRect(&doc->window->portRect);
    SetPort(savedPort);

    if (folded > 0)
        ShowError(kErrFolded);
    return true;
}

/* ---- Edit > Find / Replace ---- */

/* Case folding for "Match case" off: ASCII plus the Mac Roman accented
   letters, so "É" finds "é". */
static unsigned char gFold[256];
static Boolean gFoldReady = false;

static void InitFold(void)
{
    static const unsigned char pairs[][2] = {
        {0x87,0xE7},{0x88,0xCB},{0x89,0xE5},{0x8A,0x80},{0x8B,0xCC},
        {0x8C,0x81},{0x8D,0x82},{0x8E,0x83},{0x8F,0xE9},{0x90,0xE6},
        {0x91,0xE8},{0x92,0xEA},{0x93,0xED},{0x94,0xEB},{0x95,0xEC},
        {0x96,0x84},{0x97,0xEE},{0x98,0xF1},{0x99,0xEF},{0x9A,0x85},
        {0x9B,0xCD},{0x9C,0xF2},{0x9D,0xF4},{0x9E,0xF3},{0x9F,0x86},
        {0xBE,0xAE},{0xBF,0xAF},{0xCF,0xCE},{0xD8,0xD9}
    };
    short i;
    for (i = 0; i < 256; i++)
        gFold[i] = (i >= 'a' && i <= 'z') ? (unsigned char)(i - 32)
                                          : (unsigned char)i;
    for (i = 0; i < (short)(sizeof(pairs) / sizeof(pairs[0])); i++)
        gFold[pairs[i][0]] = pairs[i][1];
    gFoldReady = true;
}

/* Does `pat` match the `len`-byte text at offset i? The caller makes
   sure it fits (0 <= i <= len - pat[0]). */
static Boolean MatchAt(const unsigned char *text, short len, short i,
                       ConstStr255Param pat, short flags)
{
    short n = pat[0], k;
    const unsigned char *t = text + i, *p = pat + 1;

    if (flags & kFindMatchCase)
    {
        for (k = 0; k < n; k++)
            if (t[k] != p[k]) return false;
    }
    else
    {
        for (k = 0; k < n; k++)
            if (gFold[t[k]] != gFold[p[k]]) return false;
    }
    if (flags & kFindWholeWord)
    {
        /* Only an end of the match that is a word character has to sit
           on a word boundary, so "*foo" is still found in "a*foo". */
        if (i > 0 && IsWordCharDoc((char)t[0])
            && IsWordCharDoc((char)t[-1]))
            return false;
        if (i + n < len && IsWordCharDoc((char)t[n - 1])
            && IsWordCharDoc((char)t[n]))
            return false;
    }
    return true;
}

/* Offset of the next match at or after `from`, wrapping to the top; or,
   searching backward, of the last match that starts before `from`,
   wrapping to the bottom. -1 if none. */
static short FindFrom(TEHandle te, ConstStr255Param pat, short flags,
                      short from)
{
    short n = pat[0], len = (**te).teLength, i, last, found = -1;
    CharsHandle ch;
    const unsigned char *text;

    if (!gFoldReady) InitFold();
    if (n == 0 || n > len)
        return -1;
    last = len - n;   /* last offset a match can start at */
    ch = TEGetText(te);
    HLock((Handle)ch);
    text = (const unsigned char *)*ch;
    if (flags & kFindBackward)
    {
        for (i = (from - 1 < last) ? from - 1 : last; i >= 0; i--)
            if (MatchAt(text, len, i, pat, flags)) { found = i; break; }
        if (found < 0)
            for (i = last; i >= from && i >= 0; i--)
                if (MatchAt(text, len, i, pat, flags)) { found = i; break; }
    }
    else
    {
        for (i = from; i <= last; i++)
            if (MatchAt(text, len, i, pat, flags)) { found = i; break; }
        if (found < 0)
            for (i = 0; i < from && i <= last; i++)
                if (MatchAt(text, len, i, pat, flags)) { found = i; break; }
    }
    HUnlock((Handle)ch);
    return found;
}

Boolean DocFindNext(DocState *doc, ConstStr255Param pat, short flags)
{
    short at;
    if (doc == NULL)
        return false;
    at = FindFrom(doc->te, pat, flags,
                  (flags & kFindBackward) ? (**doc->te).selStart
                                          : (**doc->te).selEnd);
    if (at < 0)
        return false;
    DocBreakTypingRun(doc);
    TESetSelect(at, at + pat[0], doc->te);
    doc->selAnchor = at;
    TESelView(doc->te);
    DocAdjustScrollbar(doc);
    return true;
}

static Boolean SelectionMatches(DocState *doc, ConstStr255Param pat,
                                short flags)
{
    short s0 = (**doc->te).selStart, s1 = (**doc->te).selEnd;
    CharsHandle ch;
    Boolean ok;
    if (!gFoldReady) InitFold();
    if (pat[0] == 0 || s1 - s0 != pat[0])
        return false;
    ch = TEGetText(doc->te);
    HLock((Handle)ch);
    ok = MatchAt((const unsigned char *)*ch, (**doc->te).teLength, s0,
                 pat, flags);
    HUnlock((Handle)ch);
    return ok;
}

Boolean DocReplaceSelection(DocState *doc, ConstStr255Param pat,
                            ConstStr255Param repl, short flags)
{
    short s0, ls, le, dummy, end;
    ClipSuppress cs;

    if (doc == NULL || !SelectionMatches(doc, pat, flags))
        return false;
    if ((long)(**doc->te).teLength - pat[0] + repl[0] > kMdMaxFileBytes)
    {
        SysBeep(1);
        return false;
    }
    s0 = (**doc->te).selStart;
    DocBeforeAction(doc);
    BeginClipSuppress(&cs, doc->window);
    TEDelete(doc->te);
    if (repl[0] > 0)
        TEInsert((Ptr)(repl + 1), repl[0], doc->te);
    EndClipSuppress(&cs);
    end = s0 + repl[0];
    doc->selAnchor = end;
    MdFindLineBounds(doc->te, s0, &ls, &dummy);
    MdFindLineBounds(doc->te, end, &dummy, &le);
    DocCommitEdit(doc, ls, le);
    return true;
}

long DocReplaceAll(DocState *doc, ConstStr255Param pat,
                   ConstStr255Param repl, short flags)
{
    TEHandle te;
    CharsHandle ch;
    const unsigned char *text;
    short n = pat[0], r = repl[0], len, i, caret;
    long count = 0, newLen;
    Handle out;
    char *o;
    GrafPtr savedPort;
    RgnHandle savedClip, emptyRgn;

    if (doc == NULL || n == 0)
        return 0;
    if (!gFoldReady) InitFold();
    te = doc->te;
    len = (**te).teLength;

    ch = TEGetText(te);
    HLock((Handle)ch);
    text = (const unsigned char *)*ch;
    for (i = 0; i <= len - n; )
    {
        if (MatchAt(text, len, i, pat, flags)) { count++; i += n; }
        else i++;
    }
    HUnlock((Handle)ch);
    if (count == 0)
        return 0;
    newLen = (long)len + count * (long)(r - n);
    if (newLen > kMdMaxFileBytes)
        return -1;

    out = NewHandle(newLen > 0 ? newLen : 1);
    if (out == NULL)
        return -1;
    HLock(out);
    o = *out;
    HLock((Handle)ch);
    text = (const unsigned char *)*ch;
    for (i = 0; i < len; )
    {
        if (i <= len - n && MatchAt(text, len, i, pat, flags))
        {
            BlockMoveData(repl + 1, o, r);
            o += r;
            i += n;
        }
        else
            *o++ = text[i++];
    }
    HUnlock((Handle)ch);

    DocBeforeAction(doc);   /* one undo step for the whole thing */
    caret = (**te).selStart;

    GetPort(&savedPort);
    SetPort(doc->window);
    savedClip = NewRgn();
    emptyRgn = NewRgn();
    GetClip(savedClip);
    SetClip(emptyRgn);

    TESetText(*out, newLen, te);
    HUnlock(out);
    DisposeHandle(out);
    doc->dirtyLineStart = doc->dirtyLineEnd = -1;
    MdStyleAll(te, doc->styled);
    if (caret > (short)newLen)
        caret = (short)newLen;
    TESetSelect(caret, caret, te);
    doc->selAnchor = caret;

    SetClip(savedClip);
    DisposeRgn(savedClip);
    DisposeRgn(emptyRgn);

    DocMarkDirty(doc);
    DocAdjustScrollbar(doc);
    EraseRect(&doc->window->portRect);
    InvalRect(&doc->window->portRect);
    SetPort(savedPort);
    return count;
}
