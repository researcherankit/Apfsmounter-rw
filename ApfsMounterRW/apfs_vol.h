#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include "apfs_types.h"
#include "apfs_alloc.h"
#include "apfs_tx.h"

struct VInode {
    uint64_t ino=0, size=0, create_time=0, mod_time=0;
    uint16_t mode=0; uint32_t nlink=1;
    bool valid=false;
};
struct VDirEnt { std::string name; uint64_t ino=0; };

class ApfsVol {
public:
    ~ApfsVol() { close(); }

    // partitionOffset = byte offset on the physical disk where APFS starts.
    // Pass 0 for bare APFS disks, or the partition start offset from DeviceScan.
    bool open(const std::wstring& path, uint64_t partitionOffset = 0);
    void close();

    int         volCount()       const { return (int)m_volOids.size(); }
    std::string volName(int i)   const;
    bool        mount(int i);
    bool        mounted()        const { return m_mounted; }

    uint64_t totalBytes() const { return (uint64_t)m_bsz * m_blkCnt; }
    uint32_t blockSize()  const { return m_bsz; }
    std::string name()    const { return m_volName; }
    std::shared_ptr<ApfsAlloc> alloc() const { return m_alloc; }

    // Read
    VInode   getIno(uint64_t ino);
    void     listDir(uint64_t dir, std::function<bool(const VDirEnt&)> cb);
    int64_t  readFile(uint64_t ino, uint8_t* buf, uint64_t off, uint64_t len);
    uint64_t resolvePath(const wchar_t* p);

    // Write
    uint64_t createFile(uint64_t parent, const char* name,
                        uint16_t mode, uint32_t uid, uint32_t gid);
    uint64_t createDir (uint64_t parent, const char* name,
                        uint16_t mode, uint32_t uid, uint32_t gid);
    int64_t  writeFile (uint64_t ino, const uint8_t* buf, uint64_t off, uint64_t len);
    bool     truncate  (uint64_t ino, uint64_t newSz);
    bool     setTimes  (uint64_t ino, uint64_t modTime, uint32_t attrs);
    bool     unlink    (uint64_t ino, uint64_t parent, const char* name, bool isDir);
    bool     rename    (uint64_t ino,
                        uint64_t oldP, const char* oldN,
                        uint64_t newP, const char* newN);
    bool     commit()  { return m_tx ? m_tx->commit() : false; }

private:
    // All block addresses are relative to the APFS container start.
    // m_base is added when doing physical I/O.
    bool rawRead(uint64_t byteOff, void* buf, uint64_t len);
    bool readBlk(uint64_t paddr, void* buf);
    bool resolveOid(uint64_t omapRoot, uint64_t oid, uint64_t xid, uint64_t& paddr);

    HANDLE   m_disk   = INVALID_HANDLE_VALUE;
    uint64_t m_base   = 0;     // partition start in bytes (added to every I/O)
    uint32_t m_bsz    = 4096;
    uint64_t m_blkCnt = 0;
    uint64_t m_xid    = 0;
    uint64_t m_nxSbP  = 0;
    uint64_t m_nxOmapR= 0;
    nx_superblock_t m_nx{};
    std::vector<uint64_t>    m_volOids;
    std::vector<std::string> m_volNames;
    bool m_mounted = false;

    int      m_vi       = 0;
    uint64_t m_volSbP   = 0;
    uint64_t m_volOmapR = 0;
    uint64_t m_fsRoot   = 0;
    std::string m_volName;
    apfs_superblock_t m_vol{};

    std::shared_ptr<ApfsAlloc> m_alloc;
    std::shared_ptr<ApfsTx>    m_tx;
};
