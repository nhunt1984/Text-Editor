#ifndef DTE
#define DTE

#define _DEFAULT_SOURCE
#define _BSD_SOURCE
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#ifndef MINIEDIT_API
#define MINIEDIT_API extern
#endif

// KEY HELPERS
#ifndef CTRL_KEY
#define CTRL_KEY(k) ((k) & 0x1f)
#endif

// ----- Char Node linked list -----
typedef struct charNode {
    struct charNode* next;
    struct charNode* prev;
    char ch;
} charNode;

extern charNode* char_head;
extern charNode* char_tail;
extern charNode* cursor;

// Key code returned by the read_key() func
typedef enum keyKind {
    KEY_NONE = 0,
    KEY_ESC = 27,
    KEY_ENTER = '\n',
    KEY_BACKSPACE = 127,
    KEY_ARROW_LEFT = 1000,
    KEY_ARROW_RIGHT,
    KEY_ARROW_UP,
    KEY_ARROW_DOWN
} keyKind;

// --- Terminal raw-mode lifecycle --------------------------------------------
// Enables raw mode (non-canonical, no echo) and registers atexit() hook
// to restore cooked mode automatically.
MINIEDIT_API void enableRawMode(void);
// You usually don't need to call this directly, it's installed via atexit().
MINIEDIT_API void disableRawMode(void);

// --- Text Buffer API ---------------------------------------------------------
// Initialise empty buffer and place cursor at beginning.
MINIEDIT_API void initTextBuffer(void);

// Frees all buffer memory.
MINIEDIT_API void freeTextBuffer(void);

// Lay down a single char at cursor and advance.
MINIEDIT_API void insertCharAtCursor(char ch);

// Do a backspace.
MINIEDIT_API void doTextBuffBackSpace(void);

// Move cursor by one character (no-op at boundaries).
MINIEDIT_API void cursorLeft(void);
MINIEDIT_API void cursorRight(void);
MINIEDIT_API void cursorUp(void);
MINIEDIT_API void cursorDown(void);

// --- Rendering ---------------------------------------------------------------
// Full-screen redraw of the current buffer and cursor position.
MINIEDIT_API void render(void);

// --- Input -------------------------------------------------------------------
// Reads one keypress and returns either an ASCII code or one of keyKind.
// Returns KEY_NONE on read errors/timeouts (should be rare with VMIN=1).
MINIEDIT_API int read_key(void);

#endif
