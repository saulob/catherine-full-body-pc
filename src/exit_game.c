#include "exit_game.h"

#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

enum {
    MESSAGE_MAGIC = 0x12345678,
    MESSAGE_COUNT = 39,
    MESSAGE_SIZE_AT = 0xc,
    MESSAGE_COUNT_AT = 0x1c,
    MESSAGE_OFFSETS_AT = 0x28,
    MESSAGE_BLOCK_AT = 0x18,
    MESSAGE_NAME_AT = 4,
    MESSAGE_CONTROL_AT = 0x2c,
    MESSAGE_TEXT_AT = 0x32,
    EXIT_MESSAGE = 26,
    EXIT_ROW = CFB_EXIT_GAME_ROWS,
    TABLE_ROWS_BYTES = CFB_EXIT_GAME_ROWS * CFB_EXIT_GAME_ROW_BYTES,
    TABLE_NAME_AT = TABLE_ROWS_BYTES + CFB_EXIT_GAME_ROW_BYTES
};

static const CfbExitGameSites kSites[] = {
    {"CUSA14836-1.00",
     0x83b4d0,
     {0x389245, 0x389fe1, 0x38a0f9},
     {0x389730, 0x389cf5, 0x389d1c, 0x389edf, 0x389fe8, 0x38a117},
     0x38bf70,
     0x38c9f0,
     0x38a1d0,
     0xd49800,
     0xd4a000,
     {0x98e220, 0x98ff10, 0x991e10, 0x993bf0, 0x9959d0},
     {0x6e01042d, 0xb014904d, 0x93b6a64e, 0x14c993ea, 0x091dabb5}},
};

const CfbExitGameSites *cfb_exit_game_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* What a menu row holds besides its handler: the name of its label node, its description message, its voice state, its
 * key animation and the key's two sounds. */
typedef struct {
    char name;
    int32_t message, state, animation;
    int16_t sound, move_sound;
} Row;

static const Row kRows[CFB_EXIT_GAME_ROWS] = {
    {'1', 0, 101, 6, 3107, 3333}, {'2', 13, 102, 5, 3108, 3334}, {'3', 18, 103, 4, 3109, 3335},
    {'4', 19, 26100, 3, 3110, 3336}, {'5', 25, 104, 2, 3111, 3337},
};

/* The sixth key follows the fifth in the sounds, takes the key animation after Config's and its message, and keeps
 * Config's voice state, so the cursor moving between the two starts no other voice. */
static const Row kExitRow = {'6', EXIT_MESSAGE, 104, 1, 3112, 3338};

static const char *const kTexts[CFB_EXIT_GAME_LANGUAGES] = {
    "Exit the game and return to the desktop.",
    "Quitter le jeu et retourner au bureau.",
    "Esci dal gioco e torna al desktop.",
    ("Spiel beenden und zum Desktop zur\xc3\xbc" "ckkehren."),
    "Salir del juego y volver al escritorio.",
};
static const char kPtBrText[] = "Sair do jogo e voltar para a \xc3\xa1" "rea de trabalho.";
static int exit_game_pt_br;
void cfb_exit_game_set_pt_br(int active) { exit_game_pt_br = active != 0; }
static const char *const kTextNames[CFB_EXIT_GAME_LANGUAGES] = {
    "exit game text (English)", "exit game text (French)", "exit game text (Italian)", "exit game text (German)",
    "exit game text (Spanish)",
};

static const short kPrologue[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
/* movsx rax, word [rbx + 0xb0]: the cursor; the row's handler is called with the title object plus its offset. */
static const short kDispatch[] = {0x48, 0x0f, 0xbf, 0x83, 0xb0, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x04, 0x80, 0x49,
                                  0x8b, 0x7c, 0xc5, 0x10, 0x48, 0x01, 0xdf, 0x41, 0xff, 0x54, 0xc5, 0x08};
static const short kTableLoad[] = {0x4c, 0x8d, 0x2d, ANY, ANY, ANY, ANY};

/* mov esi, -1 or the cursor; mov ecx, 5; mov rdi, rbx; mov rdx, r13; call place */
static const short kCountPlace[] = {0xbe, 0xff, 0xff, 0xff, 0xff, 0xb9, 0x05, 0x00, 0x00, 0x00,
                                    0x48, 0x89, 0xdf, 0x4c, 0x89, 0xea, 0xe8, ANY,  ANY,  ANY, ANY};
static const short kCountPlaceCursor[] = {0x0f, 0xbf, 0xb3, 0xb0, 0x00, 0x00, 0x00, 0xb9, 0x05, 0x00, 0x00, 0x00,
                                          0x48, 0x89, 0xdf, 0x4c, 0x89, 0xea, 0xe8, ANY,  ANY,  ANY,  ANY};
/* The table is loaded, then place is called with the cursor. */
static const short kCountLoopHead[] = {0x4c, 0x8d, 0x2d, ANY,  ANY,  ANY,  ANY,  0xb9, 0x05, 0x00, 0x00, 0x00,
                                       0x48, 0x89, 0xdf, 0x0f, 0xbf, 0xb3, 0xb0, 0x00, 0x00, 0x00, 0x4c, 0x89,
                                       0xea, 0xe8, ANY,  ANY,  ANY,  ANY};
/* select(this, &cursor, table, 5, 0) */
static const short kCountSelect[] = {0x48, 0x8b, 0xb5, 0xe0, 0xfe, 0xff, 0xff, 0xb9, 0x05, 0x00, 0x00, 0x00,
                                     0x45, 0x31, 0xc0, 0x48, 0x89, 0xdf, 0x4c, 0x89, 0xea, 0xe8, ANY,  ANY,
                                     ANY,  ANY,  0x85, 0xc0, 0x0f, 0x84};

/* Each mov ecx, 5: its pattern, how far the pattern starts before it, where its call is from it, and whether the call
 * is to select (else to place). */
typedef struct {
    const short *pattern;
    size_t length;
    uint8_t lead, call;
    int selects;
} CountSite;

static const CountSite kCountSites[6] = {
    {kCountPlace, COUNT(kCountPlace), 5, 11, 0},       {kCountPlace, COUNT(kCountPlace), 5, 11, 0},
    {kCountPlaceCursor, COUNT(kCountPlaceCursor), 7, 11, 0}, {kCountPlace, COUNT(kCountPlace), 5, 11, 0},
    {kCountLoopHead, COUNT(kCountLoopHead), 7, 18, 0}, {kCountSelect, COUNT(kCountSelect), 7, 14, 1},
};

static const CfbLocator kLocators[] = {
    {"menu row handler call", kDispatch, COUNT(kDispatch)},
    {"menu table, row count and label colours", kCountLoopHead, COUNT(kCountLoopHead)},
    {"menu table, row count and cursor", kCountSelect, COUNT(kCountSelect)},
};

const CfbLocator *cfb_exit_game_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static uint32_t crc32(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t read_u32(const uint8_t *at) {
    uint32_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static uint64_t read_u64(const uint8_t *at) {
    uint64_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static int range_in(uint64_t size, uint64_t at, uint64_t length) {
    return at <= size && length <= size - at;
}

static int cstring_is(const uint8_t *image, uint64_t size, uint64_t at, char name) {
    return range_in(size, at, 2) && image[at] == (uint8_t)name && image[at + 1] == 0;
}

/* push rbp; mov rbp, rsp starts every row handler; the two menu routines also save the same five registers. */
static int function_at(const uint8_t *image, uint64_t size, uint64_t at, size_t length) {
    return cfb_pattern_at(image, size, at, kPrologue, length);
}

/* One row as the game's table stores it: name and handler as image offsets before the relocations, absolute after. */
static int row_matches(const uint8_t *row, const Row *want, uint64_t base, const uint8_t *image, uint64_t size) {
    const uint64_t name = read_u64(row), handler = read_u64(row + 8);
    if (name < base || handler < base || !cstring_is(image, size, name - base, want->name) ||
        !function_at(image, size, handler - base, 4) || read_u64(row + 16))
        return 0;
    int32_t message, state, animation;
    int16_t sound, move_sound;
    memcpy(&message, row + 0x18, 4);
    memcpy(&state, row + 0x1c, 4);
    memcpy(&animation, row + 0x20, 4);
    memcpy(&sound, row + 0x24, 2);
    memcpy(&move_sound, row + 0x26, 2);
    return message == want->message && state == want->state && animation == want->animation && sound == want->sound &&
           move_sound == want->move_sound;
}

static int rows_match(const uint8_t *image, uint64_t size, uint64_t table, uint64_t base) {
    if (!range_in(size, table, TABLE_ROWS_BYTES)) return 0;
    for (int i = 0; i < CFB_EXIT_GAME_ROWS; ++i)
        if (!row_matches(image + table + (uint64_t)i * CFB_EXIT_GAME_ROW_BYTES, &kRows[i], base, image, size)) return 0;
    return 1;
}

static int is_zero(const uint8_t *at, size_t length) {
    for (size_t i = 0; i < length; ++i)
        if (at[i]) return 0;
    return 1;
}

static int calls(const uint8_t *image, uint64_t size, uint64_t call, uint64_t function) {
    return call < size && image[call] == 0xe8 && cfb_rel32_target(image, size, call, 5) == function;
}

static int count_site(const uint8_t *image, uint64_t size, const CfbExitGameSites *sites, int index) {
    const CountSite *site = &kCountSites[index];
    const uint64_t at = sites->count_loads[index];
    return at >= site->lead && cfb_pattern_at(image, size, at - site->lead, site->pattern, site->length) &&
           calls(image, size, at + site->call, site->selects ? sites->select : sites->place);
}

/* The UTF-8 text as UTF-16 code units; 0 for anything past two-byte sequences. */
static size_t to_utf16(const char *text, uint16_t *out, size_t capacity) {
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        uint32_t unit;
        if (*p < 0x80) {
            unit = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            unit = ((uint32_t)(*p & 0x1f) << 6) | (p[1] & 0x3f);
            p += 2;
        } else {
            return 0;
        }
        if (count == capacity) return 0;
        out[count++] = (uint16_t)unit;
    }
    return count;
}

/* The sixth row's description in one language: the text and the end mark the game wrote, up to and including the end
 * mark's code unit. */
static int message_region(const uint8_t *image, uint64_t size, uint64_t message, uint32_t crc, uint64_t *text,
                          uint64_t *length) {
    if (!range_in(size, message, MESSAGE_OFFSETS_AT + MESSAGE_COUNT * 4) || read_u32(image + message) != MESSAGE_MAGIC ||
        read_u32(image + message + MESSAGE_COUNT_AT) != MESSAGE_COUNT)
        return 0;
    const uint32_t total = read_u32(image + message + MESSAGE_SIZE_AT);
    if (!range_in(size, message, total)) return 0;
    const uint32_t offset = read_u32(image + message + MESSAGE_OFFSETS_AT + 4 * EXIT_MESSAGE);
    const uint32_t next = read_u32(image + message + MESSAGE_OFFSETS_AT + 4 * (EXIT_MESSAGE + 1));
    if (total < MESSAGE_BLOCK_AT || offset > total || next > total - MESSAGE_BLOCK_AT || offset + MESSAGE_TEXT_AT >= next)
        return 0;
    const uint8_t *block = image + message + offset + MESSAGE_BLOCK_AT;
    const uint64_t end = (uint64_t)next + MESSAGE_BLOCK_AT;
    static const uint8_t control[] = {0x41, 0xd8, 0x01, 0xd9, 0x01, 0x00};
    if (memcmp(block + MESSAGE_NAME_AT, "MSG_06_00", 10) || memcmp(block + MESSAGE_CONTROL_AT, control, sizeof(control)))
        return 0;
    uint64_t at = (uint64_t)offset + MESSAGE_BLOCK_AT + MESSAGE_TEXT_AT;
    static const uint8_t mark[] = {0x00, 0x00, 0x21, 0xd8};
    while (at + sizeof(mark) <= end && memcmp(image + message + at, mark, sizeof(mark))) at += 2;
    if (at + sizeof(mark) > end) return 0;
    const uint64_t first = message + offset + MESSAGE_BLOCK_AT + MESSAGE_TEXT_AT;
    const uint64_t region = message + at + sizeof(mark) - first;
    if (crc32(image + first, (size_t)region) != crc) return 0;
    *text = first;
    *length = region;
    return 1;
}

static int plan_text(const uint8_t *image, uint64_t size, const CfbExitGameSites *sites, int language,
                     CfbPatchSet *set, char *error, size_t error_size) {
    uint64_t first, length;
    if (!message_region(image, size, sites->messages[language], sites->message_crc[language], &first, &length))
        return fail(error, error_size, "a menu message differs");
    uint16_t units[72];
    uint8_t text[160] = {0};
    const char *label = (language == 0 && exit_game_pt_br) ? kPtBrText : kTexts[language];
    const size_t count = to_utf16(label, units, COUNT(units));
    if (!count || count * 2 + 4 > length || length > sizeof(text))
        return fail(error, error_size, "the Exit Game text does not fit its message");
    for (size_t i = 0; i < count; ++i) {
        text[2 * i] = (uint8_t)units[i];
        text[2 * i + 1] = (uint8_t)(units[i] >> 8);
    }
    text[count * 2 + 2] = 0x21;
    text[count * 2 + 3] = 0xd8;
    for (uint64_t done = 0; done < length; done += CFB_PATCH_MAX_BYTES) {
        const size_t chunk = length - done < CFB_PATCH_MAX_BYTES ? (size_t)(length - done) : CFB_PATCH_MAX_BYTES;
        if (!cfb_patch_add(set, kTextNames[language], first + done, image + first + done, text + done, chunk, error,
                           error_size))
            return 0;
    }
    return 1;
}

int cfb_exit_game_plan(const uint8_t *image, uint64_t size, const CfbExitGameSites *sites, CfbExitGamePlan *out,
                       char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (!function_at(image, size, sites->select, COUNT(kPrologue)) || !function_at(image, size, sites->place, COUNT(kPrologue)) ||
        !cfb_pattern_at(image, size, sites->dispatch, kDispatch, COUNT(kDispatch)))
        return fail(error, error_size, "the menu routines differ");
    if (!rows_match(image, size, sites->table, 0)) return fail(error, error_size, "the main menu's table differs");
    for (int i = 0; i < 3; ++i) {
        const uint64_t at = sites->table_loads[i];
        if (!cfb_pattern_at(image, size, at, kTableLoad, COUNT(kTableLoad)) ||
            cfb_rel32_target(image, size, at, 7) != sites->table)
            return fail(error, error_size, "the main menu's table is loaded differently");
    }
    for (int i = 0; i < 6; ++i)
        if (!count_site(image, size, sites, i)) return fail(error, error_size, "the main menu's row count differs");
    for (size_t i = 0; i < COUNT(kLocators); ++i) {
        uint32_t found = cfb_pattern_count(image, size, kLocators[i].pattern, kLocators[i].count, 2, NULL);
        if (found != 1) return fail(error, error_size, "the menu code is not unique");
    }
    if ((sites->new_table & 7) || sites->new_table + CFB_EXIT_GAME_TABLE_BYTES > sites->new_table_end ||
        !range_in(size, sites->new_table, CFB_EXIT_GAME_TABLE_BYTES) ||
        !is_zero(image + sites->new_table, CFB_EXIT_GAME_TABLE_BYTES))
        return fail(error, error_size, "no free room for the six-row table");

    CfbPatchSet set;
    memset(&set, 0, sizeof(set));
    for (int i = 0; i < 3; ++i) {
        const uint64_t at = sites->table_loads[i];
        const int32_t disp = (int32_t)((int64_t)sites->new_table - (int64_t)(at + 7));
        if (!cfb_patch_add(&set, "exit game table load", at + 3, image + at + 3, &disp, 4, error, error_size)) return 0;
    }
    static const uint8_t six = EXIT_ROW + 1;
    for (int i = 0; i < 6; ++i)
        if (!cfb_patch_add(&set, "exit game row count", (uint64_t)sites->count_loads[i] + 1,
                           image + sites->count_loads[i] + 1, &six, 1, error, error_size))
            return 0;
    for (int language = 0; language < CFB_EXIT_GAME_LANGUAGES; ++language)
        if (!plan_text(image, size, sites, language, &set, error, error_size)) return 0;
    if (!cfb_patch_check(image, size, &set, error, error_size)) return 0;
    out->patches = set;
    out->table = sites->new_table;
    out->table_bytes = CFB_EXIT_GAME_TABLE_BYTES;
    return 1;
}

int cfb_exit_game_check_relocations(const CfbExitGamePlan *plan, const uint64_t *targets, size_t count, char *error,
                                    size_t error_size) {
    if (!cfb_patch_check_relocations(&plan->patches, targets, count, error, error_size)) return 0;
    for (size_t i = 0; i < count; ++i)
        if (targets[i] < plan->table + plan->table_bytes && plan->table < targets[i] + 8)
            return fail(error, error_size, "a relocation writes into the six-row table");
    return 1;
}

int cfb_exit_game_write_table(uint8_t *image, uint64_t size, const CfbExitGameSites *sites, uint64_t handler) {
    const uint64_t base = (uint64_t)(uintptr_t)image;
    if (!sites || !range_in(size, sites->new_table, CFB_EXIT_GAME_TABLE_BYTES) ||
        !is_zero(image + sites->new_table, CFB_EXIT_GAME_TABLE_BYTES) || !rows_match(image, size, sites->table, base))
        return 0;
    uint8_t *table = image + sites->new_table;
    memcpy(table, image + sites->table, TABLE_ROWS_BYTES);
    uint8_t *row = table + (uint64_t)EXIT_ROW * CFB_EXIT_GAME_ROW_BYTES;
    const uint64_t name = base + sites->new_table + TABLE_NAME_AT;
    memcpy(row, &name, 8);
    memcpy(row + 8, &handler, 8);
    memcpy(row + 0x18, &kExitRow.message, 4);
    memcpy(row + 0x1c, &kExitRow.state, 4);
    memcpy(row + 0x20, &kExitRow.animation, 4);
    memcpy(row + 0x24, &kExitRow.sound, 2);
    memcpy(row + 0x26, &kExitRow.move_sound, 2);
    table[TABLE_NAME_AT] = (uint8_t)kExitRow.name;
    return 1;
}

static int active;

int cfb_exit_game_main_menu(const CfbExitGameSites *sites, uint64_t table, int count) {
    if (!sites) return 0;
    if (table == sites->table && count == CFB_EXIT_GAME_ROWS) return 1;
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE) && table == sites->new_table && count == CFB_EXIT_GAME_ROWS + 1;
}

void cfb_exit_game_set_active(int value) {
    __atomic_store_n(&active, value != 0, __ATOMIC_RELEASE);
}

int cfb_exit_game_active(void) {
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE);
}

static CfbExitGameClose host_close;
static int requested;

void cfb_exit_game_set_host(CfbExitGameClose close) {
    host_close = close;
}

int cfb_exit_game_request(void) {
    if (__atomic_exchange_n(&requested, 1, __ATOMIC_ACQ_REL)) return 0;
    puts("Exit Game: requested from the main menu");
    if (!host_close || !host_close()) puts("Exit Game: the window did not take the request");
    return 1;
}

int cfb_exit_game_requested(void) {
    return __atomic_load_n(&requested, __ATOMIC_ACQUIRE);
}

CFB_GUEST_ABI int cfb_exit_game_title_entry(void *title) {
    (void)title;
    cfb_exit_game_request();
    return 0;
}

void cfb_exit_game_reset(void) {
    __atomic_store_n(&requested, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    exit_game_pt_br = 0;
    host_close = NULL;
}
