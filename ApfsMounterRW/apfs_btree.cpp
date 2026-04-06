#include "apfs_btree.h"
#include "apfs_util.h"
#include <algorithm>
#include <cassert>

static const uint32_t HDR = sizeof(btree_node_phys_t); // 56
static const uint32_t INFO= sizeof(btree_info_t);       // 40

// ── Raw I/O ───────────────────────────────────────────────────────────────────
bool ApfsBTree::rawRead(uint64_t paddr, void* buf) {
    uint64_t physOff = m_base + paddr * m_bsz;
    OVERLAPPED ov{}; ov.Offset = (DWORD)(physOff & 0xFFFFFFFFu); ov.OffsetHigh = (DWORD)(physOff >> 32);
    DWORD rd = 0;
    return ReadFile(m_disk, buf, m_bsz, &rd, &ov) && rd == m_bsz;
}
bool ApfsBTree::rawWrite(uint64_t paddr, const void* buf) {
    uint64_t physOff = m_base + paddr * m_bsz;
    OVERLAPPED ov{}; ov.Offset = (DWORD)(physOff & 0xFFFFFFFFu); ov.OffsetHigh = (DWORD)(physOff >> 32);
    DWORD wr = 0;
    return WriteFile(m_disk, buf, m_bsz, &wr, &ov) && wr == m_bsz;
}

void ApfsBTree::init(HANDLE disk, ApfsAlloc* alloc, uint32_t bsz,
                     uint64_t rootPaddr, uint64_t ownerOid, uint64_t xid,
                     CmpFn cmpFn, bool isOmap, uint64_t base) {
    m_disk = disk; m_alloc = alloc; m_bsz = bsz; m_base = base;
    m_root = rootPaddr; m_owner = ownerOid; m_xid = xid;
    m_cmp  = cmpFn; m_isOmap = isOmap;
}

// ── loadNode — decode on-disk block into BTreeEntry vector ───────────────────
bool ApfsBTree::loadNode(uint64_t paddr, std::vector<BTreeEntry>& out,
                          uint16_t& flags, uint16_t& level, uint64_t& oid) {
    std::vector<uint8_t> buf(m_bsz);
    if (!rawRead(paddr, buf.data())) return false;
    auto* nd = reinterpret_cast<btree_node_phys_t*>(buf.data());
    flags  = nd->btn_flags;
    level  = nd->btn_level;
    oid    = nd->o.o_oid;
    bool leaf   = (flags & BTNODE_LEAF)          != 0;
    bool fixed  = (flags & BTNODE_FIXED_KV_SIZE) != 0;
    bool isRoot = (flags & BTNODE_ROOT)          != 0;

    uint32_t tocOff  = HDR + nd->btn_table_space_off;
    uint32_t keysOff = tocOff + nd->btn_table_space_len;
    uint32_t vEnd    = m_bsz;
    if (leaf && isRoot) vEnd -= INFO;

    const uint8_t* base = buf.data();
    uint32_t nkeys = nd->btn_nkeys;
    out.clear(); out.reserve(nkeys);

    // Fixed KV: omap uses key=16 val=16, internal val=8
    const uint16_t FKS = 16;
    const uint16_t FVS = fixed ? (leaf ? 16u : 8u) : 0u;

    for (uint32_t i = 0; i < nkeys; i++) {
        BTreeEntry e;
        uint16_t kOff, vRaw;

        if (fixed) {
            kOff = (uint16_t)(keysOff + i * FKS);
            vRaw = (uint16_t)((i + 1) * FVS); // cumulative from vEnd
        } else {
            const auto* toc = reinterpret_cast<const kvoff_t*>(base + tocOff + i * 4);
            kOff = (uint16_t)(keysOff + toc->k);
            vRaw = toc->v;
        }

        if (kOff + 8 > (uint32_t)m_bsz) continue;
        // Value address: vEnd - vRaw  (vRaw = cumulative offset from vEnd)
        uint32_t vOff = vEnd - (uint32_t)vRaw;
        if (vOff >= (uint32_t)m_bsz) continue;

        // Key length
        uint16_t kLen;
        if (fixed) {
            kLen = FKS;
        } else {
            if (i + 1 < nkeys) {
                const auto* next = reinterpret_cast<const kvoff_t*>(base + tocOff + (i+1)*4);
                kLen = (uint16_t)(next->k - reinterpret_cast<const kvoff_t*>(base + tocOff + i*4)->k);
            } else {
                // Last key: up to start of free space
                kLen = (uint16_t)(nd->btn_free_space_off > 0
                    ? nd->btn_free_space_off - reinterpret_cast<const kvoff_t*>(base + tocOff + i*4)->k
                    : 128u);
            }
        }
        if (kOff + kLen > (uint32_t)m_bsz) kLen = (uint16_t)(m_bsz - kOff);
        e.key.assign(base + kOff, base + kOff + kLen);

        if (leaf) {
            // Value length: for fixed=FVS, for variable use min(vRaw, 512) as safe read
            uint16_t vLen = fixed ? FVS : (uint16_t)((uint32_t)m_bsz - vOff < 512u
                                                      ? (uint32_t)m_bsz - vOff : 512u);
            if (vOff + vLen > (uint32_t)m_bsz) vLen = (uint16_t)(m_bsz - vOff);
            e.val.assign(base + vOff, base + vOff + vLen);
        } else {
            // Internal: value is 8-byte child paddr
            if (vOff + 8 > (uint32_t)m_bsz) continue;
            memcpy(&e.child, base + vOff, 8);
        }
        out.push_back(std::move(e));
    }
    return true;
}

// ── saveNode — encode BTreeEntry vector to a newly allocated block ────────────
uint64_t ApfsBTree::saveNode(const std::vector<BTreeEntry>& entries,
                              uint16_t flags, uint16_t level, uint64_t oid) {
    uint64_t paddr = m_alloc->alloc(1);
    if (!paddr) return 0;

    bool leaf   = (flags & BTNODE_LEAF)          != 0;
    bool fixed  = (flags & BTNODE_FIXED_KV_SIZE) != 0;
    bool isRoot = (flags & BTNODE_ROOT)          != 0;

    std::vector<uint8_t> buf(m_bsz, 0);
    auto* nd = reinterpret_cast<btree_node_phys_t*>(buf.data());
    nd->o.o_oid     = oid;
    nd->o.o_xid     = m_xid;
    nd->o.o_type    = OBJ_PHYSICAL | OBJECT_TYPE_BTREE_NODE;
    nd->o.o_subtype = m_isOmap ? OBJECT_TYPE_OMAP : OBJECT_TYPE_FSTREE;
    nd->btn_flags   = flags;
    nd->btn_level   = level;
    nd->btn_nkeys   = (uint32_t)entries.size();

    uint32_t vEnd = m_bsz;
    if (leaf && isRoot) vEnd -= INFO;

    uint8_t* base = buf.data();

    if (fixed) {
        const uint16_t FKS = 16;
        const uint16_t FVS = leaf ? 16u : 8u;
        nd->btn_table_space_off = 0;
        nd->btn_table_space_len = 0;
        uint32_t keysOff = HDR;
        for (size_t i = 0; i < entries.size(); i++) {
            // Key
            size_t ksz = (std::min)(entries[i].key.size(), (size_t)FKS);
            memcpy(base + keysOff + i * FKS, entries[i].key.data(), ksz);
            // Value (from top, growing down)
            uint32_t vOff = vEnd - (uint32_t)(i + 1) * FVS;
            if (leaf) {
                size_t vsz = (std::min)(entries[i].val.size(), (size_t)FVS);
                memcpy(base + vOff, entries[i].val.data(), vsz);
            } else {
                memcpy(base + vOff, &entries[i].child, 8);
            }
        }
    } else {
        // Variable KV
        uint32_t tocLen  = (uint32_t)(entries.size() * 4);
        uint32_t tocOff  = HDR;
        uint32_t keysOff = tocOff + tocLen;
        nd->btn_table_space_off = 0;
        nd->btn_table_space_len = (uint16_t)tocLen;

        uint32_t kCur = 0; // cursor within key area
        uint32_t vCum = 0; // cumulative value bytes from vEnd

        for (size_t i = 0; i < entries.size(); i++) {
            auto* toc = reinterpret_cast<kvoff_t*>(base + tocOff + i * 4);
            toc->k = (uint16_t)kCur;

            // Write key
            memcpy(base + keysOff + kCur, entries[i].key.data(), entries[i].key.size());
            kCur += (uint16_t)entries[i].key.size();

            // Write value
            uint32_t vsz = leaf ? (uint32_t)entries[i].val.size() : 8u;
            vCum += vsz;
            uint32_t vOff = vEnd - vCum;
            toc->v = (uint16_t)vCum;
            if (leaf) memcpy(base + vOff, entries[i].val.data(), vsz);
            else      memcpy(base + vOff, &entries[i].child, 8);
        }
        nd->btn_free_space_off = (uint16_t)kCur;
        nd->btn_free_space_len = (uint16_t)(vEnd - keysOff - kCur - vCum);
    }

    if (leaf && isRoot) {
        // Write btree_info footer
        auto* info = reinterpret_cast<btree_info_t*>(base + vEnd);
        info->bt_fixed_kv_size = fixed ? 16u : 0u;
        info->bt_key_count     = (uint64_t)entries.size();
        info->bt_node_count    = 1;
    }

    apfs_set_checksum(buf.data(), m_bsz);
    if (!rawWrite(paddr, buf.data())) { m_alloc->free(paddr, 1); return 0; }
    return paddr;
}

// ── lowerBound ────────────────────────────────────────────────────────────────
size_t ApfsBTree::lowerBound(const std::vector<BTreeEntry>& e,
                              const std::vector<uint8_t>& k) const {
    size_t lo = 0, hi = e.size();
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (cmp(e[mid].key, k) == KCmp::Less) lo = mid + 1;
        else                                   hi = mid;
    }
    return lo;
}

// ── Lookup ────────────────────────────────────────────────────────────────────
bool ApfsBTree::lookup(const uint8_t* key, uint16_t klen,
                        std::vector<uint8_t>& val) {
    std::vector<uint8_t> k(key, key + klen);
    uint64_t cur = m_root;
    for (int d = 0; d < 16; d++) {
        std::vector<BTreeEntry> entries; uint16_t flags, level; uint64_t oid;
        if (!loadNode(cur, entries, flags, level, oid)) return false;
        bool leaf = (flags & BTNODE_LEAF) != 0;
        size_t pos = lowerBound(entries, k);
        if (leaf) {
            if (pos < entries.size() && cmp(entries[pos].key, k) == KCmp::Equal)
                { val = entries[pos].val; return true; }
            return false;
        }
        // Internal: child at pos-1 (or 0 if pos==0)
        size_t ci = pos > 0 ? pos - 1 : 0;
        if (entries.empty()) return false;
        cur = entries[ci].child;
    }
    return false;
}

// ── Enumerate ─────────────────────────────────────────────────────────────────
void ApfsBTree::enumNode(uint64_t paddr, const uint8_t* pfx, uint16_t plen, EnumCb cb) {
    std::vector<BTreeEntry> entries; uint16_t flags, level; uint64_t oid;
    if (!loadNode(paddr, entries, flags, level, oid)) return;
    bool leaf = (flags & BTNODE_LEAF) != 0;
    if (!leaf) { for (auto& e : entries) enumNode(e.child, pfx, plen, cb); return; }
    for (auto& e : entries) {
        if (plen && (e.key.size() < plen || memcmp(e.key.data(), pfx, plen) != 0)) continue;
        if (!cb(e.key.data(), (uint16_t)e.key.size(), e.val.data(), (uint16_t)e.val.size()))
            return;
    }
}
void ApfsBTree::enumerate(const uint8_t* pfx, uint16_t plen, EnumCb cb) {
    enumNode(m_root, pfx, plen, cb);
}

// ── insertNode — COW recursive insert ────────────────────────────────────────
uint64_t ApfsBTree::insertNode(uint64_t paddr,
                                const std::vector<uint8_t>& k,
                                const std::vector<uint8_t>& v,
                                SplitInfo& si) {
    std::vector<BTreeEntry> entries; uint16_t flags, level; uint64_t oid;
    if (!loadNode(paddr, entries, flags, level, oid)) return 0;
    bool leaf   = (flags & BTNODE_LEAF)   != 0;
    bool isRoot = (flags & BTNODE_ROOT)   != 0;

    if (leaf) {
        size_t pos = lowerBound(entries, k);
        if (pos < entries.size() && cmp(entries[pos].key, k) == KCmp::Equal)
            entries[pos].val = v;                        // replace
        else { BTreeEntry e; e.key=k; e.val=v; entries.insert(entries.begin()+pos, e); }

        // Split if overflowing (~85% capacity heuristic based on entry count)
        size_t cap = (m_bsz - HDR - (isRoot ? INFO : 0)) / 40; // rough
        if (entries.size() > (std::max)(cap, (size_t)4)) {
            size_t mid = entries.size() / 2;
            std::vector<BTreeEntry> L(entries.begin(), entries.begin()+mid);
            std::vector<BTreeEntry> R(entries.begin()+mid, entries.end());
            uint16_t childFlags = flags & ~(uint16_t)BTNODE_ROOT;
            uint64_t lp = saveNode(L, childFlags, level, oid);
            uint64_t rp = saveNode(R, childFlags, level, m_alloc->alloc(0)+1); // unique oid
            si.split = true; si.midKey = R[0].key; si.rightPaddr = rp;
            return lp;
        }
        return saveNode(entries, flags, level, oid);
    }

    // Internal
    size_t pos = lowerBound(entries, k);
    size_t ci  = pos > 0 ? pos - 1 : 0;
    if (entries.empty()) return 0;

    SplitInfo childSi;
    uint64_t newChild = insertNode(entries[ci].child, k, v, childSi);
    if (!newChild) return 0;
    entries[ci].child = newChild;

    if (childSi.split) {
        BTreeEntry sep; sep.key = childSi.midKey; sep.child = childSi.rightPaddr;
        entries.insert(entries.begin() + ci + 1, sep);
        // Check overflow of internal node
        size_t cap = (m_bsz - HDR) / 24;
        if (entries.size() > (std::max)(cap, (size_t)4)) {
            size_t mid = entries.size() / 2;
            std::vector<BTreeEntry> L(entries.begin(), entries.begin()+mid);
            std::vector<BTreeEntry> R(entries.begin()+mid+1, entries.end());
            si.split = true; si.midKey = entries[mid].key;
            uint16_t childFlags = flags & ~(uint16_t)BTNODE_ROOT;
            uint64_t lp = saveNode(L, childFlags, level, oid);
            uint64_t rp = saveNode(R, childFlags, level, oid+1);
            si.rightPaddr = rp;
            return lp;
        }
    }
    return saveNode(entries, flags, level, oid);
}

bool ApfsBTree::insert(const std::vector<uint8_t>& k, const std::vector<uint8_t>& v) {
    SplitInfo si;
    uint64_t newRoot = insertNode(m_root, k, v, si);
    if (!newRoot) return false;

    if (si.split) {
        // Grow tree height: new root with two children
        std::vector<BTreeEntry> rootEntries(2);
        rootEntries[0].key   = {}; // leftmost entry has empty sentinel key
        rootEntries[0].child = newRoot;
        rootEntries[1].key   = si.midKey;
        rootEntries[1].child = si.rightPaddr;
        // Load old root to get level
        std::vector<BTreeEntry> tmp; uint16_t fl, lv; uint64_t od;
        loadNode(newRoot, tmp, fl, lv, od);
        uint64_t rp = saveNode(rootEntries, BTNODE_ROOT, lv + 1, m_owner);
        if (!rp) return false;
        m_root = rp;
    } else {
        m_root = newRoot;
    }
    return true;
}

// ── removeNode — COW recursive remove ────────────────────────────────────────
uint64_t ApfsBTree::removeNode(uint64_t paddr,
                                const std::vector<uint8_t>& k, bool& found) {
    std::vector<BTreeEntry> entries; uint16_t flags, level; uint64_t oid;
    if (!loadNode(paddr, entries, flags, level, oid)) return 0;
    bool leaf = (flags & BTNODE_LEAF) != 0;
    if (leaf) {
        size_t pos = lowerBound(entries, k);
        if (pos >= entries.size() || cmp(entries[pos].key, k) != KCmp::Equal) return 0;
        entries.erase(entries.begin() + pos);
        found = true;
        return saveNode(entries, flags, level, oid);
    }
    size_t pos = lowerBound(entries, k);
    size_t ci  = pos > 0 ? pos - 1 : 0;
    if (entries.empty()) return 0;
    uint64_t newChild = removeNode(entries[ci].child, k, found);
    if (!found) return 0;
    entries[ci].child = newChild;
    return saveNode(entries, flags, level, oid);
}

bool ApfsBTree::remove(const std::vector<uint8_t>& k) {
    bool found = false;
    uint64_t newRoot = removeNode(m_root, k, found);
    if (found && newRoot) m_root = newRoot;
    return found;
}

uint64_t ApfsBTree::flush(uint64_t xid) { m_xid = xid; return m_root; }
