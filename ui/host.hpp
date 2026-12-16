#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <objbase.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <cstdio>
#include <memory>
using std::wstring;
using std::vector;
using std::min;
using std::max;
using std::to_wstring;
using namespace Gdiplus;
constexpr int W=760,H=700;
constexpr int SHOWAPP=WM_APP+18;
constexpr wchar_t APPCLASS[]=L"PadBridge.ControlPanel.1";
constexpr wchar_t ENGINECLASS[]=L"PadBridgeCppMainWindow";
constexpr wchar_t TITLE[]=L"PadBridge";
HWND mainWin=nullptr,engine=nullptr;
HINSTANCE module;
wstring dir,self,engineFile,configPath,statePath;
float dpiScale=1.f;
bool preview=false;
int px(float n){return int(std::lround(n*dpiScale));}
void note(const wstring &s){MessageBoxW(mainWin,s.c_str(),TITLE,MB_OK|MB_ICONINFORMATION);}
wstring folder(int id){wchar_t path[MAX_PATH]={};SHGetFolderPathW(nullptr,id,nullptr,SHGFP_TYPE_CURRENT,path);return path;}
wstring number(float f){wchar_t s[44];swprintf(s,44,L"%.1f",double(f));return s;}
void paths(){
    wchar_t exe[32768]={};GetModuleFileNameW(nullptr,exe,32768);self=exe;
    dir=self.substr(0,self.find_last_of(L'\\')+1);
    engineFile=dir+L"PadBridge.exe";
    configPath=folder(CSIDL_APPDATA)+L"\\PadBridgeCpp\\connection.json";
    statePath=folder(CSIDL_LOCAL_APPDATA)+L"\\PadBridgeCpp\\runtime\\state.json";
}
wstring readJson(const wstring &p){
    HANDLE f=CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(f==INVALID_HANDLE_VALUE)return {};
    char buf[16384];DWORD n=0;
    BOOL ok=ReadFile(f,buf,sizeof(buf),&n,nullptr);CloseHandle(f);
    if(!ok||!n||n>=sizeof(buf))return {};
    int len=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,buf,n,nullptr,0);
    if(len<=0)return {};
    wstring out(len,0);MultiByteToWideChar(CP_UTF8,0,buf,n,&out[0],len);
    if(out.find_last_not_of(L" \r\n\t")==wstring::npos||out[out.find_last_not_of(L" \r\n\t")]!=L'}')return {};
    return out;
}
// Only the simple status and preference fields written by PadBridge are needed.
wstring field(const wstring &s,const wchar_t *key){
    size_t p=s.find(wstring(L"\"")+key+L"\"");
    if(p==wstring::npos)return {};
    p=s.find(L':',p+wcslen(key)+2);if(p==wstring::npos)return {};
    p=s.find_first_not_of(L" \r\n\t",p+1);if(p==wstring::npos)return {};
    wchar_t c=s[p];
    if(c==L'"'||c==L'['){
        size_t end=s.find(c==L'"'?L'"':L']',p+1);
        if(end==wstring::npos)return {};
        return s.substr(p+1,end-p-1);
    }
    return s.substr(p,s.find_first_of(L",} \r\n\t",p)-p);
}
wstring sizeLabel(const wstring &s){
    int x=0,y=0;if(swscanf(s.c_str(),L" %d , %d",&x,&y)!=2||x<1||y<1)return {};
    return to_wstring(x)+L" × "+to_wstring(y);
}
bool isOurEngine(HWND h){
    DWORD pid=0;GetWindowThreadProcessId(h,&pid);
    HANDLE proc=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!proc)return false;
    wchar_t path[32768]={};DWORD n=32768;
    bool ok=QueryFullProcessImageNameW(proc,0,path,&n)&&_wcsicmp(engineFile.c_str(),path)==0;
    CloseHandle(proc);return ok;
}
HWND findEngine(){
    HWND h=nullptr;
    while((h=FindWindowExW(nullptr,h,ENGINECLASS,nullptr)))if(isOurEngine(h))return h;
    return nullptr;
}
HWND ctrl(int id){return engine?GetDlgItem(engine,id):nullptr;}
bool attach(){
    engine=findEngine();
    if(!engine){
        if(GetFileAttributesW(engineFile.c_str())==INVALID_FILE_ATTRIBUTES)return false;
        SHELLEXECUTEINFOW op={};op.cbSize=sizeof(op);op.lpFile=engineFile.c_str();
        op.lpDirectory=dir.c_str();op.nShow=SW_HIDE;op.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_FLAG_NO_UI;
        if(!ShellExecuteExW(&op))return false;
        if(op.hProcess){WaitForInputIdle(op.hProcess,4000);CloseHandle(op.hProcess);}
        for(int i=0;i<80&&!engine;i++){engine=findEngine();if(!engine)Sleep(60);}
    }
    return engine&&ctrl(1004)&&ctrl(1020);
}
bool sendTo(HWND h,UINT msg,WPARAM w,LPARAM l,LRESULT &result,UINT timeout=400){
    if(!h||!IsWindow(h))return false;
    DWORD_PTR val=0;
    if(!SendMessageTimeoutW(h,msg,w,l,SMTO_ABORTIFHUNG|SMTO_BLOCK,timeout,&val))return false;
    result=(LRESULT)val;return true;
}
wstring controlText(int id){
    wchar_t s[256]={};LRESULT v=0;
    return sendTo(ctrl(id),WM_GETTEXT,256,(LPARAM)s,v)?wstring(s):wstring();
}
void original(){
    if(!engine||!IsWindow(engine))return;
    ShowWindowAsync(engine,SW_RESTORE);
    SetForegroundWindow(engine);
}
const std::array<int,6> ids={1001,1004,1005,1006,1007,1008};
const wchar_t *labels[]={L"传输通道",L"显示模式",L"副屏位置",L"分辨率",L"目标帧率",L"视频码率"};
vector<wstring> options[]={
 {L"自动 · USB 优先",L"USB 有线",L"Wi-Fi 无线"},
 {L"扩展屏幕",L"镜像电脑主屏"},
 {L"主屏右侧",L"主屏左侧"},
 {L"iPad 原生",L"2732 × 2048",L"2388 × 1668",L"2360 × 1640",L"2224 × 1668",L"2048 × 1536",L"1920 × 1440",L"1920 × 1080",L"1600 × 1200",L"1280 × 960"},
 {L"60 FPS",L"30 FPS"},
 {L"自动",L"35 Mbps",L"24 Mbps",L"16 Mbps",L"10 Mbps",L"6 Mbps"}
};
struct Model{
    int val[6]={};
    bool stream=false,busy=false,offline=false,elevation=false,locked=false,buttonOk=true;
    wstring address,link,size,encoder,status,backend;
    float metric[4]={},queue=0,bitrate=0;
    vector<std::array<float,4>> history;
    long long stamp=0;
    ULONGLONG changed=0;
} data;
// The engine populates these lists once, when it creates its window. Read the
// actual order, including custom CLI values and additional physical displays.
bool readChoices(HWND combo, int index){
    LRESULT count=0;
    if(!sendTo(combo,CB_GETCOUNT,0,0,count)||count<1||count>128)return false;
    vector<wstring> items;
    for(int i=0;i<count;++i){
        if(index==1 && i<2){
            items.push_back(i==0?L"扩展屏幕":L"镜像电脑主屏");
            continue;
        }
        LRESULT length=0,got=0;
        if(!sendTo(combo,CB_GETLBTEXTLEN,i,0,length)||length<1||length>512)return false;
        wstring item(size_t(length)+1,L'\0');
        if(!sendTo(combo,CB_GETLBTEXT,i,reinterpret_cast<LPARAM>(item.data()),got)
           ||got<1||got>length)return false;
        item.resize(size_t(got));
        items.push_back(std::move(item));
    }
    options[index]=std::move(items);
    if(data.val[index]>=count)data.val[index]=0;
    return true;
}
void savedNumber(int index,int value,const wchar_t* suffix){
    auto& items=options[index];
    auto found=std::find_if(items.begin(),items.end(),[value](const wstring& s){
        return _wtoi(s.c_str())==value;
    });
    data.val[index]=int(found-items.begin());
    if(found==items.end())items.push_back(to_wstring(value)+suffix);
}
void configFallback(){
    auto s=readJson(configPath);
    if(s.empty())return;
    auto t=field(s,L"transport");
    data.val[0]=t==L"wifi"?2:t==L"usb"?1:0;
    data.val[1]=field(s,L"display_mode")==L"mirror"?1:0;
    data.val[2]=field(s,L"display_position")==L"left"?1:0;
    auto size=field(s,L"resolution");
    int x=0,y=0;if(swscanf(size.c_str(),L"%dx%d",&x,&y)==2)size=to_wstring(x)+L" × "+to_wstring(y);
    for(int j=1;j<=9;j++)if(size==options[3][j])data.val[3]=j;
    int fps=_wtoi(field(s,L"fps").c_str());
    if(fps>=15&&fps<=120)savedNumber(4,fps,L" FPS");
    int rate=_wtoi(field(s,L"bitrate_mbps").c_str());
    if(rate>=0&&rate<=50)savedNumber(5,rate,L" Mbps");
    data.address=field(s,L"wifi_address");
}
void refresh(){
    static HWND choicesFor=nullptr;
    bool live=!preview&&engine&&IsWindow(engine);
    if(!live)choicesFor=nullptr;
    data.offline=!preview&&!live;
    auto s=readJson(statePath);
    if(s.empty()&&preview)s=readJson(folder(CSIDL_PROFILE)+L"\\AppData\\Local\\PadBridgeCpp\\runtime\\state.json");
    if(s.empty()&&live&&data.stamp&&GetTickCount64()-data.changed<3000)return;
    auto state=field(s,L"state");
    long long stamp=_wtoi64(field(s,L"updated_ms").c_str());
    bool newSample=stamp&&stamp!=data.stamp;
    if(newSample){data.stamp=stamp;data.changed=GetTickCount64();}
    auto text=live?controlText(1020):L"";
    data.locked=live?!IsWindowEnabled(ctrl(1004)):state==L"streaming";
    data.buttonOk=live?IsWindowEnabled(ctrl(1020)):true;
    data.busy=data.locked&&!data.offline;
    if(live&&text.find(L"断开")!=wstring::npos)data.busy=true;
    bool was=data.stream;
    data.stream=data.busy&&state==L"streaming"&&(GetTickCount64()-data.changed<5500);
    if(!data.stream&&was)data.history.clear();
    if(live){
        LRESULT v;
        data.elevation=!sendTo(ctrl(1004),CB_GETCURSEL,0,0,v)&&GetLastError()==ERROR_ACCESS_DENIED;
        if(data.elevation){
            choicesFor=nullptr;
            configFallback();
        }else if(choicesFor!=engine){
            if(readChoices(ctrl(1004),1)&&readChoices(ctrl(1007),4)&&readChoices(ctrl(1008),5))
                choicesFor=engine;
        }
        for(int i=0;i<6;i++){
            if(sendTo(ctrl(ids[i]),CB_GETCURSEL,0,0,v)&&v>=0&&v<(LRESULT)options[i].size())data.val[i]=int(v);
        }
        auto addr=controlText(1002);if(!addr.empty()||!data.elevation)data.address=addr;
    }
    data.status=data.offline?L"程序已退出":data.stream?L"正在串流":data.busy?L"连接中":L"未连接";
    data.link=data.busy?field(s,L"active_link"):L"";
    if(data.link==L"wifi")data.link=L"Wi-Fi";else if(data.link==L"usb")data.link=L"USB";else data.link=data.val[0]==2?L"Wi-Fi":data.val[0]==1?L"USB":L"自动 · USB 优先";
    data.size=sizeLabel(field(s,L"stream_size"));if(data.size.empty()||!data.stream)data.size=options[3][data.val[3]];
    data.backend=field(s,L"capture_backend");data.encoder=field(s,L"encoder");
    auto suffix=data.encoder.find(L" Encoder");if(suffix!=wstring::npos)data.encoder.resize(suffix);
    const wchar_t *names[]={L"actual_fps",L"capture_ms",L"encode_ms",L"send_ms"};
    for(int i=0;i<4;i++)data.metric[i]=float(_wtof(field(s,names[i]).c_str()));
    data.queue=float(_wtof(field(s,L"queue_ms").c_str()));
    data.bitrate=float(_wtof(field(s,L"bitrate_kbps").c_str())/1000);
    if(data.stream&&newSample){
        data.history.push_back({data.metric[0],data.metric[1],data.metric[2],data.metric[3]});
        if(data.history.size()>36)data.history.erase(data.history.begin());
    }
}
void toolClick(int id){
    if(!isOurEngine(engine)||!IsWindowEnabled(ctrl(id)))return;
    LRESULT r=0;
    if(!sendTo(ctrl(id),BM_CLICK,0,0,r,2400)&&GetLastError()==ERROR_ACCESS_DENIED)original();
}
bool setChoice(int fieldId,int selection){
    int id=ids[fieldId];HWND cb=ctrl(id);LRESULT v;
    if(!IsWindowEnabled(cb)||!isOurEngine(engine))return false;
    if(!sendTo(cb,CB_GETCOUNT,0,0,v)||v!=(LRESULT)options[fieldId].size())return false;
    if(!sendTo(cb,CB_SETCURSEL,selection,0,v)||v!=selection)return false;
    return sendTo(engine,WM_COMMAND,MAKEWPARAM(id,CBN_SELCHANGE),(LPARAM)cb,v);
}
