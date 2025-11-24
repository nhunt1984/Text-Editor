#include "DTE.h"

#include <stdarg.h>

// ---------------- Terminal config ----------------

static struct termios orig_termios;

// ---------------- Editor state ----------------

static char status_msg[128] = "Ctrl-S to save | Ctrl-Q to quit";
static char current_filename[256] = "untitled.txt";
static size_t text_length = 0;
static int cursor_row = 1;
static int cursor_col = 1;
static int desired_col = 1;

// Text buffer state (defined here, declared extern in DTE.h)
charNode* char_head = NULL;
charNode* char_tail = NULL;
charNode* cursor = NULL;  // points to node BEFORE insertion point

static void setStatusMessage(const char* fmt, ...);
static void recomputeCursorPosition(void);
static void editorRefreshCursor(int sync_desired);
static void moveCursorToColumnFromAnchor(charNode* anchor);
static void loadFile(const char* filename);
static int saveFile(const char* filename);

// Print an error, clear screen and abort
static void die(const char* msg) {
    // Clear screen and move cursor home, then print error with perror
    write(STDOUT_FILENO, "\x1b[2J\x1b[H", 7);
    perror(msg);
    exit(1);
}

// restor the originl terminal mode and show the curser
void disableRawMode(void) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
    write(STDOUT_FILENO, "\x1b[?25h", 6);  // show cursor
}

// put terminal int raw mode for editor
void enableRawMode(void) {
    if (tcgetattr(STDIN_FILENO, &orig_termios) == -1)
        die("tcgetattr");
    atexit(disableRawMode);

    struct termios raw = orig_termios;

    // Turn off various input flags
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);

    // Turn off all output processing.
    raw.c_oflag &= ~(OPOST);

    // 8-bit chars.
    raw.c_cflag |= (CS8);

    // Turn off canonical mode, echo, signals, and some extended input
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);

    // Read returns after at least 1 byte
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1)
        die("tcsetattr");
}

// ---------------- Text buffer (doubly linked list) ----------------

// double linked list
static charNode* new_node(char ch) {
    charNode* p = (charNode*)malloc(sizeof *p);
    if (!p) {
        die("malloc");
    }
    p->prev = p->next = NULL;
    p->ch = ch;
    return p;
}

// initialise head and tail of the linked list
void initTextBuffer(void) {
    char_head = new_node('\0');  // sentinel head - doesnt hold a real char
    char_tail = new_node('\0');  // sentinel tail
    char_head->next = char_tail;
    char_tail->prev = char_head;
    cursor = char_head;  // insertion point is at beginning
    text_length = 0;
}

// free double linked list
void freeTextBuffer(void) {
    charNode* p = char_head;
    while (p) {
        charNode* nxt = p->next;
        free(p);
        p = nxt;
    }
    char_head = char_tail = cursor = NULL;
    text_length = 0;
}

// places specified chat at the position
static void insert_after(charNode* pos, charNode* n) {
    n->next = pos->next;
    n->prev = pos;
    pos->next->prev = n;
    pos->next = n;
}

// creates node for char, inserts at cursor, moves cursor right
void insertCharAtCursor(char ch) {
    if (!char_head) {
        initTextBuffer();
    }
    charNode* n = new_node(ch);
    insert_after(cursor, n);
    cursor = n;
    text_length++;
}

// free the node behind behind the curser
void doTextBuffBackSpace(void) {
    // Nothing to delete if cursor is at the very start
    if (!char_head || cursor == char_head) {
        return;
    }

    charNode* victim = cursor;
    charNode* prev = victim->prev;
    charNode* next = victim->next;

    prev->next = next;
    next->prev = prev;

    cursor = prev;
    free(victim);
    if (text_length > 0) text_length--;
}

// move the curser one char to the left
void cursorLeft(void) {
    if (cursor && cursor != char_head) {
        cursor = cursor->prev;
    }
}

// move the curser one char to the right
void cursorRight(void) {
    if (cursor && cursor->next != char_tail) {
        cursor = cursor->next;
    }
}

// gets the curser off the ancher
static void moveCursorToColumnFromAnchor(charNode* anchor) {
    // if the buff isnt initialised there is nothing to do
    if (!char_head) {
        return;
    }
    // start from the anchor or from the char_head if the anchor is NULL
    charNode* dest = anchor ? anchor : char_head;
    int col = 1;

    // walk forwarded until desired_col is reached or newline/tail hit
    while (dest->next != char_tail && col < desired_col) {
        if (dest->next->ch == '\n') break;
        dest = dest->next;
        col++;
    }
    cursor = dest;
}

// moves the curser up
void cursorUp(void) {
    // if its at the head dont do anything
    if (!char_head) {
        return;
    }

    charNode* anchor = cursor;
    // Move to the "anchor" just before the start of this line
    // either char_head or the \n before the curr line
    while (anchor != char_head && anchor->ch != '\n') {
        anchor = anchor->prev;
    }

    // Already on the first line ok then jumpo to the very start the buff
    if (anchor == char_head) {
        cursor = char_head;
        return;
    }

    // Find the anchor before the previous line
    // move backwards until char_head or \n hit
    charNode* prev_anchor = anchor->prev;
    while (prev_anchor != char_head && prev_anchor->ch != '\n') {
        prev_anchor = prev_anchor->prev;
    }

    moveCursorToColumnFromAnchor(prev_anchor);
}

// Move curser down one line
void cursorDown(void) {
    // If ther is no next line do nothing
    if (!char_head) {
        return;
    }

    // Move to end of this line just before \n or tail
    charNode* end = cursor;
    while (end->next != char_tail && end->next->ch != '\n') {
        end = end->next;
    }

    // No next line
    if (end->next == char_tail) {
        return;
    }

    // Anchor for next line is the newline just after end
    charNode* next_anchor = end->next;
    moveCursorToColumnFromAnchor(next_anchor);
}

// ---------------- Input ----------------

// read a single key press
// returns ASCII for keys or special value for key binds or special keys
int read_key(void) {
    char c;
    ssize_t nread;
    while ((nread = read(STDIN_FILENO, &c, 1)) == 0) {
        // keep trying
    }
    if (nread == -1) return KEY_NONE;

    if (c == '\x1b') {
        // escape sequance
        char seq[3];

        if (read(STDIN_FILENO, &seq[0], 1) != 1) return KEY_ESC;
        if (read(STDIN_FILENO, &seq[1], 1) != 1) return KEY_ESC;

        if (seq[0] == '[') {
            switch (seq[1]) {
                case 'A':
                    return KEY_ARROW_UP;
                case 'B':
                    return KEY_ARROW_DOWN;
                case 'C':
                    return KEY_ARROW_RIGHT;
                case 'D':
                    return KEY_ARROW_LEFT;
            }
        }

        return KEY_ESC;
    }

    // Map Enter key
    if (c == '\r' || c == '\n') {
        return KEY_ENTER;
    }

    return (unsigned char)c;
}

// ---------------- Rendering ----------------

// compute cureser row/col from the linked list and pointer
static void computeCursorPos(int* out_row, int* out_col) {
    int row = 1;
    int col = 1;
    charNode* p = char_head ? char_head->next : NULL;

    // Walk until we reach the node AFTER which the cursor sits
    // curser points to the char before the insertion poin
    // count everythi9ng up to curser->next
    charNode* stop = cursor ? cursor->next : NULL;

    while (p && p != char_tail && p != stop) {
        if (p->ch == '\n') {
            row++;
            col = 1;
        } else {
            col++;
        }
        p = p->next;
    }

    *out_row = row;
    *out_col = col;
}

// updates status message line
static void setStatusMessage(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status_msg, sizeof status_msg, fmt, ap);
    va_end(ap);
}

// recimpute curser row/col from the buffer
static void recomputeCursorPosition(void) {
    if (!char_head) {
        cursor_row = cursor_col = 1;
        return;
    }
    computeCursorPos(&cursor_row, &cursor_col);
}

// update curser row/col and syncs the desired col
static void editorRefreshCursor(int sync_desired) {
    recomputeCursorPosition();
    if (sync_desired) {
        desired_col = cursor_col;
    }
}

// redraw the entire screen text, status bar, messageline, and move the
// cursor to the correct position
void render(void) {
    // Hide cursor while redrawing
    write(STDOUT_FILENO, "\x1b[?25l", 6);

    // Clear screen & home cursor
    write(STDOUT_FILENO, "\x1b[2J", 4);
    write(STDOUT_FILENO, "\x1b[H", 3);

    recomputeCursorPosition();

    // Print buffer
    charNode* p = char_head ? char_head->next : NULL;
    while (p && p != char_tail) {
        if (p->ch == '\n') {
            write(STDOUT_FILENO, "\r\n", 2);
        } else {
            write(STDOUT_FILENO, &p->ch, 1);
        }
        p = p->next;
    }

    // Status line
    char info[256];
    snprintf(info, sizeof info, "File: %.64s | Ln %d, Col %d | %zu chars", current_filename, cursor_row, cursor_col, text_length);

    // Inverted status bar
    write(STDOUT_FILENO, "\r\n\x1b[7m", 6);
    write(STDOUT_FILENO, info, strlen(info));
    write(STDOUT_FILENO, "\x1b[0m", 4);
    write(STDOUT_FILENO, "\x1b[K", 3);

    // Message line
    write(STDOUT_FILENO, "\r\n", 2);
    write(STDOUT_FILENO, status_msg, strlen(status_msg));
    write(STDOUT_FILENO, "\x1b[K", 3);

    // Position terminal cursor where our logical cursor is
    char buf[64];
    int n = snprintf(buf, sizeof buf, "\x1b[%d;%dH", cursor_row, cursor_col);
    write(STDOUT_FILENO, buf, n);

    // Show cursor again
    write(STDOUT_FILENO, "\x1b[?25h", 6);
}

// ---------------- File helpers ----------------

// loads files and handles errors
static void loadFile(const char* filename) {
    // open file
    FILE* fp = fopen(filename, "r");
    // check if there is a file being loaded in
    // if not make a new file cllaed untitled
    if (!fp) {
        setStatusMessage("New file: %s (Ctrl-S to save)", filename);
        return;
    }

    // read characters from the file 1 by 1
    // until EOF and insert them into buuf at curser
    int ch;
    while ((ch = fgetc(fp)) != EOF) {
        insertCharAtCursor((char)ch);
    }
    fclose(fp);
    setStatusMessage("Opened %s", filename);
}

// saves buffer contents to given file
// return 0 on success, -1 on failure and sets a status message
static int saveFile(const char* filename) {
    FILE* fp = fopen(filename, "w");
    // error case - no input
    if (!fp) {
        setStatusMessage("Save failed: %s", strerror(errno));
        return -1;
    }

    // walk through linked list
    // write each char to the file
    for (charNode* p = char_head ? char_head->next : NULL; p && p != char_tail; p = p->next) {
        if (fputc(p->ch, fp) == EOF) {
            fclose(fp);
            setStatusMessage("Save failed: %s", strerror(errno));
            return -1;
        }
    }

    // error case - on closing
    if (fclose(fp) == EOF) {
        setStatusMessage("Save failed: %s", strerror(errno));
        return -1;
    }

    // save file if no errors
    setStatusMessage("Saved %zu chars to %s", text_length, filename);
    return 0;
}

// ---------------- Main loop ----------------

// Main editor loop factored out to allow for testing
int runEditor(int argc, char** argv) {
    // enables RAW mode, becasuse like sushi everything is better raw
    enableRawMode();
    // initiates the text buffer that writing goies into
    initTextBuffer();

    // checks for an input file on comand line
    if (argc >= 2) {
        strncpy(current_filename, argv[1], sizeof current_filename - 1);
        current_filename[sizeof current_filename - 1] = '\0';
    }

    // loads the file into the system
    loadFile(current_filename);

    editorRefreshCursor(1);

    render();

    // loops until stoped
    // checks for strokes and some predefined stroke patterns
    // if the stroke pattern is CTRL + Q -> blows its head smooth off - no questions
    // "" "" -> CTRL + S -> save file
    // checks for Big Randy
    // checks for navigation
    // checks for "it" getting sliped in
    for (;;) {
        int k = read_key();
        if (k == KEY_NONE) continue;

        if (k == CTRL_KEY('q')) {
            break;
        }

        if (k == CTRL_KEY('s')) {
            saveFile(current_filename);
            render();
            continue;
        }

        int handled = 0;
        int sync_desired = 1;
        int content_changed = 0;

        switch (k) {
            case KEY_BACKSPACE:
                doTextBuffBackSpace();
                handled = 1;
                content_changed = 1;
                break;
            case KEY_ENTER:
                insertCharAtCursor('\n');
                handled = 1;
                content_changed = 1;
                break;
            case KEY_ARROW_LEFT:
                cursorLeft();
                handled = 1;
                break;
            case KEY_ARROW_RIGHT:
                cursorRight();
                handled = 1;
                break;
            case KEY_ARROW_UP:
                cursorUp();
                handled = 1;
                sync_desired = 0;
                break;
            case KEY_ARROW_DOWN:
                cursorDown();
                handled = 1;
                sync_desired = 0;
                break;
            default:
                // Printable ASCII range
                if (k >= 32 && k <= 126) {
                    insertCharAtCursor((char)k);
                    handled = 1;
                    content_changed = 1;
                }
                break;
        }

        if (handled) {
            editorRefreshCursor(sync_desired);
        }
        render();
    }

    // On exit, clear screen and free resources
    write(STDOUT_FILENO, "\x1b[2J\x1b[H", 7);
    freeTextBuffer();
    disableRawMode();
    return 0;
}

#if defined(__GNUC__) || defined(__clang__)
#define DTE_HAVE_WEAK_ATTR 1
#else
#define DTE_HAVE_WEAK_ATTR 0
#endif

#if !defined(DTE_SUPPRESS_PRACTICE_MAIN) && (!defined(DTE_TESTING) || DTE_HAVE_WEAK_ATTR)
#if defined(DTE_TESTING) && DTE_HAVE_WEAK_ATTR
#define DTE_PRACTICE_MAIN_ATTR __attribute__((weak))
#else
#define DTE_PRACTICE_MAIN_ATTR
#endif
// The default entry point exists purely for practicing with the editor.  When
// DTE_TESTING is defined on compilers that support weak symbols, this main is
// emitted as a weak definition so a test harness that provides its own strong
// main automatically wins.  Define DTE_SUPPRESS_PRACTICE_MAIN to omit the entry
// point entirely when even a weak main would be undesirable.
DTE_PRACTICE_MAIN_ATTR int main(int argc, char** argv) {
    return runEditor(argc, argv);
}
#undef DTE_PRACTICE_MAIN_ATTR
#endif

#undef DTE_HAVE_WEAK_ATTR
