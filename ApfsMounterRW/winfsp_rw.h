#pragma once
#include <string>
#include <memory>
#include "apfs_vol.h"
class WinFspRW {
public:
    WinFspRW();
    ~WinFspRW();
    bool mount(std::shared_ptr<ApfsVol> vol, wchar_t letter, const std::wstring& label);
    void unmount();
    bool mounted() const;
    struct Impl;
private:
    std::unique_ptr<Impl> m_impl;
};
