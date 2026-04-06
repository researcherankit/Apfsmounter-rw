#pragma once
#include <windows.h>
#include <vector>
#include <memory>
#include <mutex>
#include <cstdint>
#include "apfs_types.h"
#include "apfs_util.h"
#include "apfs_alloc.h"
#include "apfs_btree.h"

class ApfsTx {
public:
    // base = partition start in bytes
    bool init(HANDLE disk, uint32_t bsz, uint64_t base,
              uint64_t nxSbPaddr, nx_superblock_t nxSb,
              uint64_t volSbPaddr, apfs_superblock_t volSb,
              uint64_t nxOmapRoot, uint64_t volOmapRoot, uint64_t fsRoot,
              std::shared_ptr<ApfsAlloc> alloc, int volIdx);

    uint64_t newIno();
    bool readIno (uint64_t ino, j_inode_val_t& out);
    bool writeIno(uint64_t ino, const j_inode_val_t& iv);
    bool delIno  (uint64_t ino);

    bool writeDirEnt(uint64_t parent, const char* name, uint64_t child, uint16_t type);
    bool delDirEnt  (uint64_t parent, const char* name);

    bool writeExtent(uint64_t ino, uint64_t logOff, uint64_t physBlk, uint64_t len);
    bool delExtents (uint64_t ino);

    struct Ext { uint64_t logOff, len, physBlk; };
    std::vector<Ext> readExtents(uint64_t ino);

    uint64_t allocBlks(uint32_t n);
    void     freeBlks (uint64_t p, uint32_t n);
    bool     writeBlkData(uint64_t physBlk, const uint8_t* data, uint64_t len);
    bool     readBlkData (uint64_t physBlk, uint8_t* data, uint64_t len);

    bool commit();
    void abort();

    ApfsBTree& fsTree() { return m_fs; }
    std::shared_ptr<ApfsAlloc> alloc() { return m_alloc; }

    static std::vector<uint8_t> inoKey (uint64_t ino);
    static std::vector<uint8_t> inoVal (const j_inode_val_t& iv);
    static std::vector<uint8_t> dirKey (uint64_t parent, const char* name);
    static std::vector<uint8_t> dirVal (uint64_t child, uint64_t ts, uint16_t flags);
    static std::vector<uint8_t> extKey (uint64_t ino, uint64_t logOff);
    static std::vector<uint8_t> extVal (uint64_t physBlk, uint64_t len);

private:
    bool writeRaw(uint64_t paddr, const void* buf);
    bool readRaw (uint64_t paddr, void* buf);

    std::mutex m_mu;
    HANDLE   m_disk   = INVALID_HANDLE_VALUE;
    uint64_t m_base   = 0;   // partition start in bytes
    uint32_t m_bsz    = 4096;
    int      m_volidx = 0;

    nx_superblock_t   m_nx{};
    apfs_superblock_t m_vol{};
    uint64_t m_nxSbPaddr=0, m_volSbPaddr=0;
    uint64_t m_nxOmapRoot=0, m_volOmapRoot=0, m_fsRoot=0;

    ApfsBTree m_nxOmap, m_volOmap, m_fs;
    std::shared_ptr<ApfsAlloc> m_alloc;
};
