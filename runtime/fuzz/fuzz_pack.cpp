// Asset pack parser (Phase 5): the release runtime reads <name>.tpak at
// start. Invariants: no crash; every parsed entry lies inside the data
// section, has a valid path and is found again by Pack::find; writing the
// parsed entries back and parsing the result gives the same index.
#include <cstdlib>

#include "pack.h"

using namespace tureen;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  std::string_view in(reinterpret_cast<const char *>(data), size);
  std::string error;
  auto p = pack::parse(in, error);
  if (!p) return 0;
  std::vector<pack::Input> inputs;
  for (const pack::Entry &e : p->entries) {
    if (e.offset + e.stored_size > p->data.size()) std::abort();
    if (!pack::valid_entry_path(e.path)) std::abort();
    if (p->find(e.path) != &e) std::abort();
    inputs.push_back({e.path, e.encoding, std::string(p->stored(e)), e.size, e.blake3});
  }
  auto again = pack::write(p->manifest, inputs, error);
  if (!again) std::abort();
  auto q = pack::parse(*again, error);
  if (!q || q->entries.size() != p->entries.size() || q->manifest != p->manifest) std::abort();
  for (size_t i = 0; i < q->entries.size(); i++)
    if (q->entries[i].path != p->entries[i].path || q->stored(q->entries[i]) != p->stored(p->entries[i])) std::abort();
  return 0;
}
