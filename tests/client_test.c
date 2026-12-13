// Test de bout en bout : parle au serveur Mac (--test) comme la 3DS,
// avec le meme code de reassemblage et de decodage (source/codec.c).
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "../source/codec.h"

static int fd;
static struct sockaddr_in server;
static uint32_t token;
static uint16_t fb[SCREEN_W * SCREEN_H];
static Reasm reasm;
static Decoder dec;
static int frames, bytes, denied;

#define CHECK(c, ...) do { if (!(c)) { printf("ECHEC : " __VA_ARGS__); puts(""); exit(1); } } while (0)

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static void sendp(const void *p, int n) { sendto(fd, p, n, 0, (void *)&server, sizeof server); }

static void hello(int code, int quality, int refresh) {
    uint8_t p[8];
    s3_header(p, MSG_HELLO);
    put16(p + 4, code);
    p[6] = quality;
    p[7] = refresh;
    sendp(p, 8);
}

static void input(uint32_t seq, uint32_t buttons, int sx, int sy) {
    uint8_t p[24] = { 0 };
    s3_header(p, MSG_INPUT);
    put32(p + 4, token);
    put32(p + 8, seq);
    put32(p + 12, buttons);
    p[20] = (uint8_t)sx;
    p[21] = (uint8_t)sy;
    sendp(p, 24);
}

static void pump(double seconds) {
    static uint8_t pkt[2048];
    double end = now() + seconds;
    while (now() < end) {
        int n = recv(fd, pkt, sizeof pkt, 0);
        if (n < 4) continue;
        if (pkt[2] == MSG_WELCOME) token = get32(pkt + 4);
        if (pkt[2] == MSG_DENIED) denied = 1;
        if (pkt[2] == MSG_FRAME && reasm_add(&reasm, pkt, n)) {
            uint8_t a[12];
            s3_header(a, MSG_ACK);
            put32(a + 4, token);
            put32(a + 8, reasm.id);
            sendp(a, 12);
            Frame f;
            CHECK(!frame_parse(reasm.data, reasm.len, &f), "image illisible");
            for (int i = 0; i < f.nparts; i++)
                CHECK(!decode_part(&dec, &f, &f.part[i], fb), "decodage JPEG (moitie %d)", i);
            frames++;
            bytes += reasm.len;
        }
    }
}

static void expect(int x, int y, int r, int g, int b) {
    uint16_t c = fb[x * SCREEN_H + SCREEN_H - 1 - y];
    int cr = (c >> 11) << 3, cg = ((c >> 5) & 63) << 2, cb = (c & 31) << 3;
    CHECK(abs(cr - r) < 40 && abs(cg - g) < 40 && abs(cb - b) < 40,
          "pixel %d,%d = %d,%d,%d au lieu de %d,%d,%d", x, y, cr, cg, cb, r, g, b);
}

static void check_picture(const char *name) {
    // image 384x240 centree : bords noirs de 8 pixels
    expect(60, 60, 200, 0, 0);
    expect(340, 60, 0, 200, 0);
    expect(60, 180, 0, 0, 200);
    expect(340, 180, 128, 128, 128);
    expect(2, 120, 0, 0, 0);
    expect(397, 120, 0, 0, 0);
    printf("OK image (%s) : %d images, %d octets au total\n", name, frames, bytes);
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
            uint16_t c = fb[x * SCREEN_H + SCREEN_H - 1 - y];
            fputc((c >> 11) << 3, f);
            fputc(((c >> 5) & 63) << 2, f);
            fputc((c & 31) << 3, f);
        }
    fclose(f);
}

int main(void) {
    codec_init_tables();
    CHECK(!decoder_init(&dec), "decodeur");
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    int buf = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    struct timeval tv = { 0, 2000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    server.sin_family = AF_INET;
    server.sin_port = htons(S3_PORT);
    server.sin_addr.s_addr = inet_addr("127.0.0.1");

    hello(1111, 1, 0);
    pump(0.5);
    CHECK(denied && !token, "un mauvais code doit etre refuse");
    hello(4321, 1, 0);
    pump(3.0);
    CHECK(token && frames > 5, "pas d'images recues (%d)", frames);
    check_picture("equilibre.ppm");

    memset(fb, 0, sizeof fb);
    frames = bytes = 0;
    hello(4321, 0, 0);      // mode RAPIDE : demi-resolution
    pump(2.0);
    check_picture("rapide.ppm");

    expect(215, 135, 128, 128, 128);    // sans zoom le repere jaune est tout petit

    memset(fb, 0, sizeof fb);
    frames = bytes = 0;
    hello(4321, 1 | (2 << 4), 0);       // ZOOM MAX : 1 pixel pour 1 point
    pump(2.0);
    check_picture("zoom.ppm");
    expect(215, 135, 255, 255, 0);

    input(1, 1u << BT_A, 0, 0);
    pump(0.1);
    input(2, 0, 100, 0);
    pump(0.1);
    input(3, 0, 0, 0);
    pump(0.2);
    puts("OK client");
    return 0;
}
