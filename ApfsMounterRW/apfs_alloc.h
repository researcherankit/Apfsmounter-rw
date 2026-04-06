#pragma once
#include <windows.h>
#include <vector>
#include <unordered_set>
#include <cstdint>
#include "apfs_types.h"

class ApfsAlloc {
public:
    // base = partition start in bytes (added to every block address)
    bool load(HANDLE hDisk, uint64_t smPaddr, uint32_t blockSize, uint64_t base = 0);

    uint64_t alloc(uint32_t n = 1);
    void     free (uint64_t paddr, uint32_t n = 1);
    void     markUsed(uint64_t paddr, uint32_t n = 1);

    uint64_t freeBlocks()  const { return m_free; }
    uint64_t totalBlocks() const { return m_total; }

    struct DirtyBitmap { uint64_t paddr; std::vector<uint8_t> data; };
    std::vector<DirtyBitmap> takeDirty();

private:
    bool readBlk(uint64_t paddr, void* buf);

    HANDLE   m_disk  = INVALID_HANDLE_VALUE;
    uint64_t m_base  = 0;
    uint32_t m_bsz   = 4096;
    uint64_t m_total = 0;
    uint64_t m_free  = 0;
    uint32_t m_bpc   = 4096;
    std::vector<uint8_t> m_bits;

    struct Region { uint64_t first, count, bitmapPaddr; };
    std::vector<Region>           m_regions;
    std::unordered_set<uint64_t>  m_dirty;

    bool getBit(uint64_t i) const { return (m_bits[i/8] >> (i%8)) & 1; }
    void setBit(uint64_t i)       { m_bits[i/8] |=  (uint8_t)(1u << (i%8)); }
    void clrBit(uint64_t i)       { m_bits[i/8] &= (uint8_t)~(1u << (i%8)); }
    void markDirty(uint64_t idx);
};
