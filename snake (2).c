/* =========================================================================
   SNAKE  --  A colourful terminal Snake game in C
   =========================================================================

   Features
     - Main menu (Play / High Score / Instructions / Exit)
     - Player picks the snake's colour (Green / Cyan / Magenta) before play
     - ANSI colours for snake, foods, obstacles, walls, score, and menus
     - Three kinds of food, each a different symbol/colour:
         *  Regular food   - always on the board, +1 score, +1 length
         +  Bonus food     - appears every 15s, lasts 5s, +5 score, NO growth
         $  Special food   - unlocked at 50 score, appears every 30s,
                              lasts 3s, +10 score, +5 length
     - Box obstacles ('#') that end the game on contact:
         - start appearing once score >= 25
         - jump to 3 obstacles once score >= 50
         - +2 more obstacles for every 5 points scored after that
     - Persistent Top-5 high score list saved to "snake_highscore.txt"
     - Increasing speed as score grows
     - Works on Linux, macOS, and Windows (see compile notes below)

   COMPILE
     Linux / macOS :  gcc -Wall -O2 -o snake snake.c
     Windows (MinGW): gcc -Wall -O2 -o snake.exe snake.c

   RUN
     ./snake            (Linux/macOS)
     snake.exe          (Windows)

   CONTROLS
     Arrow keys or W/A/S/D  - move
     P                      - pause / resume
     Q                      - quit to menu during play
   ========================================================================= */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* -------------------------------------------------------------------------
   Platform specific input / timing handling
   ------------------------------------------------------------------------- */
#ifdef _WIN32
    #include <windows.h>
    #include <conio.h>
    #define sleep_ms(ms) Sleep(ms)
    /* Older MinGW headers may not define this flag */
    #ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
        #define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
    #endif
#else
    #include <unistd.h>
    #include <termios.h>
    #include <sys/select.h>
    #include <sys/time.h>
    #define sleep_ms(ms) usleep((ms) * 1000)
#endif

/* -------------------------------------------------------------------------
   ANSI colour codes
   ------------------------------------------------------------------------- */
#define CLR_RESET       "\x1b[0m"
#define CLR_BOLD        "\x1b[1m"
#define CLR_RED         "\x1b[31m"
#define CLR_GREEN       "\x1b[32m"
#define CLR_YELLOW      "\x1b[33m"
#define CLR_BLUE        "\x1b[34m"
#define CLR_MAGENTA     "\x1b[35m"
#define CLR_CYAN        "\x1b[36m"
#define CLR_WHITE       "\x1b[37m"
#define CLR_BRIGHT_BLUE "\x1b[94m"

#define CUR_HOME    "\x1b[H"
#define CUR_HIDE    "\x1b[?25l"
#define CUR_SHOW    "\x1b[?25h"
#define SCR_CLEAR   "\x1b[2J"

/* -------------------------------------------------------------------------
   Game configuration
   ------------------------------------------------------------------------- */
#define BOARD_W      30          /* playable width  (inside border) */
#define BOARD_H      18          /* playable height (inside border) */
#define MAX_SNAKE    (BOARD_W * BOARD_H)
#define HS_FILE      "snake_highscore.txt"
#define NUM_SCORES   5           /* top-5 leaderboard */

#define START_DELAY_MS 130
#define MIN_DELAY_MS   55
#define SPEEDUP_EVERY  5         /* every N points, speed up a bit */

/* Bonus food: quick +5, no growth */
#define BONUS_INTERVAL_MS 15000
#define BONUS_DURATION_MS 5000
#define BONUS_SCORE        5

/* Special food: unlocked at 50 score, big reward */
#define SPECIAL_UNLOCK_SCORE 50
#define SPECIAL_INTERVAL_MS  30000
#define SPECIAL_DURATION_MS  3000
#define SPECIAL_SCORE        10
#define SPECIAL_GROWTH        5

/* Obstacles */
#define OBSTACLE_START_SCORE 25   /* obstacles begin appearing here    */
#define OBSTACLE_JUMP_SCORE  50   /* count jumps to OBSTACLE_JUMP_COUNT */
#define OBSTACLE_JUMP_COUNT   3
#define OBSTACLE_STEP_SCORE    5  /* every N points after the jump...  */
#define OBSTACLE_STEP_COUNT    2  /* ...add this many more obstacles   */
#define MAX_OBSTACLES        100

typedef enum { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT } Direction;

typedef struct { int x, y; } Point;

/* A food that spawns periodically and disappears if not eaten in time */
typedef struct {
    Point pos;
    int   active;
    int   spawn_timer_ms;   /* counts up while inactive, toward next spawn */
    int   active_timer_ms;  /* counts up while active, toward expiry      */
} TimedFood;

/* -------------------------------------------------------------------------
   Cross platform keyboard helpers
   ------------------------------------------------------------------------- */
#ifndef _WIN32
static struct termios g_orig_termios;

static void disable_raw_mode(void) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_termios);
    printf(CUR_SHOW);
    fflush(stdout);
}

static void enable_raw_mode(void) {
    tcgetattr(STDIN_FILENO, &g_orig_termios);
    atexit(disable_raw_mode);
    struct termios raw = g_orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON | ISIG);
    raw.c_cc[VMIN]  = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
}

static int key_available(void) {
    struct timeval tv = {0, 0};
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}

static int read_key(void) {
    unsigned char c;
    if (read(STDIN_FILENO, &c, 1) != 1) return -1;
    return c;
}
#else
static void enable_raw_mode(void) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    GetConsoleMode(hOut, &mode);
    mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(hOut, mode);
}
static int key_available(void) { return _kbhit(); }
static int read_key(void)      { return _getch(); }
#endif

enum { KEY_NONE = 0, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
       KEY_QUIT, KEY_PAUSE, KEY_ENTER, KEY_OTHER };

static int get_logical_key(void) {
    if (!key_available()) return KEY_NONE;
    int c = read_key();

#ifdef _WIN32
    if (c == 0xE0 || c == 224) {           /* arrow key prefix on Windows */
        int c2 = read_key();
        switch (c2) {
            case 72: return KEY_UP;
            case 80: return KEY_DOWN;
            case 75: return KEY_LEFT;
            case 77: return KEY_RIGHT;
        }
        return KEY_OTHER;
    }
#else
    if (c == 27) {                          /* ESC sequence on Unix */
        if (!key_available()) return KEY_OTHER;
        int c2 = read_key();
        if (c2 == '[' && key_available()) {
            int c3 = read_key();
            switch (c3) {
                case 'A': return KEY_UP;
                case 'B': return KEY_DOWN;
                case 'C': return KEY_RIGHT;
                case 'D': return KEY_LEFT;
            }
        }
        return KEY_OTHER;
    }
#endif

    switch (c) {
        case 'w': case 'W': return KEY_UP;
        case 's': case 'S': return KEY_DOWN;
        case 'a': case 'A': return KEY_LEFT;
        case 'd': case 'D': return KEY_RIGHT;
        case 'q': case 'Q': return KEY_QUIT;
        case 'p': case 'P': return KEY_PAUSE;
        case '\r': case '\n': return KEY_ENTER;
        default: return KEY_OTHER;
    }
}

static void flush_input(void) {
    int guard = 0; /* safety cap: never spin forever even if stdin is at EOF */
    while (key_available() && guard < 1000) { read_key(); guard++; }
}

/* -------------------------------------------------------------------------
   High score persistence (top NUM_SCORES scores, saved highest first)
   ------------------------------------------------------------------------- */
static void load_high_scores(int scores[NUM_SCORES]) {
    for (int i = 0; i < NUM_SCORES; i++) scores[i] = 0;

    FILE *f = fopen(HS_FILE, "r");
    if (!f) return;
    for (int i = 0; i < NUM_SCORES; i++) {
        if (fscanf(f, "%d", &scores[i]) != 1) scores[i] = 0;
    }
    fclose(f);

    /* Defensive sort, descending, in case the file was edited by hand */
    for (int i = 0; i < NUM_SCORES; i++)
        for (int j = i + 1; j < NUM_SCORES; j++)
            if (scores[j] > scores[i]) { int t = scores[i]; scores[i] = scores[j]; scores[j] = t; }
}

static void save_high_scores(const int scores[NUM_SCORES]) {
    FILE *f = fopen(HS_FILE, "w");
    if (!f) return;
    for (int i = 0; i < NUM_SCORES; i++) fprintf(f, "%d\n", scores[i]);
    fclose(f);
}

/* Inserts new_score into the sorted (desc) top-5 list if it qualifies. */
static void insert_high_score(int scores[NUM_SCORES], int new_score) {
    if (new_score <= scores[NUM_SCORES - 1]) return;
    scores[NUM_SCORES - 1] = new_score;
    for (int i = NUM_SCORES - 1; i > 0; i--) {
        if (scores[i] > scores[i - 1]) {
            int t = scores[i]; scores[i] = scores[i - 1]; scores[i - 1] = t;
        } else break;
    }
}

/* -------------------------------------------------------------------------
   Rendering helpers
   ------------------------------------------------------------------------- */
static void clear_screen(void) {
    printf(SCR_CLEAR CUR_HOME);
}

static void draw_title(void) {
    printf(CLR_BOLD CLR_GREEN
        "   _____ _   _        _        \n"
        "  / ____| | | |      | |       \n"
        " | (___ | | | | __ _ | | _____ \n"
        "  \\___ \\| |_| |/ _` || |/ / _ \\\n"
        "  ____) |  _  | (_| ||   <  __/\n"
        " |_____/|_| |_|\\__,_||_|\\_\\___|\n"
        CLR_RESET "\n");
}

/* -------------------------------------------------------------------------
   Snake colour choice
   ------------------------------------------------------------------------- */
typedef struct { const char *name; const char *code; } SnakeColourOption;

static const SnakeColourOption SNAKE_COLOURS[3] = {
    { "Green",   CLR_GREEN   },
    { "Cyan",    CLR_CYAN    },
    { "Magenta", CLR_MAGENTA },
};

static int show_colour_menu(void) {
    int selected = 0;
    flush_input();

    for (;;) {
        clear_screen();
        draw_title();
        printf(CLR_WHITE CLR_BOLD "Choose your snake colour:\n\n" CLR_RESET);

        for (int i = 0; i < 3; i++) {
            const char *arrow = (i == selected) ? (CLR_GREEN CLR_BOLD "  > ") : "    ";
            const char *style  = (i == selected) ? CLR_BOLD : "";
            printf("%s" CLR_RESET "%sooO" CLR_RESET " %s%s" CLR_RESET "\n",
                   arrow, SNAKE_COLOURS[i].code, style, SNAKE_COLOURS[i].name);
        }

        printf(CLR_CYAN "\nUse Up/Down (or W/S) to choose, Enter to confirm.\n" CLR_RESET);
        fflush(stdout);

        int k;
        do { k = get_logical_key(); sleep_ms(20); } while (k == KEY_NONE);

        if (k == KEY_UP)         selected = (selected + 2) % 3;
        else if (k == KEY_DOWN)  selected = (selected + 1) % 3;
        else if (k == KEY_ENTER) return selected;
        else if (k == KEY_QUIT)  return selected;
    }
}

/* -------------------------------------------------------------------------
   Small geometry helpers shared by food & obstacle spawning
   ------------------------------------------------------------------------- */
static int point_eq(Point a, Point b) { return a.x == b.x && a.y == b.y; }

static int cell_free(Point p, const Point *snake, int len,
                      const Point *obstacles, int obs_count,
                      const Point *avoid, int avoid_n) {
    for (int i = 0; i < len; i++)       if (point_eq(snake[i], p))     return 0;
    for (int i = 0; i < obs_count; i++) if (point_eq(obstacles[i], p)) return 0;
    for (int i = 0; i < avoid_n; i++)   if (point_eq(avoid[i], p))     return 0;
    return 1;
}

static Point random_free_cell(const Point *snake, int len,
                               const Point *obstacles, int obs_count,
                               const Point *avoid, int avoid_n) {
    Point p = {0, 0};
    int attempts = 0;
    do {
        p.x = rand() % BOARD_W;
        p.y = rand() % BOARD_H;
        attempts++;
    } while (!cell_free(p, snake, len, obstacles, obs_count, avoid, avoid_n) && attempts < 4000);
    return p;
}

/* -------------------------------------------------------------------------
   Difficulty curves
   ------------------------------------------------------------------------- */
static int compute_delay(int score) {
    int d = START_DELAY_MS - (score / SPEEDUP_EVERY) * 8;
    if (d < MIN_DELAY_MS) d = MIN_DELAY_MS;
    return d;
}

static int obstacle_target(int score) {
    if (score < OBSTACLE_START_SCORE) return 0;
    if (score < OBSTACLE_JUMP_SCORE)  return 1;
    int steps = (score - OBSTACLE_JUMP_SCORE) / OBSTACLE_STEP_SCORE;
    int count = OBSTACLE_JUMP_COUNT + steps * OBSTACLE_STEP_COUNT;
    if (count > MAX_OBSTACLES) count = MAX_OBSTACLES;
    return count;
}

/* -------------------------------------------------------------------------
   Board rendering
   ------------------------------------------------------------------------- */
static void draw_board(const Point *snake, int len, const char *snake_colour,
                        Point food, const TimedFood *bonus, const TimedFood *special,
                        const Point *obstacles, int obstacle_count,
                        int score, int high_score, int paused) {
    printf(CUR_HOME);

    printf(CLR_WHITE " Score: " CLR_YELLOW CLR_BOLD "%-6d" CLR_RESET
           CLR_WHITE "  Best: " CLR_YELLOW CLR_BOLD "%-6d" CLR_RESET
           "  %s\n\n",
           score, high_score, paused ? (CLR_RED CLR_BOLD "[PAUSED]" CLR_RESET) : "");

    static char grid[BOARD_H][BOARD_W];
    memset(grid, ' ', sizeof(grid));

    for (int i = 0; i < obstacle_count; i++) grid[obstacles[i].y][obstacles[i].x] = 'X';
    grid[food.y][food.x] = 'F';
    if (bonus->active)   grid[bonus->pos.y][bonus->pos.x]     = 'U';
    if (special->active) grid[special->pos.y][special->pos.x] = 'S';
    for (int i = 0; i < len; i++)
        grid[snake[i].y][snake[i].x] = (i == 0) ? 'H' : 'B';

    printf(CLR_BLUE "+");
    for (int x = 0; x < BOARD_W; x++) printf("-");
    printf("+\n" CLR_RESET);

    for (int y = 0; y < BOARD_H; y++) {
        printf(CLR_BLUE "|" CLR_RESET);
        for (int x = 0; x < BOARD_W; x++) {
            switch (grid[y][x]) {
                case 'H': printf("%s%sO%s", snake_colour, CLR_BOLD, CLR_RESET); break;
                case 'B': printf("%so%s", snake_colour, CLR_RESET); break;
                case 'F': printf(CLR_RED CLR_BOLD "*" CLR_RESET); break;
                case 'U': printf(CLR_YELLOW CLR_BOLD "+" CLR_RESET); break;
                case 'S': printf(CLR_BRIGHT_BLUE CLR_BOLD "$" CLR_RESET); break;
                case 'X': printf(CLR_WHITE CLR_BOLD "#" CLR_RESET); break;
                default:  printf(" ");
            }
        }
        printf(CLR_BLUE "|\n" CLR_RESET);
    }

    printf(CLR_BLUE "+");
    for (int x = 0; x < BOARD_W; x++) printf("-");
    printf("+\n" CLR_RESET);

    printf(CLR_CYAN " Arrows/WASD: move   P: pause   Q: quit to menu\n" CLR_RESET);
    printf(" " CLR_RED CLR_BOLD "*" CLR_RESET " food   "
           CLR_YELLOW CLR_BOLD "+" CLR_RESET " bonus +5   "
           CLR_BRIGHT_BLUE CLR_BOLD "$" CLR_RESET " special +10/+5len   "
           CLR_WHITE CLR_BOLD "#" CLR_RESET " obstacle\n");
    fflush(stdout);
}

/* -------------------------------------------------------------------------
   Menu screens
   ------------------------------------------------------------------------- */
static void show_instructions(void) {
    clear_screen();
    draw_title();
    printf(CLR_CYAN CLR_BOLD "HOW TO PLAY\n" CLR_RESET);
    printf(CLR_WHITE
        "  - Use Arrow keys or W/A/S/D to move the snake.\n"
        "  - Pick your snake's colour before each game.\n"
        "  - " CLR_RED "* Red food" CLR_WHITE " is always available: +1 score, +1 length.\n"
        "  - " CLR_YELLOW "+ Yellow bonus food" CLR_WHITE " appears every 15s and stays for only\n"
        "    5s: +5 score, but the snake does NOT grow.\n"
        "  - " CLR_BRIGHT_BLUE "$ Blue special food" CLR_WHITE " unlocks at 50 score, appears every\n"
        "    30s and stays for only 3s: +10 score and +5 length.\n"
        "  - " CLR_WHITE CLR_BOLD "# Box obstacles" CLR_WHITE " start appearing at 25 score and are\n"
        "    deadly on contact. They jump to 3 at 50 score, then add\n"
        "    2 more for every 5 points you score after that.\n"
        "  - Avoid hitting the walls, your own tail, or any obstacle.\n"
        "  - Press 'P' during play to pause/resume.\n"
        "  - Press 'Q' during play to quit to the menu.\n\n"
        CLR_RESET);
    printf(CLR_YELLOW "Press ENTER to return to the menu..." CLR_RESET);
    fflush(stdout);
    flush_input();
    int k;
    do { k = get_logical_key(); sleep_ms(20); } while (k != KEY_ENTER && k != KEY_QUIT);
}

static void show_high_score(const int high_scores[NUM_SCORES]) {
    clear_screen();
    draw_title();
    printf(CLR_MAGENTA CLR_BOLD "TOP %d HIGH SCORES\n\n" CLR_RESET, NUM_SCORES);
    for (int i = 0; i < NUM_SCORES; i++) {
        if (i == 0)
            printf(CLR_YELLOW CLR_BOLD "   %d) %d\n" CLR_RESET, i + 1, high_scores[i]);
        else
            printf(CLR_WHITE "   %d) %d\n" CLR_RESET, i + 1, high_scores[i]);
    }
    printf(CLR_WHITE "\nPress ENTER to return to the menu..." CLR_RESET);
    fflush(stdout);
    flush_input();
    int k;
    do { k = get_logical_key(); sleep_ms(20); } while (k != KEY_ENTER && k != KEY_QUIT);
}

static int show_main_menu(const int high_scores[NUM_SCORES]) {
    int selected = 0;
    const char *labels[4] = { "Play Game", "High Score", "Instructions", "Exit" };
    flush_input();

    for (;;) {
        clear_screen();
        draw_title();
        printf(CLR_WHITE "Best Score: " CLR_YELLOW CLR_BOLD "%d\n\n" CLR_RESET, high_scores[0]);

        for (int i = 0; i < 4; i++) {
            if (i == selected)
                printf(CLR_GREEN CLR_BOLD "  > %s\n" CLR_RESET, labels[i]);
            else
                printf(CLR_WHITE "    %s\n" CLR_RESET, labels[i]);
        }
        printf(CLR_CYAN "\nUse Up/Down (or W/S) to choose, Enter to select.\n" CLR_RESET);
        fflush(stdout);

        int k;
        do { k = get_logical_key(); sleep_ms(20); } while (k == KEY_NONE);

        if (k == KEY_UP)        selected = (selected + 3) % 4;
        else if (k == KEY_DOWN) selected = (selected + 1) % 4;
        else if (k == KEY_ENTER) return selected + 1;
        else if (k == KEY_QUIT) return 4;
    }
}

static void show_game_over(int score, int best, int new_record, int made_top5) {
    clear_screen();
    printf(CLR_RED CLR_BOLD
        "  _____                         ______              \n"
        " |  __ \\                       |  __ \\             \n"
        " | |  \\/ __ _ _ __ ___   ___    | |  \\/_   _____ _ __\n"
        " | | __ / _` | '_ ` _ \\ / _ \\   | | __\\ \\ / / _ \\ '__|\n"
        " | |_\\ \\ (_| | | | | | |  __/   | |_\\ \\\\ V /  __/ |   \n"
        "  \\____/\\__,_|_| |_| |_|\\___|    \\____/ \\_/ \\___|_|   \n"
        CLR_RESET "\n");
    printf(CLR_WHITE "  Final Score : " CLR_YELLOW CLR_BOLD "%d\n" CLR_RESET, score);
    printf(CLR_WHITE "  Best Score  : " CLR_YELLOW CLR_BOLD "%d\n" CLR_RESET, best);
    if (new_record)
        printf(CLR_MAGENTA CLR_BOLD "\n  *** NEW HIGH SCORE! ***\n" CLR_RESET);
    else if (made_top5)
        printf(CLR_MAGENTA CLR_BOLD "\n  You made the Top %d!\n" CLR_RESET, NUM_SCORES);
    printf(CLR_CYAN "\n  Press ENTER to return to the menu...\n" CLR_RESET);
    fflush(stdout);
    flush_input();
    int k;
    do { k = get_logical_key(); sleep_ms(20); } while (k != KEY_ENTER && k != KEY_QUIT);
}

/* -------------------------------------------------------------------------
   Core game loop. Returns the score achieved.
   ------------------------------------------------------------------------- */
static int run_game(int high_scores[NUM_SCORES], const char *snake_colour) {
    Point snake[MAX_SNAKE];
    int len = 3;
    Direction dir = DIR_RIGHT;
    int pending_growth = 0;

    int cx = BOARD_W / 2, cy = BOARD_H / 2;
    for (int i = 0; i < len; i++) { snake[i].x = cx - i; snake[i].y = cy; }

    Point obstacles[MAX_OBSTACLES];
    int obstacle_count = 0;
    memset(obstacles, 0, sizeof(obstacles));

    Point food = random_free_cell(snake, len, obstacles, obstacle_count, NULL, 0);

    TimedFood bonus   = { {0, 0}, 0, 0, 0 };
    TimedFood special = { {0, 0}, 0, 0, 0 };

    int score = 0;
    int paused = 0;
    int running = 1;
    int game_over = 0;

    flush_input();
    clear_screen();

    while (running) {
        int k = get_logical_key();
        if (k == KEY_QUIT) { running = 0; break; }
        if (k == KEY_PAUSE) paused = !paused;

        int delay = compute_delay(score);

        if (!paused) {
            if      (k == KEY_UP    && dir != DIR_DOWN)  dir = DIR_UP;
            else if (k == KEY_DOWN  && dir != DIR_UP)    dir = DIR_DOWN;
            else if (k == KEY_LEFT  && dir != DIR_RIGHT) dir = DIR_LEFT;
            else if (k == KEY_RIGHT && dir != DIR_LEFT)  dir = DIR_RIGHT;

            Point new_head = snake[0];
            switch (dir) {
                case DIR_UP:    new_head.y--; break;
                case DIR_DOWN:  new_head.y++; break;
                case DIR_LEFT:  new_head.x--; break;
                case DIR_RIGHT: new_head.x++; break;
            }

            /* Wall collision */
            if (new_head.x < 0 || new_head.x >= BOARD_W ||
                new_head.y < 0 || new_head.y >= BOARD_H) {
                game_over = 1; running = 0;
            } else {
                /* Self collision */
                for (int i = 0; i < len; i++) {
                    if (point_eq(snake[i], new_head)) { game_over = 1; running = 0; break; }
                }
                /* Obstacle collision */
                if (running) {
                    for (int i = 0; i < obstacle_count; i++) {
                        if (point_eq(obstacles[i], new_head)) { game_over = 1; running = 0; break; }
                    }
                }
            }

            if (running) {
                int ate_regular = point_eq(new_head, food);
                int ate_bonus   = bonus.active   && point_eq(new_head, bonus.pos);
                int ate_special = special.active && point_eq(new_head, special.pos);

                if (ate_regular) {
                    score += 1;
                    pending_growth += 1;
                    Point avoid[2]; int n = 0;
                    if (bonus.active)   avoid[n++] = bonus.pos;
                    if (special.active) avoid[n++] = special.pos;
                    food = random_free_cell(snake, len, obstacles, obstacle_count, avoid, n);
                }
                if (ate_bonus) {
                    score += BONUS_SCORE;
                    bonus.active = 0;
                    bonus.spawn_timer_ms = 0;
                }
                if (ate_special) {
                    score += SPECIAL_SCORE;
                    pending_growth += SPECIAL_GROWTH;
                    special.active = 0;
                    special.spawn_timer_ms = 0;
                }
                if (len + pending_growth > MAX_SNAKE) pending_growth = MAX_SNAKE - len;

                /* Move: grow (keep tail) if growth is pending, else shift normally */
                if (pending_growth > 0) {
                    for (int i = len; i > 0; i--) snake[i] = snake[i - 1];
                    snake[0] = new_head;
                    len++;
                    pending_growth--;
                } else {
                    for (int i = len - 1; i > 0; i--) snake[i] = snake[i - 1];
                    snake[0] = new_head;
                }

                /* Bonus food: spawn every BONUS_INTERVAL_MS, lives BONUS_DURATION_MS */
                if (bonus.active) {
                    bonus.active_timer_ms += delay;
                    if (bonus.active_timer_ms >= BONUS_DURATION_MS) {
                        bonus.active = 0;
                        bonus.spawn_timer_ms = 0;
                    }
                } else {
                    bonus.spawn_timer_ms += delay;
                    if (bonus.spawn_timer_ms >= BONUS_INTERVAL_MS) {
                        Point avoid[2]; int n = 0;
                        avoid[n++] = food;
                        if (special.active) avoid[n++] = special.pos;
                        bonus.pos = random_free_cell(snake, len, obstacles, obstacle_count, avoid, n);
                        bonus.active = 1;
                        bonus.active_timer_ms = 0;
                    }
                }

                /* Special food: unlocked once score >= SPECIAL_UNLOCK_SCORE */
                if (score >= SPECIAL_UNLOCK_SCORE) {
                    if (special.active) {
                        special.active_timer_ms += delay;
                        if (special.active_timer_ms >= SPECIAL_DURATION_MS) {
                            special.active = 0;
                            special.spawn_timer_ms = 0;
                        }
                    } else {
                        special.spawn_timer_ms += delay;
                        if (special.spawn_timer_ms >= SPECIAL_INTERVAL_MS) {
                            Point avoid[2]; int n = 0;
                            avoid[n++] = food;
                            if (bonus.active) avoid[n++] = bonus.pos;
                            special.pos = random_free_cell(snake, len, obstacles, obstacle_count, avoid, n);
                            special.active = 1;
                            special.active_timer_ms = 0;
                        }
                    }
                }

                /* Obstacles: grow toward the score-based target, never shrink */
                int target = obstacle_target(score);
                while (obstacle_count < target && obstacle_count < MAX_OBSTACLES) {
                    Point avoid[3]; int n = 0;
                    avoid[n++] = food;
                    if (bonus.active)   avoid[n++] = bonus.pos;
                    if (special.active) avoid[n++] = special.pos;
                    obstacles[obstacle_count] = random_free_cell(snake, len, obstacles, obstacle_count, avoid, n);
                    obstacle_count++;
                }
            }

            draw_board(snake, len, snake_colour, food, &bonus, &special,
                       obstacles, obstacle_count, score, high_scores[0], paused);
        } else {
            draw_board(snake, len, snake_colour, food, &bonus, &special,
                       obstacles, obstacle_count, score, high_scores[0], paused);
        }

        sleep_ms(delay);
    }

    if (game_over) {
        int old_top      = high_scores[0];
        int fifth_before = high_scores[NUM_SCORES - 1];
        insert_high_score(high_scores, score);
        save_high_scores(high_scores);
        int new_record = (score > old_top);
        int made_top5  = (!new_record && score > 0 && score > fifth_before);
        show_game_over(score, high_scores[0], new_record, made_top5);
    }

    return score;
}

/* -------------------------------------------------------------------------
   main
   ------------------------------------------------------------------------- */
int main(void) {
    srand((unsigned) time(NULL));
    enable_raw_mode();
    printf(CUR_HIDE);

    int high_scores[NUM_SCORES];
    load_high_scores(high_scores);

    for (;;) {
        int choice = show_main_menu(high_scores);
        if (choice == 1) {
            int colour_idx = show_colour_menu();
            run_game(high_scores, SNAKE_COLOURS[colour_idx].code);
        } else if (choice == 2) {
            show_high_score(high_scores);
        } else if (choice == 3) {
            show_instructions();
        } else {
            break; /* Exit */
        }
    }

    clear_screen();
    printf(CUR_SHOW CLR_RESET "Thanks for playing! Best score: %d\n", high_scores[0]);
    return 0;
}
