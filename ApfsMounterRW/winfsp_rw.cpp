// winfsp_rw.cpp — WinFsp read/write file system callbacks
// Uses plain static functions (not nested class methods) — fixes all C2589/C2059 errors.
// Uses correct WinFsp interface member names: SetBasicInfo, SetFileSize.
#include "winfsp_rw.h"
#include "apfs_util.h"
#include <winfsp/winfsp.h>
#include <cstring>
#include <cwchar>
#pragma comment(lib,"winfsp-x64.lib")

// ── Per-handle context ────────────────────────────────────────────────────────
struct FCtx { uint64_t ino, parent; bool isDir; std::wstring name; };

struct WinFspRW::Impl {
    std::shared_ptr<ApfsVol> vol;
    FSP_FILE_SYSTEM*         fs    = nullptr;
    std::wstring             label;
};

// ── Helpers ───────────────────────────────────────────────────────────────────
static std::string w2u(const wchar_t* w) {
    if (!w||!*w) return {};
    int n=WideCharToMultiByte(CP_UTF8,0,w,-1,nullptr,0,nullptr,nullptr);
    std::string s(n,'\0'); WideCharToMultiByte(CP_UTF8,0,w,-1,s.data(),n,nullptr,nullptr);
    s.resize(strlen(s.c_str())); return s;
}
static std::wstring u2w(const std::string& s) {
    int n=MultiByteToWideChar(CP_UTF8,0,s.c_str(),-1,nullptr,0);
    std::wstring w(n,L'\0'); MultiByteToWideChar(CP_UTF8,0,s.c_str(),-1,w.data(),n);
    w.resize(wcslen(w.c_str())); return w;
}
static void splitP(const wchar_t* f, std::wstring& par, std::wstring& nm) {
    std::wstring fp(f?f:L""); size_t s=fp.rfind(L'\\');
    if (s==std::wstring::npos){par=L"\\";nm=fp;}
    else{par=fp.substr(0,s);nm=fp.substr(s+1);}
    if (par.empty()) par=L"\\";
}
static void fill(const VInode& in, FSP_FSCTL_FILE_INFO* fi) {
    memset(fi,0,sizeof(*fi));
    fi->FileAttributes=(in.mode&APFS_S_IFMT)==APFS_S_IFDIR?FILE_ATTRIBUTE_DIRECTORY:FILE_ATTRIBUTE_NORMAL;
    fi->FileSize=in.size; fi->AllocationSize=(in.size+4095ULL)&~4095ULL;
    fi->CreationTime=apfs_to_filetime(in.create_time);
    fi->LastWriteTime=apfs_to_filetime(in.mod_time);
    fi->LastAccessTime=fi->ChangeTime=fi->LastWriteTime;
    fi->HardLinks=in.nlink; fi->IndexNumber=in.ino;
}
static WinFspRW::Impl* G(FSP_FILE_SYSTEM* F){ return static_cast<WinFspRW::Impl*>(F->UserContext); }

// ── Callbacks — plain static functions ───────────────────────────────────────
static NTSTATUS cb_GetVolumeInfo(FSP_FILE_SYSTEM* F, FSP_FSCTL_VOLUME_INFO* I) {
    auto* g=G(F); memset(I,0,sizeof(*I));
    I->TotalSize=g->vol->totalBytes();
    auto al=g->vol->alloc(); I->FreeSize=al?al->freeBlocks()*g->vol->blockSize():0;
    I->VolumeLabelLength=(UINT16)(g->label.size()*sizeof(wchar_t));
    wcsncpy_s(I->VolumeLabel,32,g->label.c_str(),_TRUNCATE);
    return STATUS_SUCCESS;
}
static NTSTATUS cb_GetSecByName(FSP_FILE_SYSTEM* F, PWSTR File,
    PUINT32 Attr, PSECURITY_DESCRIPTOR, SIZE_T* SzP) {
    auto* g=G(F); uint64_t ino=g->vol->resolvePath(File);
    if (!ino) return STATUS_OBJECT_NAME_NOT_FOUND;
    VInode in=g->vol->getIno(ino); if (!in.valid) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (Attr) *Attr=(in.mode&APFS_S_IFMT)==APFS_S_IFDIR?FILE_ATTRIBUTE_DIRECTORY:FILE_ATTRIBUTE_NORMAL;
    if (SzP) *SzP=0; return STATUS_SUCCESS;
}
static NTSTATUS cb_Create(FSP_FILE_SYSTEM* F, PWSTR File,
    UINT32 Opts, UINT32, UINT32, PSECURITY_DESCRIPTOR, UINT64,
    PVOID* Ctx, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); std::wstring par,nm; splitP(File,par,nm);
    uint64_t pino=g->vol->resolvePath(par.c_str());
    if (!pino) return STATUS_OBJECT_PATH_NOT_FOUND;
    std::string name=w2u(nm.c_str());
    bool isDir=(Opts&FILE_DIRECTORY_FILE)!=0;
    uint64_t ino=isDir?g->vol->createDir(pino,name.c_str(),0755,0,0)
                      :g->vol->createFile(pino,name.c_str(),0644,0,0);
    if (!ino) return STATUS_INSUFFICIENT_RESOURCES;
    auto* c=new FCtx; c->ino=ino; c->parent=pino; c->isDir=isDir; c->name=nm;
    *Ctx=c; fill(g->vol->getIno(ino),Fi); return STATUS_SUCCESS;
}
static NTSTATUS cb_Open(FSP_FILE_SYSTEM* F, PWSTR File,
    UINT32, UINT32, PVOID* Ctx, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); uint64_t ino=g->vol->resolvePath(File);
    if (!ino) return STATUS_OBJECT_NAME_NOT_FOUND;
    VInode in=g->vol->getIno(ino); if (!in.valid) return STATUS_OBJECT_NAME_NOT_FOUND;
    std::wstring par,nm; splitP(File,par,nm);
    uint64_t pino=g->vol->resolvePath(par.c_str());
    auto* c=new FCtx; c->ino=ino; c->parent=pino;
    c->isDir=(in.mode&APFS_S_IFMT)==APFS_S_IFDIR; c->name=nm;
    *Ctx=c; fill(in,Fi); return STATUS_SUCCESS;
}
static NTSTATUS cb_Overwrite(FSP_FILE_SYSTEM* F, PVOID Ctx,
    UINT32, BOOLEAN, UINT64, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    g->vol->truncate(c->ino,0); fill(g->vol->getIno(c->ino),Fi); return STATUS_SUCCESS;
}
static VOID cb_Close(FSP_FILE_SYSTEM*, PVOID Ctx){ delete static_cast<FCtx*>(Ctx); }
static NTSTATUS cb_GetFileInfo(FSP_FILE_SYSTEM* F, PVOID Ctx, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    VInode in=g->vol->getIno(c->ino); if (!in.valid) return STATUS_INVALID_HANDLE;
    fill(in,Fi); return STATUS_SUCCESS;
}
// SetBasicInfo = correct WinFsp member name
static NTSTATUS cb_SetBasicInfo(FSP_FILE_SYSTEM* F, PVOID Ctx,
    UINT32 Attrs, UINT64, UINT64, UINT64 LWT, UINT64, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    uint64_t mt=LWT?filetime_to_apfs(LWT):apfs_now();
    g->vol->setTimes(c->ino,mt,Attrs); fill(g->vol->getIno(c->ino),Fi);
    return STATUS_SUCCESS;
}
// SetFileSize = correct WinFsp member name  
static NTSTATUS cb_SetFileSize(FSP_FILE_SYSTEM* F, PVOID Ctx,
    UINT64 NewSz, BOOLEAN, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    g->vol->truncate(c->ino,NewSz); fill(g->vol->getIno(c->ino),Fi);
    return STATUS_SUCCESS;
}
static NTSTATUS cb_Read(FSP_FILE_SYSTEM* F, PVOID Ctx,
    PVOID Buf, UINT64 Off, ULONG Len, PULONG Done) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    if (c->isDir) return STATUS_INVALID_DEVICE_REQUEST;
    int64_t n=g->vol->readFile(c->ino,(uint8_t*)Buf,Off,Len);
    if (n<0) return STATUS_IO_DEVICE_ERROR;
    *Done=(ULONG)n; return STATUS_SUCCESS;
}
static NTSTATUS cb_Write(FSP_FILE_SYSTEM* F, PVOID Ctx,
    PVOID Buf, UINT64 Off, ULONG Len, BOOLEAN ToEof, BOOLEAN,
    PULONG Done, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    if (c->isDir) return STATUS_INVALID_DEVICE_REQUEST;
    if (ToEof){ VInode in=g->vol->getIno(c->ino); Off=in.valid?in.size:0; }
    int64_t n=g->vol->writeFile(c->ino,(const uint8_t*)Buf,Off,Len);
    if (n<0) return STATUS_IO_DEVICE_ERROR;
    *Done=(ULONG)n; fill(g->vol->getIno(c->ino),Fi); return STATUS_SUCCESS;
}
static NTSTATUS cb_Flush(FSP_FILE_SYSTEM* F, PVOID Ctx, FSP_FSCTL_FILE_INFO* Fi) {
    auto* g=G(F); g->vol->commit();
    if (Ctx&&Fi){auto* c=static_cast<FCtx*>(Ctx);VInode in=g->vol->getIno(c->ino);if(in.valid)fill(in,Fi);}
    return STATUS_SUCCESS;
}
static NTSTATUS cb_SetDelete(FSP_FILE_SYSTEM* F, PVOID Ctx, PWSTR, BOOLEAN Del) {
    if (!Del) return STATUS_SUCCESS;
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    std::string nm=w2u(c->name.c_str());
    return g->vol->unlink(c->ino,c->parent,nm.c_str(),c->isDir)?STATUS_SUCCESS:STATUS_ACCESS_DENIED;
}
static NTSTATUS cb_Rename(FSP_FILE_SYSTEM* F, PVOID Ctx,
    PWSTR, PWSTR NewFile, BOOLEAN) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    std::wstring np,nn; splitP(NewFile,np,nn);
    uint64_t npino=g->vol->resolvePath(np.c_str());
    if (!npino) return STATUS_OBJECT_PATH_NOT_FOUND;
    std::string on=w2u(c->name.c_str()), nname=w2u(nn.c_str());
    if (!g->vol->rename(c->ino,c->parent,on.c_str(),npino,nname.c_str()))
        return STATUS_ACCESS_DENIED;
    c->parent=npino; c->name=nn; return STATUS_SUCCESS;
}
static NTSTATUS cb_ReadDir(FSP_FILE_SYSTEM* F, PVOID Ctx,
    PWSTR, PWSTR Marker, PVOID Buf, ULONG Len, PULONG Done) {
    auto* g=G(F); auto* c=static_cast<FCtx*>(Ctx);
    if (!c->isDir) return STATUS_NOT_A_DIRECTORY;
    ULONG wr=0;
    union{ UINT8 B[FIELD_OFFSET(FSP_FSCTL_DIR_INFO,FileNameBuf)+MAX_PATH*2]; FSP_FSCTL_DIR_INFO D; } db;
    auto add=[&](const std::wstring& wn, uint64_t ino)->bool{
        VInode in=g->vol->getIno(ino); if (!in.valid) return true;
        FSP_FSCTL_FILE_INFO fi; fill(in,&fi); memset(&db.D,0,sizeof(db.D));
        db.D.Size=(UINT16)(FIELD_OFFSET(FSP_FSCTL_DIR_INFO,FileNameBuf)+wn.size()*sizeof(wchar_t));
        db.D.FileInfo=fi; wcsncpy_s(db.D.FileNameBuf,wn.size()+1,wn.c_str(),wn.size());
        return FspFileSystemAddDirInfo(&db.D,Buf,Len,&wr)!=FALSE;
    };
    if (!add(L".",c->ino)) goto done;
    if (!add(L"..",c->parent?c->parent:c->ino)) goto done;
    {
        bool past=(Marker==nullptr||!Marker[0]);
        g->vol->listDir(c->ino,[&](const VDirEnt& e)->bool{
            std::wstring wn=u2w(e.name);
            if (!past){if(wn==Marker)past=true;return true;}
            return add(wn,e.ino);
        });
    }
done:
    FspFileSystemAddDirInfo(nullptr,Buf,Len,&wr); *Done=wr; return STATUS_SUCCESS;
}

// ── Public API ────────────────────────────────────────────────────────────────
WinFspRW::WinFspRW():m_impl(std::make_unique<Impl>()){}
WinFspRW::~WinFspRW(){unmount();}

bool WinFspRW::mount(std::shared_ptr<ApfsVol> vol, wchar_t letter, const std::wstring& label){
    m_impl->vol=vol; m_impl->label=label;
    FSP_FSCTL_VOLUME_PARAMS p{};
    p.Version=sizeof(p); p.SectorSize=(UINT16)vol->blockSize();
    p.SectorsPerAllocationUnit=1; p.MaxComponentLength=255;
    p.VolumeSerialNumber=0x41504653u; p.FileInfoTimeout=500;
    p.CaseSensitiveSearch=1; p.CasePreservedNames=1; p.UnicodeOnDisk=1;
    p.ReadOnlyVolume=0; p.PostCleanupWhenModifiedOnly=1; p.PassQueryDirectoryFileName=1;
    wcscpy_s(p.FileSystemName,L"APFS");

    FSP_FILE_SYSTEM_INTERFACE iface{};
    iface.GetVolumeInfo    =cb_GetVolumeInfo;
    iface.GetSecurityByName=cb_GetSecByName;
    iface.Create           =cb_Create;
    iface.Open             =cb_Open;
    iface.Overwrite        =cb_Overwrite;
    iface.Close            =cb_Close;
    iface.Read             =cb_Read;
    iface.Write            =cb_Write;
    iface.Flush            =cb_Flush;
    iface.GetFileInfo      =cb_GetFileInfo;
    iface.SetBasicInfo     =cb_SetBasicInfo;  // ← correct name
    iface.SetFileSize      =cb_SetFileSize;   // ← correct name
    iface.SetDelete        =cb_SetDelete;
    iface.Rename           =cb_Rename;
    iface.ReadDirectory    =cb_ReadDir;

    NTSTATUS st=FspFileSystemCreate((PWSTR)L"" FSP_FSCTL_DISK_DEVICE_NAME,&p,&iface,&m_impl->fs);
    if (!NT_SUCCESS(st)) return false;
    m_impl->fs->UserContext=m_impl.get();
    wchar_t mp[4]={letter,L':',L'\\',L'\0'};
    st=FspFileSystemSetMountPoint(m_impl->fs,mp);
    if (!NT_SUCCESS(st)){FspFileSystemDelete(m_impl->fs);m_impl->fs=nullptr;return false;}
    st=FspFileSystemStartDispatcher(m_impl->fs,0);
    if (!NT_SUCCESS(st)){FspFileSystemDelete(m_impl->fs);m_impl->fs=nullptr;return false;}
    return true;
}
void WinFspRW::unmount(){
    if (!m_impl->fs) return;
    if (m_impl->vol) m_impl->vol->commit();
    FspFileSystemStopDispatcher(m_impl->fs);
    FspFileSystemDelete(m_impl->fs); m_impl->fs=nullptr;
}
bool WinFspRW::mounted() const { return m_impl&&m_impl->fs; }
