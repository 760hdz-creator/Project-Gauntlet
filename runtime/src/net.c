/* Netplay: up to 4 players on different PCs (Windows and Linux together), lockstep over UDP, no server.
 *
 * Every PC runs the whole game in deterministic mode (det.c), so the same inputs give the same frames everywhere; only
 * controller states travel. The host decides each frame's inputs:
 *   - every PC samples its own pad at the end of frame f and sends it for frame f + 1 + delay (2 frames ahead by
 *     default, so the packet has 33 ms at 60 fps to arrive before it is needed)
 *   - the host gathers them and sends the final input set of each frame to everyone; an input that has not arrived
 *     when that player has sent nothing at all for FILL_MS is replaced by their last input (a lag spike does not
 *     freeze the others; a PC that is only slower, loading say, is waited for, as in any lockstep game)
 *   - every PC, the host too, plays frame f + 1 only with the host's input set for it
 * Packets carry the last 8 frames of inputs, so a lost packet is covered by the next one (no resends needed).
 * Every 60 frames each PC adds a hash of the game's memory; a mismatch is reported as "out of sync".
 *
 * Start: everyone connects before the game boots (no joining a running game). The host sends its gameplay settings
 * (set on the guests) and its hard disk folder (saves, options); guests play on that copy in out/nethdd, so their own
 * saves are not touched.
 *
 *   GT_NET=host            host on GT_NETPORT (default 27450), wait for GT_NETPLAYERS players in all (default 2)
 *   GT_NET=join:<address>  join a host: IPv4 address or name, optional :port
 *   GT_NETROLLBACK=0       host: always wait for everybody's inputs (lockstep); otherwise rollback, see further down
 *   GT_NETPRED=<frames>    rollback: at most so many unconfirmed frames (default 12)
 *   GT_NETDELAY=<frames>   input delay (default: from the round trip time the host measures while the guests join,
 *                          2..8 frames; the host's value is used)
 * Test hooks: GT_NETLAG=<ms> delays every packet sent, GT_NETLOSS=<percent> drops that share, GT_NETSTALL=<frame>:<ms>
 * stops this PC that long at the end of that frame (still sending, like a slow load; <frame>:<ms>:1 = silent, frozen).
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
#else
#include <windows.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/select.h>
#include <sys/time.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "rt.h"
#include "rb.h"

#define NET_MAGIC   0x314E5447u   /* "GTN1" */
#define NET_PROTO   1
#define GAME_PAD    20            /* XINPUT_GAMEPAD (buttons, 8 analog buttons, 4 thumb axes), host LB/RB/L3/R3 bits */
#define PAD_BYTES   21            /* the same and the view that player's picture needs (gpu_view_need) */
#define REDUNDANT   8             /* frames of inputs per packet */
#define RING        256           /* frames kept */
#define FILL_MS     150
#define DROP_MS     10000
#define MAXP        4
#define CHUNK       1000

enum { P_HELLO = 1, P_WELCOME, P_REJECT, P_FILE, P_FILEACK, P_START, P_INPUT, P_TICK, P_PING, P_PONG, P_PUNCH, P_RINPUT, P_RTICK };

typedef struct { uint8_t b[PAD_BYTES]; } Pad;

int g_net;                              /* netplay on: 1 host, 2 guest */
static SOCKET sock = INVALID_SOCKET;
static int my_slot, nplayers = 2, delay = 2;
static struct sockaddr_in peer[MAXP];   /* host: each guest's address (slot 1..); guest: peer[0] = the host */
static int peer_ok[MAXP];
static uint64_t peer_seen[MAXP];        /* wall time of the last packet from that slot */
static Pad inbox[MAXP][RING];           /* host: inputs per slot per frame */
static uint8_t inbox_has[MAXP][RING];
static uint32_t inbox_frame[MAXP][RING];
static Pad ticks[RING][MAXP];           /* final input sets */
static uint32_t tick_frame[RING];       /* frame number held in that ring slot (0 = none) */
static Pad last_pad[MAXP];
static uint32_t produced;               /* host: highest frame whose input set is final */
static Pad cur[MAXP];                   /* the input set of the frame being played */
static uint32_t hashes_f[16]; static uint64_t hashes_v[16];   /* this PC's recent state hashes (frame % 60 == 0) */
static uint32_t keep_f[16]; static uint64_t keep_v[16];   /* rollback: hashes of frames not confirmed yet */
static int out_of_sync;
static Pad mine[RING]; static uint32_t mine_frame[RING], mine_last;
static uint32_t my_hash_f; static uint64_t my_hash;
static uint32_t peer_need[MAXP];        /* host: the next frame each guest still needs (from its INPUT packets) */
static uint32_t guest_need;             /* guest: the next frame this PC needs */

uint64_t det_state_hash(void);   /* det.c */
extern char g_hdd_root[32];      /* fs.c */
extern uint64_t g_det_epoch;     /* kernel.c */
void sched_pace_shift(int64_t t100ns);   /* sched.c */
int rb_can(void);                /* rb.c */
#ifndef _WIN32
void linux_pump_events(void);
#endif

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint64_t wall_ms(void) { return sched_wall_100ns() / 10000; }

static void env_set(const char *key, const char *val) {
#ifdef _WIN32
    _putenv_s(key, val);
#else
    if (val[0]) setenv(key, val, 1); else unsetenv(key);
#endif
}

/* ------------------------------------------------------------------ sockets */

static int net_open(int port) {
#ifdef _WIN32
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
#endif
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&a, sizeof a)) { LOG("[net] cannot use UDP port %d\n", port); return 0; }
    int big = 1 << 20;
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(sock, FIONBIO, &nb);
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big);
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL) | O_NONBLOCK);
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
#endif
    return 1;
}

/* GT_NETLAG / GT_NETLOSS test hooks: a queue of delayed packets, sent when due */
typedef struct { uint64_t due; struct sockaddr_in to; int n; uint8_t b[1500]; } Lagged;
static Lagged *lagq; static int lag_n, lag_ms = -1, loss_pct;
static uint32_t loss_rng = 0x9E3779B9u;

static void lag_pump(void) {
    uint64_t now = sched_wall_100ns() / 10000;
    int w = 0;
    for (int i = 0; i < lag_n; i++) {
        if (lagq[i].due <= now) sendto(sock, (const char *)lagq[i].b, lagq[i].n, 0, (const struct sockaddr *)&lagq[i].to, sizeof lagq[i].to);
        else { if (w != i) lagq[w] = lagq[i]; w++; }
    }
    lag_n = w;
}

static void send_to(const struct sockaddr_in *to, const uint8_t *p, int n) {
    if (lag_ms < 0) {
        const char *e = getenv("GT_NETLAG"); lag_ms = e ? atoi(e) : 0;
        e = getenv("GT_NETLOSS"); loss_pct = e ? atoi(e) : 0;
        if (lag_ms || loss_pct) LOG("[net] test: %d ms lag, %d %% loss on sent packets\n", lag_ms, loss_pct);
    }
    if (loss_pct) {
        loss_rng ^= loss_rng << 13; loss_rng ^= loss_rng >> 17; loss_rng ^= loss_rng << 5;
        if ((int)(loss_rng % 100) < loss_pct) return;
    }
    if (lag_ms > 0 && n <= 1500) {
        if (!lagq) lagq = calloc(2048, sizeof *lagq);
        if (lagq && lag_n < 2048) {
            Lagged *q = &lagq[lag_n++];
            q->due = sched_wall_100ns() / 10000 + (uint64_t)lag_ms; q->to = *to; q->n = n; memcpy(q->b, p, (size_t)n);
        }
        lag_pump();
        return;
    }
    sendto(sock, (const char *)p, n, 0, (const struct sockaddr *)to, sizeof *to);
}

static int recv_from(uint8_t *buf, int cap, struct sockaddr_in *from) {
    if (lag_n) lag_pump();
    for (;;) {
        socklen_t fl = sizeof *from;
        int n = (int)recvfrom(sock, (char *)buf, cap, 0, (struct sockaddr *)from, &fl);
        if (n < 0) {
#ifdef _WIN32
            if (WSAGetLastError() == WSAECONNRESET) continue;   /* an ICMP "port unreachable" from an earlier send */
#endif
            return 0;
        }
        if (n >= 8 && get32(buf) == NET_MAGIC) return n;
    }
}

static int same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static void idle_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
    linux_pump_events();
#endif
}

int g_net_rb;
static int guest_can[MAXP];

/* ------------------------------------------------------------------ session setup */

/* Settings that change the game itself: every PC must use the host's. */
static const char *const sim_keys[] = {
    "GT_FPS", "GT_ITEMFIX", "GT_FLOORFIX", "GT_GORE", "GT_GORESCALE", "GT_DRAWDIST", "GT_GOD", "GT_MAXLEVEL",
    "GT_CRYSTALS", "GT_BOSSHP", "GT_BOSSTIMER", "GT_UNLOCK", "GT_POWERUPS", "GT_ALLCHARS", "GT_GOLD", "GT_RUNES",
    "GT_SHARDS", "GT_SKIPCLOUD9", "GT_FULLLEVELS", "GT_QUIT", "GT_INVUI", "GT_WHEELFAV", "GT_TELEPORT", "GT_VBLANKHZ", "GT_NETEXIT", NULL };

static const char *build_id(void) {
#ifdef GT_VERSION
    return GT_VERSION "/net5";
#else
    return "dev/net5";
#endif
}

/* The host's hard disk folder as a list of files (path relative to the root, '/' separated); p0.bin (zeros) is not
 * sent packed (zero runs). */
typedef struct { char path[160]; uint8_t *data; uint32_t size; } NetFile;
static NetFile *files; static int nfiles;

static void add_file(const char *rel, const char *full) {
    FILE *f = fopen(full, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0 || n > (8 << 20)) { fclose(f); return; }
    NetFile *nf = realloc(files, sizeof *files * (size_t)(nfiles + 1));
    if (!nf) { fclose(f); return; }
    files = nf;
    NetFile *e = &files[nfiles++];
    snprintf(e->path, sizeof e->path, "%s", rel);
    uint8_t *raw = malloc((size_t)n + 1);
    e->size = 0; e->data = NULL;
    if (raw && fread(raw, 1, (size_t)n, f) == (size_t)n) {
        /* zero-run packing (p0.bin is 1 MB of almost only zeros): raw size(4), then pairs of zero count(4), literal
         * count(4), literal bytes */
        uint8_t *z = malloc((size_t)n * 9 / 8 + 64);
        if (z) {
            uint32_t at = 4, i = 0; put32(z, (uint32_t)n);
            while (i < (uint32_t)n) {
                uint32_t zs = i;
                while (i < (uint32_t)n && !raw[i]) i++;
                uint32_t ls = i, zr = 0;
                while (i < (uint32_t)n) {   /* a literal ends where 16 zeros in a row start */
                    if (!raw[i]) { if (++zr == 16) { i -= 15; break; } } else zr = 0;
                    i++;
                }
                put32(z + at, ls - zs); put32(z + at + 4, i - ls); memcpy(z + at + 8, raw + ls, i - ls);
                at += 8 + (i - ls);
            }
            e->data = z; e->size = at;
        }
    }
    free(raw);
    fclose(f);
}

/* guest: unpack a received file; NULL if it is broken */
static uint8_t *unpack(const uint8_t *z, uint32_t zn, uint32_t *out_n) {
    if (zn < 4) return NULL;
    uint32_t n = get32(z), at = 4, o = 0;
    if (n > (8u << 20)) return NULL;
    uint8_t *raw = calloc(n + 1, 1);
    if (!raw) return NULL;
    while (at + 8 <= zn) {
        uint32_t zr = get32(z + at), lit = get32(z + at + 4); at += 8;
        if (zr > n - o || lit > n - o - zr || lit > zn - at) { free(raw); return NULL; }
        o += zr; memcpy(raw + o, z + at, lit); o += lit; at += lit;
    }
    *out_n = n;
    return raw;
}

/* Folders go too, empty ones as well (a missing partition folder makes the game prepare the disk and reboot): a path
 * ending in '/' with no data. */
static void add_dir(const char *rel) {
    NetFile *nf = realloc(files, sizeof *files * (size_t)(nfiles + 1));
    if (!nf) return;
    files = nf;
    NetFile *e = &files[nfiles++];
    snprintf(e->path, sizeof e->path, "%s/", rel);
    e->size = 0; e->data = NULL;
}

static void scan_dir(const char *root, const char *rel) {
    char dir[400];
    snprintf(dir, sizeof dir, "%s%s%s", root, rel[0] ? "/" : "", rel);
#ifdef _WIN32
    char pat[420]; snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char r[300], full[720];
        snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", fd.cFileName);
        snprintf(full, sizeof full, "%s/%s", root, r);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { add_dir(r); scan_dir(root, r); }
        else add_file(r, full);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    char hd[400]; snprintf(hd, sizeof hd, "%s", dir);
    for (char *q = hd; *q; q++) if (*q == '\\') *q = '/';
    DIR *d = opendir(hd);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char r[300], full[720]; struct stat st;
        snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        snprintf(full, sizeof full, "%s/%s", hd, e->d_name);
        if (stat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) { add_dir(r); scan_dir(root, r); }
        else add_file(r, full);
    }
    closedir(d);
#endif
}

static void mkdirs_for(const char *path) {
    char p[400]; snprintf(p, sizeof p, "%s", path);
    for (char *q = p + 1; *q; q++) {
        if (*q != '/') continue;
        *q = 0; CreateDirectoryA(p, NULL); *q = '/';
    }
}

/* Guest: empty out/nethdd (only what is below that folder) before the host's copy arrives. */
static void clear_dir(const char *dir) {
#ifdef _WIN32
    char pat[420]; snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char full[720]; snprintf(full, sizeof full, "%s/%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { clear_dir(full); RemoveDirectoryA(full); }
        else DeleteFileA(full);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char full[720]; struct stat st;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (lstat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) { clear_dir(full); rmdir(full); } else unlink(full);
    }
    closedir(d);
#endif
}

/* WELCOME: magic, type, slot, players, delay, epoch(8), file count(4), then "KEY=value\n" lines */
static int make_welcome(uint8_t *p, int slot) {
    put32(p, NET_MAGIC); p[4] = P_WELCOME; p[5] = (uint8_t)slot; p[6] = (uint8_t)nplayers; p[7] = (uint8_t)delay;
    put64(p + 8, g_det_epoch); put32(p + 16, (uint32_t)nfiles);
    int n = 20;
    for (int i = 0; sim_keys[i] && n < 1300; i++) {
        const char *v = getenv(sim_keys[i]);
        n += snprintf((char *)p + n, (size_t)(1400 - n), "%s=%s\n", sim_keys[i], v ? v : "");
    }
    p[n] = 0;
    return n + 1;
}

/* FILE chunk: magic, type, 0, 0, 0, file index(4), offset(4), size(4), path length(1), path, data (<= CHUNK) */
static int make_chunk(uint8_t *p, int fi, uint32_t off) {
    NetFile *e = &files[fi];
    int pl = (int)strlen(e->path);
    put32(p, NET_MAGIC); p[4] = P_FILE; p[5] = p[6] = p[7] = 0;
    put32(p + 8, (uint32_t)fi); put32(p + 12, off); put32(p + 16, e->size); p[20] = (uint8_t)pl;
    memcpy(p + 21, e->path, (size_t)pl);
    uint32_t k = e->size - off < CHUNK ? e->size - off : CHUNK;
    if (k) memcpy(p + 21 + pl, e->data + off, k);
    return 21 + pl + (int)k;
}

/* ------------------------------------------------------------------ join codes, UPnP, STUN
 *
 * A join code is the host's public address (IPv4 + UDP port, 48 bits) in 10 characters of Crockford base 32, shown as
 * XXXXX-XXXXX: easier to pass on than an IP address, and no server of ours is involved. The host finds its public
 * address two ways:
 *   - UPnP: asks the router (SSDP discovery, then SOAP AddPortMapping) to forward the UDP port to this PC, for one hour,
 *     renewed by the next session and removed at exit; GetExternalIPAddress gives the address. Works with most home
 *     routers, and then anyone can join.
 *   - STUN (stun.l.google.com:19302, GT_NETSTUN=<host:port> for another, GT_NETSTUN=0 for none): asks a public server
 *     which address its packets come from. Without UPnP or a forwarded port, a guest can only get in when the router
 *     keeps that mapping open to everyone (full cone NAT); the log says when the router changes ports (then no code
 *     works: forward the port by hand, or play over Tailscale / ZeroTier / Radmin VPN with their addresses). */
static const char B32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static void make_code(uint32_t ip_be, uint16_t port_host, char out[16]) {
    uint64_t v = (uint64_t)ntohl(ip_be) << 16 | port_host;
    char t[10];
    for (int i = 9; i >= 0; i--) { t[i] = B32[v & 31]; v >>= 5; }
    snprintf(out, 16, "%.5s-%.5s", t, t + 5);
}

/* a code (dashes and spaces ignored, O = 0, I and L = 1, any case) -> address; 0 if it is not one */
static int parse_code(const char *s, struct sockaddr_in *a) {
    uint64_t v = 0; int n = 0;
    for (; *s; s++) {
        int ch = toupper((unsigned char)*s);
        if (ch == '-' || ch == ' ') continue;
        if (ch == 'O') ch = '0';
        if (ch == 'I' || ch == 'L') ch = '1';
        const char *p = strchr(B32, ch);
        if (!p) return 0;
        v = v << 5 | (uint64_t)(p - B32); n++;
    }
    if (n != 10 || (v >> 48)) return 0;
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET; a->sin_addr.s_addr = htonl((uint32_t)(v >> 16)); a->sin_port = htons((uint16_t)(v & 0xFFFF));
    return a->sin_addr.s_addr && a->sin_port;
}

static int resolve4(const char *name, int port, struct sockaddr_in *out) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints); hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    char ps[16]; snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(name, ps, &hints, &res) || !res) return 0;
    memcpy(out, res->ai_addr, sizeof *out);
    freeaddrinfo(res);
    return 1;
}

/* this PC's address on the local network: the source address the system would use for the internet (no packet sent) */
static uint32_t local_ip(void) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(53); a.sin_addr.s_addr = htonl(0x08080808u);
    uint32_t ip = 0;
    if (!connect(s, (struct sockaddr *)&a, sizeof a)) {
        struct sockaddr_in me; socklen_t ml = sizeof me;
        if (!getsockname(s, (struct sockaddr *)&me, &ml)) ip = me.sin_addr.s_addr;
    }
    CLOSESOCK(s);
    return ip;
}

static int is_private(uint32_t ip_be) {
    uint32_t ip = ntohl(ip_be);
    return (ip >> 24) == 10 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xC0A8 || (ip >> 22) == (100u << 2 | 1) /* 100.64/10 */
        || (ip >> 24) == 127 || (ip >> 16) == 0xA9FE || ip == 0;
}

/* STUN Binding request from the game socket (so the answer is the mapping guests will use) */
static struct sockaddr_in stun_srv;   /* the server of the last answer: keepalive target while the host waits */
static int stun_srv_ok;

static void stun_request(const struct sockaddr_in *to, uint8_t req[20]) {
    put32(req, htonl(0x00010000u)); put32(req + 4, htonl(0x2112A442u));
    static uint64_t seed;
    if (!seed) seed = sched_wall_100ns() ^ ((uint64_t)local_ip() << 20);
    for (int i = 8; i < 20; i++) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; req[i] = (uint8_t)(seed >> 56); }
    sendto(sock, (const char *)req, 20, 0, (const struct sockaddr *)to, sizeof *to);
}

/* the public address of the game socket as seen by STUN server `server` (host:port) */
static int stun_one(const char *server, struct sockaddr_in *pub) {
    char name[200]; snprintf(name, sizeof name, "%s", server);
    int sport = 3478;
    char *colon = strrchr(name, ':');
    if (colon) { *colon = 0; sport = atoi(colon + 1); }
    struct sockaddr_in to;
    if (!resolve4(name, sport, &to)) { LOG("[net] STUN server %s not found\n", name); return 0; }
    uint8_t req[20], buf[600];
    uint64_t t0 = wall_ms(), last = 0;
    stun_request(&to, req);
    while (wall_ms() - t0 < 2000) {
        if (wall_ms() - last >= 500) {
            last = wall_ms();
            sendto(sock, (const char *)req, 20, 0, (const struct sockaddr *)&to, sizeof to);
        }
        struct sockaddr_in from; socklen_t fl = sizeof from;
        int n = (int)recvfrom(sock, (char *)buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n < 20 || buf[0] != 0x01 || buf[1] != 0x01 || memcmp(buf + 4, req + 4, 16)) { idle_ms(5); continue; }
        int len = buf[2] << 8 | buf[3];
        if (len > n - 20) len = n - 20;
        for (int at = 20; at + 4 <= 20 + len;) {
            int type = buf[at] << 8 | buf[at + 1], al = buf[at + 2] << 8 | buf[at + 3];
            const uint8_t *v = buf + at + 4;
            if (at + 4 + al > 20 + len) break;
            if ((type == 0x0020 || type == 0x0001) && al >= 8 && v[1] == 0x01) {
                uint16_t p = (uint16_t)(v[2] << 8 | v[3]);
                uint32_t ip = (uint32_t)v[4] << 24 | (uint32_t)v[5] << 16 | (uint32_t)v[6] << 8 | v[7];
                if (type == 0x0020) { p ^= 0x2112; ip ^= 0x2112A442u; }
                memset(pub, 0, sizeof *pub);
                pub->sin_family = AF_INET; pub->sin_port = htons(p); pub->sin_addr.s_addr = htonl(ip);
                stun_srv = to; stun_srv_ok = 1;
                return 1;
            }
            at += 4 + ((al + 3) & ~3);
        }
    }
    LOG("[net] no answer from the STUN server %s\n", name);
    return 0;
}

/* Public address and the router's kind of NAT, from two STUN servers on different networks (GT_NETSTUN=<host:port>
 * for one server of your own, GT_NETSTUN=0 for none). Returns 0 (no answer), 1 (the router gives one public port for
 * every destination: friends can get in, by code or both-way codes) or 2 (a new port per destination, "symmetric"
 * NAT: only UPnP, a forwarded port or a VPN works). */
static int stun_query(struct sockaddr_in *pub) {
    const char *srv = getenv("GT_NETSTUN");
    if (srv && (!*srv || !strcmp(srv, "0"))) return 0;
    if (srv) return stun_one(srv, pub);
    struct sockaddr_in second;
    if (!stun_one("stun.l.google.com:19302", pub)) return stun_one("stun.cloudflare.com:3478", pub);
    struct sockaddr_in keep = stun_srv;
    int two = stun_one("stun.cloudflare.com:3478", &second);
    stun_srv = keep;
    if (two && (second.sin_port != pub->sin_port || second.sin_addr.s_addr != pub->sin_addr.s_addr)) return 2;
    return 1;
}

/* Hole punching: a router lets packets in from an address only after this PC has sent to it. The host sends small
 * packets to the guests whose codes it was given (GT_NETPEERS=<code or ip:port>,..., or lines added to
 * out/netpeers.txt while it waits: the launcher's "Let in"), while those guests keep sending HELLO: both routers open. */
static struct sockaddr_in punch[8];
static int npunch;
static void punch_add(const char *t) {
    while (*t == ' ' || *t == '\t') t++;
    char v[200]; snprintf(v, sizeof v, "%s", t);
    for (int k = (int)strlen(v) - 1; k >= 0 && (v[k] == '\r' || v[k] == '\n' || v[k] == ' '); k--) v[k] = 0;
    if (!v[0] || npunch >= 8) return;
    struct sockaddr_in a;
    int ok = 0;
    if (!strchr(v, '.') && !strchr(v, ':')) ok = parse_code(v, &a);
    else {
        char h[200]; snprintf(h, sizeof h, "%s", v);
        int pp = 27450; char *c = strrchr(h, ':');
        if (c) { *c = 0; pp = atoi(c + 1); }
        ok = resolve4(h, pp, &a);
    }
    if (!ok) { LOG("[net] not a code or address: %s\n", v); return; }
    for (int i = 0; i < npunch; i++) if (same_addr(&punch[i], &a)) return;
    punch[npunch++] = a;
    LOG("[net] letting in %s:%d\n", inet_ntoa(a.sin_addr), ntohs(a.sin_port));
}
static void punch_poll(void) {
    static uint64_t last_read, last_send, last_keep;
    uint64_t now = wall_ms();
    if (!last_read) {
        const char *e = getenv("GT_NETPEERS");
        if (e) { char b[600]; snprintf(b, sizeof b, "%s", e); for (char *q = strtok(b, ","); q; q = strtok(NULL, ",")) punch_add(q); }
    }
#ifdef _WIN32
    {   /* The host waits for its players with no window; only the launcher's Stop button ends it. A player who
         * closed the launcher instead left a game running for good, and it kept every later update from replacing
         * gauntlet.exe (0.2.17 update: "Could not replace gauntlet.exe"). GT_NETPARENT = the launcher's process id:
         * when that process is gone, the wait ends. */
        static HANDLE par; static int pinit;
        if (!pinit) { pinit = 1; const char *e = getenv("GT_NETPARENT"); if (e && atoi(e) > 0) par = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)atoi(e)); }
        if (par && WaitForSingleObject(par, 0) == WAIT_OBJECT_0) { LOG("[net] the launcher was closed while waiting for players: stopping\n"); ExitProcess(0); }
    }
#endif
    if (now - last_read >= 500) {
        last_read = now;
        FILE *f = fopen("out/netpeers.txt", "r");
        if (f) { char line[200]; while (fgets(line, sizeof line, f)) punch_add(line); fclose(f); }
    }
    if (npunch && now - last_send >= 200) {
        last_send = now;
        uint8_t p[8]; put32(p, NET_MAGIC); p[4] = P_PUNCH; p[5] = p[6] = p[7] = 0;
        for (int i = 0; i < npunch; i++) send_to(&punch[i], p, 8);
    }
    if (stun_srv_ok && now - last_keep >= 15000) {   /* keep the router's mapping of the game port alive */
        last_keep = now;
        uint8_t req[20]; stun_request(&stun_srv, req);
    }
}

/* TCP with time limits (the router's UPnP web server) */
static SOCKET tcp_connect(uint32_t ip_be, int port, int ms) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = ip_be;
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
    connect(s, (struct sockaddr *)&a, sizeof a);
    fd_set w; FD_ZERO(&w); FD_SET(s, &w);
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    int err = 1; socklen_t el = sizeof err;
    if (select((int)s + 1, NULL, &w, NULL, &tv) != 1 || getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &el) || err) {
        CLOSESOCK(s);
        return INVALID_SOCKET;
    }
#ifdef _WIN32
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
    DWORD to = (DWORD)ms; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) & ~O_NONBLOCK);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
    return s;
}

/* one HTTP request, the whole answer (headers too) into resp; returns its length, -1 on failure */
static int http_do(uint32_t ip_be, int port, const char *req, char *resp, int cap) {
    SOCKET s = tcp_connect(ip_be, port, 2000);
    if (s == INVALID_SOCKET) return -1;
    int len = (int)strlen(req), sent = 0;
    while (sent < len) { int k = (int)send(s, req + sent, len - sent, 0); if (k <= 0) { CLOSESOCK(s); return -1; } sent += k; }
    int n = 0;
    while (n < cap - 1) { int k = (int)recv(s, resp + n, cap - 1 - n, 0); if (k <= 0) break; n += k; }
    resp[n] = 0;
    CLOSESOCK(s);
    return n;
}

/* "http://1.2.3.4:5000/path" -> ip, port, path */
static int parse_url(const char *url, uint32_t *ip_be, int *port, char *path, int pcap) {
    if (strncmp(url, "http://", 7)) return 0;
    const char *h = url + 7, *slash = strchr(h, '/');
    char host[100]; int hl = (int)(slash ? slash - h : (int)strlen(h));
    if (hl <= 0 || hl >= (int)sizeof host) return 0;
    memcpy(host, h, (size_t)hl); host[hl] = 0;
    *port = 80;
    char *c = strchr(host, ':');
    if (c) { *c = 0; *port = atoi(c + 1); }
    struct sockaddr_in a;
    if (!resolve4(host, *port, &a)) return 0;
    *ip_be = a.sin_addr.s_addr;
    snprintf(path, (size_t)pcap, "%s", slash ? slash : "/");
    return 1;
}

static const char *find_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return hay;
    }
    return NULL;
}

/* text between <tag> and </tag> after p */
static int xml_value(const char *p, const char *tag, char *out, int cap) {
    char open[64], close[64];
    snprintf(open, sizeof open, "<%s>", tag); snprintf(close, sizeof close, "</%s>", tag);
    const char *a = find_ci(p, open);
    if (!a) return 0;
    a += strlen(open);
    const char *b = find_ci(a, close);
    if (!b || b - a >= cap) return 0;
    memcpy(out, a, (size_t)(b - a)); out[b - a] = 0;
    return 1;
}

static struct { uint32_t ip; int port; char path[200], service[100]; int mapped_port; } upnp;

static int upnp_soap(const char *action, const char *args, char *resp, int cap) {
    char body[1500], req[2400];
    snprintf(body, sizeof body,
             "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"%s\">%s</u:%s>"
             "</s:Body></s:Envelope>\r\n", action, upnp.service, args, action);
    struct in_addr ia; ia.s_addr = upnp.ip;
    snprintf(req, sizeof req,
             "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
             "SOAPAction: \"%s#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
             upnp.path, inet_ntoa(ia), upnp.port, upnp.service, action, (int)strlen(body), body);
    int n = http_do(upnp.ip, upnp.port, req, resp, cap);
    return n > 12 && strstr(resp, " 200 ") != NULL;
}

static void upnp_unmap(void) {
    if (!upnp.mapped_port) return;
    char args[300], resp[4000];
    snprintf(args, sizeof args, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort>"
             "<NewProtocol>UDP</NewProtocol>", upnp.mapped_port);
    int ok = upnp_soap("DeletePortMapping", args, resp, sizeof resp);
    LOG("[net] UPnP: forwarding of UDP port %d %s\n", upnp.mapped_port, ok ? "removed" : "not removed (it ends by itself)");
    upnp.mapped_port = 0;
}

/* forward UDP `port` on the router to this PC; the router's internet address into *ext. GT_NETUPNP=0: skip. */
static int upnp_map(int port, uint32_t *ext) {
    const char *e = getenv("GT_NETUPNP");
    if (e && *e == '0') return 0;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
    {   /* send on the network interface that reaches the internet (not a WSL / Hyper-V / VPN adapter) */
        struct in_addr ifa; ifa.s_addr = local_ip();
        struct sockaddr_in b; memset(&b, 0, sizeof b);
        b.sin_family = AF_INET; b.sin_addr = ifa;
        bind(s, (struct sockaddr *)&b, sizeof b);
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&ifa, sizeof ifa);
        int ttl = 2; setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof ttl);
    }
    struct sockaddr_in mc; memset(&mc, 0, sizeof mc);
    mc.sin_family = AF_INET; mc.sin_port = htons(1900); mc.sin_addr.s_addr = htonl(0xEFFFFFFAu);   /* 239.255.255.250 */
    static const char *const targets[] = { "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
        "urn:schemas-upnp-org:device:InternetGatewayDevice:2", "urn:schemas-upnp-org:service:WANIPConnection:1" };
    char loc[300] = "", buf[1500];
    uint64_t t0 = wall_ms(), last = 0;
    while (!loc[0] && wall_ms() - t0 < 2500) {
        if (!last || wall_ms() - last >= 700) {
            last = wall_ms();
            for (int i = 0; i < 3; i++) {
                char ms[300];
                int k = snprintf(ms, sizeof ms, "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\n"
                                 "MX: 2\r\nST: %s\r\n\r\n", targets[i]);
                sendto(s, ms, k, 0, (struct sockaddr *)&mc, sizeof mc);
            }
        }
        struct sockaddr_in from; socklen_t fl = sizeof from;
        int n = (int)recvfrom(s, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) { idle_ms(10); continue; }
        buf[n] = 0;
        const char *l = find_ci(buf, "\nLOCATION:");
        if (!l) continue;
        l += 10;
        while (*l == ' ') l++;
        int k = 0;
        while (l[k] && l[k] != '\r' && l[k] != '\n' && k < (int)sizeof loc - 1) k++;
        memcpy(loc, l, (size_t)k); loc[k] = 0;
    }
    CLOSESOCK(s);
    if (!loc[0]) { LOG("[net] UPnP: no router answered\n"); return 0; }
    uint32_t dip; int dport; char dpath[200];
    if (!parse_url(loc, &dip, &dport, dpath, sizeof dpath)) return 0;
    static char xml[65536];
    char req[400];
    struct in_addr ia; ia.s_addr = dip;
    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n", dpath, inet_ntoa(ia), dport);
    if (http_do(dip, dport, req, xml, sizeof xml) <= 0) { LOG("[net] UPnP: router description unreadable\n"); return 0; }
    const char *svc = NULL;
    for (const char *p = xml; (p = find_ci(p, "<serviceType>")); p++) {
        char st[100];
        if (!xml_value(p, "serviceType", st, sizeof st)) break;
        if (strstr(st, "WANIPConnection:") || strstr(st, "WANPPPConnection:")) { svc = p; snprintf(upnp.service, sizeof upnp.service, "%s", st); break; }
    }
    char ctrl[200];
    if (!svc || !xml_value(svc, "controlURL", ctrl, sizeof ctrl)) { LOG("[net] UPnP: the router has no port forwarding service\n"); return 0; }
    upnp.ip = dip; upnp.port = dport;
    if (!strncmp(ctrl, "http://", 7)) { if (!parse_url(ctrl, &upnp.ip, &upnp.port, upnp.path, sizeof upnp.path)) return 0; }
    else snprintf(upnp.path, sizeof upnp.path, "%s%s", ctrl[0] == '/' ? "" : "/", ctrl);
    uint32_t me = local_ip();
    struct in_addr mi; mi.s_addr = me;
    char args[700], resp[4000];
    int ok = 0;
    for (int lease = 3600; ; lease = 0) {   /* some routers only take permanent mappings (error 725) */
        snprintf(args, sizeof args,
                 "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                 "<NewInternalPort>%d</NewInternalPort><NewInternalClient>%s</NewInternalClient><NewEnabled>1</NewEnabled>"
                 "<NewPortMappingDescription>Gauntlet netplay</NewPortMappingDescription>"
                 "<NewLeaseDuration>%d</NewLeaseDuration>", port, port, inet_ntoa(mi), lease);
        ok = upnp_soap("AddPortMapping", args, resp, sizeof resp);
        if (ok || !lease) break;
    }
    if (!ok) { LOG("[net] UPnP: the router refused to forward UDP port %d\n", port); return 0; }
    upnp.mapped_port = port;
    atexit(upnp_unmap);
    char ipt[40] = "";
    if (upnp_soap("GetExternalIPAddress", "", resp, sizeof resp) && xml_value(resp, "NewExternalIPAddress", ipt, sizeof ipt)) {
        struct in_addr x;
        if (inet_pton(AF_INET, ipt, &x) == 1) *ext = x.s_addr;
    }
    return 1;
}

/* host: find the public address, log the join code and write it to out/netcode.txt (the launcher shows it) */
static void host_announce(int port) {
    uint32_t ext = 0;
    struct sockaddr_in pub;
    int mapped = upnp_map(port, &ext);
    int stun = stun_query(&pub);
    int symmetric = stun == 2;
    uint32_t lan = local_ip();
    struct in_addr li; li.s_addr = lan;
    char lan_s[40]; snprintf(lan_s, sizeof lan_s, "%s", inet_ntoa(li));
    char code[16] = "";
    const char *how = "";
    if (mapped && ext && !is_private(ext)) { make_code(ext, (uint16_t)port, code); how = "router port forwarded by UPnP"; }
    else if (stun && !is_private(pub.sin_addr.s_addr)) {
        make_code(pub.sin_addr.s_addr, ntohs(pub.sin_port), code);
        how = mapped ? "UPnP mapped, but the router is behind another router" : "no UPnP: works only if your router lets it in";
    }
    if (mapped && ext && is_private(ext))
        LOG("[net] the router's internet address %s is a private one: your provider shares it (CGNAT), codes may fail\n",
            inet_ntoa(*(struct in_addr *)&ext));
    if (symmetric && !mapped)
        LOG("[net] this router gives a new port for every destination (symmetric NAT): codes can't work here; forward "
            "UDP port %d to %s by hand, or play over Tailscale / ZeroTier / Radmin VPN\n", port, lan_s);
    else if (stun && !mapped)
        LOG("[net] if a friend can't get in with the code, they send you their own code: paste it under Let in\n");
    if (code[0]) LOG("[net] JOIN CODE %s (%s; on this network: %s:%d)\n", code, how, lan_s, port);
    else LOG("[net] no join code (no internet address found); on this network: %s:%d\n", lan_s, port);
    CreateDirectoryA("out", NULL);
    FILE *f = fopen("out/netcode.txt", "w");
    if (f) { fprintf(f, "code=%s\nlan=%s:%d\nupnp=%d\nnat=%s\n", code, lan_s, port, mapped, symmetric ? "symmetric" : stun ? "open" : "unknown"); fclose(f); }
    remove("out/netpeers.txt");
}

static void host_setup(int port) {
    const char *e = getenv("GT_NETPLAYERS");
    nplayers = e ? atoi(e) : 2;
    if (nplayers < 2) nplayers = 2;
    if (nplayers > MAXP) nplayers = MAXP;
    e = getenv("GT_NETDELAY");
    int fixed_delay = e && *e;
    delay = fixed_delay ? atoi(e) : 2;
    if (delay < 0) delay = 0;
    if (delay > 8) delay = 8;
    {   /* the session's date (what the game reads as the clock): the host's, whole seconds, sent to everyone */
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        g_det_epoch = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000000ull * 10000000ull;
        char ep[32]; snprintf(ep, sizeof ep, "%llu", (unsigned long long)g_det_epoch);
        env_set("GT_DETEPOCH", ep);   /* det_init (after net_init) reads it */
    }
    scan_dir(g_hdd_root, "");
    LOG("[net] hosting on UDP port %d for %d players (%d hard disk files)\n", port, nplayers, nfiles);
    host_announce(port);
    if (getenv("GT_NETCODEONLY")) { LOG("[net] GT_NETCODEONLY: done\n"); exit(0); }   /* test: code, then quit */
    my_slot = 0;
    int joined = 1;
    uint32_t acked[MAXP] = {0};   /* per guest: 1 = welcome received, then 1 + files written */
    uint32_t rtt[MAXP], pongs[MAXP] = {0};   /* lowest round trip time seen (ms), answers counted */
    for (int i = 0; i < MAXP; i++) rtt[i] = 100000;
    uint64_t last_send = 0;
    uint8_t buf[1500], out[1500];
    for (;;) {
        struct sockaddr_in from; int n;
        while ((n = recv_from(buf, sizeof buf - 1, &from)) > 0) {
            buf[n] = 0;
            int s = -1;
            for (int i = 1; i < MAXP; i++) if (peer_ok[i] && same_addr(&peer[i], &from)) s = i;
            if (buf[4] == P_HELLO && s < 0) {
                const char *id = (const char *)buf + 8;
                if (buf[5] != NET_PROTO || strcmp(id, build_id())) {
                    put32(out, NET_MAGIC); out[4] = P_REJECT; out[5] = out[6] = out[7] = 0;
                    int k = 8 + snprintf((char *)out + 8, 300, "this PC runs %.60s, the host runs %s", id, build_id()) + 1;
                    send_to(&from, out, k);
                    LOG("[net] refused a player: version %.60s\n", id);
                    continue;
                }
                if (joined >= nplayers) continue;
                s = joined++;
                peer[s] = from; peer_ok[s] = 1; guest_can[s] = buf[6];
                LOG("[net] player %d joined from %s:%d\n", s + 1, inet_ntoa(from.sin_addr), ntohs(from.sin_port));
            }
            if (s < 0) continue;
            peer_seen[s] = wall_ms();
            if (buf[4] == P_FILEACK && n >= 12) { uint32_t a = get32(buf + 8); if (a > acked[s]) acked[s] = a; }
            if (buf[4] == P_PONG && n >= 16) {
                uint64_t r = wall_ms() - get64(buf + 8);
                if (r < rtt[s]) rtt[s] = (uint32_t)r;
                pongs[s]++;
            }
        }
        int all_ready = joined == nplayers;
        for (int i = 1; i < joined; i++) all_ready &= acked[i] >= (uint32_t)nfiles + 1 && pongs[i] >= 8;
        if (all_ready) break;
        if (wall_ms() - last_send >= 30) {   /* the welcome, then the files one by one, each guest at its own pace */
            last_send = wall_ms();
            for (int i = 1; i < joined; i++) {
                uint8_t ping[16]; put32(ping, NET_MAGIC); ping[4] = P_PING; ping[5] = ping[6] = ping[7] = 0;
                put64(ping + 8, wall_ms()); send_to(&peer[i], ping, 16);
                if (acked[i] == 0) { int k = make_welcome(out, i); send_to(&peer[i], out, k); continue; }
                int fi = (int)acked[i] - 1;
                if (fi >= nfiles) continue;
                uint32_t off = 0;
                do { int k = make_chunk(out, fi, off); send_to(&peer[i], out, k); off += CHUNK; } while (off < files[fi].size);
            }
        }
        punch_poll();
        idle_ms(2);
    }
    /* input delay: the frames a pad needs to go guest -> host -> guest (round trip), plus one to spare */
    uint32_t worst = 0;
    for (int i = 1; i < nplayers; i++) if (rtt[i] > worst) worst = rtt[i];
    if (!fixed_delay) {
        delay = (int)((worst * 3 + 49) / 50) + 1;   /* ceil(rtt / 16.7 ms) + 1 */
        if (delay < 2) delay = 2;
        if (delay > 8) delay = 8;
    }
    e = getenv("GT_NETROLLBACK");
    g_net_rb = rb_can() && !(e && *e == '0');
    for (int i = 1; i < nplayers; i++) if (g_net_rb && !guest_can[i]) { g_net_rb = 0; LOG("[net] player %d's version has no rollback: everybody waits for everybody\n", i + 1); }
    if (g_net_rb && !fixed_delay) delay = worst < 40 ? 1 : worst < 80 ? 2 : worst < 130 ? 3 : 4;   /* the rest is guessed and corrected */
    for (int i = 1; i < nplayers; i++) {   /* START (if all are lost, a guest also starts on the first frame inputs) */
        put32(out, NET_MAGIC); out[4] = P_START; out[5] = (uint8_t)i; out[6] = (uint8_t)nplayers; out[7] = (uint8_t)(delay | (g_net_rb ? 0x80 : 0));
        for (int k = 0; k < 5; k++) send_to(&peer[i], out, 8);
    }
    LOG("[net] all %d players in, round trip %u ms: input delay %d frames, %s, starting\n", nplayers, worst, delay, g_net_rb ? "rollback" : "lockstep");
}

static int guest_setup(const char *target, int port) {
    char host[256]; snprintf(host, sizeof host, "%s", target);
    int hport = port;
    char *colon = strrchr(host, ':');
    if (colon) { *colon = 0; hport = atoi(colon + 1); }
    if (!strchr(target, '.') && !strchr(target, ':') && parse_code(target, &peer[0])) hport = ntohs(peer[0].sin_port);   /* a join code */
    else if (!resolve4(host, hport, &peer[0])) { LOG("[net] cannot find host %s\n", host); return 0; }
    peer_ok[0] = 1;
    if (!is_private(peer[0].sin_addr.s_addr)) {   /* over the internet: this PC's own code, for the host's "Let in" */
        struct sockaddr_in me;
        int nat = stun_query(&me);
        char mine_code[16] = "";
        if (nat && !is_private(me.sin_addr.s_addr)) {
            make_code(me.sin_addr.s_addr, ntohs(me.sin_port), mine_code);
            LOG("[net] YOUR CODE %s (if joining takes long, give it to the host to paste under Let in)%s\n", mine_code,
                nat == 2 ? "; this router gives a new port for every destination, so it may not work" : "");
        }
        CreateDirectoryA("out", NULL);
        FILE *f = fopen("out/netcode.txt", "w");
        if (f) { fprintf(f, "mycode=%s\n", mine_code); fclose(f); }
    }
    LOG("[net] joining %s:%d\n", inet_ntoa(peer[0].sin_addr), hport);
    uint8_t buf[1500], out[400];
    int welcomed = 0; uint32_t have = 0, total_files = 0;
    uint8_t *fbuf = NULL, *got_map = NULL; uint32_t fsize = 0, fgot = 0; int fidx = -1; char fpath[200] = "";
    uint64_t t0 = wall_ms(), last = 0;
    for (;;) {
        if (wall_ms() - t0 > 120000) { LOG("[net] no answer from the host in 2 minutes\n"); return 0; }
        if (wall_ms() - last >= 100) {
            last = wall_ms();
            if (!welcomed) {
                put32(out, NET_MAGIC); out[4] = P_HELLO; out[5] = NET_PROTO; out[6] = (uint8_t)rb_can(); out[7] = 0;
                int k = 8 + snprintf((char *)out + 8, 200, "%s", build_id()) + 1;
                send_to(&peer[0], out, k);
            } else {
                put32(out, NET_MAGIC); out[4] = P_FILEACK; out[5] = out[6] = out[7] = 0; put32(out + 8, have + 1);
                send_to(&peer[0], out, 12);
            }
        }
        struct sockaddr_in from; int n;
        while ((n = recv_from(buf, sizeof buf - 1, &from)) > 0) {
            if (!same_addr(&from, &peer[0])) continue;
            buf[n] = 0;
            if (buf[4] == P_REJECT) { LOG("[net] the host refused: %s\n", buf + 8); return 0; }
            if (buf[4] == P_WELCOME && !welcomed && n >= 20) {
                welcomed = 1;
                my_slot = buf[5]; nplayers = buf[6]; delay = buf[7];
                if (my_slot < 1 || my_slot >= MAXP || nplayers > MAXP || delay > 8) return 0;
                g_det_epoch = get64(buf + 8);
                { char ep[32]; snprintf(ep, sizeof ep, "%llu", (unsigned long long)g_det_epoch); env_set("GT_DETEPOCH", ep); }
                total_files = get32(buf + 16);
                char *line = (char *)buf + 20;
                while (*line) {
                    char *nl = strchr(line, '\n'); if (!nl) break; *nl = 0;
                    char *eq = strchr(line, '=');
                    if (eq) {   /* only the gameplay settings: never paths or anything else a host could misuse */
                        *eq = 0;
                        for (int k = 0; sim_keys[k]; k++) if (!strcmp(line, sim_keys[k])) { env_set(line, eq + 1); break; }
                    }
                    line = nl + 1;
                }
                LOG("[net] joined as player %d of %d (input delay %d, %u hard disk files)\n", my_slot + 1, nplayers,
                    delay, total_files);
                { const char *n = getenv("GT_NETHDDN"); snprintf(g_hdd_root, sizeof g_hdd_root, "out\\nethdd"); if (n && *n) snprintf(g_hdd_root, sizeof g_hdd_root, "out\\nethdd%d", atoi(n) & 0xFFFF); }   /* test: several guests on one PC */
                char hddf[32]; snprintf(hddf, sizeof hddf, "out/%s", g_hdd_root + 4);
                CreateDirectoryA("out", NULL); CreateDirectoryA(hddf, NULL);
                clear_dir(hddf);
                last = 0;
            }
            if (buf[4] == P_FILE && welcomed && n >= 21) {
                uint32_t fi = get32(buf + 8), off = get32(buf + 12), size = get32(buf + 16); int pl = buf[20];
                if (fi != have || n < 21 + pl || size > (8u << 20)) continue;
                if (fidx != (int)fi) {
                    free(fbuf); free(got_map);
                    fidx = (int)fi; fsize = size; fgot = 0;
                    fbuf = malloc(size + 1); got_map = calloc(size / CHUNK + 2, 1);
                    if (!fbuf || !got_map) return 0;
                    memcpy(fpath, buf + 21, (size_t)pl); fpath[pl] = 0;
                }
                uint32_t k = (uint32_t)(n - 21 - pl);
                if (off <= fsize && k <= fsize - off && !got_map[off / CHUNK]) {
                    memcpy(fbuf + off, buf + 21 + pl, k); got_map[off / CHUNK] = 1; fgot += k;
                }
                if (fgot >= fsize) {
                    if (strstr(fpath, "..") || fpath[0] == '/' || fpath[0] == '\\' || strchr(fpath, ':')) {
                        LOG("[net] bad file name from the host\n");
                        return 0;
                    }
                    char full[300]; snprintf(full, sizeof full, "out/%s/%s", g_hdd_root + 4, fpath);
                    mkdirs_for(full);
                    size_t fl = strlen(full);
                    if (fl && full[fl - 1] != '/') {
                        uint32_t rn = 0; uint8_t *raw = unpack(fbuf, fsize, &rn);
                        if (!raw) { LOG("[net] broken file from the host: %s\n", fpath); return 0; }
                        FILE *f = fopen(full, "wb");
                        if (f) { fwrite(raw, 1, rn, f); fclose(f); }
                        free(raw);
                    }
                    have++; fidx = -1; last = 0;
                }
            }
            if (buf[4] == P_PING && n >= 16) { buf[4] = P_PONG; send_to(&peer[0], buf, 16); continue; }
            if ((buf[4] == P_START || buf[4] == P_TICK || buf[4] == P_RTICK) && welcomed && have >= total_files) {
                free(fbuf); free(got_map);
                int d = buf[4] == P_RTICK ? buf[6] : buf[7];
                if ((d & 0x7F) <= 8) delay = d & 0x7F;
                g_net_rb = d >> 7;
                if (g_net_rb && !rb_can()) { LOG("[net] the host plays with rollback, this version cannot\n"); return 0; }
                LOG("[net] starting, input delay %d frames, %s\n", delay, g_net_rb ? "rollback" : "lockstep");
                return 1;
            }
        }
        idle_ms(2);
    }
}

static void rb_net_start(void);
void net_init(void) {
    const char *e = getenv("GT_NET");
    if (!e || !*e) return;
    const char *ps = getenv("GT_NETPORT");
    int port = ps ? atoi(ps) : 27450;
    if (!strcmp(e, "host")) {
        if (!net_open(port)) return;
        g_net = 1;
        host_setup(port);
    } else if (!strncmp(e, "join:", 5)) {
        if (!net_open(0)) return;
        g_net = 2;
        if (!guest_setup(e + 5, port)) { LOG("[net] netplay off\n"); g_net = 0; return; }
    } else return;
    env_set("GT_DET", "1");   /* det_init (right after us) turns deterministic mode on */
    for (int s = 0; s < MAXP; s++) peer_seen[s] = wall_ms();
    /* frames 1..delay+1 have no inputs from anyone yet: neutral */
    for (uint32_t f = 1; f <= (uint32_t)delay + 1; f++) { tick_frame[f % RING] = f; memset(ticks[f % RING], 0, sizeof ticks[0]); }
    produced = (uint32_t)delay + 1;
    mine_last = produced;
    if (g_net_rb) rb_net_start();
}

/* ------------------------------------------------------------------ frames */

int net_active(void) { return g_net != 0; }
int gt_net_skip_movie(void) { return g_net != 0; }
int net_players(void) { return nplayers; }
int net_out_of_sync(void) { return out_of_sync; }

/* The game updates what its culling lets through, so all PCs must cull alike: for the widest view any player has in this frame. Each
 * player's need travels with the pad (byte 20: width in the high four bits, zoom in the low four, steps of g_view_wide and g_view_zooms), so a frame played again
 * culls as on every other PC. (Before: factor 3 and zoom 2 for all, 2.5 times the draws in the Tower.) */
extern float g_cull_x, g_cull_zoom;
extern const float g_view_wide[16], g_view_zooms[16];   /* gpu_d3d11.c */
uint8_t gpu_view_need(void);   /* gpu_d3d11.c */
static void view_apply(void) {
    int w = 0, z = 0;
    for (int s = 0; s < nplayers; s++) { int v = cur[s].b[GAME_PAD]; if (v >> 4 > w) w = v >> 4; if ((v & 15) > z) z = v & 15; }
    g_cull_x = 1.0f / g_view_wide[w]; g_cull_zoom = 1.0f / g_view_zooms[z];
}
static void view_alone(void) { g_cull_x = 1.0f / 3.0f; g_cull_zoom = 0.5f; }   /* the session is over: wide enough for any picture */

/* hle.c: the pad the game reads for a port during this frame */
void net_pad(int port, uint8_t *pad) {
    if (port < 0 || port >= MAXP) { memset(pad, 0, GAME_PAD); return; }
    memcpy(pad, cur[port].b, GAME_PAD);
}

static void hash_check(int slot, uint32_t f, uint64_t h) {
    if (!f || out_of_sync) return;
    int i = (int)((f / 60) % 16);
    if (hashes_f[i] != f) return;
    if (hashes_v[i] == h) {
        static int said;
        if (!said) { said = 1; LOG("[net] in sync with player %d at frame %u (checked every 60 frames)\n", slot + 1, f); }
        return;
    }
    out_of_sync = 1;
    LOG("[net] OUT OF SYNC with player %d at frame %u (%016llX here, %016llX there)\n", slot + 1, f,
        (unsigned long long)hashes_v[i], (unsigned long long)h);
}

/* INPUT: magic, type, slot, count, newest frame(4), hash frame(4), hash(8), next frame needed(4), then count pads
 * (newest first) */
static void send_inputs(void) {
    uint8_t p[28 + REDUNDANT * PAD_BYTES];
    put32(p, NET_MAGIC); p[4] = P_INPUT; p[5] = (uint8_t)my_slot;
    int k = 0;
    for (; k < REDUNDANT && mine_last > (uint32_t)k && mine_frame[(mine_last - k) % RING] == mine_last - k; k++)
        memcpy(p + 28 + k * PAD_BYTES, mine[(mine_last - k) % RING].b, PAD_BYTES);
    p[6] = (uint8_t)k; p[7] = 0;
    put32(p + 8, mine_last); put32(p + 12, my_hash_f); put64(p + 16, my_hash); put32(p + 24, guest_need);
    send_to(&peer[0], p, 28 + k * PAD_BYTES);
}

/* TICK: magic, type, players, count, delay, newest frame(4), hash frame(4), hash(8), count x 4 pads (newest first).
 * Each guest gets the 8 frames from the one it still needs (or the newest 8), so one that fell behind catches up. */
static void send_ticks(void) {
    uint8_t p[24 + REDUNDANT * MAXP * PAD_BYTES];
    put32(p, NET_MAGIC); p[4] = P_TICK; p[5] = (uint8_t)nplayers; p[7] = (uint8_t)delay;
    put32(p + 12, my_hash_f); put64(p + 16, my_hash);
    for (int s = 1; s < nplayers; s++) {
        if (!peer_ok[s]) continue;
        uint32_t start = produced >= REDUNDANT ? produced - REDUNDANT + 1 : 1;
        if (peer_need[s] && peer_need[s] < start && produced - peer_need[s] < RING - 16) start = peer_need[s];
        uint32_t newest = start + REDUNDANT - 1 < produced ? start + REDUNDANT - 1 : produced;
        int k = 0;
        for (; k < REDUNDANT && newest >= start + (uint32_t)k && newest - k >= 1 && tick_frame[(newest - k) % RING] == newest - k; k++)
            memcpy(p + 24 + k * MAXP * PAD_BYTES, ticks[(newest - k) % RING], MAXP * PAD_BYTES);
        p[6] = (uint8_t)k; put32(p + 8, newest);
        send_to(&peer[s], p, 24 + k * MAXP * PAD_BYTES);
    }
}

static void rb_packet(const uint8_t *b, int n, const struct sockaddr_in *from);
static void handle_packets(void) {
    uint8_t buf[1500]; struct sockaddr_in from; int n;
    while ((n = recv_from(buf, sizeof buf, &from)) > 0) {
        if (g_net_rb) { rb_packet(buf, n, &from); continue; }
        if (g_net == 1 && buf[4] == P_INPUT && n >= 28) {
            int s = buf[5], k = buf[6];
            if (s < 1 || s >= nplayers || !peer_ok[s] || !same_addr(&from, &peer[s]) || n < 28 + k * PAD_BYTES) continue;
            peer_seen[s] = wall_ms();
            uint32_t newest = get32(buf + 8), nd = get32(buf + 24);
            if (nd > peer_need[s]) peer_need[s] = nd;
            hash_check(s, get32(buf + 12), get64(buf + 16));
            for (int i = 0; i < k; i++) {
                uint32_t f = newest - (uint32_t)i;
                if (f <= produced || f > produced + RING / 2) continue;   /* final already, or nonsense */
                inbox_frame[s][f % RING] = f; inbox_has[s][f % RING] = 1;
                memcpy(inbox[s][f % RING].b, buf + 28 + i * PAD_BYTES, PAD_BYTES);
            }
        } else if (g_net == 2 && buf[4] == P_TICK && n >= 24 && same_addr(&from, &peer[0])) {
            int k = buf[6];
            if (n < 24 + k * MAXP * PAD_BYTES) continue;
            peer_seen[0] = wall_ms();
            uint32_t newest = get32(buf + 8);
            hash_check(0, get32(buf + 12), get64(buf + 16));
            for (int i = 0; i < k; i++) {
                uint32_t f = newest - (uint32_t)i;
                if (!f || tick_frame[f % RING] == f) continue;
                tick_frame[f % RING] = f;
                memcpy(ticks[f % RING], buf + 24 + i * MAXP * PAD_BYTES, MAXP * PAD_BYTES);
            }
        }
    }
}

/* Host: make the next frames' input sets final while every player's input is there. A player who has sent nothing
 * for FILL_MS (a lag spike) gets their last pad repeated instead; one still sending (only slower) is waited for. */
static void host_produce(void) {
    uint64_t now = wall_ms();
    for (;;) {
        uint32_t f = produced + 1;
        if (f > mine_last) return;   /* the host's own input sets how far ahead it can go */
        int ready = 1;
        for (int s = 1; s < nplayers; s++)
            if (peer_ok[s] && !(inbox_has[s][f % RING] && inbox_frame[s][f % RING] == f) && now - peer_seen[s] < FILL_MS)
                ready = 0;
        for (int s = 1; s < nplayers; s++)   /* never more than half the ring ahead of a guest's own progress */
            if (peer_ok[s] && peer_need[s] && f > peer_need[s] + RING / 2) ready = 0;
        if (!ready) return;
        Pad *t = ticks[f % RING];
        memset(t, 0, sizeof ticks[0]);
        t[0] = mine[f % RING];
        for (int s = 1; s < nplayers; s++) {
            if (peer_ok[s] && inbox_has[s][f % RING] && inbox_frame[s][f % RING] == f) last_pad[s] = inbox[s][f % RING];
            if (peer_ok[s]) t[s] = last_pad[s];
            inbox_has[s][f % RING] = 0;
        }
        tick_frame[f % RING] = f;
        produced = f;
    }
}

static void rb_send(void);
/* det.c, every scheduler round: keep packets flowing while the game shows a movie or loads (no frame ends then), so
 * nobody takes the silence for a lost player. */
void net_round(void) {
    if (!g_net) return;
    static uint64_t last;
    uint64_t now = wall_ms();
    if (now - last < 50) return;
    last = now;
    handle_packets();
    if (g_net_rb) rb_send(); else if (g_net == 1) send_ticks(); else send_inputs();
}

static void stall_test(uint32_t f) {
        static int stall_f = -2, stall_ms, stall_silent;
    if (stall_f == -2) { const char *e = getenv("GT_NETSTALL"); stall_f = -1; if (e) sscanf(e, "%d:%d:%d", &stall_f, &stall_ms, &stall_silent); }
    if ((int)f == stall_f) {
        LOG("[net] test: stalling %d ms at frame %u\n", stall_ms, f);
        uint64_t until = wall_ms() + (uint64_t)stall_ms;
        while (wall_ms() < until) { if (!stall_silent) net_round(); idle_ms(5); }   /* :1 = frozen (silent), else a slow load */
    }
}

/* det.c gt_frame_end: frame f is over. Send this PC's pad for frame f + 1 + delay, then wait for frame f + 1's set. */
void hle_net_sample(uint8_t *pad20);   /* hle.c: this PC's own pad (controller, keyboard, scripted input) */
void net_frame_end(uint32_t f) {
    if (!g_net || g_net_rb) return;   /* rollback: rb.c, after the scheduler round */
    uint32_t target = f + 1 + (uint32_t)delay;
    Pad p; hle_net_sample(p.b); p.b[GAME_PAD] = gpu_view_need();
    mine[target % RING] = p; mine_frame[target % RING] = target; mine_last = target;
    if (f % 60 == 0) {
        my_hash_f = f; my_hash = det_state_hash();
        hashes_f[(f / 60) % 16] = f; hashes_v[(f / 60) % 16] = my_hash;
    }
    stall_test(f);
    uint32_t need = f + 1;
    guest_need = need;
    uint64_t last_tx = 0;
    int first = 1;
    uint32_t sent_produced = produced;
    for (;;) {
        handle_packets();
        if (g_net == 1) {
            host_produce();
            for (int s = 1; s < nplayers; s++)
                if (peer_ok[s] && wall_ms() - peer_seen[s] > DROP_MS) {
                    peer_ok[s] = 0;
                    LOG("[net] player %d left (no packets for %d s)\n", s + 1, DROP_MS / 1000);
                }
        }
        if (first || wall_ms() - last_tx >= 15 || (g_net == 1 && produced != sent_produced)) {
            first = 0; last_tx = wall_ms(); sent_produced = produced;
            if (g_net == 1) send_ticks(); else send_inputs();
        }
        if (tick_frame[need % RING] == need) break;
        if (g_net == 2 && wall_ms() - peer_seen[0] > DROP_MS) {
            LOG("[net] the host is gone (no packets for %d s): playing on alone\n", DROP_MS / 1000);
            g_net = 0; view_alone();
            memset(cur, 0, sizeof cur);
            return;
        }
        idle_ms(1);
    }
    memcpy(cur, ticks[need % RING], sizeof cur);
    view_apply();
}

/* ------------------------------------------------------------------ rollback (rb.c)
 *
 * When every player's build can do it (HELLO says so, START and the RTICK packets carry the host's decision), nobody waits
 * for the others' inputs: a frame is played with what is known, and for a pad that has not arrived with the last one that did (a held
 * button stays held, and the game makes no new press of it). When the real input arrives and differs, rb.c goes back to the frame before
 * it and plays the frames again.
 *   - An input is final once the host has it; the host sends every player's final inputs on, each player's on their own, so a pad that is
 *     there does not wait for one that is late.
 *   - A frame is confirmed when all its inputs are final and it was played with them. Nobody plays more than GT_NETPRED (12)
 *     frames past the last confirmed one. Files are opened and written in confirmed frames only (net_rb_confirm).
 *   - The PC that is ahead slows down a little (each packet says which frame its sender is at), so that nobody does all the work. */
static int max_pred = 12;
static Pad fin[MAXP][RING]; static uint8_t fin_has[MAXP][RING]; static uint32_t fin_f[MAXP][RING];
static uint32_t fin_to[MAXP];              /* every input of that player up to this frame is final (here) */
static Pad used[RING][MAXP];               /* the inputs each frame was played with */
static uint32_t playing, confirmed;        /* the frame being played; the last confirmed one */
static uint32_t guest_has[MAXP][MAXP];     /* host: how far each guest has each player's final inputs */
static uint32_t host_has;                  /* guest: how far the host has this PC's inputs */
static uint32_t their_frame[MAXP]; static int their_ahead[MAXP], my_ahead[MAXP];   /* in 1/16 frames; time sync */
static uint32_t my_frame;
static Pad quant_last;
#define RB_PADS 14                         /* inputs of one player per packet, with four players */

static int fin_is(int s, uint32_t f) { return fin_has[s][f % RING] && fin_f[s][f % RING] == f; }
static void fin_put(int s, uint32_t f, const void *pad) {
    if (f <= fin_to[s] || f > fin_to[s] + RING / 2 || fin_is(s, f)) return;
    memcpy(fin[s][f % RING].b, pad, PAD_BYTES); fin_f[s][f % RING] = f; fin_has[s][f % RING] = 1;
    while (fin_is(s, fin_to[s] + 1)) fin_to[s]++;
}

/* A stick that shakes a little would make every guess wrong: 16 steps each way, and it must move most of a step to change. */
static void quantise(Pad *p) {
    for (int i = 0; i < 4; i++) {
        int16_t v, o; memcpy(&v, p->b + 10 + 2 * i, 2); memcpy(&o, quant_last.b + 10 + 2 * i, 2);
        int q = v > 31000 ? 32767 : v < -31000 ? -32767 : ((v + 32768 + 1024) / 2048 - 16) * 2048;
        if (q > 32767) q = 32767;
        if (abs(v - o) < 1500 && !(q == 0 && o)) q = o;
        int16_t w = (int16_t)q; memcpy(p->b + 10 + 2 * i, &w, 2);
    }
    for (int i = 0; i < 8; i++) {
        int v = p->b[2 + i], o = quant_last.b[2 + i], q = v > 239 ? 255 : v < 16 ? 0 : (v + 16) / 32 * 32;
        if (q > 255) q = 255;
        if (abs(v - o) < 24 && q && q != 255) q = o;
        p->b[2 + i] = (uint8_t)q;
    }
    quant_last = *p;
}

/* RINPUT (guest to host): magic, type, slot, count, 0, sender's frame(4), ahead(4), hash frame(4), hash(8), first frame(4), have x 4 (4 each), pads
 * RTICK (host to guest): magic, type, players, delay | 80, 0, sender's frame(4), ahead(4), hash frame(4), hash(8), the host has your
 * inputs up to(4), then per player: first frame(4), count(1), pads */
static int rb_head(uint8_t *p, int type, int peer_slot) {
    put32(p, NET_MAGIC); p[4] = (uint8_t)type; p[5] = p[6] = p[7] = 0;
    put32(p + 8, my_frame); put32(p + 12, (uint32_t)my_ahead[peer_slot]); put32(p + 16, my_hash_f); put64(p + 20, my_hash);
    return 28;
}
static void rb_send(void) {
    uint8_t p[1500];
    if (g_net == 2) {
        int n = rb_head(p, P_RINPUT, 0), k = 0; uint32_t first = host_has + 1;
        p[5] = (uint8_t)my_slot; put32(p + n, first); n += 4;
        for (int s = 0; s < MAXP; s++) { put32(p + n, fin_to[s]); n += 4; }
        for (; k < 2 * RB_PADS && first + (uint32_t)k <= mine_last && mine_frame[(first + k) % RING] == first + (uint32_t)k; k++) { memcpy(p + n, mine[(first + k) % RING].b, PAD_BYTES); n += PAD_BYTES; }
        p[6] = (uint8_t)k; send_to(&peer[0], p, n);
        return;
    }
    int pads = 2 * RB_PADS * 2 / nplayers;         /* 28, 18 or 14 each: under 1200 bytes */
    for (int g = 1; g < nplayers; g++) {
        if (!peer_ok[g]) continue;
        int n = rb_head(p, P_RTICK, g);
        p[5] = (uint8_t)nplayers; p[6] = (uint8_t)(delay | 0x80); put32(p + n, fin_to[g]); n += 4;
        for (int s = 0; s < nplayers; s++) {
            uint32_t first = guest_has[g][s] + 1; int k = 0, at = n; n += 5;
            for (; k < pads && first + (uint32_t)k <= fin_to[s] && fin_is(s, first + (uint32_t)k); k++) { memcpy(p + n, fin[s][(first + k) % RING].b, PAD_BYTES); n += PAD_BYTES; }
            put32(p + at, first); p[at + 4] = (uint8_t)k;
        }
        send_to(&peer[g], p, n);
    }
}
static void rb_hash_out(void);
static void rb_heard(int s, const uint8_t *b) {
    peer_seen[s] = wall_ms();
    uint32_t f = get32(b + 8);
    if (f < their_frame[s]) return;                /* an old packet */
    their_frame[s] = f; their_ahead[s] = (int)get32(b + 12);
    int a = ((int)my_frame - (int)f) * 16;
    my_ahead[s] += (a - my_ahead[s]) / 8;           /* smooth */
}
static void rb_packet(const uint8_t *b, int n, const struct sockaddr_in *from) {
    if (g_net == 1 && b[4] == P_RINPUT && n >= 48) {
        int s = b[5], k = b[6];
        if (s < 1 || s >= nplayers || !peer_ok[s] || !same_addr(from, &peer[s]) || n < 48 + k * PAD_BYTES) return;
        rb_heard(s, b); hash_check(s, get32(b + 16), get64(b + 20));
        uint32_t first = get32(b + 28);
        for (int i = 0; i < MAXP; i++) { uint32_t h = get32(b + 32 + 4 * i); if (h > guest_has[s][i] && h <= fin_to[i]) guest_has[s][i] = h; }
        for (int i = 0; i < k; i++) fin_put(s, first + (uint32_t)i, b + 48 + i * PAD_BYTES);
    } else if (g_net == 2 && b[4] == P_RTICK && n >= 32 && same_addr(from, &peer[0])) {
        rb_heard(0, b); hash_check(0, get32(b + 16), get64(b + 20));
        uint32_t h = get32(b + 28); if (h > host_has && h <= mine_last) host_has = h;
        int at = 32;
        for (int s = 0; s < nplayers && at + 5 <= n; s++) {
            uint32_t first = get32(b + at); int k = b[at + 4]; at += 5;
            if (at + k * PAD_BYTES > n) return;
            for (int i = 0; i < k; i++) fin_put(s, first + (uint32_t)i, b + at + i * PAD_BYTES);
            at += k * PAD_BYTES;
        }
    }
}

/* Host: its own pad is final at once. A player who left plays on with a neutral pad; one who has sent nothing for FILL_MS while the
 * others cannot go on without them keeps their last pad (`stuck`). */
static void rb_host_fill(uint32_t want, int stuck) {
    static const Pad neutral; uint64_t now = wall_ms();
    /* Never so far that a guest who comes back would miss inputs that are no longer kept: then everybody waits, until that guest is
     * back or counts as gone. */
    if (stuck) for (int g = 1; g < nplayers; g++) if (peer_ok[g]) for (int s = 0; s < nplayers; s++)
        if (want > guest_has[g][s] + RING / 2) want = guest_has[g][s] + RING / 2;
    while (fin_to[0] < mine_last) fin_put(0, fin_to[0] + 1, mine[(fin_to[0] + 1) % RING].b);
    for (int s = 1; s < nplayers; s++) {
        if (peer_ok[s] && now - peer_seen[s] > DROP_MS) { peer_ok[s] = 0; LOG("[net] player %d left (no packets for %d s)\n", s + 1, DROP_MS / 1000); }
        if (!peer_ok[s]) while (fin_to[s] < want) fin_put(s, fin_to[s] + 1, neutral.b);
        else if (stuck && now - peer_seen[s] >= FILL_MS) while (fin_to[s] < want) fin_put(s, fin_to[s] + 1, fin[s][fin_to[s] % RING].b);
    }
}

/* the first frame that was played with an input that turned out otherwise (0 = none); moves `confirmed` on */
static uint32_t rb_check(void) {
    for (uint32_t f = confirmed + 1; f <= playing; f++) {
        int all = 1;
        for (int s = 0; s < nplayers; s++) {
            if (!fin_is(s, f)) { all = 0; continue; }
            if (memcmp(fin[s][f % RING].b, used[f % RING][s].b, PAD_BYTES)) return f;
        }
        if (all && f == confirmed + 1) confirmed = f;
    }
    rb_hash_out();
    return 0;
}

static struct { uint32_t back, again, deepest, stalls, waits; uint64_t stall_ms, wait_ms, t0; uint32_t next; double back_ms, back_max; } rbs;
void net_rb_count(uint32_t frames, double ms) { rbs.back++; rbs.again += frames; if (frames > rbs.deepest) rbs.deepest = frames; rbs.back_ms += ms; if (ms > rbs.back_max) rbs.back_max = ms; }

/* Nothing more can be played until inputs come: keep the packets going. 0 = the host is gone. */
static int rb_idle(uint64_t *last_tx, uint32_t want) {
    if (g_net == 1) rb_host_fill(want, 1);
    if (g_net == 2 && wall_ms() - peer_seen[0] > DROP_MS) {
        LOG("[net] the host is gone (no packets for %d s): playing on alone\n", DROP_MS / 1000);
        g_net = 0; view_alone(); memset(cur, 0, sizeof cur);
        return 0;
    }
    if (wall_ms() - *last_tx >= 15) { *last_tx = wall_ms(); rb_send(); }
    idle_ms(1);
    return 1;
}

/* rb.c, once for each new frame f that ended: this PC's pad, the packets, the time sync */
void net_rb_frame(uint32_t f) {
    uint32_t target = f + 1 + (uint32_t)delay;
    Pad p; hle_net_sample(p.b); p.b[GAME_PAD] = gpu_view_need(); quantise(&p);
    mine[target % RING] = p; mine_frame[target % RING] = target; mine_last = target;
    my_frame = f;
    stall_test(f);
    handle_packets();
    if (g_net == 1) rb_host_fill(f + 1, 0);
    rb_send();
    int lead = -100000;                            /* half the difference: the way there and back cancels out */
    for (int s = 0; s < nplayers; s++) if (s != my_slot && (g_net == 1 ? peer_ok[s] : !s)) { int l = (my_ahead[s] - their_ahead[s]) / 2; if (l > lead) lead = l; }
    if (lead > 16) sched_pace_shift((lead < 128 ? lead - 8 : 120) * 1000);   /* more than a frame ahead: 1.6 ms later for each, 12 at most (a slow PC sets the pace) */
    if (lead < -99999) lead = 0;
    if (f >= rbs.next) {
        if (rbs.next)
            LOG("[net] f=%u (600 frames in %.1f s): %u corrections, %.1f frames each (most %u), %.1f ms each (most %.1f); waited %u times (%u ms), %u for files (%u ms); lead %.1f frames, %u unconfirmed\n", f, (wall_ms() - rbs.t0) / 1000.0,
                rbs.back, rbs.back ? (double)rbs.again / rbs.back : 0.0, rbs.deepest, rbs.back ? rbs.back_ms / rbs.back : 0.0, rbs.back_max, rbs.stalls, (unsigned)rbs.stall_ms,
                rbs.waits, (unsigned)rbs.wait_ms, lead / 16.0, f - confirmed);
        memset(&rbs, 0, sizeof rbs); rbs.next = f + 600; rbs.t0 = wall_ms();
    }
}

/* rb.c: frame f is over, may f + 1 be played? Waits while too many frames are unconfirmed. Returns a frame to correct, or 0. */
uint32_t net_rb_wait(uint32_t f) {
    uint64_t last_tx = wall_ms(), t0 = last_tx; int waited = 0;
    for (;;) {
        if (!g_net) return 0;
        handle_packets();
        if (g_net == 1) rb_host_fill(f + 1, 0);
        uint32_t bad = rb_check();
        if (!bad && f + 1 > confirmed + (uint32_t)max_pred) { if (!waited++) rbs.stalls++; if (rb_idle(&last_tx, confirmed + 1)) continue; return 0; }
        if (waited) rbs.stall_ms += wall_ms() - t0;
        return bad;
    }
}

/* fs.c through rb_need_confirmed, in the middle of the frame being played: wait until it is confirmed. Returns a frame to correct, or 0. */
uint32_t net_rb_confirm(void) {
    uint64_t last_tx = 0, t0 = wall_ms(); int waited = 0;
    for (;;) {
        if (!g_net) return 0;
        handle_packets();
        if (g_net == 1) rb_host_fill(playing, 0);
        uint32_t bad = rb_check();
        if (bad || confirmed >= playing) { if (waited) { rbs.waits++; rbs.wait_ms += wall_ms() - t0; } return bad; }
        waited = 1;
        if (!rb_idle(&last_tx, playing)) return 0;
    }
}

/* rb.c: the inputs frame f will be played with */
void net_rb_inputs(uint32_t f) {
    if (!g_net) return;
    memset(cur, 0, sizeof cur);
    for (int s = 0; s < nplayers; s++) {
        if (fin_is(s, f)) cur[s] = fin[s][f % RING];
        else if (s == my_slot && mine_frame[f % RING] == f) cur[s] = mine[f % RING];
        else if (fin_to[s]) cur[s] = fin[s][fin_to[s] % RING];
    }
    memcpy(used[f % RING], cur, sizeof cur);
    view_apply();
    playing = f;
}
uint32_t net_rb_confirmed(void) { return confirmed; }
/* rb.c: a state was saved at the end of frame f (again, when the frame was played again): its hash counts once the frame is confirmed */
void net_rb_hash(uint32_t f, uint64_t h) { hashes_f[(f / 60) % 16] = 0; keep_f[(f / 60) % 16] = f; keep_v[(f / 60) % 16] = h; }
static void rb_hash_out(void) {
    for (int i = 0; i < 16; i++) if (keep_f[i] && keep_f[i] <= confirmed && playing > keep_f[i]) {
        hashes_f[i] = keep_f[i]; hashes_v[i] = keep_v[i];
        if (keep_f[i] > my_hash_f) { my_hash_f = keep_f[i]; my_hash = keep_v[i]; }
        keep_f[i] = 0;
    }
}

static void rb_net_start(void) {
    const char *e = getenv("GT_NETPRED"); if (e && *e) max_pred = atoi(e);
    if (max_pred < 1) max_pred = 1;
    if (max_pred > 13) max_pred = 13;              /* rb.c keeps 16 states */
    static const Pad neutral;                      /* frames 1..delay+1 have no inputs from anyone */
    for (int s = 0; s < MAXP; s++) for (uint32_t f = 1; f <= (uint32_t)delay + 1; f++) fin_put(s, f, neutral.b);
    for (int g = 0; g < MAXP; g++) for (int s = 0; s < MAXP; s++) guest_has[g][s] = (uint32_t)delay + 1;
    host_has = (uint32_t)delay + 1; playing = 1; confirmed = 1;
}
