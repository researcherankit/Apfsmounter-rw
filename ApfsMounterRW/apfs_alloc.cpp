#include "apfs_alloc.h"
#include <algorithm>
#include <cstring>

bool ApfsAlloc::readBlk(uint64_t paddr, void* buf) {
    uint64_t physOff = m_base + paddr * m_bsz;
    OVERLAPPED ov{};
    ov.Offset     = (DWORD)(physOff & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(physOff >> 32);
    DWORD rd = 0;
    return ReadFile(m_disk, buf, m_bsz, &rd, &ov) && rd == m_bsz;
}

bool ApfsAlloc::load(HANDLE hDisk, uint64_t smPaddr, uint32_t blockSize, uint64_t base) {
    m_disk = hDisk; m_bsz = blockSize; m_base = base;
    std::vector<uint8_t> smBuf(blockSize);
    if (!readBlk(smPaddr, smBuf.data())) return false;
    auto* sm  = reinterpret_cast<spaceman_phys_t*>(smBuf.data());
    auto& dev = sm->sm_dev[SD_MAIN];
    m_total = dev.sm_block_count;
    m_free  = dev.sm_free_count;
    m_bpc   = sm->sm_blocks_per_chunk;

    m_bits.assign((m_total + 7) / 8, 0xFFu);

    uint32_t cibCount = dev.sm_cib_count;
    uint32_t addrOff  = dev.sm_addr_offset;
    const uint64_t* cibAddrs = reinterpret_cast<const uint64_t*>(smBuf.data() + addrOff);

    std::vector<uint8_t> cibBuf(blockSize), bmpBuf(blockSize);
    for (uint32_t ci = 0; ci < cibCount; ci++) {
        uint64_t cibPaddr = cibAddrs[ci];
        if (!cibPaddr) continue;
        if (!readBlk(cibPaddr, cibBuf.data())) continue;
        auto* cib = reinterpret_cast<chunk_info_block_t*>(cibBuf.data());
        for (uint32_t ch = 0; ch < cib->cib_chunk_info_count; ch++) {
            const chunk_info_t& ci2 = cib->cib_chunk_info[ch];
            uint64_t first = (uint64_t)(ci * sm->sm_chunks_per_cib + ch) * m_bpc;
            uint64_t cnt   = (first + m_bpc <= m_total) ? m_bpc : (m_total - first);
            if (first >= m_total) break;
            m_regions.push_back({first, cnt, ci2.ci_bitmap_addr});
            if (!ci2.ci_bitmap_addr) continue;
            if (!readBlk(ci2.ci_bitmap_addr, bmpBuf.data())) continue;
            for (uint64_t b = 0; b < cnt; b++)
                if (!((bmpBuf[b/8] >> (b%8)) & 1)) clrBit(first + b);
        }
    }
    return true;
}

uint64_t ApfsAlloc::alloc(uint32_t n) {
    if (m_free < n) return 0;
    uint64_t run = 0, runLen = 0;
    for (uint64_t i = 0; i < m_total; i++) {
        if (!getBit(i)) {
            if (!runLen) run = i;
            if (++runLen >= n) {
                for (uint64_t j = run; j < run + n; j++) { setBit(j); markDirty(j); }
                m_free -= n; return run;
            }
        } else runLen = 0;
    }
    return 0;
}
void ApfsAlloc::free(uint64_t paddr, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint64_t idx = paddr + i;
        if (idx < m_total && getBit(idx)) { clrBit(idx); markDirty(idx); m_free++; }
    }
}
void ApfsAlloc::markUsed(uint64_t paddr, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint64_t idx = paddr + i;
        if (idx < m_total && !getBit(idx)) { setBit(idx); markDirty(idx); if (m_free) m_free--; }
    }
}
void ApfsAlloc::markDirty(uint64_t idx) {
    for (auto& r : m_regions)
        if (idx >= r.first && idx < r.first + r.count && r.bitmapPaddr)
            { m_dirty.insert(r.bitmapPaddr); return; }
}
std::vector<ApfsAlloc::DirtyBitmap> ApfsAlloc::takeDirty() {
    std::vector<DirtyBitmap> out;
    for (uint64_t bp : m_dirty) {
        for (auto& r : m_regions) {
            if (r.bitmapPaddr != bp) continue;
            DirtyBitmap db; db.paddr = bp; db.data.assign(m_bsz, 0u);
            for (uint64_t b = 0; b < r.count; b++)
                if (getBit(r.first + b)) db.data[b/8] |= (uint8_t)(1u << (b%8));
            out.push_back(std::move(db)); break;
        }
    }
    m_dirty.clear(); return out;
}
