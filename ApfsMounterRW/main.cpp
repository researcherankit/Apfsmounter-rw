// main.cpp — APFS Mounter RW for Windows 11
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <thread>
#include <memory>
#include "device_scan.h"
#include "apfs_vol.h"
#include "winfsp_rw.h"
#pragma comment(lib,"comctl32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(linker,"/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

enum { ID_SCAN=101,ID_MOUNT=102,ID_EJECT=103,ID_DISKS=104,ID_VOLS=105,
       ID_LETTER=106,ID_STATUS=107,ID_BANNER=108 };

struct Session { std::shared_ptr<ApfsVol> vol; std::shared_ptr<WinFspRW> mnt;
                 wchar_t letter=0; std::wstring name; };

static HWND g_hw=nullptr;
static std::vector<DiskInfo>  g_disks;
static std::vector<Session>   g_sessions;
static std::shared_ptr<ApfsVol> g_cur;

static void St(const std::wstring& s){ SetWindowTextW(GetDlgItem(g_hw,ID_STATUS),s.c_str()); }

static std::vector<wchar_t> letters(){
    DWORD used=GetLogicalDrives(); std::vector<wchar_t> v;
    for (wchar_t c=L'D';c<=L'Z';c++) if (!(used&(1u<<(c-L'A')))) v.push_back(c);
    return v;
}
static void refreshLetters(){
    HWND h=GetDlgItem(g_hw,ID_LETTER); SendMessage(h,CB_RESETCONTENT,0,0);
    for (wchar_t c:letters()){wchar_t s[3]={c,L':',0};SendMessage(h,CB_ADDSTRING,0,(LPARAM)s);}
    SendMessage(h,CB_SETCURSEL,0,0);
}
static void onScan(){
    St(L"Scanning…");
    HWND hL=GetDlgItem(g_hw,ID_DISKS); SendMessage(hL,LB_RESETCONTENT,0,0);
    g_disks=DeviceScan::scan(); bool any=false;
    for (auto& d:g_disks){
        if (!d.isApfs) continue; any=true;
        wchar_t sz[32]; swprintf_s(sz,L" [%.1f GiB]",(double)d.size/1073741824.0);
        SendMessage(hL,LB_ADDSTRING,0,(LPARAM)(d.name+sz).c_str());
    }
    if (!any){SendMessage(hL,LB_ADDSTRING,0,(LPARAM)L"  (No APFS drives detected)");
               St(L"No APFS drives found. Connect your Mac drive and click Scan.");}
    else St(L"Select a disk, then a volume, then click Mount.");
    SendMessage(GetDlgItem(g_hw,ID_VOLS),LB_RESETCONTENT,0,0); g_cur.reset();
}
static void onDiskSel(){
    HWND hDL=GetDlgItem(g_hw,ID_DISKS),hVL=GetDlgItem(g_hw,ID_VOLS);
    SendMessage(hVL,LB_RESETCONTENT,0,0);
    LRESULT sel=SendMessage(hDL,LB_GETCURSEL,0,0); if(sel==LB_ERR) return;
    int shown=-1; DiskInfo* di=nullptr;
    for (auto& d:g_disks){if(!d.isApfs)continue;if(++shown==(int)sel){di=&d;break;}}
    if (!di) return;
    St(L"Opening disk…");
    auto v=std::make_shared<ApfsVol>();
    if (!v->open(di->path, di->apfsOffset)){St(L"Cannot open disk. Run as Administrator.");return;}
    for (int i=0;i<v->volCount();i++){
        std::string nm=v->volName(i); std::wstring wn(nm.begin(),nm.end());
        if (wn.empty()) wn=L"Volume "+std::to_wstring(i);
        SendMessage(hVL,LB_ADDSTRING,0,(LPARAM)wn.c_str());
    }
    g_cur=v; St(L"Select a volume and click Mount.");
}
static void onMount(){
    HWND hVL=GetDlgItem(g_hw,ID_VOLS),hLet=GetDlgItem(g_hw,ID_LETTER);
    LRESULT sv=SendMessage(hVL,LB_GETCURSEL,0,0),sl=SendMessage(hLet,CB_GETCURSEL,0,0);
    if (sv==LB_ERR||sl==CB_ERR){St(L"Select volume and drive letter first.");return;}
    if (!g_cur){St(L"Select a disk first.");return;}
    wchar_t lb[4]={}; SendMessage(hLet,CB_GETLBTEXT,sl,(LPARAM)lb);
    wchar_t nb[256]={}; SendMessage(hVL,LB_GETTEXT,sv,(LPARAM)nb);
    wchar_t letter=lb[0]; std::wstring label=nb;
    St(L"Mounting "+label+L" as "+letter+L":\\…");
    if (!g_cur->mount((int)sv)){St(L"Mount failed. Volume may be encrypted or damaged.");return;}
    Session s; s.vol=g_cur; s.mnt=std::make_shared<WinFspRW>();
    s.letter=letter; s.name=label;
    if (!s.mnt->mount(g_cur,letter,label)){
        St(L"WinFsp mount failed. Install: github.com/winfsp/winfsp/releases");return;}
    g_sessions.push_back(std::move(s)); g_cur.reset();
    refreshLetters();
    St(label+L" mounted at "+letter+L":\\ — Read/Write.");
    wchar_t ep[4]={letter,L':',L'\\',0}; ShellExecuteW(nullptr,L"open",ep,nullptr,nullptr,SW_SHOW);
}
static void onEject(){
    if (g_sessions.empty()){St(L"No volumes mounted.");return;}
    std::wstring msg=L"Mounted:\n";
    for (size_t i=0;i<g_sessions.size();i++)
        msg+=std::to_wstring(i+1)+L". "+g_sessions[i].name+L" \u2192 "+g_sessions[i].letter+L":\\\n";
    msg+=L"\nCommit and eject all?";
    if (MessageBoxW(g_hw,msg.c_str(),L"Eject",MB_YESNO|MB_ICONQUESTION)==IDYES){
        for (auto& s:g_sessions){if(s.vol)s.vol->commit();if(s.mnt)s.mnt->unmount();}
        g_sessions.clear(); refreshLetters(); St(L"All volumes ejected.");}
}

static LRESULT CALLBACK WndProc(HWND hw,UINT msg,WPARAM wp,LPARAM lp){
    switch(msg){
    case WM_CREATE:{
        g_hw=hw;
        HFONT hF=(HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HINSTANCE hI=(HINSTANCE)GetWindowLongPtrW(hw,GWLP_HINSTANCE);
        auto lbl=[&](const wchar_t* t,int x,int y,int w,int ht){
            HWND hc=CreateWindowW(L"STATIC",t,WS_CHILD|WS_VISIBLE|SS_LEFT,x,y,w,ht,hw,nullptr,hI,nullptr);
            SendMessage(hc,WM_SETFONT,(WPARAM)hF,TRUE);
        };
        auto ctl=[&](const wchar_t* cls,const wchar_t* t,DWORD sty,int x,int y,int w,int ht,int id)->HWND{
            HWND hc=CreateWindowW(cls,t,WS_CHILD|WS_VISIBLE|sty,x,y,w,ht,hw,(HMENU)(intptr_t)id,hI,nullptr);
            SendMessage(hc,WM_SETFONT,(WPARAM)hF,TRUE); return hc;
        };
        lbl(L"APFS Disks detected:",12,12,340,18);
        ctl(L"LISTBOX",L"",WS_BORDER|WS_VSCROLL|LBS_NOTIFY,12,30,340,120,ID_DISKS);
        lbl(L"Volumes on selected disk:",12,160,340,18);
        ctl(L"LISTBOX",L"",WS_BORDER|WS_VSCROLL|LBS_NOTIFY,12,178,340,100,ID_VOLS);
        ctl(L"BUTTON",L"\U0001F50D  Scan Drives",BS_PUSHBUTTON,370,30,155,32,ID_SCAN);
        lbl(L"Drive letter:",370,76,80,18);
        ctl(L"COMBOBOX",L"",CBS_DROPDOWNLIST|CBS_HASSTRINGS|WS_VSCROLL,370,94,80,200,ID_LETTER);
        refreshLetters();
        ctl(L"BUTTON",L"\u2B06  Mount Read-Write",BS_PUSHBUTTON,370,138,155,32,ID_MOUNT);
        ctl(L"BUTTON",L"\u23CF  Commit & Eject All",BS_PUSHBUTTON,370,180,155,32,ID_EJECT);
        ctl(L"STATIC",L"Click Scan to detect APFS drives.",WS_BORDER|SS_SUNKEN|SS_LEFT,12,293,513,22,ID_STATUS);
        ctl(L"STATIC",L"\u2705 Read-Write  \u00B7  User-space COW  \u00B7  No BSOD  \u00B7  WinFsp required",
            SS_CENTER|WS_BORDER,12,320,513,20,ID_BANNER);
        return 0;
    }
    case WM_CTLCOLORSTATIC:{
        HWND hc=(HWND)lp;
        if (GetDlgCtrlID(hc)==ID_BANNER){
            SetTextColor((HDC)wp,RGB(0,100,0)); SetBkColor((HDC)wp,RGB(220,255,220));
            static HBRUSH hBr=CreateSolidBrush(RGB(220,255,220)); return (LRESULT)hBr;
        }
        return DefWindowProcW(hw,msg,wp,lp);
    }
    case WM_COMMAND:
        switch(LOWORD(wp)){
        case ID_SCAN:  std::thread([]{onScan();}).detach(); break;
        case ID_DISKS: if(HIWORD(wp)==LBN_SELCHANGE) onDiskSel(); break;
        case ID_MOUNT: onMount(); break;
        case ID_EJECT: onEject(); break;
        } return 0;
    case WM_DESTROY:
        for (auto& s:g_sessions){if(s.vol)s.vol->commit();if(s.mnt)s.mnt->unmount();}
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hw,msg,wp,lp);
}

int WINAPI wWinMain(HINSTANCE hI,HINSTANCE,LPWSTR,int nShow){
    // Auto-elevate
    {HANDLE ht=nullptr; OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&ht);
     TOKEN_ELEVATION e{}; DWORD sz=sizeof(e);
     GetTokenInformation(ht,TokenElevation,&e,sz,&sz); CloseHandle(ht);
     if (!e.TokenIsElevated){
         wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr,exe,MAX_PATH);
         SHELLEXECUTEINFOW sei={sizeof(sei)}; sei.lpVerb=L"runas"; sei.lpFile=exe; sei.nShow=nShow;
         ShellExecuteExW(&sei); return 0;}}
    InitCommonControls();
    WNDCLASSEXW wc={sizeof(wc)};
    wc.lpfnWndProc=WndProc; wc.hInstance=hI;
    wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);
    wc.lpszClassName=L"ApfsMounterRW";
    RegisterClassExW(&wc);
    HWND hw=CreateWindowExW(0,L"ApfsMounterRW",
        L"APFS Mounter RW \u2500 Windows 11 \u00B7 Read/Write \u00B7 User-Mode \u00B7 No BSOD",
        WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,
        CW_USEDEFAULT,CW_USEDEFAULT,558,385,nullptr,nullptr,hI,nullptr);
    ShowWindow(hw,nShow); UpdateWindow(hw);
    PostMessage(hw,WM_COMMAND,MAKEWPARAM(ID_SCAN,BN_CLICKED),0);
    MSG m; while(GetMessage(&m,nullptr,0,0)){TranslateMessage(&m);DispatchMessage(&m);}
    return (int)m.wParam;
}
