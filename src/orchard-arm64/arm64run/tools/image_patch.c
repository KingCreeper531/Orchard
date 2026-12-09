// Builds Apple's arm64e system image (cryptex-system-arm64e) from the RIDIFF10 image patch in a
// full macOS update, inside Orchard's macOS, with the patch code macOS itself uses for updates
// (libParallelCompression's RawImagePatch). The patch (4.5 GB for 26.7.3) is read from the PC
// over TCP, from patch_server.py, so it needs no room on the Mac's disk; the image (7.1 GB) is
// written to <output>, and checked against the digest in the patch. Copy it to the PC afterwards
// (serve.py takes a PUT) and delete it.
//
//   image_patch <host> <port> <output> [verbose 0-2]      (PC: python patch_server.py <patch>)
//
// Run it in the foreground of the SSH session: macOS ends a background process's connections to
// the PC ("No route to host") once the session that started it closes.
//
// RawImagePatch(options) only takes a patch path; it calls RawImagePatchInternal(options, stream)
// with no stream. That one is not exported: its address comes from RawImagePatch's tail jump.
// The options layout is read from RawImagePatchInternal (macOS 26.7; its verbose output names the
// fields): input, output and patch paths, flags (1: cryptex cache, 2: static content), threads
// (0: default), verbosity. A NULL input means patching the output in place.
//
// Protocol (patch_server.py): a request is op (1 byte), offset (u64), length (u64); the reply is
// an i64 (bytes, or the size; -1 for an error), then for P that many bytes. Z: the patch's size.
// P: read the patch. Requests can be repeated, so a broken connection is reopened and the request
// sent again.
#include <AppleArchive/AppleArchive.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct patch_options {
    void *callback, *callback_arg;   // left empty
    const char *input, *output, *patch;
    uint32_t flags;
    int32_t threads;
    int32_t verbose;
    uint32_t reserved[3];
};

// ---- the connection
static pthread_mutex_t net_lock = PTHREAD_MUTEX_INITIALIZER;
static int sock = -1;
static struct sockaddr_in server;
static uint64_t received_bytes;

static int send_all(const void *p, size_t n) {
    for (const char *c = p; n;) {
        ssize_t r = send(sock, c, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        c += r, n -= (size_t)r;
    }
    return 0;
}
static int recv_all(void *p, size_t n) {
    for (char *c = p; n;) {
        ssize_t r = recv(sock, c, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        c += r, n -= (size_t)r;
    }
    return 0;
}

// One request, with its reply's data (for P) put in `in`. Returns the reply's number.
static int64_t request(char op, uint64_t off, uint64_t len, void *in) {
    pthread_mutex_lock(&net_lock);
    for (int attempt = 0;; ++attempt) {
        if (sock < 0) {
            sock = socket(AF_INET, SOCK_STREAM, 0);
            int one = 1;
            setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
            if (connect(sock, (struct sockaddr *)&server, sizeof server) < 0) goto broken;
        }
        char head[17];
        head[0] = op;
        memcpy(head + 1, &off, 8);
        memcpy(head + 9, &len, 8);
        if (send_all(head, sizeof head) < 0) goto broken;
        int64_t reply;
        if (recv_all(&reply, 8) < 0) goto broken;
        if (op == 'P' && reply > 0 && recv_all(in, (size_t)reply) < 0) goto broken;
        if (op == 'P') received_bytes += reply > 0 ? (uint64_t)reply : 0;
        pthread_mutex_unlock(&net_lock);
        return reply;
    broken:
        fprintf(stderr, "image_patch: connection to the PC lost (%s); again\n", strerror(errno));
        if (sock >= 0) close(sock);
        sock = -1;
        if (attempt == 60) {
            fprintf(stderr, "image_patch: giving up\n");
            exit(1);
        }
        sleep(attempt < 10 ? 1 : 5);
    }
}

// ---- the patch, read in 8 MiB blocks (a few kept)
#define BLOCK (8u << 20)
#define NBLOCKS 8
static struct block { int64_t index; uint64_t used; size_t len; char *data; } blocks[NBLOCKS];
static uint64_t use_clock;
static pthread_mutex_t patch_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t patch_size;
static off_t patch_position;

static ssize_t patch_pread(void *arg, void *buf, size_t n, off_t off) {
    (void)arg;
    if (off >= patch_size) return 0;
    if ((int64_t)(off + n) > patch_size) n = (size_t)(patch_size - off);
    size_t done = 0;
    pthread_mutex_lock(&patch_lock);
    while (done < n) {
        int64_t index = (off + (off_t)done) / BLOCK;
        struct block *b = NULL, *oldest = &blocks[0];
        for (int i = 0; i < NBLOCKS; ++i) {
            if (blocks[i].index == index) { b = &blocks[i]; break; }
            if (blocks[i].used < oldest->used) oldest = &blocks[i];
        }
        if (!b) {
            b = oldest;
            int64_t got = request('P', (uint64_t)index * BLOCK, BLOCK, b->data);
            if (got <= 0) { b->index = -1; pthread_mutex_unlock(&patch_lock); return -1; }
            b->index = index;
            b->len = (size_t)got;
        }
        b->used = ++use_clock;
        size_t at = (size_t)(off + (off_t)done - index * (int64_t)BLOCK);
        if (at >= b->len) break;
        size_t len = b->len - at;
        if (len > n - done) len = n - done;
        memcpy((char *)buf + done, b->data + at, len);
        done += len;
    }
    pthread_mutex_unlock(&patch_lock);
    return (ssize_t)done;
}
static ssize_t patch_read(void *arg, void *buf, size_t n) {
    ssize_t r = patch_pread(arg, buf, n, patch_position);
    if (r > 0) patch_position += r;
    return r;
}
static off_t patch_seek(void *arg, off_t off, int whence) {
    (void)arg;
    off_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? patch_position + off : patch_size + off;
    if (to < 0) return -1;
    return patch_position = to;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: image_patch <host> <port> [verbose]\n"); return 2; }
    server.sin_family = AF_INET;
    server.sin_port = htons((uint16_t)atoi(argv[2]));
    if (inet_pton(AF_INET, argv[1], &server.sin_addr) != 1) { fprintf(stderr, "image_patch: bad host\n"); return 2; }
    patch_size = request('Z', 0, 0, NULL);
    if (patch_size <= 0) { fprintf(stderr, "image_patch: the PC has no patch\n"); return 1; }
    for (int i = 0; i < NBLOCKS; ++i) {
        blocks[i].index = -1;
        if (!(blocks[i].data = malloc(BLOCK))) return 1;
    }

    // RawImagePatch: push rbp; mov rbp, rsp; xor esi, esi; pop rbp; jmp RawImagePatchInternal
    void *h = dlopen("/usr/lib/libParallelCompression.dylib", RTLD_NOW);
    const uint8_t *f = h ? dlsym(h, "RawImagePatch") : NULL;
    static const uint8_t expect[] = {0x55, 0x48, 0x89, 0xe5, 0x31, 0xf6, 0x5d, 0xe9};
    if (!f || memcmp(f, expect, sizeof expect)) {
        fprintf(stderr, "image_patch: this macOS's RawImagePatch isn't the one this tool knows\n");
        return 1;
    }
    int32_t rel;
    memcpy(&rel, f + 8, 4);
    int (*patch_internal)(struct patch_options *, AAByteStream) = (void *)(f + 12 + rel);

    AAByteStream s = AACustomByteStreamOpen();
    AACustomByteStreamSetReadProc(s, patch_read);
    AACustomByteStreamSetPReadProc(s, patch_pread);
    AACustomByteStreamSetSeekProc(s, patch_seek);

    struct patch_options o = {0};
    o.input = "/dev/null";   // a full replacement: there is no image to start from
    o.output = argv[3];
    o.verbose = argc > 4 ? atoi(argv[4]) : 1;
    int r = patch_internal(&o, s);
    fprintf(stderr, "image_patch: RawImagePatch returned %d; %llu MiB of patch read from the PC\n", r,
            (unsigned long long)(received_bytes >> 20));
    return r == 0 ? 0 : 1;
}
