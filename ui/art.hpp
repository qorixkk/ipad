#pragma once
#include "host.hpp"
struct Box{
    float x,y,w,h;
    bool contains(float a,float b)const{return a>=x&&a<x+w&&b>=y&&b<y+h;}
    RectF rect()const{return RectF(x,y,w,h);}
};
Color c(unsigned rgb,int alpha=255){return Color(alpha,(rgb>>16)&255,(rgb>>8)&255,rgb&255);}
const auto white=c(0xf3f7ff),ink=c(0x10141d),muted=c(0x97a7c1),soft=c(0xc5d0e3),aqua=c(0x73e8d0),edge=c(0xffffff,26);
void roundPath(GraphicsPath &p,Box b,float radius){
    float d=min(min(b.w,b.h),radius*2);
    if(d<=0){p.AddRectangle(b.rect());return;}
    p.AddArc(b.x,b.y,d,d,180,90);p.AddArc(b.x+b.w-d,b.y,d,d,270,90);
    p.AddArc(b.x+b.w-d,b.y+b.h-d,d,d,0,90);p.AddArc(b.x,b.y+b.h-d,d,d,90,90);p.CloseFigure();
}
void rounded(Graphics&g,Box b,float r,Color fill,Color stroke=Color(0,0,0,0),float w=1){
    GraphicsPath p;roundPath(p,b,r);SolidBrush brush(fill);g.FillPath(&brush,&p);
    if(stroke.GetA()){Pen pen(stroke,w);g.DrawPath(&pen,&p);}
}
void gradient(Graphics &g,Box box,float r,Color a,Color b,float angle=90){
    GraphicsPath p;roundPath(p,box,r);LinearGradientBrush brush(RectF(box.x-1,box.y-1,box.w+2,box.h+2),a,b,angle);g.FillPath(&brush,&p);
}
void line(Graphics &g,float x,float y,float u,float v,Color col,float width=1.5f){
    Pen p(col,width);p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);g.DrawLine(&p,x,y,u,v);
}
void disk(Graphics &g,float x,float y,float r,Color col){
    SolidBrush b(col);g.FillEllipse(&b,x-r,y-r,r*2,r*2);
}
void halo(Graphics &g,float x,float y,float rx,float ry,Color color){
    GraphicsPath area;area.AddEllipse(x-rx,y-ry,rx*2,ry*2);
    PathGradientBrush radial(&area);radial.SetCenterPoint(PointF(x,y));radial.SetCenterColor(color);
    Color outer(0,color.GetR(),color.GetG(),color.GetB());int n=1;radial.SetSurroundColors(&outer,&n);g.FillPath(&radial,&area);
}
void text(Graphics &g,wstring s,Box b,float sz,Color col,bool bold=false,int align=0,const wchar_t *face=nullptr){
    bool ascii=true;for(auto ch:s)if(ch>255){ascii=false;break;}
    auto fontName=face?face:ascii?L"Segoe UI":L"Microsoft YaHei UI";
    Font f(fontName,sz,bold?FontStyleBold:FontStyleRegular,UnitPixel);
    StringFormat fmt(StringFormat::GenericTypographic());fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetAlignment(align==2?StringAlignmentFar:align==1?StringAlignmentCenter:StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    SolidBrush brush(col);g.DrawString(s.c_str(),-1,&f,b.rect(),&fmt,&brush);
}
void glyph(Graphics&g,wchar_t code,float x,float y,float size,Color col){
    text(g,wstring(1,code),{x-size,y-size-0.7f,2*size,2*size},size,col,false,1,L"Segoe Fluent Icons");
}
void logo(Graphics &g,float x,float y,float size){
    auto saved=g.Save();g.TranslateTransform(x,y);g.ScaleTransform(size/32,size/32);
    gradient(g,{0,0,32,32},9,c(0x8af6dd),c(0x69a7ff),48);
    rounded(g,{6.f,7.5f,17,12},2.25f,c(0,0),c(0x102339),2);
    line(g,10,23,14,23,c(0x102339),1.9f);
    line(g,13,20,13,22,c(0x102339),1.75f);
    rounded(g,{16.3f,13.5f,10.6f,12},2.4f,c(0x102339),c(0x82d9e6),1.1f);
    line(g,20.5f,23,22.6f,23,c(0x82eee6),1.2f);
    g.Restore(saved);
}
void wifi(Graphics &g,float x,float y,Color col){
    Pen p(col,1.65f);p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);
    for(float r:{5.f,9.f})g.DrawArc(&p,x-r,y+4-r,r*2,r*2,222.f,96.f);
    disk(g,x,y+4,1.45f,col);
}
void connectIcon(Graphics &g,float x,float y,Color color){
    Pen p(color,1.65f);p.SetStartCap(LineCapRound);p.SetEndCap(LineCapRound);
    g.DrawArc(&p,x-6.5f,y-6,13.f,13.f,-56.f,292.f);line(g,x,y-7,x,y-1,color,1.8f);
}
void tune(Graphics &g,float x,float y,Color col){
    for(int n=0;n<2;n++){
        float a=x+(n?-3.f:3.f),b=y+(n?4.f:-4.f);
        line(g,x-8,b,a-2.5f,b,col,1.55f);line(g,a+2.5f,b,x+8,b,col,1.55f);
        Pen pen(col,1.5f);g.DrawEllipse(&pen,a-2.2f,b-2.2f,4.4f,4.4f);
    }
}
void landscape(Graphics &g,Box frame,float radius){
    auto saved=g.Save();
    GraphicsPath clip;roundPath(clip,frame,radius);g.SetClip(&clip,CombineModeIntersect);
    g.TranslateTransform(frame.x,frame.y);g.ScaleTransform(frame.w/240.f,frame.h/138.f);
    gradient(g,{-2,-2,244,142},0,c(0x213669),c(0x4789bc),72);
    halo(g,152,58,128,85,c(0xacecf4,174));halo(g,37,27,96,85,c(0x777be4,130));
    halo(g,150,51,43,43,c(0xc4f9ff,185));disk(g,150,51,11,c(0xe5fdff));
    for(int i=0;i<30;i++){
        float x=std::fmod(7+i*106.65f,238.f),y=std::fmod(10+i*i*11.51f,48.f);
        disk(g,x,y,i%4?.48f:.87f,c(0xffffff,85+i%5*23));
    }
    auto hill=[&](PointF a,PointF b,PointF d,PointF e,PointF f,PointF h,PointF i,unsigned top,unsigned bottom){
        GraphicsPath p;p.StartFigure();p.AddBezier(a,b,d,e);p.AddBezier(e,f,h,i);
        p.AddLine(i,PointF(244,146));p.AddLine(244.f,146.f,-3.f,146.f);p.CloseFigure();
        LinearGradientBrush brush(RectF(-4.f,5.f,252.f,144.f),c(top),c(bottom),80.f);
        g.FillPath(&brush,&p);Pen tip(c(0xcaf9ff,62),.7f);g.DrawPath(&tip,&p);
    };
    hill({-3,69},{39,48},{61,41},{98,60},{156,82},{199,31},{244,37},0x97d9ff,0x4765b0);
    hill({-3,55},{35,23},{78,74},{130,76},{183,75},{207,59},{244,66},0x798aff,0x254079);
    hill({-3,94},{42,63},{71,91},{111,86},{194,77},{184,39},{244,48},0x9ffff2,0x087999);
    hill({-3,72},{44,43},{107,112},{166,91},{199,81},{223,67},{244,76},0x286bbe,0x102858);
    hill({-3,122},{23,98},{83,91},{117,109},{169,136},{221,60},{244,59},0x21d5d4,0x073965);
    hill({-3,120},{59,74},{97,123},{146,122},{202,121},{215,79},{244,83},0x224683,0x06162f);
    for(int i=0;i<5;i++){
        Pen p(c(0x83e6ff,55-i*8),.65f);
        g.DrawBezier(&p,-2.f,120.f+3*i,48.f,88.f+2*i,76.f,115.f+2*i,139.f,125.f+2*i);
    }
    g.Restore(saved);
}
void devices(Graphics &g){
    auto saved=g.Save();GraphicsPath bound;roundPath(bound,{24,64,712,190},21);g.SetClip(&bound);
    halo(g,518,178,264,192,c(0x498fea,96));halo(g,701,169,189,169,c(0x21eac4,60));
    for(int i=0;i<7;i++){
        Pen contour(c(0x91d7ff,25-i*2),.85f);
        g.DrawBezier(&contour,300.f+i*10,260.f,425.f+i*4,190.f,436.f,99.f+i*7,746.f,43.f+i*10);
    }
    halo(g,525,231,192,13,c(0x030b19,175));
    gradient(g,{474,199,37,28},4,c(0x243349),c(0x7189a3));
    gradient(g,{450,224,86,5},2.4f,c(0xc5def5),c(0x556782));
    for(int i=11;i>=1;--i)rounded(g,{380.f-i*.5f,88.f+i,225.f+i,130},11,c(0x020c24,10));
    gradient(g,{380,86,225,129},10,c(0xc6d7ea),c(0x627797),116);
    rounded(g,{381.3f,87.3f,222.4f,126.4f},9,c(0x080f20));
    landscape(g,{386,92,213,117},5);
    for(int i=14;i>=1;--i)rounded(g,{550.f-i*.83f,135.f+i*.3f,141.f+i,100},12,c(0x020b25,9));
    gradient(g,{552,132,144,101},12,c(0xe2eeff),c(0x849bb5),127.f);
    rounded(g,{553.3f,133.3f,141.4f,98.4f},11,c(0x060c19));
    landscape(g,{559,139,130,87},6.5f);
    line(g,610,223.5f,639,223.5f,c(0xe7eef9,222),1.6f);
    disk(g,556.3f,181,1.15f,c(0x426087));
    g.Restore(saved);
}
void chart(Graphics &g,int idx,Box b,Color col){
    if(!data.stream||data.history.empty())return;
    float lo=data.metric[idx],hi=lo;
    for(auto &row:data.history){lo=min(lo,row[idx]);hi=max(hi,row[idx]);}
    float diff=max(hi-lo,idx==3?.4f:1.f);
    float mid=(lo+hi)*.5f;
    int count=int(data.history.size());
    float dx=b.w/max(1,count-1);
    vector<PointF> pts;
    for(int k=0;k<count;k++){
        float y=b.y+b.h*(.5f-(data.history[k][idx]-mid)*.82f/diff);
        pts.push_back(PointF(b.x+b.w-dx*(count-k-1),y));
    }
    if(count>1){
        GraphicsPath path;path.AddLines(pts.data(),count);
        Pen pen(col,1.45f);pen.SetLineJoin(LineJoinRound);g.DrawPath(&pen,&path);
        path.AddLine(pts.back(),PointF(b.x+b.w,b.y+b.h+3));path.AddLine(b.x+b.w,b.y+b.h+3,pts.front().X,b.y+b.h+3);path.CloseFigure();
        LinearGradientBrush fill(PointF(b.x,b.y-1),PointF(b.x,b.y+b.h+4),c(col.GetValue(),64),c(col.GetValue(),0));g.FillPath(&fill,&path);
    }else line(g,b.x,pts.back().Y,b.x+b.w,pts.back().Y,c(col.GetValue(),100),1);
    disk(g,pts.back().X,pts.back().Y,2.25f,col);
}
