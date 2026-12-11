#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STR_MAX (512 * 1024)
#define VIDGRAPH_NONE 65535
#define LINE_MAX 2048
#define NODE_MAX 65535
#define ROOT_MAX 127

static char strD[STR_MAX];
static int strN;
static int nameD[NODE_MAX];
static int parentD[NODE_MAX];
static int fileD[NODE_MAX];
static int nodeN;
static int rootN;
static int orderD[NODE_MAX];
static int posD[NODE_MAX];
static int outParentD[NODE_MAX];
static char outStrD[STR_MAX];
static int outStrN;

static int
fail(char *why)
{
  fprintf(stderr, "vidgraph: %s\n", why);
  return 1;
}

static int
add_node(char *s, int parent, int file)
{
  int i, n = strlen(s);
  for (i = 0; i < nodeN; i++)
    if (parentD[i] == parent && fileD[i] == file && !strcmp(strD + nameD[i], s)) return i;
  if (nodeN >= NODE_MAX || strN + n + 1 > STR_MAX) exit(fail("graph too large"));
  nameD[nodeN] = strN;
  parentD[nodeN] = parent;
  fileD[nodeN] = file;
  memcpy(strD + strN, s, n + 1);
  strN += n + 1;
  return nodeN++;
}

static int
ingest_line(char *line)
{
  char buf[LINE_MAX];
  char *part[32], *p, *save;
  int npart = 0, i, prev = -1;

  p = line + strlen(line);
  while (p > line && (p[-1] == '\r' || p[-1] == '\n')) *--p = 0;
  if (!*line) return 0;
  if (strlen(line) >= LINE_MAX) return fail("line too long");
  memcpy(buf, line, strlen(line) + 1);

  for (p = buf; (part[npart] = strtok_r(p, "/", &save)); p = 0) {
    if (!*part[npart]) continue;
    if (npart + 1 >= 32) return fail("path too deep");
    npart++;
  }
  if (!npart) return 0;

  for (i = 0; i < npart - 1; i++) prev = add_node(part[i], prev, 0);
  if (prev < 0) prev = add_node("file", -1, 0);
  add_node(part[npart - 1], prev, 1);
  return 0;
}

static int
parse_num(char *s, char *pfx)
{
  int n = strlen(pfx);
  if (strncasecmp(s, pfx, n)) return -1;
  s += n;
  while (*s == ' ') s++;
  if (!isdigit(*s)) return -1;
  return atoi(s);
}

static int
name_kind(char *s, int file)
{
  if (file) return 3;
  if (parse_num(s, "season") >= 0) return 0;
  if (parse_num(s, "episode") >= 0) return 1;
  return 2;
}

static int
name_num(char *s, int file)
{
  int n;
  if (file) return isdigit(*s) ? atoi(s) : -1;
  n = parse_num(s, "season");
  return n >= 0 ? n : parse_num(s, "episode");
}

static int
name_cmp(char *a, char *b, int file)
{
  int ka = name_kind(a, file), kb = name_kind(b, file), na, nb;
  if (ka != kb) return ka - kb;
  na = name_num(a, file);
  nb = name_num(b, file);
  if ((na < 0) != (nb < 0)) return (na < 0) - (nb < 0);
  if (na != nb) return na - nb;
  return strcmp(a, b);
}

static int
cmp_node(const void *pa, const void *pb)
{
  const int *a = pa, *b = pb;
  int c;
  if (fileD[*a] != fileD[*b]) return fileD[*a] - fileD[*b];
  c = name_cmp(strD + nameD[*a], strD + nameD[*b], fileD[*a]);
  return c ? c : *a - *b;
}

static int
order_graph(void)
{
  int i, h, at, n = 0;

  for (i = 0; i < nodeN; i++)
    if (parentD[i] < 0) orderD[n++] = i;
  qsort(orderD, n, sizeof orderD[0], cmp_node);
  rootN = n;
  for (h = 0; h < n; h++) {
    at = n;
    for (i = 0; i < nodeN; i++)
      if (parentD[i] == orderD[h]) orderD[n++] = i;
    qsort(orderD + at, n - at, sizeof orderD[0], cmp_node);
  }
  for (i = 0; i < nodeN; i++) {
    char *name = strD + nameD[orderD[i]];
    posD[orderD[i]] = i;
    memcpy(outStrD + outStrN, name, strlen(name) + 1);
    outStrN += strlen(name) + 1;
  }
  for (i = 0; i < nodeN; i++) {
    outParentD[i] = parentD[orderD[i]] < 0 ? -1 : posD[parentD[orderD[i]]];
  }
  return 0;
}

static int
emit_bytes(FILE *f, char *s, int n)
{
  int i, col = 0, hex = 0;
  fputc('"', f);
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (col >= 72) {
      fputs("\"\n\"", f);
      col = 0;
      hex = 0;
    }
    if (c == 0) {
      fputs("\\0\"\"", f);
      col += 4;
      hex = 0;
    } else if (c == '\\' || c == '"') {
      fprintf(f, "\\%c", c);
      col += 2;
      hex = 0;
    } else if (c == '\n') {
      fputs("\\n", f);
      col += 2;
      hex = 0;
    } else if (c == '\r') {
      fputs("\\r", f);
      col += 2;
      hex = 0;
    } else if (c == '\t') {
      fputs("\\t", f);
      col += 2;
      hex = 0;
    } else if (c >= 0x20 && c < 0x7f && c != '?') {
      if (hex && isxdigit(c)) {
        fputs("\"\"", f);
        col += 2;
      }
      fputc(c, f);
      col++;
      hex = 0;
    } else {
      fprintf(f, "\\x%02x", c);
      col += 4;
      hex = 1;
    }
  }
  fputc('"', f);
  return 0;
}

static int
emit_c(FILE *f)
{
  int i, none = VIDGRAPH_NONE;
  fprintf(f, "#include <stdint.h>\n\n");
  fprintf(f, "#define VIDGRAPH_ROOT_N %d\n", rootN);
  fprintf(f, "#define VIDGRAPH_N %d\n", nodeN);
  fprintf(f, "#define VIDGRAPH_STR_N %d\n", outStrN);
  fprintf(f, "#define VIDGRAPH_NONE %d\n", none);
  fprintf(f, "#define VIDGRAPH_MAX %d\n", NODE_MAX);
  fprintf(f, "#define VIDGRAPH_ROOT_MAX %d\n\n", ROOT_MAX);
  fprintf(f, "static const char vidgraph_str[VIDGRAPH_STR_N] =\n");
  emit_bytes(f, outStrD, outStrN);
  fprintf(f, ";\n\nstatic const uint16_t vidgraph_parent[VIDGRAPH_N] = {");
  for (i = 0; i < nodeN; i++) {
    if (i % 16 == 0) fprintf(f, "\n ");
    fprintf(f, " %d,", outParentD[i] < 0 ? none : outParentD[i]);
  }
  fprintf(f, "\n};\n");
  return 0;
}

static int
emit_file(char *dir, char *name, void *data, int n)
{
  char path[4096];
  FILE *f;
  snprintf(path, sizeof path, "%s/%s", dir, name);
  f = fopen(path, "wb");
  if (!f) return fail("cannot open output");
  fwrite(data, 1, n, f);
  fclose(f);
  return 0;
}

static int
emit_bin(char *dir)
{
  static uint16_t parent[NODE_MAX];
  int i;
  for (i = 0; i < nodeN; i++) parent[i] = outParentD[i] < 0 ? VIDGRAPH_NONE : outParentD[i];
  emit_file(dir, "vidgraph_str.bin", outStrD, outStrN);
  emit_file(dir, "vidgraph_parent.bin", parent, nodeN * sizeof parent[0]);
  return 0;
}

int
main(int argc, char **argv)
{
  char line[LINE_MAX], *inpath = 0, *outpath = 0, *bindir = 0;
  FILE *in = stdin, *out = stdout;
  int i, n = 0;

  for (i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-o") && i + 1 < argc) outpath = argv[++i];
    else if (!strcmp(argv[i], "-b") && i + 1 < argc) bindir = argv[++i];
    else if (argv[i][0] != '-')
      inpath = argv[i];
    else
      return fail("usage: vidgraph [list] [-o out.c] [-b dir]");
  }
  if (inpath) {
    in = fopen(inpath, "r");
    if (!in) return fail("cannot open input");
  }
  if (outpath) {
    out = fopen(outpath, "w");
    if (!out) return fail("cannot open output");
  }
  while (fgets(line, sizeof line, in)) {
    char *nl = strchr(line, '\n');
    if (!nl && !feof(in)) return fail("line too long");
    if (nl) *nl = 0;
    if (ingest_line(line)) return 1;
    n++;
  }
  if (order_graph()) return 1;
  if (in != stdin) fclose(in);
  if (bindir) emit_bin(bindir);
  if (outpath || !bindir) emit_c(out);
  if (out != stdout) fclose(out);
  fprintf(stderr, "vidgraph: %d lines, %d nodes, %d roots, %d string bytes\n", n, nodeN, rootN, outStrN);
  return 0;
}
