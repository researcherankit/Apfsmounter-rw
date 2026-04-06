#pragma once
#include <windows.h>
#include <string>
#include <vector>

struct DiskInfo {
    int          idx;
    std::wstring path;
    std::wstring name;
    uint64_t     size;
    bool         isApfs;
    uint64_t     apfsOffset; // byte offset where NXSB was found
};

class DeviceScan {
public:
    static std::vector<DiskInfo> scan(int max = 16);

    // Public so free helper functions in the .cpp can call it
    static bool readAt(HANDLE h, uint64_t off, void* buf, uint32_t len);

private:
    static uint64_t     findApfsOffset(HANDLE h, uint32_t& outBlockSize);
    static uint64_t     findApfsInPartitions(HANDLE h, uint32_t& outBlockSize);
    static std::wstring friendlyName(int idx);
    static uint64_t     diskSize(HANDLE h);
};
