#include "apfs_vol.h"
#include "apfs_util.h"
#include <algorithm>
#include <cstring>

// ── Raw I/O — m_base shifts all block addresses to the partition start ────────
bool ApfsVol::rawRead(uint64_t off, void* buf, uint64_t len) {
    // off is relative to the APFS container; add m_base for physical offset
    uint64_t physOff = m_base + off;
    OVERLAPPED ov{};
    ov.Offset     = (DWORD)(physOff & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(physOff >> 32);
    DWORD rd = 0;
    return ReadFile(m_disk, buf, (DWORD)len, &rd, &ov) && rd == (DWORD)len;
}
bool ApfsVol::readBlk(uint64_t p, void* buf) {
    return rawRead(p * m_bsz, buf, m_bsz);
}

// ── OMap B-tree lookup ────────────────────────────────────────────────────────
bool ApfsVol::resolveOid(uint64_t root, uint64_t oid, uint64_t xid, uint64_t& out) {
    uint64_t cur = root;
    for (int d = 0; d < 16; d++) {
        std::vector<uint8_t> buf(m_bsz);
        if (!readBlk(cur, buf.data())) return false;
        auto* nd  = reinterpret_cast<btree_node_phys_t*>(buf.data());
        bool leaf  = (nd->btn_flags & BTNODE_LEAF)          != 0;
        bool fixed = (nd->btn_flags & BTNODE_FIXED_KV_SIZE) != 0;
        uint32_t tocOff  = (uint32_t)sizeof(btree_node_phys_t) + nd->btn_table_space_off;
        uint32_t keysOff = tocOff + nd->btn_table_space_len;
        uint32_t vEnd    = m_bsz;
        if (leaf && (nd->btn_flags & BTNODE_ROOT)) vEnd -= (uint32_t)sizeof(btree_info_t);
        const uint8_t* base = buf.data();
        int64_t  bIdx = -1; uint64_t bXid = 0;
        for (uint32_t i = 0; i < nd->btn_nkeys; i++) {
            uint16_t kOff = fixed
                ? (uint16_t)(keysOff + i * 16)
                : (uint16_t)(keysOff +
                    reinterpret_cast<const kvoff_t*>(base + tocOff + i * 4)->k);
            if (kOff + 16 > (uint32_t)m_bsz) continue;
            omap_key_t k{}; memcpy(&k, base + kOff, 16);
            if (k.ok_oid != oid) continue;
            if (k.ok_xid <= xid && k.ok_xid >= bXid) { bXid = k.ok_xid; bIdx = (int64_t)i; }
        }
        if (!leaf) {
            if (bIdx < 0) bIdx = 0;
            uint16_t vOff = fixed
                ? (uint16_t)(vEnd - ((uint32_t)bIdx + 1) * 8)
                : (uint16_t)(vEnd -
                    reinterpret_cast<const kvoff_t*>(base + tocOff + bIdx * 4)->v);
            uint64_t child = 0; memcpy(&child, base + vOff, 8); cur = child;
            continue;
        }
        if (bIdx < 0) return false;
        uint16_t vOff = fixed
            ? (uint16_t)(vEnd - ((uint32_t)bIdx + 1) * 16)
            : (uint16_t)(vEnd -
                reinterpret_cast<const kvoff_t*>(base + tocOff + bIdx * 4)->v);
        omap_val_t ov{}; memcpy(&ov, base + vOff, sizeof(ov));
        out = ov.ov_paddr; return true;
    }
    return false;
}

// ── Open ──────────────────────────────────────────────────────────────────────
bool ApfsVol::open(const std::wstring& path, uint64_t partitionOffset) {
    m_disk = CreateFileW(path.c_str(),
                         GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING,
                         FILE_FLAG_NO_BUFFERING | FILE_FLAG_RANDOM_ACCESS |
                         FILE_FLAG_WRITE_THROUGH, nullptr);
    if (m_disk == INVALID_HANDLE_VALUE) return false;

    // Store the partition byte offset — every subsequent rawRead adds this.
    m_base = partitionOffset;

    // Read container superblock at block 0 of the APFS container
    std::vector<uint8_t> b(4096);
    if (!rawRead(0, b.data(), 4096)) return false;
    auto* nx = reinterpret_cast<nx_superblock_t*>(b.data());
    if (nx->nx_magic != NX_MAGIC) return false;

    m_bsz    = nx->nx_block_size;
    m_blkCnt = nx->nx_block_count;
    m_xid    = nx->nx_o.o_xid;
    m_nxSbP  = 0;

    // Walk checkpoint descriptor area for the latest superblock
    std::vector<uint8_t> best = b;
    for (uint32_t i = 0; i < nx->nx_xp_desc_blocks; i++) {
        std::vector<uint8_t> blk(m_bsz);
        if (!readBlk(nx->nx_xp_desc_base + i, blk.data())) continue;
        auto* c = reinterpret_cast<nx_superblock_t*>(blk.data());
        if (c->nx_magic != NX_MAGIC) continue;
        if (c->nx_o.o_xid >= m_xid) {
            m_xid   = c->nx_o.o_xid;
            best    = blk;
            m_nxSbP = nx->nx_xp_desc_base + i;
        }
    }
    memcpy(&m_nx, best.data(), sizeof(m_nx));
    m_nxOmapR = m_nx.nx_omap_oid;

    // Enumerate volumes
    m_volOids.clear(); m_volNames.clear();
    for (uint32_t i = 0; i < NX_MAX_FILE_SYSTEMS; i++) {
        if (!m_nx.nx_fs_oid[i]) break;
        m_volOids.push_back(m_nx.nx_fs_oid[i]);
        std::string nm = "Volume " + std::to_string(i);
        uint64_t vp = 0;
        if (resolveOid(m_nxOmapR, m_nx.nx_fs_oid[i], m_xid, vp)) {
            std::vector<uint8_t> vsb(m_bsz);
            if (readBlk(vp, vsb.data())) {
                auto* a = reinterpret_cast<apfs_superblock_t*>(vsb.data());
                if (a->apfs_magic == APFS_MAGIC && a->apfs_volname[0])
                    nm = std::string(reinterpret_cast<char*>(a->apfs_volname));
            }
        }
        m_volNames.push_back(nm);
    }
    return !m_volOids.empty();
}

std::string ApfsVol::volName(int i) const {
    return (i >= 0 && i < (int)m_volNames.size()) ? m_volNames[i] : "";
}
void ApfsVol::close() {
    if (m_disk != INVALID_HANDLE_VALUE) {
        if (m_tx) m_tx->commit();
        CloseHandle(m_disk); m_disk = INVALID_HANDLE_VALUE;
    }
    m_mounted = false;
}

bool ApfsVol::mount(int i) {
    if (i < 0 || i >= (int)m_volOids.size()) return false;
    m_vi = i;
    if (!resolveOid(m_nxOmapR, m_volOids[i], m_xid, m_volSbP)) return false;
    std::vector<uint8_t> vsb(m_bsz);
    if (!readBlk(m_volSbP, vsb.data())) return false;
    auto* a = reinterpret_cast<apfs_superblock_t*>(vsb.data());
    if (a->apfs_magic != APFS_MAGIC) return false;
    memcpy(&m_vol, a, sizeof(m_vol));
    m_volName = std::string(reinterpret_cast<char*>(m_vol.apfs_volname));
    if (!resolveOid(m_nxOmapR,  a->apfs_omap_oid,      m_xid, m_volOmapR)) return false;
    if (!resolveOid(m_volOmapR, a->apfs_root_tree_oid,  m_xid, m_fsRoot))   return false;
    m_alloc = std::make_shared<ApfsAlloc>();
    if (!m_alloc->load(m_disk, m_nx.nx_spaceman_oid, m_bsz, m_base)) return false;
    m_tx = std::make_shared<ApfsTx>();
    if (!m_tx->init(m_disk, m_bsz, m_base,
                    m_nxSbP, m_nx, m_volSbP, m_vol,
                    m_nxOmapR, m_volOmapR, m_fsRoot,
                    m_alloc, i)) return false;
    m_mounted = true; return true;
}

uint64_t ApfsVol::resolvePath(const wchar_t* path) {
    uint64_t cur = APFS_ROOT_INO;
    if (!path || !path[0] || (path[0] == L'\\' && !path[1])) return cur;
    std::wstring ws(path[0] == L'\\' ? path + 1 : path);
    for (size_t s = 0; s < ws.size();) {
        size_t sl = ws.find(L'\\', s);
        std::wstring seg = ws.substr(s, sl == std::wstring::npos ? std::wstring::npos : sl - s);
        s = (sl == std::wstring::npos) ? ws.size() : sl + 1;
        if (seg.empty()) continue;
        int n = WideCharToMultiByte(CP_UTF8, 0, seg.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string nm(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, seg.c_str(), -1, nm.data(), n, nullptr, nullptr);
        nm.resize(strlen(nm.c_str()));
        bool found = false;
        listDir(cur, [&](const VDirEnt& e) -> bool {
            if (e.name == nm) { cur = e.ino; found = true; return false; }
            return true;
        });
        if (!found) return 0;
    }
    return cur;
}

VInode ApfsVol::getIno(uint64_t ino) {
    VInode r{}; r.ino = ino; if (!m_tx) return r;
    j_inode_val_t iv{}; if (!m_tx->readIno(ino, iv)) return r;
    r.mode = iv.mode; r.size = iv.uncompressed_size;
    r.create_time = iv.create_time; r.mod_time = iv.mod_time;
    r.nlink = (uint32_t)(iv.nlink > 0 ? iv.nlink : 1); r.valid = true;
    return r;
}
void ApfsVol::listDir(uint64_t dir, std::function<bool(const VDirEnt&)> cb) {
    if (!m_tx) return;
    uint64_t h = apfs_make_hdr(dir, APFS_TYPE_DIR_REC);
    uint8_t pfx[8]; memcpy(pfx, &h, 8);
    m_tx->fsTree().enumerate(pfx, 8,
        [&](const uint8_t* k, uint16_t kl, const uint8_t* v, uint16_t) -> bool {
        if (kl < 13) return true;
        auto* dk = reinterpret_cast<const j_drec_hashed_key_t*>(k);
        if (apfs_key_oid(dk->hdr) != dir) return false;
        uint32_t nl = drec_name_len(dk->name_len_and_hash);
        if (!nl) return true;
        uint64_t ci = 0; memcpy(&ci, v, 8);
        VDirEnt e; e.name = std::string(dk->name, nl - 1); e.ino = ci;
        return cb(e);
    });
}
int64_t ApfsVol::readFile(uint64_t ino, uint8_t* buf, uint64_t off, uint64_t len) {
    if (!m_tx) return -1;
    auto exts = m_tx->readExtents(ino);
    int64_t total = 0; uint8_t* dst = buf;
    for (auto& e : exts) {
        if (off >= e.logOff + e.len) continue;
        if (e.logOff >= off + len) break;
        uint64_t s   = (off > e.logOff) ? off : e.logOff;
        uint64_t end = (off + len < e.logOff + e.len) ? off + len : e.logOff + e.len;
        uint64_t rd  = end - s;
        if (!rawRead(e.physBlk * m_bsz + (s - e.logOff), dst, rd)) return -1;
        dst += rd; total += (int64_t)rd; off += rd;
    }
    return total;
}

static j_inode_val_t mkIno(uint64_t parent, uint64_t ino,
                              uint16_t mode, uint32_t uid, uint32_t gid) {
    j_inode_val_t iv{};
    iv.parent_id = parent; iv.private_id = ino;
    iv.create_time = apfs_now(); iv.mod_time = iv.create_time;
    iv.change_time = iv.create_time; iv.access_time = iv.create_time;
    iv.nlink = 1; iv.owner = uid; iv.group = gid; iv.mode = mode;
    return iv;
}
uint64_t ApfsVol::createFile(uint64_t parent, const char* name,
                              uint16_t mode, uint32_t uid, uint32_t gid) {
    if (!m_tx) return 0;
    uint64_t ino = m_tx->newIno();
    j_inode_val_t iv = mkIno(parent, ino, (uint16_t)(mode | APFS_S_IFREG), uid, gid);
    if (!m_tx->writeIno(ino, iv)) return 0;
    if (!m_tx->writeDirEnt(parent, name, ino, 4)) { m_tx->delIno(ino); return 0; }
    j_inode_val_t piv{};
    if (m_tx->readIno(parent, piv)) { piv.nchildren++; piv.mod_time = apfs_now(); m_tx->writeIno(parent, piv); }
    m_tx->commit(); return ino;
}
uint64_t ApfsVol::createDir(uint64_t parent, const char* name,
                             uint16_t mode, uint32_t uid, uint32_t gid) {
    if (!m_tx) return 0;
    uint64_t ino = m_tx->newIno();
    j_inode_val_t iv = mkIno(parent, ino, (uint16_t)(mode | APFS_S_IFDIR), uid, gid);
    if (!m_tx->writeIno(ino, iv)) return 0;
    if (!m_tx->writeDirEnt(parent, name, ino, 0)) { m_tx->delIno(ino); return 0; }
    j_inode_val_t piv{};
    if (m_tx->readIno(parent, piv)) { piv.nchildren++; piv.mod_time = apfs_now(); m_tx->writeIno(parent, piv); }
    m_tx->commit(); return ino;
}
int64_t ApfsVol::writeFile(uint64_t ino, const uint8_t* buf,
                            uint64_t off, uint64_t len) {
    if (!m_tx || !len) return 0;
    j_inode_val_t iv{}; if (!m_tx->readIno(ino, iv)) return -1;
    auto exts = m_tx->readExtents(ino);
    uint64_t written = 0, cursor = off; const uint8_t* src = buf;
    while (cursor < off + len) {
        uint64_t blkOff = (cursor / m_bsz) * m_bsz;
        uint64_t inBlk  = cursor % m_bsz;
        uint64_t chunk  = (std::min)(off + len - cursor, m_bsz - inBlk);
        ApfsTx::Ext* found = nullptr;
        for (auto& e : exts)
            if (blkOff >= e.logOff && blkOff < e.logOff + e.len) { found = &e; break; }
        uint64_t pb;
        if (found) pb = found->physBlk + (blkOff - found->logOff) / m_bsz;
        else {
            pb = m_tx->allocBlks(1); if (!pb) return written ? (int64_t)written : -1;
            std::vector<uint8_t> z(m_bsz, 0); m_tx->writeBlkData(pb, z.data(), m_bsz);
            m_tx->writeExtent(ino, blkOff, pb, m_bsz);
        }
        if (chunk < m_bsz || inBlk) {
            std::vector<uint8_t> tmp(m_bsz, 0);
            m_tx->readBlkData(pb, tmp.data(), m_bsz);
            memcpy(tmp.data() + inBlk, src, (size_t)chunk);
            m_tx->writeBlkData(pb, tmp.data(), m_bsz);
        } else m_tx->writeBlkData(pb, src, m_bsz);
        src += chunk; written += chunk; cursor += chunk;
    }
    if (off + len > iv.uncompressed_size) iv.uncompressed_size = off + len;
    iv.mod_time = apfs_now(); iv.change_time = iv.mod_time;
    m_tx->writeIno(ino, iv); m_tx->commit();
    return (int64_t)written;
}
bool ApfsVol::truncate(uint64_t ino, uint64_t newSz) {
    if (!m_tx) return false;
    j_inode_val_t iv{}; if (!m_tx->readIno(ino, iv)) return false;
    if (newSz == iv.uncompressed_size) return true;
    if (newSz < iv.uncompressed_size) {
        auto exts = m_tx->readExtents(ino);
        for (auto& e : exts) {
            if (e.logOff >= newSz) {
                m_tx->fsTree().remove(ApfsTx::extKey(ino, e.logOff));
                m_tx->freeBlks(e.physBlk, (uint32_t)((e.len + m_bsz - 1) / m_bsz));
            } else if (e.logOff + e.len > newSz) {
                uint64_t keep    = newSz - e.logOff;
                uint64_t freeOff = (keep + m_bsz - 1) / m_bsz;
                uint64_t freeCnt = (e.len + m_bsz - 1) / m_bsz - freeOff;
                if (freeCnt) m_tx->freeBlks(e.physBlk + freeOff, (uint32_t)freeCnt);
                m_tx->writeExtent(ino, e.logOff, e.physBlk, keep);
            }
        }
    }
    iv.uncompressed_size = newSz; iv.mod_time = apfs_now();
    m_tx->writeIno(ino, iv); m_tx->commit(); return true;
}
bool ApfsVol::setTimes(uint64_t ino, uint64_t mt, uint32_t) {
    if (!m_tx) return false;
    j_inode_val_t iv{}; if (!m_tx->readIno(ino, iv)) return false;
    iv.mod_time = mt; iv.change_time = apfs_now();
    m_tx->writeIno(ino, iv); m_tx->commit(); return true;
}
bool ApfsVol::unlink(uint64_t ino, uint64_t parent, const char* name, bool) {
    if (!m_tx) return false;
    m_tx->delExtents(ino); m_tx->delIno(ino); m_tx->delDirEnt(parent, name);
    j_inode_val_t piv{};
    if (m_tx->readIno(parent, piv)) {
        if (piv.nchildren > 0) piv.nchildren--;
        piv.mod_time = apfs_now(); m_tx->writeIno(parent, piv);
    }
    m_tx->commit(); return true;
}
bool ApfsVol::rename(uint64_t ino, uint64_t op, const char* on,
                      uint64_t np, const char* nn) {
    if (!m_tx) return false;
    j_inode_val_t iv{}; if (!m_tx->readIno(ino, iv)) return false;
    bool isDir = (iv.mode & APFS_S_IFMT) == APFS_S_IFDIR;
    m_tx->delDirEnt(op, on); m_tx->writeDirEnt(np, nn, ino, isDir ? 0 : 4);
    if (np != op) {
        iv.parent_id = np; iv.mod_time = apfs_now(); m_tx->writeIno(ino, iv);
        j_inode_val_t a{}, b{};
        if (m_tx->readIno(op, a)) { if (a.nchildren > 0) a.nchildren--; a.mod_time = apfs_now(); m_tx->writeIno(op, a); }
        if (m_tx->readIno(np, b)) { b.nchildren++; b.mod_time = apfs_now(); m_tx->writeIno(np, b); }
    }
    m_tx->commit(); return true;
}
