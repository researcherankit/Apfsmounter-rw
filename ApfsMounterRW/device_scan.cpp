// device_scan.cpp
// Scans physical disks for an APFS container superblock (magic 'NXSB').
// Checks both block 0 AND every GPT/MBR partition start offset so that
// drives with a partition table are detected correctly.
#include "device_scan.h"
#include "apfs_types.h"
#include <winioctl.h>
#include <cstring>
#pragma comment(lib,"setupapi.lib")

// ── Aligned read at arbitrary byte offset ────────────────────────────────────
// FILE_FLAG_NO_BUFFERING requires 512-byte-aligned reads at 512-byte offsets.
bool DeviceScan::readAt(HANDLE h, uint64_t off, void* buf, uint32_t len) {
    // Round down offset to 512-byte boundary, read enough sectors
    const uint32_t SECT = 512;
    uint64_t alignOff  = (off / SECT) * SECT;
    uint32_t prefix    = (uint32_t)(off - alignOff);
    uint32_t readLen   = ((prefix + len + SECT - 1) / SECT) * SECT;

    std::vector<uint8_t> tmp(readLen);
    OVERLAPPED ov{};
    ov.Offset     = (DWORD)(alignOff & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(alignOff >> 32);
    DWORD rd = 0;
    if (!ReadFile(h, tmp.data(), readLen, &rd, &ov)) return false;
    if (rd < prefix + len) return false;
    memcpy(buf, tmp.data() + prefix, len);
    return true;
}

// ── Check if a given byte offset holds an APFS superblock ────────────────────
static bool checkApfs(HANDLE h, uint64_t off, uint32_t& outBlockSize) {
    // Try 4096-byte block size first, then 512
    for (uint32_t bsz : {4096u, 512u}) {
        alignas(512) uint8_t buf[4096]{};
        if (!DeviceScan::readAt(h, off, buf, bsz)) continue;
        auto* nx = reinterpret_cast<nx_superblock_t*>(buf);
        if (nx->nx_magic == NX_MAGIC && nx->nx_block_size >= 512) {
            outBlockSize = nx->nx_block_size;
            return true;
        }
    }
    return false;
}

// ── Scan GPT partitions ───────────────────────────────────────────────────────
uint64_t DeviceScan::findApfsInPartitions(HANDLE h, uint32_t& outBlockSize) {
    // Use IOCTL_DISK_GET_DRIVE_LAYOUT_EX to enumerate all partitions
    // Buffer needs to be large enough for many partitions
    const DWORD bufSize = sizeof(DRIVE_LAYOUT_INFORMATION_EX)
                          + 127 * sizeof(PARTITION_INFORMATION_EX);
    std::vector<uint8_t> buf(bufSize, 0);
    DWORD returned = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX,
                         nullptr, 0, buf.data(), bufSize, &returned, nullptr))
        return UINT64_MAX;

    auto* layout = reinterpret_cast<DRIVE_LAYOUT_INFORMATION_EX*>(buf.data());
    for (DWORD i = 0; i < layout->PartitionCount; i++) {
        const auto& part = layout->PartitionEntry[i];
        if (part.PartitionLength.QuadPart == 0) continue;
        uint64_t startByte = (uint64_t)part.StartingOffset.QuadPart;
        uint32_t bsz = 4096;
        if (checkApfs(h, startByte, bsz)) {
            outBlockSize = bsz;
            return startByte;
        }
    }
    return UINT64_MAX;
}

// ── Main probe: check block 0, then all partitions ────────────────────────────
uint64_t DeviceScan::findApfsOffset(HANDLE h, uint32_t& outBlockSize) {
    // 1. Check block 0 (bare APFS drive or first partition = whole disk)
    uint32_t bsz = 4096;
    if (checkApfs(h, 0, bsz)) { outBlockSize = bsz; return 0; }

    // 2. Walk GPT/MBR partition table
    return findApfsInPartitions(h, outBlockSize);
}

// ── Public scan ───────────────────────────────────────────────────────────────
std::vector<DiskInfo> DeviceScan::scan(int max) {
    std::vector<DiskInfo> out;
    for (int i = 0; i < max; i++) {
        std::wstring p = L"\\\\.\\PhysicalDrive" + std::to_wstring(i);
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING,
                               FILE_FLAG_NO_BUFFERING, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        uint64_t sz = diskSize(h);
        if (!sz) { CloseHandle(h); continue; }

        uint32_t bsz = 4096;
        uint64_t apfsOff = findApfsOffset(h, bsz);
        CloseHandle(h);

        DiskInfo d;
        d.idx        = i;
        d.path       = p;
        d.size       = sz;
        d.name       = friendlyName(i);
        d.isApfs     = (apfsOff != UINT64_MAX);
        d.apfsOffset = d.isApfs ? apfsOff : 0;
        out.push_back(d);
    }
    return out;
}

std::wstring DeviceScan::friendlyName(int idx) {
    std::wstring p = L"\\\\.\\PhysicalDrive" + std::to_wstring(idx);
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return L"Drive " + std::to_wstring(idx);

    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty;
    q.QueryType  = PropertyStandardQuery;
    char buf[1024]{};
    DWORD ret = 0;
    DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
                    &q, sizeof(q), buf, sizeof(buf), &ret, nullptr);
    CloseHandle(h);

    auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf);
    std::string nm;
    if (d->VendorIdOffset)  nm += std::string(buf + d->VendorIdOffset);
    if (d->ProductIdOffset) nm += " " + std::string(buf + d->ProductIdOffset);
    while (!nm.empty() && nm.back() == ' ') nm.pop_back();
    if (nm.empty()) nm = "Drive " + std::to_string(idx);
    return std::wstring(nm.begin(), nm.end())
           + L" (PhysicalDrive" + std::to_wstring(idx) + L")";
}

uint64_t DeviceScan::diskSize(HANDLE h) {
    GET_LENGTH_INFORMATION li{}; DWORD ret = 0;
    DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO,
                    nullptr, 0, &li, sizeof(li), &ret, nullptr);
    return (uint64_t)li.Length.QuadPart;
}
