#pragma once
#include "panel.hpp"

WNDPROC editProc=nullptr;
HFONT inputFont=nullptr;
HBRUSH inputBg=nullptr;
int pressed=NOHIT;
bool selecting=false,inMenu=false,closing=false,managed=false;
HICON appIcon=nullptr;
void repaint(){InvalidateRect(mainWin,nullptr,FALSE);}
void redrawStatus(){
    if(!IsWindow(engine))engine=findEngine();
    refresh();
    repaint();
}
void closeEditor(bool commit){
    if(!editing)return;
    editing=false;
    if(commit&&ctrl(1002)&&IsWindowEnabled(ctrl(1002))){
        wchar_t raw[192]={};GetWindowTextW(input,raw,192);
        wstring s(raw);auto first=s.find_first_not_of(L" \t");
        if(first==wstring::npos)s.clear();else s=s.substr(first,s.find_last_not_of(L" \t")-first+1);
        LRESULT v=0;
        if(s!=data.address&&(!sendTo(ctrl(1002),WM_SETTEXT,0,(LPARAM)s.c_str(),v)||!v))
            note(L"无法更新地址。请从更多工具打开原版窗口设置。");
    }
    ShowWindow(input,SW_HIDE);reveal=false;redrawStatus();
}
LRESULT CALLBACK editHandler(HWND hwnd,UINT msg,WPARAM w,LPARAM l){
    if(msg==WM_KEYDOWN&&(w==VK_RETURN||w==VK_ESCAPE||w==VK_TAB)){
        closeEditor(w!=VK_ESCAPE);SetFocus(mainWin);return 0;
    }
    if(msg==WM_KILLFOCUS&&editing)closeEditor(true);
    return CallWindowProcW(editProc,hwnd,msg,w,l);
}
void openEditor(){
    if(!input)return;
    editing=true;Box b=actionBox(ADDRESS);
    SetWindowTextW(input,data.address.c_str());
    SetWindowPos(input,HWND_TOP,px(b.x+9),px(b.y+7),px(b.w-18),px(23),SWP_SHOWWINDOW);
    SendMessageW(input,EM_SETSEL,0,-1);SetFocus(input);repaint();
}
int popupMenu(HMENU menu,float x,float y,bool right=false){
    POINT pt={px(x),px(y)};ClientToScreen(mainWin,&pt);inMenu=true;
    int choice=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON|
                    (right?TPM_RIGHTALIGN:TPM_LEFTALIGN),pt.x,pt.y,0,mainWin,nullptr);
    DestroyMenu(menu);inMenu=false;hover=NOHIT;repaint();return choice;
}
bool privileges(){
    if(!data.elevation||managed)return true;
    int a=MessageBoxW(mainWin,L"PadBridge 正以管理员权限运行。要更改连接或显示设置，控制面板需要同等权限。\n\n是否以管理员身份重新打开控制面板？连接会保留，打开后请再次选择操作。",
           L"PadBridge · 控制权限",MB_ICONINFORMATION|MB_YESNO|MB_DEFBUTTON2);
    if(a!=IDYES)return false;
    SHELLEXECUTEINFOW si={};si.cbSize=sizeof(si);si.hwnd=mainWin;
    si.lpVerb=L"runas";si.lpFile=self.c_str();si.lpDirectory=dir.c_str();si.lpParameters=L"/manage";si.nShow=SW_SHOWNORMAL;
    si.fMask=SEE_MASK_FLAG_NO_UI;
    if(ShellExecuteExW(&si))PostMessageW(mainWin,WM_CLOSE,0,0);
    else if(GetLastError()!=ERROR_CANCELLED)note(L"未能重新打开。可通过更多工具切回原版窗口。");
    return false;
}
void chooseSetting(int index){
    auto m=CreatePopupMenu();
    for(int j=0;j<int(options[index].size());++j){
        AppendMenuW(m,MF_STRING|(j==data.val[index]?MF_CHECKED:0),100+j,options[index][j].c_str());
    }
    auto b=fieldBox(index);
    int v=popupMenu(m,b.x,b.y+b.h+3);
    if(!v||v-100==data.val[index])return;
    if(!setChoice(index,v-100))note(L"当前设置暂时不可用，请确认是否已经断开连接。");
}
void more(){
    HMENU m=CreatePopupMenu();
    auto inactive=data.offline?MF_GRAYED:0;
    AppendMenuW(m,MF_STRING|inactive,1,L"显示原版窗口");
    AppendMenuW(m,MF_STRING|inactive,2,L"环境诊断…");
    AppendMenuW(m,MF_STRING|inactive,3,L"在原版中管理驱动和壁纸…");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,4,L"打开程序目录");
    AppendMenuW(m,MF_STRING,5,L"关闭面板，保留连接");
    AppendMenuW(m,MF_STRING|inactive,6,L"退出 PadBridge…");
    int choice=popupMenu(m,728,682,true);
    if(choice==1||choice==3){original();ShowWindow(mainWin,SW_MINIMIZE);}
    if(choice==2&&privileges()){original();toolClick(1022);}
    if(choice==4)ShellExecuteW(mainWin,L"open",dir.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if(choice==5)PostMessageW(mainWin,WM_CLOSE,0,0);
    if(choice==6&&MessageBoxW(mainWin,L"退出 PadBridge 会断开正在使用的 iPad。确定退出？",TITLE,MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES&&privileges()){
        toolClick(1023);if(!IsWindow(engine))PostMessageW(mainWin,WM_CLOSE,0,0);
    }
}
void activate(int id){
    if(!available(id)||inMenu)return;
    if(id==CLOSE){PostMessageW(mainWin,WM_CLOSE,0,0);return;}
    if(id==MINIMIZE){ShowWindow(mainWin,SW_MINIMIZE);return;}
    if(id==EYE){reveal=!reveal;repaint();return;}
    if(id==MORE){more();return;}
    if(id==POWER&&data.offline){
        if(!attach())note(L"未能打开同目录的 PadBridge.exe。");
        else ShowWindowAsync(engine,SW_HIDE);
        redrawStatus();return;
    }
    if(!isOurEngine(engine)||!privileges())return;
    if(id>=0&&id<6)chooseSetting(id);
    else if(id==ADDRESS){openEditor();return;}
    else if(id==POWER||id==SEARCH){
        if(id==SEARCH||!data.busy){
            // Keep modal discovery or validation messages accessible.
            ShowWindowAsync(engine,SW_SHOWNOACTIVATE);
        }
        SetCursor(LoadCursorW(nullptr,IDC_WAIT));
        toolClick(id==POWER?1020:1003);
        SetCursor(LoadCursorW(nullptr,IDC_ARROW));
        if(engine&&GetLastActivePopup(engine)==engine&&IsWindowEnabled(engine))ShowWindowAsync(engine,SW_HIDE);
    }
    redrawStatus();
}
void resizeUI(HWND h,UINT dpi,int x,int y){
    dpiScale=dpi/96.f;
    MONITORINFO m={};m.cbSize=sizeof(m);GetMonitorInfoW(MonitorFromPoint({x,y},MONITOR_DEFAULTTONEAREST),&m);
    auto area=m.rcWork;
    dpiScale=min({dpiScale,(area.right-area.left-24)/float(W),(area.bottom-area.top-34)/float(H)});
    x=std::clamp(x,int(area.left),int(area.right)-px(W));y=std::clamp(y,int(area.top),int(area.bottom)-px(H));
    SetWindowPos(h,nullptr,x,y,px(W),px(H),SWP_NOACTIVATE|SWP_NOZORDER);
    if(input){
        auto f=CreateFontW(-px(14),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        SendMessageW(input,WM_SETFONT,(WPARAM)f,TRUE);
        if(inputFont)DeleteObject(inputFont);
        inputFont=f;
    }
}
void paintWindow(HWND h){
    PAINTSTRUCT ps={};HDC dc=BeginPaint(h,&ps);RECT rc={};GetClientRect(h,&rc);
    int w=rc.right,ht=rc.bottom;
    if(w>0&&ht>0){
        HDC buffer=CreateCompatibleDC(dc);HBITMAP bitmap=CreateCompatibleBitmap(dc,w,ht);
        if(buffer&&bitmap){
            auto old=SelectObject(buffer,bitmap);
            {Graphics g(buffer);drawUI(g);}
            BitBlt(dc,0,0,w,ht,buffer,0,0,SRCCOPY);
            SelectObject(buffer,old);
        }
        if(bitmap)DeleteObject(bitmap);
        if(buffer)DeleteDC(buffer);
    }
    EndPaint(h,&ps);
}
LRESULT CALLBACK mainProc(HWND h,UINT msg,WPARAM w,LPARAM l){
    auto target=[&](){return hit(GET_X_LPARAM(l)/dpiScale,GET_Y_LPARAM(l)/dpiScale);};
    switch(msg){
    case WM_NCHITTEST:{
        POINT pt={GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(h,&pt);
        if(pt.y<px(63)&&pt.x<px(655))return HTCAPTION;
        return HTCLIENT;
    }
    case WM_CREATE:{
        mainWin=h;
        inputBg=CreateSolidBrush(RGB(17,24,36));
        input=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|ES_AUTOHSCROLL,0,0,1,1,h,(HMENU)44,module,nullptr);
        if(input){
            editProc=(WNDPROC)SetWindowLongPtrW(input,GWLP_WNDPROC,(LONG_PTR)editHandler);
            SendMessageW(input,EM_SETLIMITTEXT,160,0);
        }
        SetTimer(h,1,1000,nullptr);return 0;
    }
    case WM_CTLCOLOREDIT:
        SetBkColor((HDC)w,RGB(17,24,36));SetTextColor((HDC)w,RGB(229,235,246));return (LRESULT)inputBg;
    case WM_DPICHANGED:{
        auto r=(RECT*)l;closeEditor(true);resizeUI(h,HIWORD(w),r->left,r->top);repaint();return 0;
    }
    case WM_SIZE:
        if(w==SIZE_MINIMIZED){KillTimer(h,1);reveal=false;}
        else if(w==SIZE_RESTORED){SetTimer(h,1,1000,nullptr);if(engine)redrawStatus();}
        return 0;
    case WM_TIMER:
        if(!inMenu&&!closing&&!IsIconic(h)&&!editing)redrawStatus();
        return 0;
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:paintWindow(h);return 0;
    case WM_MOUSEMOVE:{
        int id=target();if(hover!=id||keyboard){
            hover=id;keyboard=false;
            TRACKMOUSEEVENT m={sizeof(m),TME_LEAVE,h,0};TrackMouseEvent(&m);
            SetCursor(LoadCursorW(nullptr,id==NOHIT?IDC_ARROW:id==ADDRESS?IDC_IBEAM:IDC_HAND));repaint();
        }
        return 0;
    }
    case WM_MOUSELEAVE:hover=NOHIT;repaint();return 0;
    case WM_SETCURSOR:
        if(LOWORD(l)==HTCLIENT){SetCursor(LoadCursorW(nullptr,hover==NOHIT?IDC_ARROW:hover==ADDRESS?IDC_IBEAM:IDC_HAND));return TRUE;}
        break;
    case WM_LBUTTONDOWN:
        SetFocus(h);keyboard=false;focus=pressed=target();selecting=true;SetCapture(h);return 0;
    case WM_CAPTURECHANGED:selecting=false;return 0;
    case WM_LBUTTONUP:{
        bool valid=selecting&&target()==pressed;int id=pressed;
        selecting=false;ReleaseCapture();if(valid)activate(id);return 0;
    }
    case WM_KEYDOWN:
        if(w==VK_TAB){
            keyboard=true;int step=GetKeyState(VK_SHIFT)&0x8000?-1:1;
            do{focus=(focus+step+EYE+1)%(EYE+1);}while(!available(focus));
            repaint();
        }else if((w==VK_RETURN||w==VK_SPACE)&&keyboard)activate(focus);
        else if(w==VK_ESCAPE)ShowWindow(h,SW_MINIMIZE);
        return 0;
    case WM_ACTIVATE:
        if(LOWORD(w)==WA_INACTIVE){reveal=false;repaint();}
        break;
    case SHOWAPP:
        ShowWindow(h,SW_RESTORE);SetForegroundWindow(h);redrawStatus();return 0;
    case WM_CLOSE:
        closing=true;DestroyWindow(h);return 0;
    case WM_DESTROY:
        KillTimer(h,1);
        if(inputFont)DeleteObject(inputFont);
        if(inputBg)DeleteObject(inputBg);
        PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,msg,w,l);
}
int run(bool manage){
    managed=manage;
    if(!manage){
        auto other=FindWindowW(APPCLASS,TITLE);
        if(other){ShowWindowAsync(other,SW_RESTORE);SetForegroundWindow(other);return 0;}
    }
    if(!attach()){note(L"未能连接到同目录的 PadBridge.exe。请确认原程序可以运行。");return 2;}
    refresh();
    WNDCLASSW wc={};wc.hInstance=module;wc.lpfnWndProc=mainProc;wc.lpszClassName=APPCLASS;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hIcon=LoadIconW(module,MAKEINTRESOURCEW(1));
    if(!RegisterClassW(&wc))return 3;
    dpiScale=GetDpiForSystem()/96.f;RECT area;SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
    int x=max(int(area.left),(int(area.right+area.left)-px(W))/2);
    int y=max(int(area.top),(int(area.bottom+area.top)-px(H))/2);
    auto h=CreateWindowExW(WS_EX_APPWINDOW,APPCLASS,TITLE,WS_POPUP|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,
        x,y,px(W),px(H),nullptr,nullptr,module,nullptr);
    if(!h)return 4;
    resizeUI(h,GetDpiForWindow(h),x,y);
    DWORD corner=2,dark=1,border=RGB(46,57,74);
    DwmSetWindowAttribute(h,33,&corner,sizeof(corner));DwmSetWindowAttribute(h,20,&dark,sizeof(dark));
    DwmSetWindowAttribute(h,34,&border,sizeof(border));
    if(IsWindowVisible(engine)&&IsWindowEnabled(engine)&&GetLastActivePopup(engine)==engine)
        ShowWindowAsync(engine,SW_HIDE);
    ShowWindow(h,SW_SHOWNORMAL);UpdateWindow(h);SetForegroundWindow(h);
    MSG msg={};while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    return 0;
}
