// 3DS 簡易テキストブラウザ v0.1
// A: URL入力 / 十字キー上下: スクロール / L,R: ページ送り / START: 終了

#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>

#define MAX_REDIRECTS 5
#define MAX_BODY      (512 * 1024)
#define COLS          58      // 1行の最大桁数(全角は2桁として数える)
#define LINE_H        14.0f
#define VISIBLE       16

static char errmsg[128] = "";

/* ---------- URL処理 ---------- */

// リダイレクト先(相対URL対応)を cur に反映
static void resolve_url(char *cur, size_t n, const char *loc) {
    if (!strncmp(loc, "http://", 7) || !strncmp(loc, "https://", 8)) {
        snprintf(cur, n, "%s", loc);
        return;
    }
    const char *p = strstr(cur, "://");
    if (!p) return;
    const char *slash = strchr(p + 3, '/');
    int hostEnd = slash ? (int)(slash - cur) : (int)strlen(cur);
    char base[1024];
    snprintf(base, sizeof base, "%.*s", hostEnd, cur);
    if (loc[0] == '/') snprintf(cur, n, "%s%s", base, loc);
    else               snprintf(cur, n, "%s/%s", base, loc);
}

/* ---------- 通信 ---------- */

static char *fetch(const char *url, size_t *outSize) {
    char cur[1024];
    snprintf(cur, sizeof cur, "%s", url);
    errmsg[0] = 0;

    for (int r = 0; r <= MAX_REDIRECTS; r++) {
        httpcContext ctx;
        Result res = httpcOpenContext(&ctx, HTTPC_METHOD_GET, cur, 1);
        if (R_FAILED(res)) { snprintf(errmsg, sizeof errmsg, "open失敗 0x%08lX", res); return NULL; }

        // 学習用: 証明書検証を無効化(セキュリティ上は推奨されません)
        httpcSetSSLOpt(&ctx, SSLCOPT_DisableVerify);
        httpcSetKeepAlive(&ctx, HTTPC_KEEPALIVE_ENABLED);
        httpcAddRequestHeaderField(&ctx, "User-Agent", "3DSBrowser/0.1");

        res = httpcBeginRequest(&ctx);
        if (R_FAILED(res)) {
            snprintf(errmsg, sizeof errmsg, "接続失敗 0x%08lX", res);
            httpcCloseContext(&ctx);
            return NULL;
        }

        u32 status = 0;
        httpcGetResponseStatusCode(&ctx, &status);

        if (status >= 300 && status < 400) {
            char loc[1024];
            if (R_SUCCEEDED(httpcGetResponseHeader(&ctx, "Location", loc, sizeof loc))) {
                httpcCloseContext(&ctx);
                resolve_url(cur, sizeof cur, loc);
                continue;
            }
        }
        if (status != 200) {
            snprintf(errmsg, sizeof errmsg, "HTTPステータス %lu", status);
            httpcCloseContext(&ctx);
            return NULL;
        }

        size_t size = 0, cap = 0x8000;
        char *buf = malloc(cap + 1);
        if (!buf) { httpcCloseContext(&ctx); return NULL; }

        Result rr;
        do {
            if (size + 0x1000 > cap) {
                if (cap >= MAX_BODY) break;
                cap *= 2;
                char *nb = realloc(buf, cap + 1);
                if (!nb) break;
                buf = nb;
            }
            u32 got = 0;
            rr = httpcDownloadData(&ctx, (u8 *)buf + size, 0x1000, &got);
            size += got;
        } while (rr == (Result)HTTPC_RESULTCODE_DOWNLOADPENDING);

        httpcCloseContext(&ctx);
        buf[size] = 0;
        *outSize = size;
        return buf;
    }
    snprintf(errmsg, sizeof errmsg, "リダイレクトが多すぎます");
    return NULL;
}

/* ---------- HTML → テキスト ---------- */

static void put_utf8(char *out, size_t *o, unsigned cp) {
    if (cp < 0x80) out[(*o)++] = (char)cp;
    else if (cp < 0x800) {
        out[(*o)++] = 0xC0 | (cp >> 6);
        out[(*o)++] = 0x80 | (cp & 0x3F);
    } else if (cp < 0x10000) {
        out[(*o)++] = 0xE0 | (cp >> 12);
        out[(*o)++] = 0x80 | ((cp >> 6) & 0x3F);
        out[(*o)++] = 0x80 | (cp & 0x3F);
    } else {
        out[(*o)++] = 0xF0 | (cp >> 18);
        out[(*o)++] = 0x80 | ((cp >> 12) & 0x3F);
        out[(*o)++] = 0x80 | ((cp >> 6) & 0x3F);
        out[(*o)++] = 0x80 | (cp & 0x3F);
    }
}

static void put_nl(char *out, size_t *o) {
    if (*o > 0 && out[*o - 1] != '\n') out[(*o)++] = '\n';
}

static bool is_block(const char *n) {
    static const char *t[] = {"br","p","div","li","tr","ul","ol","table","section",
        "article","header","footer","h1","h2","h3","h4","h5","h6","blockquote","pre",NULL};
    for (int i = 0; t[i]; i++) if (!strcmp(n, t[i])) return true;
    return false;
}

static char *html_to_text(const char *html, size_t len) {
    char *out = malloc(len * 2 + 64);
    if (!out) return NULL;
    size_t o = 0;
    bool skip = false, lastSpace = true;

    for (size_t i = 0; i < len; i++) {
        char c = html[i];

        if (c == '<') {
            if (!strncmp(html + i, "<!--", 4)) {
                const char *e = strstr(html + i + 4, "-->");
                if (!e) break;
                i = (size_t)(e - html) + 2;
                continue;
            }
            size_t j = i + 1;
            bool closing = false;
            if (j < len && html[j] == '/') { closing = true; j++; }
            char name[16]; size_t k = 0;
            while (j < len && k < 15 && isalnum((unsigned char)html[j]))
                name[k++] = tolower((unsigned char)html[j++]);
            name[k] = 0;

            size_t e = i;
            while (e < len && html[e] != '>') e++;

            if (!strcmp(name, "script") || !strcmp(name, "style")) skip = !closing;
            else if (!skip && is_block(name)) {
                put_nl(out, &o);
                if (!closing && !strcmp(name, "li")) { out[o++] = '-'; out[o++] = ' '; }
                lastSpace = true;
            }
            i = e;
            continue;
        }
        if (skip) continue;

        if (c == '&') {
            const char *semi = memchr(html + i, ';', (i + 10 < len) ? 10 : len - i);
            if (semi) {
                size_t l = (size_t)(semi - (html + i)) - 1;
                const char *ent = html + i + 1;
                bool ok = true;
                if (l == 3 && !strncmp(ent, "amp", 3)) out[o++] = '&';
                else if (l == 2 && !strncmp(ent, "lt", 2)) out[o++] = '<';
                else if (l == 2 && !strncmp(ent, "gt", 2)) out[o++] = '>';
                else if (l == 4 && !strncmp(ent, "quot", 4)) out[o++] = '"';
                else if (l == 4 && !strncmp(ent, "nbsp", 4)) out[o++] = ' ';
                else if (l >= 2 && ent[0] == '#') {
                    unsigned cp = (ent[1] == 'x' || ent[1] == 'X')
                        ? (unsigned)strtoul(ent + 2, NULL, 16)
                        : (unsigned)strtoul(ent + 1, NULL, 10);
                    if (cp) put_utf8(out, &o, cp); else ok = false;
                } else ok = false;
                if (ok) { i = (size_t)(semi - html); lastSpace = false; continue; }
            }
        }

        if (isspace((unsigned char)c)) {
            if (!lastSpace) out[o++] = ' ';
            lastSpace = true;
        } else {
            out[o++] = c;
            lastSpace = false;
        }
    }
    out[o] = 0;
    return out;
}

/* ---------- 行に折り返し ---------- */

static char **lines = NULL;
static int nlines = 0, linesCap = 0;

static void clear_lines(void) {
    for (int i = 0; i < nlines; i++) free(lines[i]);
    free(lines);
    lines = NULL; nlines = linesCap = 0;
}

static void add_line(const char *s, size_t len) {
    if (nlines == linesCap) {
        linesCap = linesCap ? linesCap * 2 : 256;
        lines = realloc(lines, sizeof(char *) * linesCap);
    }
    char *p = malloc(len + 1);
    memcpy(p, s, len);
    p[len] = 0;
    lines[nlines++] = p;
}

static void wrap_logical(const char *s, size_t len) {
    size_t start = 0, i = 0;
    int col = 0;
    long lastSp = -1;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        int cl = c < 0x80 ? 1 : (c >> 5 == 6 ? 2 : (c >> 4 == 14 ? 3 : 4));
        int w  = c < 0x80 ? 1 : 2;
        if (i + cl > len) cl = (int)(len - i);
        if (col + w > COLS) {
            bool atSpace = (lastSp > (long)start);
            size_t brk = atSpace ? (size_t)lastSp : i;
            add_line(s + start, brk - start);
            start = atSpace ? brk + 1 : brk;
            i = start; col = 0; lastSp = -1;
            continue;
        }
        if (c == ' ') lastSp = (long)i;
        col += w; i += cl;
    }
    add_line(s + start, len - start);
}

static void build_lines(const char *text) {
    clear_lines();
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        while (l > 0 && *p == ' ') { p++; l--; }   // 行頭の空白を除去
        if (l > 0) wrap_logical(p, l);
        if (!nl) break;
        p = nl + 1;
    }
}

/* ---------- 描画 ---------- */

static C3D_RenderTarget *topT, *botT;
static C2D_TextBuf textBuf;
static char curUrl[1024] = "https://";
static int scroll = 0;

static void draw_str(const char *s, float x, float y, float scale, u32 color) {
    C2D_Text t;
    C2D_TextParse(&t, textBuf, s);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, scale, scale, color);
}

static void draw_frame(const char *status) {
    u32 white = C2D_Color32(255, 255, 255, 255);
    u32 black = C2D_Color32(20, 20, 20, 255);
    u32 gray  = C2D_Color32(90, 90, 90, 255);
    u32 red   = C2D_Color32(200, 30, 30, 255);

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TextBufClear(textBuf);

    C2D_TargetClear(topT, white);
    C2D_SceneBegin(topT);
    for (int i = 0; i < VISIBLE; i++) {
        int idx = scroll + i;
        if (idx >= nlines) break;
        if (lines[idx][0]) draw_str(lines[idx], 4.0f, 2.0f + i * LINE_H, 0.5f, black);
    }

    C2D_TargetClear(botT, white);
    C2D_SceneBegin(botT);
    draw_str("簡易ブラウザ v0.1", 8, 6, 0.6f, black);
    draw_str(curUrl, 8, 30, 0.45f, gray);
    char pos[64];
    snprintf(pos, sizeof pos, "%d / %d 行", nlines ? scroll + 1 : 0, nlines);
    draw_str(pos, 8, 50, 0.45f, gray);
    if (status && status[0]) draw_str(status, 8, 72, 0.5f, red);
    draw_str("A: URLを入力", 8, 150, 0.5f, black);
    draw_str("十字キー上下: スクロール", 8, 170, 0.5f, black);
    draw_str("L / R: ページ送り", 8, 190, 0.5f, black);
    draw_str("START: 終了", 8, 210, 0.5f, black);

    C3D_FrameEnd(0);
}

/* ---------- ページ読み込み ---------- */

static void load_page(const char *url) {
    draw_frame("読み込み中...");
    size_t size = 0;
    char *html = fetch(url, &size);
    if (!html) {
        clear_lines();
        scroll = 0;
        return;
    }
    char *text = html_to_text(html, size);
    free(html);
    if (!text) { snprintf(errmsg, sizeof errmsg, "メモリ不足"); return; }
    build_lines(text);
    free(text);
    scroll = 0;
}

static bool ask_url(void) {
    char buf[1024];
    SwkbdState kb;
    swkbdInit(&kb, SWKBD_TYPE_WESTERN, 2, (int)sizeof buf - 1);
    swkbdSetHintText(&kb, "URLを入力");
    swkbdSetInitialText(&kb, curUrl);
    swkbdSetFeatures(&kb, SWKBD_FIXED_WIDTH * 0);
    if (swkbdInputText(&kb, buf, sizeof buf) != SWKBD_BUTTON_CONFIRM) return false;
    if (!buf[0]) return false;
    if (strncmp(buf, "http://", 7) && strncmp(buf, "https://", 8))
        snprintf(curUrl, sizeof curUrl, "https://%s", buf);
    else
        snprintf(curUrl, sizeof curUrl, "%s", buf);
    return true;
}

/* ---------- main ---------- */

int main(void) {
    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    topT = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    botT = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    textBuf = C2D_TextBufNew(4096);
    httpcInit(0);

    unsigned frame = 0;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        u32 held = hidKeysHeld();
        if (down & KEY_START) break;

        if (down & KEY_A) {
            if (ask_url()) load_page(curUrl);
        }

        int maxScroll = nlines > VISIBLE ? nlines - VISIBLE : 0;
        if (held & KEY_DOWN) { if (frame % 3 == 0) scroll++; }
        if (held & KEY_UP)   { if (frame % 3 == 0) scroll--; }
        if (down & KEY_R) scroll += VISIBLE - 1;
        if (down & KEY_L) scroll -= VISIBLE - 1;
        if (scroll > maxScroll) scroll = maxScroll;
        if (scroll < 0) scroll = 0;

        draw_frame(errmsg);
        frame++;
    }

    clear_lines();
    httpcExit();
    C2D_TextBufDelete(textBuf);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
