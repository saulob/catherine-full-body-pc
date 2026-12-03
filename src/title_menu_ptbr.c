#include "title_menu_ptbr.h"

#include <stdio.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

enum {
    BMD_MAGIC = 0x12345678u,
    BMD_COUNT = 39,
    BMD_SIZE = 7400,
    BMD_RVA = 0x98e220u,
    BMD_BASE = 0x18u,
};

/* UTF-8 strings with '\x1f' marking internal NUL line breaks between two displayed lines. */
static const char *const kPtBrEntries[BMD_COUNT] = {
    "Aproveite a hist\xc3\xb3ria controlando nosso atormentado\x1fprotagonista e guiando-o rumo \xc3\xa0 liberdade.",
    "Comece a hist\xc3\xb3ria desde o in\xc3\xad" "cio.",
    "Continue a hist\xc3\xb3ria de onde parou.",
    "Pesadelos tranquilos assombram nosso protagonista.\x1f" "Escolha se nunca quiser morrer.",
    "Pesadelos simples assombram nosso protagonista. Escolha\x1fse quiser jogar em um ritmo tranquilo.",
    "Pesadelos comuns assombram nosso protagonista. Escolha\x1fse quiser um pouco de desafio.",
    "Pesadelos assustadores assombram nosso protagonista.\x1f" "Escolha se quiser aperfei\xc3\xa7oar sua t\xc3\xa9" "cnica.",
    "Neste modo, todos os blocos t\xc3\xaam o tamanho normal.\x1fRecomendado para quem busca a jogabilidade tradicional.",
    "Neste modo, blocos de formatos incomuns aparecem nos\x1fquebra-cabe\xc3\xa7" "as. Recomendado para quem busca uma experi\xc3\xaancia nova.",
    "Muito bem. Aproveite o mundo de Catherine: Full Body em um ritmo tranquilo.",
    "Muito bem. Aproveite o mundo de Catherine: Full Body com conforto.",
    "Muito bem. Aproveite o mundo de Catherine: Full Body plenamente.",
    "Muito bem. Aproveite o mundo de Catherine: Full Body ao m\xc3\xa1ximo.",
    "Encare desafios dif\xc3\xad" "ceis. H\xc3\xa1 um n\xc3\xbamero limitado de\x1fitens para usar no quebra-cabe\xc3\xa7" "a.",
    "Escale Babel sozinho.",
    "Escale Babel com um amigo.",
    "Veja os recordes de Babel.",
    "Veja o ranking de Babel.",
    "Enfrente outro jogador para vencer em\x1fv\xc3\xa1rias fases de quebra-cabe\xc3\xa7" "a.",
    "Enfrente um oponente online ou jogue em\x1f" "coopera\xc3\xa7\xc3\xa3o com um amigo.",
    "Dispute pontos contra oponentes de n\xc3\xadvel parecido.\x1fLute pela vit\xc3\xb3ria e suba no ranking.",
    "Enfrente oponentes aleat\xc3\xb3rios\x1fsem afetar o ranking.",
    "Jogue com um amigo online. Voc\xc3\xaa pode escolher\x1f" "entre Coliseu e Babel.",
    "Veja o ranking do Coliseu.",
    "Veja o ranking de Babel.",
    "Altere as configura\xc3\xa7\xc3\xb5" "es.",
    "Sair do jogo e voltar para a \xc3\xa1rea de trabalho.",
    "Salve seus dados na nuvem.",
    "Carregue os dados salvos na nuvem.",
    "Voc\xc3\xaa parece estar segurando esse bot\xc3\xa3o de prop\xc3\xb3sito.\x1fSer\xc3\xa1 que j\xc3\xa1 nos encontramos antes?",
    "Comando desconhecido. N\xc3\xa3o tenho nada para voc\xc3\xaa.",
    "Comando desconhecido. N\xc3\xa3o posso dar o que n\xc3\xa3o tenho.",
    "\xc3\x89 um tanto preocupante que voc\xc3\xaa continue inserindo\x1f" "esses comandos.",
    "No momento, n\xc3\xa3o h\xc3\xa1 pesadelo mais f\xc3\xa1" "cil que Seguro.",
    "Que tal ao menos um cumprimento? Quanto tempo, hein?",
    "Por que n\xc3\xa3o para de enrolar e come\xc3\xa7" "a logo o jogo?",
    "Parece que voc\xc3\xaa gosta de fazer desvios.",
    "Sei que \xc3\xa9 repentino, mas aqui vai um conselho.",
    "\"O tempo pode ser curto, mas n\xc3\xa3o fazer nada j\xc3\xa1 \xc3\xa9 um\x1fpasso adiante.\" --Seu Vener\xc3\xa1vel Narrador",
};

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t to_utf16(const char *s, uint16_t *out, size_t cap) {
    size_t n = 0;
    for (const uint8_t *p = (const uint8_t *)s; *p;) {
        uint32_t cp = 0;
        if (*p == 0x1f) {
            cp = 0;
            ++p;
        } else if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            cp = ((uint32_t)(*p & 0x1f) << 6) | (uint32_t)(p[1] & 0x3f);
            p += 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            cp = ((uint32_t)(*p & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (uint32_t)(p[2] & 0x3f);
            p += 3;
        } else {
            return 0;
        }
        if (n >= cap) return 0;
        out[n++] = (uint16_t)cp;
    }
    return n;
}

static int fail(char *error, size_t error_size, const char *msg) {
    if (error && error_size) snprintf(error, error_size, "%s", msg);
    return 0;
}

int cfb_title_menu_ptbr_apply(uint8_t *image, uint64_t size, const char *build, char *error, size_t error_size) {
    if (!image || !build || strcmp(build, "CUSA14836-1.00") != 0)
        return fail(error, error_size, "unsupported build for pt-BR title descriptions");
    if (size < (uint64_t)BMD_RVA + BMD_SIZE)
        return fail(error, error_size, "image too small for title BMD");

    uint8_t *bmd = image + BMD_RVA;
    if (read_u32(bmd) != BMD_MAGIC || read_u32(bmd + 0x0c) != BMD_SIZE || read_u32(bmd + 0x1c) != BMD_COUNT)
        return fail(error, error_size, "title BMD header mismatch");

    const uint32_t rel_off = read_u32(bmd + 0x10);
    if (rel_off > BMD_SIZE) return fail(error, error_size, "title BMD reloc offset out of range");

    static const uint8_t kCtrl[6] = {0x41, 0xd8, 0x01, 0xd9, 0x01, 0x00};
    typedef struct { uint32_t text_at, cap; uint16_t units[128]; size_t count; } Slot;
    Slot slots[BMD_COUNT];

    for (uint32_t i = 0; i < BMD_COUNT; ++i) {
        const uint32_t off = read_u32(bmd + 0x28 + i * 4);
        const uint32_t next_pos = (i + 1 < BMD_COUNT) ? (BMD_BASE + read_u32(bmd + 0x28 + (i + 1) * 4)) : rel_off;
        const uint32_t entry_pos = BMD_BASE + off;
        if (entry_pos + 0x32 > next_pos || next_pos > rel_off)
            return fail(error, error_size, "title BMD entry out of range");
        if (memcmp(bmd + entry_pos + 4, "MSG_", 4) != 0)
            return fail(error, error_size, "title BMD entry name mismatch");
        if (memcmp(bmd + entry_pos + 0x2c, kCtrl, sizeof(kCtrl)) != 0)
            return fail(error, error_size, "title BMD control header mismatch");
        const uint32_t text_at = entry_pos + 0x32;
        const uint32_t cap = next_pos - text_at;
        const size_t n = to_utf16(kPtBrEntries[i], slots[i].units, COUNT(slots[i].units));
        if (!n || n * 2 + 4 > cap)
            return fail(error, error_size, "pt-BR title description does not fit its slot");
        slots[i].text_at = text_at;
        slots[i].cap = cap;
        slots[i].count = n;
    }

    for (uint32_t i = 0; i < BMD_COUNT; ++i) {
        uint8_t *dst = bmd + slots[i].text_at;
        memset(dst, 0, slots[i].cap);
        for (size_t k = 0; k < slots[i].count; ++k) {
            dst[k * 2] = (uint8_t)(slots[i].units[k] & 0xff);
            dst[k * 2 + 1] = (uint8_t)(slots[i].units[k] >> 8);
        }
        dst[slots[i].count * 2] = 0x00;
        dst[slots[i].count * 2 + 1] = 0x00;
        dst[slots[i].count * 2 + 2] = 0x21;
        dst[slots[i].count * 2 + 3] = 0xd8;
    }
    return BMD_COUNT;
}
