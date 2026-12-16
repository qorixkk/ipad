#pragma once
#include "art.hpp"
enum {NOHIT=-1,POWER=6,ADDRESS,SEARCH,MORE,MINIMIZE,CLOSE,EYE};
int hover=NOHIT,focus=NOHIT;
bool reveal=false,keyboard=false,editing=false;
HWND input=nullptr;
const Box powerBox={50,187,132,42},moreBox={605,658,130,33},minBox={669,10,40,42},closeBox={709,10,40,42};
Box fieldBox(int i){return {46.f+(i%3)*227,462.f+(i/3)*70,213,37};}
Box actionBox(int id){
    if(id>=0&&id<6)return fieldBox(id);
    switch(id){
        case POWER:return powerBox;
        case MINIMIZE:return minBox;
        case CLOSE:return closeBox;
        case ADDRESS:return {130,599,228,36};
        case EYE:return {362,600,35,34};
        case SEARCH:return {411,599,112,36};
        case MORE:return moreBox;
    }
    return {0,0,0,0};
}
bool available(int id){
    if(id<0)return false;
    if(id>=MORE)return true;
    if(data.offline)return id==POWER;
    if(id==POWER)return data.buttonOk;
    if(data.locked)return false;
    if(id==ADDRESS||id==SEARCH)return data.val[0]!=1;
    return id<6&&(id!=2||data.val[1]==0);
}
int hit(float x,float y){
    for(int i=0;i<=EYE;i++)if(actionBox(i).contains(x,y)&&available(i))return i;
    return NOHIT;
}
void header(Graphics&g){
    logo(g,25,16,32);
    text(g,L"PadBridge",{68,12,180,38},21,white,true);
    bool good=data.stream;auto color=good?aqua:data.busy?c(0xffca75):muted;
    float x=good?561.f:551.f;
    disk(g,x,32,7,c(color.GetValue(),24));disk(g,x,32,3.8f,color);
    text(g,data.status,{x+14,16,89,32},13.6f,color,true);
    line(g,654,23,654,41,edge,1);
    if(hover==MINIMIZE)rounded(g,minBox,8,c(0xffffff,13));
    if(hover==CLOSE)rounded(g,closeBox,8,c(0xde4a5b,186));
    line(g,683,32,695,32,soft,1.4f);
    line(g,724,26,735,37,white,1.45f);line(g,735,26,724,37,white,1.45f);
}
void hero(Graphics&g){
    Box card={24,64,712,190};
    gradient(g,card,21,c(0x1e304e),c(0x173050),15);
    devices(g);
    rounded(g,card,21,c(0,0),c(0x98caff,52),1);
    text(g,L"iPad",{49,84,91,52},36,white,true);
    const bool wifiLink=data.link.find(L"Wi-Fi")!=wstring::npos;
    const bool automatic=data.link.find(L"自动")!=wstring::npos;
    float badge=automatic?138.f:83.f;
    rounded(g,{147,98,badge,26},13,c(0xafcfff,27),c(0xb5ddff,33));
    if(wifiLink)wifi(g,164,111,c(0xbcdfff));else glyph(g,0xe88e,164,111,13,c(0xbcdfff));
    text(g,data.link,{179,97,badge-34,27},12.8f,c(0xd5e8ff),true);
    wstring desc=options[1][data.val[1]]+L"   ·   "+data.size;
    text(g,desc,{51,135,304,26},15.2f,c(0xc7d7ed));
    bool on=hover==POWER;
    Color bg=data.busy?c(0xddeeff,on?57:30):c(on?0xa7f9e5:0x83ebd3);
    if(!data.buttonOk&&!data.offline)bg=c(0xddeeff,15);
    Color fg=data.busy?white:c(0x092432);
    rounded(g,powerBox,12,bg,c(0xd4efff,data.busy?76:0),1);
    connectIcon(g,74,207.5f,fg);
    text(g,data.offline?L"重新启动":data.busy?L"断开连接":L"连接 iPad",{92,187,88,41},14.7f,fg,true);
}
void metrics(Graphics&g){
    const wchar_t *names[]={L"发送帧率",L"屏幕采集",L"视频编码",L"网络发送"};
    const Color colors[]={aqua,c(0x7aafff),c(0xb6a0ff),c(0x76d6f6)};
    for(int i=0;i<4;i++){
        float x=42.f+178*i;
        if(i)line(g,x-18,279,x-18,371,edge,1);
        text(g,names[i],{x,272,140,23},13.8f,muted);
        wstring val=data.stream?number(data.metric[i]):L"—";
        text(g,val,{x,296,105,41},28,white,true);
        float unitOffset=(val.length()-1)*16.3f+12;
        if(data.stream)text(g,i?L"ms":L"FPS",{x+unitOffset,308,52,26},13.2f,colors[i],true);
        chart(g,i,{x,344,139,25},colors[i]);
        if(!data.stream)line(g,x,356,x+137,356,c(colors[i].GetValue(),80),1.2f);
    }
}
wstring maskAddress(){
    if(data.address.empty())return L"自动发现";
    if(reveal&&!preview)return data.address;
    auto a=data.address.find(L'.'),b=data.address.rfind(L'.');
    if(a!=wstring::npos&&b!=a&&b!=wstring::npos)return data.address.substr(0,a)+L".•••.•••"+data.address.substr(b);
    return L"••••••••";
}
void settings(Graphics &g){
    rounded(g,{24,393,712,256},19,c(0x181f2b),c(0xb7d1f6,29));
    tune(g,55,421,c(0xaecbff));
    text(g,L"连接与画面",{74,404,210,33},16.3f,white,true);
    if(data.locked){
        glyph(g,0xe72e,566,421,13,muted);
        text(g,L"断开连接后可调整设置",{575,409,136,24},12.5f,muted,false,2);
    }else if(data.elevation)text(g,L"更改设置时需要管理员权限",{460,407,250,28},12.6f,muted,false,2);
    for(int i=0;i<6;i++){
        Box b=fieldBox(i);bool on=available(i),over=hover==i&&on;
        text(g,labels[i],{b.x+1,b.y-24,b.w,21},13.3f,muted);
        rounded(g,b,9,over?c(0x2b394d):on?c(0x212c3b):c(0x141b26),over?c(0x6aa4ef):on?c(0x3c4a5f):c(0x2a3341));
        wstring t=options[i][data.val[i]];
        if(i==5&&!data.val[i]&&data.stream&&data.bitrate>0)t+=L"  ·  "+number(data.bitrate)+L" Mbps";
        if(i==2&&data.val[1])t=L"不适用";
        text(g,t,{b.x+13,b.y-1,b.w-43,b.h},14.2f,on?white:soft);
        Color chevron=on?muted:c(0x627087);
        float x=b.x+b.w-19,y=b.y+18;
        line(g,x-4,y-1,x,y+3,chevron,1.5f);line(g,x,y+3,x+4,y-1,chevron,1.5f);
    }
    line(g,46,587,714,587,c(0xffffff,22),1);
    text(g,L"iPad 地址",{46,599,83,35},13.4f,muted);
    if(available(ADDRESS))rounded(g,actionBox(ADDRESS),8,c(0x111824),hover==ADDRESS?c(0x6aa4ef):edge);
    if(!editing)text(g,maskAddress(),{140,598,215,36},14,soft);
    glyph(g,reveal?0xed1a:0xe7b3,379,617,16,hover==EYE?white:muted);
    Color act=available(SEARCH)?c(0x9aceff):c(0x77869d);
    if(hover==SEARCH)rounded(g,actionBox(SEARCH),9,c(0xffffff,13));
    glyph(g,0xe721,427,617,14,act);
    text(g,L"搜索 iPad",{443,600,93,33},13.3f,act);
    if(data.val[1]==0){
        glyph(g,0xe7f4,582,617,15,c(0x88b9f6));
        text(g,data.val[2]?L"独立扩展 · 左侧":L"独立扩展 · 右侧",{597,600,113,33},12.6f,c(0xacc9ee),false,2);
    }
}
void footer(Graphics&g){
    wstring t;
    if(data.stream)t=data.backend+L"    ·    "+data.encoder+L"    ·    排队 "+number(data.queue)+L" ms";
    else if(data.offline)t=L"PadBridge 已退出，点击重新启动即可连接。";
    else if(data.busy)t=L"正在与 iPad 建立连接…";
    else t=L"请在 iPad 上打开 OpenDisplay";
    text(g,t,{30,658,535,33},12.5f,muted);
    if(hover==MORE)rounded(g,moreBox,9,c(0xffffff,12));
    text(g,L"更多工具",{610,658,91,33},13.4f,soft,false,2);
    for(int i=0;i<3;i++)disk(g,712+5*i,675,1.45f,soft);
}
void drawUI(Graphics &g){
    g.SetSmoothingMode(SmoothingModeAntiAlias);g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.Clear(ink);g.ScaleTransform(dpiScale,dpiScale);
    header(g);hero(g);metrics(g);settings(g);footer(g);
    if(keyboard&&focus>=0&&available(focus)){
        auto b=actionBox(focus);rounded(g,{b.x-2,b.y-2,b.w+4,b.h+4},10,c(0,0),aqua,1.45f);
    }
}
void saveProof(const wstring &path){
    Bitmap b(px(W),px(H),PixelFormat32bppRGB);
    {Graphics g(&b);drawUI(g);}
    CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
    b.Save(path.c_str(),&png,nullptr);
}
