#pragma once
#include <windows.h>
#include <vector>
#include <functional>
#include <cstdint>
#include <cstring>
#include "apfs_types.h"
#include "apfs_alloc.h"

// One decoded B+ tree entry
struct BTreeEntry {
    std::vector<uint8_t> key;
    std::vector<uint8_t> val;      // leaf nodes
    uint64_t             child = 0; // internal nodes
};

// Comparison result
enum class KCmp { Less, Equal, Greater };
using CmpFn = std::function<KCmp(const uint8_t* a, uint16_t al,
                                  const uint8_t* b, uint16_t bl)>;
using EnumCb = std::function<bool(const uint8_t* k, uint16_t kl,
                                   const uint8_t* v, uint16_t vl)>;

// ─────────────────────────────────────────────────────────────────────────────
// ApfsBTree — COW B+ tree with insert / remove / lookup / enumerate
// ─────────────────────────────────────────────────────────────────────────────
class ApfsBTree {
public:
    void init(HANDLE disk, ApfsAlloc* alloc, uint32_t bsz,
              uint64_t rootPaddr, uint64_t ownerOid, uint64_t xid,
              CmpFn cmp, bool isOmap, uint64_t base = 0);

    bool lookup(const uint8_t* key, uint16_t klen, std::vector<uint8_t>& val);
    bool insert(const std::vector<uint8_t>& key, const std::vector<uint8_t>& val);
    bool remove(const std::vector<uint8_t>& key);
    void enumerate(const uint8_t* prefix, uint16_t pfxLen, EnumCb cb);
    uint64_t flush(uint64_t xid);
    uint64_t rootPaddr() const { return m_root; }

private:
    // Node I/O: decode block → entries vector
    bool loadNode(uint64_t paddr, std::vector<BTreeEntry>& out,
                  uint16_t& flags, uint16_t& level, uint64_t& oid);
    // Encode entries → new block on disk; returns new paddr (0=error)
    uint64_t saveNode(const std::vector<BTreeEntry>& entries,
                      uint16_t flags, uint16_t level, uint64_t oid);

    // COW recursive helpers
    struct SplitInfo { bool split=false; std::vector<uint8_t> midKey; uint64_t rightPaddr=0; };
    uint64_t  insertNode(uint64_t paddr, const std::vector<uint8_t>& k,
                         const std::vector<uint8_t>& v, SplitInfo& si);
    uint64_t  removeNode(uint64_t paddr, const std::vector<uint8_t>& k, bool& found);
    void      enumNode (uint64_t paddr, const uint8_t* pfx, uint16_t plen, EnumCb cb);

    size_t lowerBound(const std::vector<BTreeEntry>& e,
                      const std::vector<uint8_t>& k) const;
    KCmp   cmp(const std::vector<uint8_t>& a,
               const std::vector<uint8_t>& b) const {
        return m_cmp(a.data(), (uint16_t)a.size(), b.data(), (uint16_t)b.size());
    }

    bool rawRead(uint64_t paddr, void* buf);
    bool rawWrite(uint64_t paddr, const void* buf);

    HANDLE   m_disk   = INVALID_HANDLE_VALUE;
    ApfsAlloc* m_alloc= nullptr;
    uint32_t m_bsz    = 4096;
    uint64_t m_root   = 0;
    uint64_t m_owner  = 0;
    uint64_t m_xid    = 0;
    bool     m_isOmap = false;
    uint64_t m_base   = 0;
    CmpFn    m_cmp;
};

// ── Standard comparison functions ────────────────────────────────────────────
inline KCmp cmpOmap(const uint8_t* a, uint16_t, const uint8_t* b, uint16_t) {
    omap_key_t ka, kb;
    memcpy(&ka, a, sizeof(ka)); memcpy(&kb, b, sizeof(kb));
    if (ka.ok_oid  < kb.ok_oid)  return KCmp::Less;
    if (ka.ok_oid  > kb.ok_oid)  return KCmp::Greater;
    if (ka.ok_xid  < kb.ok_xid)  return KCmp::Less;
    if (ka.ok_xid  > kb.ok_xid)  return KCmp::Greater;
    return KCmp::Equal;
}
inline KCmp cmpFs(const uint8_t* a, uint16_t al, const uint8_t* b, uint16_t bl) {
    if (al < 8 || bl < 8) return KCmp::Equal;
    uint64_t ha, hb; memcpy(&ha, a, 8); memcpy(&hb, b, 8);
    uint64_t oa = apfs_key_oid(ha), ob = apfs_key_oid(hb);
    uint8_t  ta = apfs_key_type(ha), tb = apfs_key_type(hb);
    if (oa < ob) return KCmp::Less; if (oa > ob) return KCmp::Greater;
    if (ta < tb) return KCmp::Less; if (ta > tb) return KCmp::Greater;
    uint16_t sa = al - 8, sb = bl - 8, sc = sa < sb ? sa : sb;
    int r = sc ? memcmp(a + 8, b + 8, sc) : 0;
    if (r < 0) return KCmp::Less; if (r > 0) return KCmp::Greater;
    if (sa < sb) return KCmp::Less; if (sa > sb) return KCmp::Greater;
    return KCmp::Equal;
}
