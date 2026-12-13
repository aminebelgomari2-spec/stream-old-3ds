// Stream3DS - ecran du Mac sur l'ecran du haut, commandes sur la 3DS.
//
// Fils d'execution (Old 3DS) :
//   reseau   (coeur 0, priorite haute) : recoit les images
//   entrees  (coeur 0, priorite haute) : boutons + tactile, envoyes tout de suite
//   principal(coeur 0)                 : decode la 1re moitie de l'image, interface
//   aide     (coeur 1)                 : decode la 2e moitie
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "codec.h"

#define SOC_SIZE 0x100000
#define CFG_FILE "sdmc:/3ds/stream3ds.cfg"
#define STACK    (32 * 1024)

/* ---------- reglages ---------- */

static struct { char ip[32]; int code, quality, swap, zoom; } cfg = { "", -1, 1, 0, 0 };
static const char *ZOOM_NAMES[3] = { "ZOOM x1", "ZOOM x2", "ZOOM MAX" };
static const char *QUALITY_NAMES[3] = { "RAPIDE", "EQUILIBRE", "NET" };

static void cfg_load(void) {
    FILE *f = fopen(CFG_FILE, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "ip=", 3)) snprintf(cfg.ip, sizeof cfg.ip, "%s", line + 3);
        else if (!strncmp(line, "code=", 5)) cfg.code = atoi(line + 5);
        else if (!strncmp(line, "quality=", 8)) cfg.quality = atoi(line + 8) % 3;
        else if (!strncmp(line, "swap=", 5)) cfg.swap = atoi(line + 5) & 1;
        else if (!strncmp(line, "zoom=", 5)) cfg.zoom = atoi(line + 5) % 3;
    }
    fclose(f);
}

static void cfg_save(void) {
    mkdir("sdmc:/3ds", 0777);
    FILE *f = fopen(CFG_FILE, "w");
    if (!f) return;
    fprintf(f, "ip=%s\ncode=%d\nquality=%d\nswap=%d\nzoom=%d\n", cfg.ip, cfg.code, cfg.quality, cfg.swap, cfg.zoom);
    fclose(f);
}

/* ---------- reseau ---------- */

static int sock = -1;
static LightLock sockLock;
static struct sockaddr_in server;

static void net_send_to(const void *p, int n, const struct sockaddr_in *to) {
    LightLock_Lock(&sockLock);
    sendto(sock, p, n, 0, (const struct sockaddr *)to, sizeof *to);
    LightLock_Unlock(&sockLock);
}

static int net_recv(void *p, int cap, struct sockaddr_in *from) {
    socklen_t len = sizeof *from;
    LightLock_Lock(&sockLock);
    int n = recvfrom(sock, p, cap, 0, (struct sockaddr *)from, &len);
    LightLock_Unlock(&sockLock);
    return n;
}

static int net_open(void) {
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(S3_PORT);
    a.sin_addr.s_addr = gethostid();
    bind(sock, (struct sockaddr *)&a, sizeof a);
    int buf = 0x20000, one = 1;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
    return 0;
}

// Cherche le serveur sur le reseau local (diffusion)
static void discover(void) {
    uint8_t p[4];
    s3_header(p, MSG_DISCOVER);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(S3_PORT);
    a.sin_addr.s_addr = htonl(0xFFFFFFFF);
    net_send_to(p, 4, &a);
    a.sin_addr.s_addr = (u32)gethostid() | htonl(0x000000FF);
    net_send_to(p, 4, &a);
}

/* ---------- etat partage ---------- */

static volatile bool running;          // session en cours
static volatile u32 token;             // 0 = pas encore accepte
static volatile bool denied, wantKeyboard, wantQuit, inputPaused, uiDirty;
static volatile u64 lastRx;
static volatile int pingMs = -1, refreshCount;
static volatile bool mouseMode;
static volatile int macFlags = -1;       // bit0 : le Mac autorise souris et clavier
static volatile int stickX, stickY;
static volatile u32 touchHeld;         // boutons tactiles enfonces (pour l'affichage)

static Reasm reasm;
static uint8_t ready[S3_MAX_FRAME];
static u32 readyLen, readyId;
static volatile bool readyFull;
static LightEvent readyEvent;

static void send_id(uint8_t type, u32 v) {
    uint8_t p[12];
    s3_header(p, type);
    put32(p + 4, token);
    put32(p + 8, v);
    net_send_to(p, 12, &server);
}

static void send_hello(void) {
    uint8_t p[8];
    s3_header(p, MSG_HELLO);
    put16(p + 4, cfg.code);
    p[6] = cfg.quality | (cfg.zoom << 4);
    p[7] = refreshCount;
    net_send_to(p, 8, &server);
}

/* ---------- fil reseau ---------- */

static void net_thread(void *arg) {
    static uint8_t pkt[S3_DATAGRAM + 4];
    struct sockaddr_in from;
    u64 lastHello = 0, lastPing = 0, lastChunk = 0;
    u32 doneId = 0, nackedId = 0;
    int sentView = -1;

    while (running) {
        u64 now = osGetTime();
        int view = cfg.quality | (cfg.zoom << 4);
        if (view != sentView || now - lastHello > (token ? 1000 : 300)) {
            send_hello();
            sentView = view;
            lastHello = now;
        }
        if (token && now - lastPing > 500) { send_id(MSG_PING, (u32)now); lastPing = now; }

        int n, budget = 64;
        while (budget-- > 0 && (n = net_recv(pkt, sizeof pkt, &from)) > 0) {
            if (n < 4 || pkt[0] != 'S' || pkt[1] != '3' || pkt[3] != S3_VERSION) continue;
            if (from.sin_addr.s_addr != server.sin_addr.s_addr) continue;
            lastRx = osGetTime();
            switch (pkt[2]) {
            case MSG_WELCOME:
                if (n >= 9) {
                    if (token != get32(pkt + 4) || macFlags != pkt[8]) uiDirty = true;
                    token = get32(pkt + 4);
                    macFlags = pkt[8];
                }
                break;
            case MSG_DENIED:
                denied = true;
                break;
            case MSG_PONG:
                if (n >= 8) pingMs = (u32)osGetTime() - get32(pkt + 4);
                break;
            case MSG_FRAME:
                if (n <= S3_FRAME_HDR) break;
                lastChunk = osGetTime();
                if (reasm_add(&reasm, pkt, n)) {
                    doneId = reasm.id;
                    if (!readyFull) {
                        memcpy(ready, reasm.data, reasm.len);
                        readyLen = reasm.len;
                        readyId = reasm.id;
                        __dmb();
                        readyFull = true;
                        LightEvent_Signal(&readyEvent);
                    } else {
                        send_id(MSG_NACK, reasm.id);
                    }
                }
                break;
            }
        }
        // image incomplete depuis 25 ms : des paquets sont perdus, on le signale
        if (token && reasm.count && reasm.got < reasm.count && reasm.id != doneId
            && reasm.id != nackedId && osGetTime() - lastChunk > 25) {
            send_id(MSG_NACK, reasm.id);
            nackedId = reasm.id;
        }
        svcSleepThread(1000000);
    }
}

/* ---------- interface de l'ecran du bas ---------- */

#define STICK_CX 160
#define STICK_CY 116
#define STICK_R  72

typedef struct { int x, y, w, h; const char *game, *mouse; int btGame, btMouse; } Btn;
static const Btn BTNS[] = {
    {   2,  24, 76, 54, "ZL",  "CLIC G",   BT_ZL,   BT_MOUSE_L },
    { 242,  24, 76, 54, "ZR",  "CLIC D",   BT_ZR,   BT_MOUSE_R },
    {   2,  82, 76, 54, "L3",  "MOL. +",   BT_L3,   BT_SCROLL_UP },
    { 242,  82, 76, 54, "R3",  "MOL. -",   BT_R3,   BT_SCROLL_DOWN },
    { 242, 140, 76, 54, "MENU","ENTREE",   BT_MENU, BT_ENTER },
};
#define NBTN (int)(sizeof BTNS / sizeof BTNS[0])

static const Btn B_MODE    = {   2, 140,  76, 54, 0, 0, 0, 0 };
static const Btn B_QUALITY = {   2, 202, 76, 36, 0, 0, 0, 0 };
static const Btn B_ZOOM    = {  82, 202, 76, 36, 0, 0, 0, 0 };
static const Btn B_KEYB    = { 162, 202, 76, 36, 0, 0, 0, 0 };
static const Btn B_SWAP    = { 242, 202, 76, 36, 0, 0, 0, 0 };

static bool inside(const Btn *b, int x, int y) {
    return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

/* ---------- fil des entrees ---------- */

static void input_thread(void *arg) {
    uint8_t last[24] = { 0 };
    u64 lastSend = 0, quitSince = 0;
    u32 seq = 0;
    int zone = -1; // element touche au debut du contact

    while (running) {
        if (inputPaused) { zone = -1; svcSleepThread(20000000); continue; }
        hidScanInput();
        u32 k = hidKeysHeld(), down = hidKeysDown();
        circlePosition cp;
        hidCircleRead(&cp);

        u32 b = 0, th = 0;
        int sx = 0, sy = 0;
        #define MAP(key, bit) if (k & (key)) b |= 1u << (bit)
        MAP(KEY_A, BT_A); MAP(KEY_B, BT_B); MAP(KEY_X, BT_X); MAP(KEY_Y, BT_Y);
        MAP(KEY_L, cfg.swap ? BT_ZL : BT_L); MAP(KEY_R, cfg.swap ? BT_ZR : BT_R);
        MAP(KEY_START, BT_START); MAP(KEY_SELECT, BT_SELECT);
        MAP(KEY_DUP, BT_UP); MAP(KEY_DDOWN, BT_DOWN); MAP(KEY_DLEFT, BT_LEFT); MAP(KEY_DRIGHT, BT_RIGHT);

        if (k & KEY_TOUCH) {
            touchPosition t;
            hidTouchRead(&t);
            if (down & KEY_TOUCH) {
                zone = -1;
                int dx = t.px - STICK_CX, dy = t.py - STICK_CY;
                if (dx * dx + dy * dy <= (STICK_R + 8) * (STICK_R + 8)) zone = 100;
                for (int i = 0; i < NBTN; i++) if (inside(&BTNS[i], t.px, t.py)) zone = i;
                if (inside(&B_MODE, t.px, t.py))    { mouseMode = !mouseMode; uiDirty = true; }
                if (inside(&B_QUALITY, t.px, t.py)) { cfg.quality = (cfg.quality + 1) % 3; uiDirty = true; }
                if (inside(&B_ZOOM, t.px, t.py))    { cfg.zoom = (cfg.zoom + 1) % 3; uiDirty = true; }
                if (inside(&B_KEYB, t.px, t.py))    wantKeyboard = true;
                if (inside(&B_SWAP, t.px, t.py))    { cfg.swap ^= 1; uiDirty = true; }
            }
            if (zone == 100) {
                float fx = (t.px - STICK_CX) / (float)STICK_R, fy = (t.py - STICK_CY) / (float)STICK_R;
                float m = fx * fx + fy * fy;
                if (m > 1.0f) { m = __builtin_sqrtf(m); fx /= m; fy /= m; }
                sx = fx * 100; sy = fy * 100;
            } else if (zone >= 0 && zone < NBTN) {
                th = 1u << (mouseMode ? BTNS[zone].btMouse : BTNS[zone].btGame);
            }
        } else {
            zone = -1;
        }
        b |= th;
        stickX = sx; stickY = sy; touchHeld = th;

        // START + SELECT pendant 1 s : retour au menu
        if ((k & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) {
            if (!quitSince) quitSince = osGetTime();
            else if (osGetTime() - quitSince > 1000) wantQuit = true;
        } else quitSince = 0;

        uint8_t p[24];
        memset(p, 0, sizeof p);
        s3_header(p, MSG_INPUT);
        put32(p + 4, token);
        put32(p + 12, b);
        put16(p + 16, (u16)cp.dx);
        put16(p + 18, (u16)cp.dy);
        p[20] = (u8)(s8)sx;
        p[21] = (u8)(s8)sy;
        p[22] = mouseMode;

        u64 now = osGetTime();
        bool changed = memcmp(p + 12, last + 12, 12) != 0;
        if (token && (changed || now - lastSend >= 24)) {
            put32(p + 8, ++seq);
            net_send_to(p, sizeof p, &server);
            memcpy(last, p, sizeof p);
            lastSend = now;
        }
        svcSleepThread(6000000);
    }
}

/* ---------- decodage sur le coeur 1 ---------- */

static Decoder decMain, decHelp;
static LightEvent helpGo, helpDone;
static const Frame *helpFrame;
static u16 *helpFb;
static Thread helpThread;

static void help_thread(void *arg) {
    for (;;) {
        LightEvent_Wait(&helpGo);
        if (!helpFrame) break;
        decode_part(&decHelp, helpFrame, &helpFrame->part[1], helpFb);
        LightEvent_Signal(&helpDone);
    }
}

/* ---------- dessin ---------- */

static u16 ui[320 * 240]; // tampon (meme disposition que l'ecran)
static const u8 *font;

#define RGB(r, g, b) ((u16)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

static void rect(int x, int y, int w, int h, u16 c) {
    for (int i = x; i < x + w; i++) {
        if (i < 0 || i >= 320) continue;
        for (int j = y; j < y + h; j++)
            if (j >= 0 && j < 240) ui[i * 240 + 239 - j] = c;
    }
}

static void text(int x, int y, const char *s, u16 c) {
    for (; *s; s++, x += 8) {
        const u8 *g = font + (u8)*s * 8;
        for (int j = 0; j < 8; j++)
            for (int i = 0; i < 8; i++)
                if (g[j] & (0x80 >> i)) rect(x + i, y + j, 1, 1, c);
    }
}

static void button(const Btn *b, const char *label, bool on) {
    rect(b->x, b->y, b->w, b->h, on ? RGB(60, 140, 255) : RGB(48, 52, 64));
    text(b->x + (b->w - (int)strlen(label) * 8) / 2, b->y + b->h / 2 - 4, label, RGB(255, 255, 255));
}

static void disc(int cx, int cy, int r, u16 c) {
    for (int dx = -r; dx <= r; dx++) {
        int h = __builtin_sqrtf((float)(r * r - dx * dx));
        rect(cx + dx, cy - h, 1, 2 * h + 1, c);
    }
}

static void draw_ui(int fps) {
    rect(0, 0, 320, 240, RGB(18, 20, 26));
    char s[48];
    if (!token) snprintf(s, sizeof s, "Connexion a %s ...", cfg.ip);
    else snprintf(s, sizeof s, "%2d images/s   ping %d ms", fps, pingMs);
    text(8, 7, s, RGB(150, 220, 160));
    if (token && macFlags >= 0 && !(macFlags & 1)) {
        rect(0, 0, 320, 22, RGB(200, 40, 40));
        text(8, 7, "MAC : active Terminal / Accessibilite", RGB(255, 255, 255));
    }

    disc(STICK_CX, STICK_CY, STICK_R, RGB(34, 38, 48));
    disc(STICK_CX + stickX * (STICK_R - 22) / 100, STICK_CY + stickY * (STICK_R - 22) / 100, 22,
         mouseMode ? RGB(255, 170, 60) : RGB(60, 140, 255));

    for (int i = 0; i < NBTN; i++) {
        int bit = mouseMode ? BTNS[i].btMouse : BTNS[i].btGame;
        button(&BTNS[i], mouseMode ? BTNS[i].mouse : BTNS[i].game, touchHeld & (1u << bit));
    }
    button(&B_MODE, mouseMode ? "SOURIS" : "MANETTE", mouseMode);
    button(&B_QUALITY, QUALITY_NAMES[cfg.quality], false);
    button(&B_ZOOM, ZOOM_NAMES[cfg.zoom], cfg.zoom);
    button(&B_KEYB, "CLAVIER", false);
    button(&B_SWAP, cfg.swap ? "L=ZL" : "L=L", cfg.swap);

    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    memcpy(fb, ui, sizeof ui);
    GSPGPU_FlushDataCache(fb, sizeof ui);
}

/* ---------- clavier ---------- */

static void screens_stream_mode(void) {
    gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static void clear_top(void) {
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
    memset(fb, 0, SCREEN_W * SCREEN_H * 2);
    GSPGPU_FlushDataCache(fb, SCREEN_W * SCREEN_H * 2);
}

static void keyboard(void) {
    static u32 textSeq;
    static char buf[512];
    inputPaused = true;
    svcSleepThread(30000000);
    SwkbdState kb;
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, 160);
    swkbdSetHintText(&kb, "Texte a taper sur le Mac");
    swkbdSetFeatures(&kb, SWKBD_DEFAULT_QWERTY);
    buf[0] = 0;
    if (swkbdInputText(&kb, buf, sizeof buf) == SWKBD_BUTTON_CONFIRM && token) {
        static uint8_t p[12 + sizeof buf];
        int n = strlen(buf);
        s3_header(p, MSG_TEXT);
        put32(p + 4, token);
        put32(p + 8, ++textSeq);
        memcpy(p + 12, buf, n);
        for (int i = 0; i < 3; i++) { net_send_to(p, 12 + n, &server); svcSleepThread(8000000); }
    }
    screens_stream_mode();
    clear_top();
    refreshCount++;       // demande au Mac de renvoyer toute l'image
    uiDirty = true;
    lastRx = osGetTime();
    inputPaused = false;
}

/* ---------- menu HOME / mise en veille ---------- */

static aptHookCookie aptCookie;

static void apt_hook(APT_HookType type, void *arg) {
    if (type == APTHOOK_ONSUSPEND || type == APTHOOK_ONSLEEP) {
        inputPaused = true;
    } else if (type == APTHOOK_ONRESTORE || type == APTHOOK_ONWAKEUP) {
        lastRx = osGetTime();
        refreshCount++;
        uiDirty = true;
        inputPaused = false;
    }
}

/* ---------- session ---------- */

static const char *stream(void) {
    running = true;
    token = 0;
    denied = wantKeyboard = wantQuit = inputPaused = readyFull = false;
    pingMs = -1;
    macFlags = -1;
    lastRx = osGetTime();
    memset(&reasm, 0, sizeof reasm);
    LightEvent_Init(&readyEvent, RESET_ONESHOT);

    screens_stream_mode();
    clear_top();
    aptSetSleepAllowed(false);

    Thread tNet = threadCreate(net_thread, NULL, STACK, 0x2D, -2, false);
    Thread tIn = threadCreate(input_thread, NULL, STACK, 0x2E, -2, false);
    const char *msg = "Deconnecte.";
    if (!tNet || !tIn) { msg = "Erreur : creation des fils impossible"; wantQuit = true; }

    int frames = 0, fps = 0, lastW = 0, lastH = 0;
    u64 fpsAt = osGetTime(), uiAt = 0;
    int shownX = 0, shownY = 0;
    u32 shownTh = 0;
    uiDirty = true;

    while (aptMainLoop() && !wantQuit) {
        LightEvent_WaitTimeout(&readyEvent, 15000000);

        if (readyFull) {
            static uint8_t work[S3_MAX_FRAME];
            u32 len = readyLen, id = readyId;
            memcpy(work, ready, len);
            __dmb();
            readyFull = false;
            send_id(MSG_ACK, id); // le Mac peut deja preparer la suivante

            Frame f;
            if (!frame_parse(work, len, &f)) {
                u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
                if (f.imgW != lastW || f.imgH != lastH) { clear_top(); lastW = f.imgW; lastH = f.imgH; }
                bool parallel = f.nparts == 2 && helpThread;
                if (parallel) { helpFrame = &f; helpFb = fb; LightEvent_Signal(&helpGo); }
                decode_part(&decMain, &f, &f.part[0], fb);
                if (parallel) LightEvent_Wait(&helpDone);
                else if (f.nparts == 2) decode_part(&decMain, &f, &f.part[1], fb);
                GSPGPU_FlushDataCache(fb, SCREEN_W * SCREEN_H * 2);
                frames++;
            }
        }

        u64 now = osGetTime();
        if (now - fpsAt >= 1000) {
            fps = frames * 1000 / (now - fpsAt);
            frames = 0;
            fpsAt = now;
            uiDirty = true;
        }
        bool moved = stickX != shownX || stickY != shownY || touchHeld != shownTh;
        if (uiDirty || (moved && now - uiAt > 66)) {
            uiDirty = false;
            shownX = stickX; shownY = stickY; shownTh = touchHeld;
            draw_ui(fps);
            uiAt = now;
        }
        if (wantKeyboard) { wantKeyboard = false; keyboard(); }
        if (denied) { msg = "Code refuse. Appuie sur X pour le corriger."; break; }
        if (osGetTime() - lastRx > (token ? 4000 : 8000)) {
            msg = "Pas de reponse du Mac (serveur lance ?\nmeme Wi-Fi ? pare-feu ?)";
            break;
        }
    }

    if (token) for (int i = 0; i < 3; i++) send_id(MSG_BYE, 0);
    running = false;
    if (tNet) { threadJoin(tNet, U64_MAX); threadFree(tNet); }
    if (tIn) { threadJoin(tIn, U64_MAX); threadFree(tIn); }
    aptSetSleepAllowed(true);
    cfg_save();
    return msg;
}

/* ---------- menu ---------- */

static void menu_screen(const char *msg, const char *found) {
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    consoleInit(GFX_TOP, NULL);
    printf("\x1b[2;2HStream3DS - ton Mac sur la 3DS\n\n");
    if (found[0]) printf(" Mac trouve : %s\n", found);
    printf(" Adresse du Mac : %s\n", cfg.ip[0] ? cfg.ip : "(recherche...)");
    if (cfg.code >= 0) printf(" Code : %04d\n\n", cfg.code);
    else printf(" Code : (pas encore saisi)\n\n");
    printf("  A     : se connecter\n");
    printf("  X     : saisir le code affiche sur le Mac\n");
    printf("  Y     : saisir l'adresse IP a la main\n");
    printf("  START : quitter\n\n");
    printf(" En jeu : START+SELECT 1 s = menu\n\n %s\n", msg);
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    memset(fb, 0, 320 * 240 * 2);
    GSPGPU_FlushDataCache(fb, 320 * 240 * 2);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static bool ask(const char *hint, const char *initial, char *out, int size, int maxLen) {
    SwkbdState kb;
    swkbdInit(&kb, SWKBD_TYPE_NUMPAD, 2, maxLen);
    swkbdSetNumpadKeys(&kb, L'.', 0);
    swkbdSetHintText(&kb, hint);
    swkbdSetInitialText(&kb, initial);
    out[0] = 0;
    return swkbdInputText(&kb, out, size) == SWKBD_BUTTON_CONFIRM && out[0];
}

static void ask_code(void) {
    char buf[8];
    if (ask("Code a 4 chiffres affiche sur le Mac", "", buf, sizeof buf, 4)) {
        cfg.code = atoi(buf);
        cfg_save();
    }
}

int main(void) {
    osSetSpeedupEnable(true);
    gfxInitDefault();
    font = consoleGetDefault()->font.gfx;
    codec_init_tables();
    cfg_load();
    LightLock_Init(&sockLock);
    LightEvent_Init(&helpGo, RESET_ONESHOT);
    LightEvent_Init(&helpDone, RESET_ONESHOT);

    u32 *socBuf = memalign(0x1000, SOC_SIZE);
    bool net = socBuf && socInit(socBuf, SOC_SIZE) == 0 && net_open() == 0;
    bool dec = decoder_init(&decMain) == 0 && decoder_init(&decHelp) == 0;

    // 2e coeur : sur Old 3DS il faut reserver du temps sur le coeur systeme.
    // 60 % : le reste sert au Wi-Fi, qui tourne sur ce coeur.
    if (R_SUCCEEDED(APT_SetAppCpuTimeLimit(60)))
        helpThread = threadCreate(help_thread, NULL, STACK, 0x2F, 1, false);

    const char *msg = !net ? "Erreur : Wi-Fi indisponible" : !dec ? "Erreur : memoire" : "";
    char found[40] = "";
    u64 lastDiscover = 0;
    aptHook(&aptCookie, apt_hook, NULL);
    menu_screen(msg, found);

    while (aptMainLoop()) {
        hidScanInput();
        u32 k = hidKeysDown();
        if (k & KEY_START) break;
        if (net) {
            if (osGetTime() - lastDiscover > 1000) { discover(); lastDiscover = osGetTime(); }
            uint8_t p[128];
            struct sockaddr_in from;
            int n = net_recv(p, sizeof p - 1, &from);
            if (n >= 4 && p[0] == 'S' && p[1] == '3' && p[2] == MSG_INFO) {
                p[n] = 0;
                const char *ip = inet_ntoa(from.sin_addr);
                if (strcmp(ip, cfg.ip) || strncmp(found, (char *)p + 4, sizeof found - 1)) {
                    snprintf(cfg.ip, sizeof cfg.ip, "%s", ip);
                    snprintf(found, sizeof found, "%s", (char *)p + 4);
                    menu_screen(msg, found);
                }
            }
            if (k & KEY_X) { ask_code(); menu_screen(msg, found); }
            if (k & KEY_Y) {
                char buf[32];
                if (ask("Adresse IP du Mac", cfg.ip, buf, sizeof buf, 15)) {
                    snprintf(cfg.ip, sizeof cfg.ip, "%s", buf);
                    found[0] = 0;
                    cfg_save();
                }
                menu_screen(msg, found);
            }
            if ((k & KEY_A) && dec) {
                if (cfg.code < 0) ask_code();
                if (cfg.code >= 0 && cfg.ip[0]) {
                    memset(&server, 0, sizeof server);
                    server.sin_family = AF_INET;
                    server.sin_port = htons(S3_PORT);
                    server.sin_addr.s_addr = inet_addr(cfg.ip);
                    msg = stream();
                } else {
                    msg = "Il faut l'adresse du Mac et le code.";
                }
                menu_screen(msg, found);
            }
        }
        gfxFlushBuffers();
        gspWaitForVBlank();
    }

    aptUnhook(&aptCookie);
    if (helpThread) {
        helpFrame = NULL;
        LightEvent_Signal(&helpGo);
        threadJoin(helpThread, U64_MAX);
        threadFree(helpThread);
    }
    decoder_free(&decMain);
    decoder_free(&decHelp);
    if (sock >= 0) close(sock);
    if (net) socExit();
    free(socBuf);
    gfxExit();
    return 0;
}
