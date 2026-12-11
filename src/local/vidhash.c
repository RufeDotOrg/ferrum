uint32_t
vidgraph_library_hash(const char *str, int str_n, int roots, uint64_t *root_hash)
{
  uint64_t h = 5381;
  int r, at = 0;
  for (r = 0; r < roots; r++) {
    root_hash[r] = 5381;
    for (; str[at]; at++) root_hash[r] = (root_hash[r] ^ str[at] & 0xff) * 0x100000001b3ull;
    at++;
    h = (h ^ root_hash[r]) * 0x100000001b3ull;
  }
  h = (h ^ roots) * 0x100000001b3ull;
  h = (h ^ str_n) * 0x100000001b3ull;
  return h ^ h >> 32;
}
