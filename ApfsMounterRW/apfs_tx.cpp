#include "apfs_tx.h"
#include <cstring>
#include <algorithm>

// All block-addressed I/O adds m_base to convert container-relative to physical
bool ApfsTx::writeRaw(uint64_t paddr, const void* buf) {
    uint64_t physOff = m_base + paddr * m_bsz;
    OVERLAPPED ov{};
    ov.Offset=(DWORD)(physOff&0xFFFFFFFFu); ov.OffsetHigh=(DWORD)(physOff>>32);
    DWORD wr=0; return WriteFile(m_disk,buf,m_bsz,&wr,&ov)&&wr==m_bsz;
}
bool ApfsTx::readRaw(uint64_t paddr, void* buf) {
    uint64_t physOff = m_base + paddr * m_bsz;
    OVERLAPPED ov{};
    ov.Offset=(DWORD)(physOff&0xFFFFFFFFu); ov.OffsetHigh=(DWORD)(physOff>>32);
    DWORD rd=0; return ReadFile(m_disk,buf,m_bsz,&rd,&ov)&&rd==m_bsz;
}

bool ApfsTx::init(HANDLE disk, uint32_t bsz, uint64_t base,
                   uint64_t nxSbPaddr, nx_superblock_t nxSb,
                   uint64_t volSbPaddr, apfs_superblock_t volSb,
                   uint64_t nxOmapRoot, uint64_t volOmapRoot, uint64_t fsRoot,
                   std::shared_ptr<ApfsAlloc> alloc, int volIdx) {
    m_disk=disk; m_bsz=bsz; m_base=base; m_volidx=volIdx;
    m_nx=nxSb; m_vol=volSb;
    m_nxSbPaddr=nxSbPaddr; m_volSbPaddr=volSbPaddr;
    m_nxOmapRoot=nxOmapRoot; m_volOmapRoot=volOmapRoot; m_fsRoot=fsRoot;
    m_alloc=alloc;
    uint64_t xid = nxSb.nx_o.o_xid + 1;
    // Pass base to BTree so its internal I/O is also partition-offset-aware
    m_nxOmap.init(disk,alloc.get(),bsz,nxOmapRoot,  nxSb.nx_omap_oid,    xid,cmpOmap,true,  base);
    m_volOmap.init(disk,alloc.get(),bsz,volOmapRoot, volSb.apfs_omap_oid, xid,cmpOmap,true,  base);
    m_fs.init    (disk,alloc.get(),bsz,fsRoot,       volSb.apfs_root_tree_oid,xid,cmpFs,false,base);
    return true;
}

// Key/value builders (unchanged from before)
std::vector<uint8_t> ApfsTx::inoKey(uint64_t ino) {
    uint64_t h=apfs_make_hdr(ino,APFS_TYPE_INODE);
    std::vector<uint8_t> k(8); memcpy(k.data(),&h,8); return k;
}
std::vector<uint8_t> ApfsTx::inoVal(const j_inode_val_t& iv) {
    std::vector<uint8_t> v(sizeof(iv)); memcpy(v.data(),&iv,sizeof(iv)); return v;
}
std::vector<uint8_t> ApfsTx::dirKey(uint64_t parent, const char* name) {
    size_t nl=strlen(name)+1;
    uint32_t hash=apfs_hash_name(name,nl-1);
    uint32_t nlh=make_drec_nlh((uint32_t)nl,hash);
    std::vector<uint8_t> k(8+4+nl);
    uint64_t h=apfs_make_hdr(parent,APFS_TYPE_DIR_REC);
    memcpy(k.data(),&h,8); memcpy(k.data()+8,&nlh,4); memcpy(k.data()+12,name,nl);
    return k;
}
std::vector<uint8_t> ApfsTx::dirVal(uint64_t child, uint64_t ts, uint16_t flags) {
    std::vector<uint8_t> v(18,0);
    memcpy(v.data(),&child,8); memcpy(v.data()+8,&ts,8); memcpy(v.data()+16,&flags,2);
    return v;
}
std::vector<uint8_t> ApfsTx::extKey(uint64_t ino, uint64_t logOff) {
    j_file_extent_key_t ek{};
    ek.hdr=apfs_make_hdr(ino,APFS_TYPE_FILE_EXTENT); ek.logical_addr=logOff;
    std::vector<uint8_t> k(sizeof(ek)); memcpy(k.data(),&ek,sizeof(ek)); return k;
}
std::vector<uint8_t> ApfsTx::extVal(uint64_t physBlk, uint64_t len) {
    j_file_extent_val_t ev{};
    ev.len_and_flags=len&0x00FFFFFFFFFFFFFFull; ev.phys_block_num=physBlk;
    std::vector<uint8_t> v(sizeof(ev)); memcpy(v.data(),&ev,sizeof(ev)); return v;
}

uint64_t ApfsTx::newIno() { std::lock_guard<std::mutex> lg(m_mu); return m_vol.apfs_next_obj_id++; }
bool ApfsTx::readIno(uint64_t ino, j_inode_val_t& out) {
    auto k=inoKey(ino); std::vector<uint8_t> v;
    if (!m_fs.lookup(k.data(),(uint16_t)k.size(),v)||v.size()<sizeof(out)) return false;
    memcpy(&out,v.data(),sizeof(out)); return true;
}
bool ApfsTx::writeIno(uint64_t ino,const j_inode_val_t& iv){
    std::lock_guard<std::mutex> lg(m_mu); return m_fs.insert(inoKey(ino),inoVal(iv));
}
bool ApfsTx::delIno(uint64_t ino){
    std::lock_guard<std::mutex> lg(m_mu); return m_fs.remove(inoKey(ino));
}
bool ApfsTx::writeDirEnt(uint64_t parent,const char* name,uint64_t child,uint16_t type){
    std::lock_guard<std::mutex> lg(m_mu);
    return m_fs.insert(dirKey(parent,name),dirVal(child,apfs_now(),type));
}
bool ApfsTx::delDirEnt(uint64_t parent,const char* name){
    std::lock_guard<std::mutex> lg(m_mu); return m_fs.remove(dirKey(parent,name));
}
bool ApfsTx::writeExtent(uint64_t ino,uint64_t logOff,uint64_t physBlk,uint64_t len){
    std::lock_guard<std::mutex> lg(m_mu);
    return m_fs.insert(extKey(ino,logOff),extVal(physBlk,len));
}
bool ApfsTx::delExtents(uint64_t ino){
    std::lock_guard<std::mutex> lg(m_mu);
    uint64_t h=apfs_make_hdr(ino,APFS_TYPE_FILE_EXTENT); uint8_t pfx[8]; memcpy(pfx,&h,8);
    std::vector<std::vector<uint8_t>> keys;
    m_fs.enumerate(pfx,8,[&](const uint8_t* k,uint16_t kl,const uint8_t* v,uint16_t vl)->bool{
        if(kl<8) return true;
        uint64_t kh; memcpy(&kh,k,8);
        if(apfs_key_oid(kh)!=ino||apfs_key_type(kh)!=APFS_TYPE_FILE_EXTENT) return false;
        keys.push_back(std::vector<uint8_t>(k,k+kl));
        if(vl>=(uint16_t)sizeof(j_file_extent_val_t)){
            j_file_extent_val_t ev{}; memcpy(&ev,v,sizeof(ev));
            uint64_t len2=ev.len_and_flags&0x00FFFFFFFFFFFFFFull;
            m_alloc->free(ev.phys_block_num,(uint32_t)((len2+m_bsz-1)/m_bsz));
        }
        return true;
    });
    for(auto& k2:keys) m_fs.remove(k2); return true;
}
std::vector<ApfsTx::Ext> ApfsTx::readExtents(uint64_t ino){
    std::vector<Ext> out;
    uint64_t h=apfs_make_hdr(ino,APFS_TYPE_FILE_EXTENT); uint8_t pfx[8]; memcpy(pfx,&h,8);
    m_fs.enumerate(pfx,8,[&](const uint8_t* k,uint16_t kl,const uint8_t* v,uint16_t vl)->bool{
        if(kl<(uint16_t)sizeof(j_file_extent_key_t)||vl<(uint16_t)sizeof(j_file_extent_val_t)) return true;
        j_file_extent_key_t ek{}; j_file_extent_val_t ev{};
        memcpy(&ek,k,sizeof(ek)); memcpy(&ev,v,sizeof(ev));
        if(apfs_key_oid(ek.hdr)!=ino) return false;
        out.push_back({ek.logical_addr,ev.len_and_flags&0x00FFFFFFFFFFFFFFull,ev.phys_block_num});
        return true;
    });
    std::sort(out.begin(),out.end(),[](const Ext& a,const Ext& b){return a.logOff<b.logOff;});
    return out;
}
uint64_t ApfsTx::allocBlks(uint32_t n){ return m_alloc->alloc(n); }
void     ApfsTx::freeBlks(uint64_t p,uint32_t n){ m_alloc->free(p,n); }
bool ApfsTx::writeBlkData(uint64_t pb,const uint8_t* data,uint64_t len){
    std::vector<uint8_t> buf(m_bsz,0);
    for(uint64_t i=0,r=len;r>0;i++,r-=(std::min)(r,(uint64_t)m_bsz)){
        uint64_t c=(std::min)(r,(uint64_t)m_bsz);
        memset(buf.data(),0,m_bsz); memcpy(buf.data(),data+i*m_bsz,(size_t)c);
        if(!writeRaw(pb+i,buf.data())) return false;
    }
    return true;
}
bool ApfsTx::readBlkData(uint64_t pb,uint8_t* data,uint64_t len){
    std::vector<uint8_t> buf(m_bsz);
    for(uint64_t i=0,r=len;r>0;i++,r-=(std::min)(r,(uint64_t)m_bsz)){
        uint64_t c=(std::min)(r,(uint64_t)m_bsz);
        if(!readRaw(pb+i,buf.data())) return false;
        memcpy(data+i*m_bsz,buf.data(),(size_t)c);
    }
    return true;
}

bool ApfsTx::commit(){
    std::lock_guard<std::mutex> lg(m_mu);
    uint64_t newXid=m_nx.nx_o.o_xid+1;
    for(auto& db:m_alloc->takeDirty()){
        uint64_t physOff=m_base+db.paddr*m_bsz;
        OVERLAPPED ov{}; ov.Offset=(DWORD)(physOff&0xFFFFFFFFu); ov.OffsetHigh=(DWORD)(physOff>>32);
        DWORD wr=0; WriteFile(m_disk,db.data.data(),m_bsz,&wr,&ov);
    }
    uint64_t newFs=m_fs.flush(newXid), newVMap=m_volOmap.flush(newXid), newNMap=m_nxOmap.flush(newXid);
    m_vol.apfs_o.o_xid=newXid; m_vol.apfs_root_tree_oid=newFs;
    m_vol.apfs_omap_oid=newVMap; m_vol.apfs_last_mod_time=apfs_now();
    uint64_t newVolP=m_alloc->alloc(1); if(!newVolP) return false;
    std::vector<uint8_t> vb(m_bsz,0); memcpy(vb.data(),&m_vol,sizeof(m_vol));
    apfs_set_checksum(vb.data(),m_bsz); if(!writeRaw(newVolP,vb.data())) return false;
    {
        omap_key_t ok{}; ok.ok_oid=m_nx.nx_fs_oid[m_volidx]; ok.ok_xid=newXid;
        omap_val_t ov2{}; ov2.ov_paddr=newVolP; ov2.ov_size=m_bsz;
        std::vector<uint8_t> k(sizeof(ok)),v(sizeof(ov2));
        memcpy(k.data(),&ok,sizeof(ok)); memcpy(v.data(),&ov2,sizeof(ov2));
        m_nxOmap.insert(k,v); newNMap=m_nxOmap.flush(newXid);
    }
    uint32_t slot=(m_nx.nx_xp_desc_index+m_nx.nx_xp_desc_len)%m_nx.nx_xp_desc_blocks;
    m_nx.nx_o.o_xid=newXid; m_nx.nx_next_xid=newXid+1;
    m_nx.nx_omap_oid=newNMap; m_nx.nx_xp_desc_index=slot;
    std::vector<uint8_t> nb(m_bsz,0); memcpy(nb.data(),&m_nx,sizeof(m_nx));
    apfs_set_checksum(nb.data(),m_bsz);
    if(!writeRaw(m_nx.nx_xp_desc_base+slot,nb.data())) return false;
    FlushFileBuffers(m_disk); return true;
}
void ApfsTx::abort(){}
