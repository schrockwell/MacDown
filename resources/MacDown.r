#include "Windows.r"
#include "Menus.r"
#include "Dialogs.r"
#include "Processes.r"
#include "Finder.r"
#include "Types.r"

/* 'vers' resource and the 'MDED' owner string; generated from VERSION. */
#include "version.r"

/* ---- Main document window ---- */

resource 'WIND' (128, "MacDown") {
    { 80, 56, 270, 456 },    /* 400x190 — small enough to leave room, top=80 */
    zoomDocProc,
    invisible,
    goAway,
    0x0,
    "untitled",
    noAutoCenter
};

/* ---- Menu bar ---- */

resource 'MBAR' (128) {
    { 128, 129, 130, 131, 133, 135, 132 }
};

resource 'MENU' (128, "Apple") {
    128, textMenuProc, allEnabled, enabled,
    apple,
    {
        "About MacDown\0xC9",         noIcon, noKey,  noMark, plain;
        "Keyboard Shortcuts\0xC9",   noIcon, noKey,  noMark, plain;
        "-",                         noIcon, noKey,  noMark, plain;
    }
};

resource 'MENU' (129, "File") {
    129, textMenuProc, allEnabled, enabled,
    "File",
    {
        "New",                    noIcon, "N",    noMark, plain;
        "Open\0xC9",              noIcon, "O",    noMark, plain;
        /* Submenu: key byte 0x1B marks a hierarchical item and the
           mark byte is the submenu's MENU ID (134). Written as a
           literal -- Multiversal's `hierarchicalMenu` constant is
           defined as "\0x$1B", which Rez compiles to 0x01. */
        "Open Recent",            noIcon, "\0x1B", "\0x86", plain;
        "-",                      noIcon, noKey,  noMark, plain;
        "Close",                  noIcon, "W",    noMark, plain;
        "Close All",              noIcon, noKey,  noMark, plain;
        "Save",                   noIcon, "S",    noMark, plain;
        "Save As\0xC9",           noIcon, noKey,  noMark, plain;
        "Revert to Saved",        noIcon, noKey,  noMark, plain;
        "-",                      noIcon, noKey,  noMark, plain;
        "Quit",                   noIcon, "Q",    noMark, plain;
    }
};

resource 'MENU' (130, "Edit") {
    130, textMenuProc, allEnabled, enabled,
    "Edit",
    {
        "Undo",                       noIcon, "Z",    noMark, plain;
        /* Cmd-Shift-Z, handled in HandleKey (src/main.c). */
        "Redo",                       noIcon, noKey,  noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Cut",                        noIcon, "X",    noMark, plain;
        "Copy",                       noIcon, "C",    noMark, plain;
        "Paste",                      noIcon, "V",    noMark, plain;
        "Clear",                      noIcon, noKey,  noMark, plain;
        "Select All",                 noIcon, "A",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Duplicate",                  noIcon, "D",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Find\0xC9",                  noIcon, "F",    noMark, plain;
        "Find Again",                 noIcon, "G",    noMark, plain;
        /* Cmd-Shift-G, handled in HandleKey (src/main.c). */
        "Find Previous",              noIcon, noKey,  noMark, plain;
        "Replace & Find Again",       noIcon, "=",    noMark, plain;
        "Use Selection for Find",     noIcon, "E",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Preferences\0xC9",            noIcon, ",",    noMark, plain;
    }
};

resource 'MENU' (131, "Format") {
    131, textMenuProc, allEnabled, enabled,
    "Format",
    {
        "Bold",                       noIcon, "B",    noMark, plain;
        "Italic",                     noIcon, "I",    noMark, plain;
        "Code",                       noIcon, noKey,  noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Link",                       noIcon, "K",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        /* Line endings for this file; checked by AdjustMenus. */
        "Mac (CR)",                   noIcon, noKey,  noMark, plain;
        "Unix (LF)",                  noIcon, noKey,  noMark, plain;
        "Windows (CR+LF)",            noIcon, noKey,  noMark, plain;
    }
};

resource 'MENU' (133, "Line") {
    133, textMenuProc, allEnabled, enabled,
    "Line",
    {
        "Heading 1",                  noIcon, "1",    noMark, plain;
        "Heading 2",                  noIcon, "2",    noMark, plain;
        "Heading 3",                  noIcon, "3",    noMark, plain;
        "Heading 4",                  noIcon, "4",    noMark, plain;
        "Heading 5",                  noIcon, "5",    noMark, plain;
        "Heading 6",                  noIcon, "6",    noMark, plain;
        "No Heading",                 noIcon, "0",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Task",                       noIcon, "L",    noMark, plain;
        "Blockquote",                 noIcon, noKey,  noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
        "Indent",                     noIcon, "]",    noMark, plain;
        "Outdent",                    noIcon, "[",    noMark, plain;
    }
};

/* Filled in by RebuildHeadingsMenu() in src/document.c each time the
   menu bar is clicked: one item per heading in the front document. */
resource 'MENU' (135, "Headings") {
    135, textMenuProc, allEnabled, enabled,
    "Headings",
    {
        "No Headings",                noIcon, noKey,  noMark, plain;
    }
};

/* File > Open Recent submenu. Not in the MBAR -- inserted as a
   hierarchical menu at startup and rebuilt by RebuildRecentMenu() in
   src/document.c (one item per recent file, separator, Clear Menu). */
resource 'MENU' (134, "Open Recent") {
    134, textMenuProc, allEnabled, enabled,
    "Open Recent",
    {
        "Clear Menu",                 noIcon, noKey,  noMark, plain;
    }
};

resource 'MENU' (132, "Window") {
    132, textMenuProc, allEnabled, enabled,
    "Window",
    {
        "Browser",                    noIcon, "/",    noMark, plain;
        "Next Window",                noIcon, "`",    noMark, plain;
        "-",                          noIcon, noKey,  noMark, plain;
    }
};

/* ---- About box ---- A plain-bordered window (no title bar, no
   close box) dismissed by any click or keypress. Drawn by hand at
   runtime — see DoAbout() in src/main.c. */

resource 'WIND' (129, "About") {
    { 90, 80, 195, 400 },
    dBoxProc,
    visible,
    noGoAway,
    0x0,
    "",
    noAutoCenter
};

resource 'WIND' (130, "Shortcuts") {
    { 60, 60, 247, 420 },
    dBoxProc,
    visible,
    noGoAway,
    0x0,
    "",
    noAutoCenter
};

/* ---- Browser window ---- */

resource 'WIND' (131, "Browser") {
    { 40, 20, 250, 200 },     /* 210 tall x 180 wide, top-left of screen */
    zoomDocProc,
    invisible,                /* shown by BrowserShow after it's positioned */
    goAway,
    0x0,
    "Browser",
    noAutoCenter
};

/* ---- Generic error alert ---- Used by ShowError() in document.c.
   ParamText sets ^0 to the message from STR# 128. */

resource 'ALRT' (128, "Error") {
    { 80, 80, 190, 420 },
    128,
    {
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
    },
    centerMainScreen
};

resource 'DITL' (128, "Error") {
    {
        { 72, 262, 92, 322 },
        Button { enabled, "OK" };

        { 12, 64, 64, 322 },
        StaticText { disabled, "^0" };
    }
};

/* ---- Save changes? prompt ---- */

resource 'ALRT' (129, "Save Changes") {
    { 70, 60, 210, 380 },
    129,
    {
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
    },
    centerMainScreen
};

resource 'DITL' (129, "Save Changes") {
    {
        /* Item numbers are what DocPromptSaveIfDirty switches on:
           1 Save (default, outlined by CautionAlert), 2 Don't Save,
           3 Cancel. Laid out in the System 7 order. */
        { 102, 224, 122, 304 },
        Button { enabled, "Save" };

        { 102, 20, 122, 110 },
        Button { enabled, "Don\0xD5t Save" };

        { 102, 140, 122, 210 },
        Button { enabled, "Cancel" };

        { 10, 72, 58, 304 },
        StaticText { disabled,
            "Do you want to save the changes you made?" };
    }
};

/* ---- New Folder prompt (browser toolbar "+" button) ----

   Item 5 is a userItem we paint with a 3-px rounded outline around the
   Create button at runtime — the classic-Mac convention for marking a
   default button on dialogs without using System 7's
   SetDialogDefaultItem (which doesn't exist on 6.0.8). */

resource 'DLOG' (130, "New Folder") {
    { 80, 80, 200, 380 },
    movableDBoxProc,
    visible,
    noGoAway,
    0x0,
    130,
    "",
    centerMainScreen
};

resource 'DITL' (130, "New Folder") {
    {
        { 84, 220, 104, 280 },
        Button { enabled, "Create" };

        { 84, 140, 104, 200 },
        Button { enabled, "Cancel" };

        { 12, 12, 32, 288 },
        StaticText { disabled, "New folder:" };

        { 40, 12, 60, 288 },
        EditText { enabled, "Untitled folder" };

        { 80, 216, 108, 284 },
        UserItem { disabled };
    }
};

/* ---- Preferences (Edit > Preferences..., Cmd-,) ----

   A modeless window with a close box -- no OK/Cancel; changes apply
   (and are saved) as soon as they're made. Driven from the main event
   loop in src/main.c. */

resource 'DLOG' (133, "Preferences") {
    { 80, 66, 208, 444 },
    noGrowDocProc,
    invisible,
    goAway,
    0x0,
    133,
    "Preferences",
    centerMainScreen
};

resource 'DITL' (133, "Preferences") {
    {
        /* 1 */ { 12, 14, 30, 364 },
        CheckBox { enabled, "Reopen windows at launch" };

        /* 2, 3, 4: font and size pop-ups (user items, see main.c) */
        { 42, 14, 58, 140 },
        StaticText { disabled, "Font:" };
        { 40, 144, 60, 308 },
        UserItem { enabled };
        { 40, 314, 60, 364 },
        UserItem { enabled };

        /* 5, 6: line endings for new files */
        { 70, 14, 86, 140 },
        StaticText { disabled, "New files use:" };
        { 68, 144, 88, 364 },
        UserItem { enabled };

        /* 7, 8: Markdown styling limit */
        { 98, 14, 114, 140 },
        StaticText { disabled, "Style Markdown:" };
        { 96, 144, 116, 364 },
        UserItem { enabled };
    }
};

/* ---- Permanent-delete confirmation (browser toolbar trash button) ----

   ParamText sets ^0 to the entry name and ^1 to "file"/"folder". */

resource 'ALRT' (131, "Delete?") {
    { 80, 80, 200, 420 },
    131,
    {
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
    },
    centerMainScreen
};

resource 'DITL' (131, "Delete?") {
    {
        { 80, 232, 100, 312 },
        Button { enabled, "Delete" };

        { 80, 122, 100, 202 },
        Button { enabled, "Cancel" };

        { 12, 64, 64, 308 },
        StaticText { disabled,
            "Permanently delete the ^1 \0xD2^0\0xD3?" };
    }
};

/* ---- File > Revert to Saved confirmation. ^0 = file name. ---- */

resource 'ALRT' (134, "Revert") {
    { 80, 80, 190, 420 },
    134,
    {
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
    },
    centerMainScreen
};

resource 'DITL' (134, "Revert") {
    {
        { 76, 232, 96, 312 },
        Button { enabled, "Revert" };

        { 76, 132, 96, 212 },
        Button { enabled, "Cancel" };

        { 12, 64, 60, 312 },
        StaticText { disabled,
            "Revert to the saved version of \0xD2^0\0xD3? "
            "Your changes will be lost." };
    }
};

/* ---- Edit > Find (modeless). Item numbers are used by src/find.c. ---- */

resource 'DLOG' (135, "Find") {
    { 50, 60, 196, 420 },
    noGrowDocProc,
    invisible,
    goAway,
    0x0,
    135,
    "Find",
    centerMainScreen
};

resource 'DITL' (135, "Find") {
    {
        /* 1 */ { 114, 276, 134, 346 },
        Button { enabled, "Find" };
        /* 2 */ { 114, 190, 134, 264 },
        Button { enabled, "Replace" };
        /* 3 */ { 114, 86, 134, 178 },
        Button { enabled, "Replace All" };
        /* 4 */ { 13, 12, 29, 74 },
        StaticText { disabled, "Find:" };
        /* 5 */ { 13, 82, 29, 344 },
        EditText { enabled, "" };
        /* 6 */ { 41, 12, 57, 74 },
        StaticText { disabled, "Replace:" };
        /* 7 */ { 41, 82, 57, 344 },
        EditText { enabled, "" };
        /* 8 */ { 64, 80, 82, 190 },
        CheckBox { enabled, "Match case" };
        /* 9: status ("Not found.", "3 replacements.") */
        { 65, 196, 81, 346 },
        StaticText { disabled, "" };
        /* 10: default-button outline around Find */
        { 110, 272, 138, 350 },
        UserItem { disabled };
        /* 11 */ { 84, 80, 102, 190 },
        CheckBox { enabled, "Whole word" };
    }
};

/* ---- "Folder is not empty" alert (blocks permanent folder delete) ---- */

resource 'ALRT' (132, "Folder Not Empty") {
    { 80, 80, 200, 420 },
    132,
    {
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
        OK, visible, sound1;
    },
    centerMainScreen
};

resource 'DITL' (132, "Folder Not Empty") {
    {
        { 80, 252, 100, 312 },
        Button { enabled, "OK" };

        { 12, 64, 64, 308 },
        StaticText { disabled,
            "The folder \0xD2^0\0xD3 isn\0xD5t empty. Remove its contents first." };
    }
};

/* ---- Error / info strings ---- */

resource 'STR#' (128, "Errors") {
    {
        "Couldn\0xD5t open the file.";
        "File is too large to edit (TextEdit\0xD5s 32K limit).";
        "Some characters were converted to MacRoman.";
        "Couldn\0xD5t save the file.";
        "Couldn\0xD5t create the file.";
        "Too many documents open. Close one and try again.";
        "That file couldn\0xD5t be found. It\0xD5s been removed from Open Recent.";
    }
};

/* ---- Finder bundle: app icon + .TEXT document association ---- */

resource 'BNDL' (128) {
    'MDED',
    0,
    {
        'ICN#', { 0, 128, 1, 129 };
        'FREF', { 0, 128, 1, 129 };
    }
};

resource 'FREF' (128) {
    'APPL', 0, ""
};

resource 'FREF' (129) {
    'TEXT', 1, ""
};

/* App / document icons — generated from app.png / document.png by
   scripts/png-to-icn.py. The mask is a flood-filled silhouette so the
   white interior of the page outline stays opaque (no desktop bleed
   through) without needing a PNG alpha channel. */

resource 'ICN#' (128, "App") {
    {
        /* data */
        $"00010000 00028000 00044000 00082000"
        $"00101000 00240800 00420400 00812200"
        $"01019100 02025080 04022040 08114020"
        $"10288010 20650008 40923F04 81484082"
        $"41208041 20913022 1001C814 080E7F8F"
        $"04023007 02010007 01008007 00806007"
        $"00401FE7 0020021F 00100407 00080800"
        $"00041000 00022000 00014000 00008000",
        /* mask */
        $"00010000 00038000 0007C000 000FE000"
        $"001FF000 003FF800 007FFC00 00FFFE00"
        $"01FFFF00 03FFFF80 07FFFFC0 0FFFFFE0"
        $"1FFFFFF0 3FFFFFF8 7FFFFFFC FFFFFFFE"
        $"7FFFFFFF 3FFFFFFF 1FFFFFFF 0FFFFFFF"
        $"07FFFFFF 03FFFFFF 01FFFFFF 00FFFFFF"
        $"007FFFFF 003FFE1F 001FFC07 000FF800"
        $"0007F000 0003E000 0001C000 00008000"
    }
};

resource 'ICN#' (129, "Document") {
    {
        /* data */
        $"0FFFFE00 08000300 08000280 08000240"
        $"08001220 08001210 080013F8 08547008"
        $"08AA9008 082A9008 082AF408 08010808"
        $"08000008 08000008 083DEF88 08000008"
        $"08F7BD88 08000008 08DEF788 08000008"
        $"08F7DE08 08000008 08000008 083DDB88"
        $"08000008 08F77788 08000008 08EFBD88"
        $"08000008 08000008 08000008 0FFFFFF8",
        /* mask */
        $"0FFFFE00 0FFFFF00 0FFFFF80 0FFFFFC0"
        $"0FFFFFE0 0FFFFFF0 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
        $"0FFFFFF8 0FFFFFF8 0FFFFFF8 0FFFFFF8"
    }
};

/* ---- SIZE: Apple-Event-aware so 'odoc' fires from Finder ---- */

resource 'SIZE' (-1) {
    reserved,
    acceptSuspendResumeEvents,
    reserved,
    canBackground,
    doesActivateOnFGSwitch,
    backgroundAndForeground,
    dontGetFrontClicks,
    ignoreChildDiedEvents,
    is32BitCompatible,
    isHighLevelEventAware,
    onlyLocalHLEvents,
    notStationeryAware,
    dontUseTextEditServices,
    reserved,
    reserved,
    reserved,
    786432,                 /* 768K preferred */
    393216                  /* 384K minimum */
};
