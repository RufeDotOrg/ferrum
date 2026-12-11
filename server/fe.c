#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define main vidgraph_main
#include "../src/vidgraph.c"
#undef main
#include "../src/local/vidhash.c"

#define FE_PORT 8080
#define FE_PROBE "supernova"
#define FE_CHUNK (256 * 1024)
#define FE_FRAME 4096
#define FE_RECV 4096
#define FE_PATH 1024
#define FE_CLIENTS 8
#define FE_SCALE 10
#define FE_IDLE (3000 / FE_SCALE)
#define FE_MAPS 8
#define FE_STR_PATH "vidgraph_str.bin"
#define FE_PARENT_PATH "vidgraph_parent.bin"

struct clientS {
  int32_t fd, recvN, used, sendP, sendN, map, idle;
  int64_t off, end;
  void *body;
  char recv[FE_RECV + 1];
  char send[FE_FRAME];
};

static struct clientS clientD[FE_CLIENTS];

struct mapS {
  int32_t refs;
  uint64_t use, dev, ino;
  int64_t size;
  char *addr;
};

static struct mapS mapD[FE_MAPS];
static uint64_t fe_tickD;

struct metricS {
  unsigned long long idle, clients, requests, ok, library_cached, partial, missing, range, timeout, drop;
};

static struct metricS metricD;
static volatile sig_atomic_t fe_stopD;
static uint16_t fe_parentD[NODE_MAX];
static uint32_t fe_hashD;
static int fe_portD;

static void
die(char *why, char *what)
{
  fprintf(stderr, "fe: %s %s\n", why, what);
  exit(1);
}

static void
fe_walk(char *path, int n)
{
  struct dirent *e;
  struct stat sv;
  DIR *d = opendir(n ? path : ".");
  if (!d) die("opendir", path);
  if (n) path[n++] = '/';
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    strcpy(path + n, e->d_name);
    if (stat(path, &sv)) die("stat", path);
    if (!n && !S_ISDIR(sv.st_mode)) continue;
    if (S_ISDIR(sv.st_mode)) fe_walk(path, n + strlen(e->d_name));
    else if (S_ISREG(sv.st_mode)) {
      char line[LINE_MAX];
      strcpy(line, path);
      if (ingest_line(line)) exit(1);
    }
  }
  closedir(d);
}

static void
server_init(void)
{
  char path[LINE_MAX];
  uint64_t root_hash[ROOT_MAX];
  char msg[64];
  int i;
  fe_walk(path, 0);
  if (!nodeN) die("no files", "");
  order_graph();
  if (rootN > ROOT_MAX) {
    snprintf(msg, sizeof msg, "%d roots, limit %d", rootN, ROOT_MAX);
    die("too many shows", msg);
  }
  for (i = 0; i < nodeN; i++) fe_parentD[i] = outParentD[i] < 0 ? VIDGRAPH_NONE : outParentD[i];
  fe_hashD = vidgraph_library_hash(outStrD, outStrN, rootN, root_hash);
  fprintf(stderr, "fe: %d nodes, %d roots, %d string bytes, library hash %u\n", nodeN, rootN, outStrN, fe_hashD);
}

static int
fe_listen(int port)
{
  struct sockaddr_in a = {AF_INET, htons(port), {INADDR_ANY}};
  void *pa = &a;
  int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  if (bind(fd, pa, sizeof a) || listen(fd, FE_CLIENTS)) die("listen", strerror(errno));
  return fd;
}

static void fe_close(int c);

static void
fe_sigint(int sig)
{
  fe_stopD = sig;
}

static void
fe_metrics(void)
{
  int c;
  for (c = 0; c < FE_CLIENTS; c++)
    if (clientD[c].fd >= 0) fe_close(c);
  printf("idle accept %llu\n", metricD.idle);
  printf("clients %llu\n", metricD.clients);
  printf("requests %llu\n", metricD.requests);
  printf("200 %llu\n", metricD.ok);
  printf("library_cached %llu\n", metricD.library_cached);
  printf("206 %llu\n", metricD.partial);
  printf("404 %llu\n", metricD.missing);
  printf("416 %llu\n", metricD.range);
  printf("timeout %llu\n", metricD.timeout);
  printf("drop %llu\n", metricD.drop);
  exit(0);
}

static void
fe_detach(int c)
{
  struct clientS *cl = &clientD[c];
  if (cl->map < 0) return;
  mapD[cl->map].refs--;
  mapD[cl->map].use = fe_tickD;
  cl->map = -1;
}

static void
fe_close(int c)
{
  struct clientS *cl = &clientD[c];
  fe_detach(c);
  if (cl->fd >= 0) close(cl->fd);
  cl->fd = -1;
  cl->recvN = cl->sendP = cl->sendN = cl->idle = 0;
}

static int
fe_map(int c, int fd, struct stat *sv)
{
  struct clientS *cl = &clientD[c];
  int i, v = -1;
  for (i = 0; i < FE_MAPS; i++)
    if (mapD[i].addr && mapD[i].dev == sv->st_dev && mapD[i].ino == sv->st_ino && mapD[i].size == sv->st_size) {
      cl->map = i;
      cl->body = mapD[i].addr;
      mapD[i].refs++;
      return close(fd), 0;
    }
  for (i = 0; i < FE_MAPS; i++) {
    if (mapD[i].refs) continue;
    if (v < 0 || (!mapD[i].addr && mapD[v].addr) || (!!mapD[i].addr == !!mapD[v].addr && mapD[i].use < mapD[v].use)) v = i;
  }
  if (mapD[v].addr) munmap(mapD[v].addr, mapD[v].size);
  mapD[v].addr = mmap(0, sv->st_size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (mapD[v].addr == MAP_FAILED) {
    mapD[v].addr = 0;
    return 1;
  }
  mapD[v].size = sv->st_size;
  mapD[v].dev = sv->st_dev;
  mapD[v].ino = sv->st_ino;
  mapD[v].refs++;
  cl->map = v;
  cl->body = mapD[v].addr;
  return 0;
}

static int
fe_reply(int c, char *status, long long size, long long a, long long b, long long total)
{
  char *s = clientD[c].send;
  int n = snprintf(s, FE_FRAME, "HTTP/1.1 %s\r\nAccept-Ranges: bytes\r\nContent-Length: %lld\r\n", status, size);
  if (a >= 0) n += snprintf(s + n, FE_FRAME - n, "Content-Range: bytes %lld-%lld/%lld\r\n", a, b, total);
  n += snprintf(s + n, FE_FRAME - n, "\r\n");
  return n;
}

static int
fe_alnum(int ch)
{
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

static int
fe_hex(int ch)
{
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

static int
fe_decode(char *p, char *e)
{
  char *w = p;
  while (p < e) {
    if (*p != '%') {
      *w++ = *p++;
      continue;
    }
    if (e - p < 3 || fe_hex(p[1]) < 0 || fe_hex(p[2]) < 0) return 1;
    *w++ = fe_hex(p[1]) * 16 + fe_hex(p[2]);
    p += 3;
  }
  *w = 0;
  return 0;
}

static int
fe_child(int parent, char *p, int n, int file)
{
  int i;
  char *q;
  for (i = 0; i < nodeN; i++) {
    if (parentD[i] != parent || fileD[i] != file) continue;
    q = strD + nameD[i];
    if (*q == *p && !strncmp(q, p, n) && !q[n]) return i;
  }
  return -1;
}

static int
fe_lookup(char *p)
{
  int node = -1;
  char *s;
  while ((s = strchr(p, '/'))) {
    node = fe_child(node, p, s - p, 0);
    if (node < 0) return 1;
    p = s + 1;
  }
  return fe_child(node, p, strlen(p), 1) < 0;
}

static int
fe_request(int c)
{
  struct clientS *cl = &clientD[c];
  struct stat sv;
  char *p = cl->recv, *e, *r;
  void *body = 0;
  int head = !strncmp(p, "HEAD ", 5), n, fd = -1;
  int64_t a = 0, b = -1, size = 0;
  if (!head && strncmp(p, "GET ", 4)) return 1;
  p += head ? 5 : 4;
  e = strchr(p, ' ');
  if (!e || strncmp(e, " HTTP/1", 7) || e - p >= FE_PATH || *p != '/') return 1;
  if (!fe_alnum(p[1])) return 1;
  if (fe_decode(p, e)) return 1;
  if (strstr(p, "..")) return 1;
  fe_detach(c);
  if (!strcmp(p + 1, FE_STR_PATH)) {
    r = strstr(e + 1, "\r\nLibraryHash: ");
    if (r && strtoull(r + 15, 0, 10) == fe_hashD) {
      metricD.library_cached++;
      cl->sendN = fe_reply(c, "200 OK", 0, -1, 0, 0);
      cl->off = cl->end = 0;
      return 0;
    }
    body = outStrD;
    size = outStrN;
  }
  if (!strcmp(p + 1, FE_PARENT_PATH)) body = fe_parentD, size = nodeN * sizeof fe_parentD[0];
  cl->body = body;
  if (!body) {
    fd = fe_lookup(p + 1) ? -1 : open(p + 1, O_RDONLY);
    if (fd < 0 || fstat(fd, &sv) || !S_ISREG(sv.st_mode)) {
      if (fd >= 0) close(fd);
      metricD.missing++;
      cl->sendN = fe_reply(c, "404 Not Found", 0, -1, 0, 0);
      cl->off = cl->end = 0;
      return 0;
    }
    size = sv.st_size;
  }
  cl->off = 0;
  cl->end = head ? 0 : size;
  r = strstr(e + 1, "\r\nRange: bytes=");
  if (r && !head) {
    a = strtoll(r + 15, &r, 10);
    if (*r != '-' || a < 0) return close(fd), 1;
    b = r[1] >= '0' && r[1] <= '9' ? strtoll(r + 1, 0, 10) : size - 1;
    if (b >= size) b = size - 1;
    if (a > b) {
      metricD.range++;
      cl->sendN = fe_reply(c, "416 Range Not Satisfiable", 0, -1, 0, 0);
      cl->end = 0;
      return close(fd), 0;
    }
    if (b - a >= FE_CHUNK) b = a + FE_CHUNK - 1;
    cl->off = a;
    cl->end = b + 1;
    metricD.partial++;
    n = fe_reply(c, "206 Partial Content", b - a + 1, a, b, size);
  } else {
    metricD.ok++;
    n = fe_reply(c, "200 OK", size, -1, 0, 0);
  }
  cl->sendN = n;
  if (head || !size) return close(fd), 0;
  return fd < 0 ? 0 : fe_map(c, fd, &sv);
}

static int
fe_recv(int c)
{
  struct clientS *cl = &clientD[c];
  char *e;
  int r = recv(cl->fd, cl->recv + cl->recvN, FE_RECV - cl->recvN, 0);
  if (!r || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) return 1;
  if (r > 0) cl->idle = 0;
  for (; r > 0; r--, cl->recvN++)
    if (cl->recv[cl->recvN] & 0x80) return 1;
  cl->recv[cl->recvN] = 0;
  if (strncmp(cl->recv, "GET ", cl->recvN < 4 ? cl->recvN : 4) && strncmp(cl->recv, "HEAD ", cl->recvN < 5 ? cl->recvN : 5)) return 1;
  e = strstr(cl->recv, "\r\n\r\n");
  if (!e) return cl->recvN == FE_RECV;
  cl->used = e + 4 - cl->recv;
  e[2] = 0;
  metricD.requests++;
  return fe_request(c);
}

static int
fe_send(int c)
{
  struct clientS *cl = &clientD[c];
  int64_t n = cl->end - cl->off;
  char *body = cl->body;
  int r;
  if (cl->sendP < cl->sendN) r = send(cl->fd, cl->send + cl->sendP, cl->sendN - cl->sendP, MSG_NOSIGNAL);
  else r = send(cl->fd, body + cl->off, n < FE_CHUNK ? n : FE_CHUNK, MSG_NOSIGNAL);
  if (r < 0) return errno != EAGAIN && errno != EWOULDBLOCK;
  cl->idle = 0;
  if (cl->sendP < cl->sendN) cl->sendP += r;
  else cl->off += r;
  if (cl->sendP < cl->sendN || cl->off < cl->end) return 0;
  cl->recvN -= cl->used;
  memmove(cl->recv, cl->recv + cl->used, cl->recvN + 1);
  cl->sendP = cl->sendN = 0;
  return 0;
}

static void *
fe_discover(void *arg)
{
  struct sockaddr_in a = {AF_INET, htons(FE_PORT)}, from;
  void *pa = &a, *pf = &from;
  char buf[64], reply[16];
  socklen_t fl;
  int fd = socket(AF_INET, SOCK_DGRAM, 0), n;
  if (bind(fd, pa, sizeof a)) die("discover", strerror(errno));
  for (;;) {
    fl = sizeof from;
    n = recvfrom(fd, buf, sizeof buf, 0, pf, &fl);
    if (n == sizeof FE_PROBE - 1 && !memcmp(buf, FE_PROBE, n)) {
      n = snprintf(reply, sizeof reply, "%d", fe_portD);
      sendto(fd, reply, n, 0, pf, fl);
    }
  }
  return arg;
}

int
main(int argc, char **argv)
{
  int ls, fd, c, n = 0, last, one = 1;
  struct sigaction sa = {0};
  sa.sa_handler = fe_sigint;
  sigaction(SIGINT, &sa, 0);
  server_init();
  pthread_t discover;
  fe_portD = argc > 1 ? atoi(argv[1]) : FE_PORT;
  ls = fe_listen(fe_portD);
  pthread_create(&discover, 0, fe_discover, 0);
  for (c = 0; c < FE_CLIENTS; c++) clientD[c].fd = clientD[c].map = -1;
  for (;;) {
    if (fe_stopD) fe_metrics();
    if (!n) fcntl(ls, F_SETFL, fcntl(ls, F_GETFL) & ~O_NONBLOCK);
    if (n < FE_CLIENTS && (fd = accept(ls, 0, 0)) >= 0) {
      for (c = 0; clientD[c].fd >= 0; c++) ;
      clientD[c].fd = fd;
      metricD.clients++;
      metricD.idle += !n;
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
    if (!n) fcntl(ls, F_SETFL, fcntl(ls, F_GETFL) | O_NONBLOCK);
    last = n;
    n = 0;
    for (c = 0; c < FE_CLIENTS; c++) {
      struct clientS *cl = &clientD[c];
      if (cl->fd < 0) continue;
      cl->idle++;
      if (cl->idle == FE_IDLE) {
        metricD.timeout++;
        fe_close(c);
      } else if (cl->sendN ? fe_send(c) : fe_recv(c)) {
        metricD.drop++;
        fe_close(c);
      }
      n += cl->fd >= 0;
    }
    if (n != last) listen(ls, FE_CLIENTS - n);
    fe_tickD++;
    usleep(1000 * FE_SCALE);
  }
}
