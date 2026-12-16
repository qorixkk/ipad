#include "window.hpp"
// Draw the taskbar and launcher icon using the same device symbol as the header.
bool writeIcon(){
    CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
    IStream *stream=nullptr;
    if(FAILED(CreateStreamOnHGlobal(nullptr,TRUE,&stream)))return false;
    Bitmap image(256,256,PixelFormat32bppARGB);
    {Graphics g(&image);g.SetSmoothingMode(SmoothingModeAntiAlias);logo(g,0,0,256);}
    if(image.Save(stream,&png,nullptr)!=Ok){stream->Release();return false;}
    STATSTG stat={};stream->Stat(&stat,STATFLAG_NONAME);
    DWORD bytes=stat.cbSize.LowPart;
    vector<BYTE> buffer(bytes);LARGE_INTEGER zero={};ULONG n=0;
    stream->Seek(zero,STREAM_SEEK_SET,nullptr);stream->Read(buffer.data(),bytes,&n);stream->Release();
    if(!n||bytes!=n)return false;
    FILE *f=_wfopen((dir+L"ui\\panel.ico").c_str(),L"wb");if(!f)return false;
    WORD header[]={0,1,1,0,0,1,32};DWORD offset=22;
    fwrite(header,1,sizeof(header),f);fwrite(&bytes,4,1,f);fwrite(&offset,4,1,f);
    fwrite(buffer.data(),1,bytes,f);return fclose(f)==0;
}
int WINAPI wWinMain(HINSTANCE h,HINSTANCE,LPWSTR raw,int){
    module=h;SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    GdiplusStartupInput start;
    ULONG_PTR token=0;if(GdiplusStartup(&token,&start,nullptr)!=Ok)return 1;
    paths();configFallback();
    wstring cmd=raw;int result=0;
    if(cmd==L"/icon")result=writeIcon()?0:8;
    else if(cmd==L"/preview"||cmd==L"/sample"){
        preview=true;dpiScale=1.25f;
        refresh();
        if(cmd==L"/sample"&&data.stream){
            for(int i=0;i<23;i++){Sleep(1060);refresh();}
        }
        saveProof(dir+L"PadBridge-preview.png");
    }else result=run(cmd==L"/manage");
    GdiplusShutdown(token);CoUninitialize();return result;
}
