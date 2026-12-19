uint64_t
vidgraph_root_hash(char *s)
{
  uint64_t h = 5381;
  for (; *s; s++) h = (h ^ *s & 0xff) * 0x100000001b3ull;
  return h;
}

uint32_t
vidgraph_library_hash(char *str, int str_n, int roots)
{
  uint64_t h = 5381;
  int r, at = 0;
  for (r = 0; r < roots; r++) {
    h = (h ^ vidgraph_root_hash(str + at)) * 0x100000001b3ull;
    at += strlen(str + at) + 1;
  }
  h = (h ^ roots) * 0x100000001b3ull;
  h = (h ^ str_n) * 0x100000001b3ull;
  return h ^ h >> 32;
}
