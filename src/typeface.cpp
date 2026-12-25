#include "typeface.hpp"
#include "archive.hpp"
#include <windows.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <cmath>

namespace sg::zh {
namespace {
using Microsoft::WRL::ComPtr;
// Proportional SC and TC Regular in the verified 45-face collection.
constexpr u32 faceIndex(Face face) {return face==Face::TC?18:17;}
struct Source {
    std::unique_ptr<Package> file;
    ComPtr<IDWriteFactory> factory;
    std::array<ComPtr<IDWriteFontFace>,2> faces;

    Source() {
        if(hostOption("SG_FONT")=="original") return;
        std::wstring path(32768,0);
        auto size=GetModuleFileNameW(nullptr,path.data(),DWORD(path.size()));
        if(!size || size>=path.size()) return;
        path.resize(size);
        auto dir=std::filesystem::path(path).parent_path();
        std::error_code ec;
        const auto name=dir/L"SourceHanSans.ttc";
        if(std::filesystem::is_regular_file(name,ec)) {
            auto input=std::make_unique<Package>(name,Package::Profile::ChineseFont);
            ComPtr<IDWriteFontFile> font;
            require(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED,__uuidof(IDWriteFactory),
                    reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) &&
                    SUCCEEDED(factory->CreateFontFileReference(name.c_str(),nullptr,&font)),"DirectWrite font file");
            IDWriteFontFile* files[]={font.Get()};
            for(auto face:{Face::SC,Face::TC})
                require(SUCCEEDED(factory->CreateFontFace(DWRITE_FONT_FACE_TYPE_OPENTYPE_COLLECTION,
                        1,files,faceIndex(face),DWRITE_FONT_SIMULATIONS_NONE,&faces[size_t(face)])),"Source Han Sans Regular face");
            file=std::move(input);
            std::cout<<"FONT SourceHanSans.ttc zh-Hans=17 zh-Hant=18 weight=400\n";
            return;
        }
    }
};
const Source* source() {
    static const auto instance=[]() -> std::unique_ptr<Source> {
        try {return std::make_unique<Source>();}
        catch(const std::exception& ex) {
            std::cout<<"FONT using original assets: "<<ex.what()<<'\n';
            return {};
        }
    }();
    return instance && instance->file?instance.get():nullptr;
}
}
bool enabled() {return source()!=nullptr;}

// FreeType in the game expects a single sfnt. Copy just the selected face
// and its shared tables, rebasing the big-endian directory. This avoids
// reserving 112 MiB of the game's 256 MiB mapping arena for an entire TTC.
const Buffer& outline(Face face) {
    auto extract=[](Face selected) {
        auto data=source()->file->bytes();
        auto word=[](Bytes b,size_t i){return _byteswap_ulong(read<u32>(b,i));};
        auto put=[](Buffer& b,size_t i,u32 n) {
            n=_byteswap_ulong(n);
            std::memcpy(b.data()+i,&n,4);
        };
        auto offset=word(data,12+4*faceIndex(selected));
        auto count=_byteswap_ushort(read<u16>(data,offset+4));
        require(word(data,offset)==0x4f54544f && count && count<128,"CJK font directory");
        const auto dir=slice(data,offset,12+16*count);
        Buffer out(dir.begin(),dir.end());
        size_t adjustment=0;
        for(unsigned i=0;i<count;++i) {
            const auto at=12+i*16;
            auto table=slice(data,word(dir,at+8),word(dir,at+12));
            if(word(dir,at)==0x68656164) adjustment=out.size()+8;
            put(out,at+8,u32(out.size()));
            out.insert(out.end(),table.begin(),table.end());
            out.resize(up(out.size(),4));
        }
        require(adjustment && adjustment+4<=out.size(),"CJK font header");
        put(out,adjustment,0);
        u32 sum=0;
        for(size_t i=0;i<out.size();i+=4) sum+=word(out,i);
        put(out,adjustment,0xb1b0afba-sum);
        return out;
    };
    if(face==Face::TC) {
        static const Buffer tc=extract(Face::TC);
        return tc;
    }
    static const Buffer sc=extract(Face::SC);
    return sc;
}

Mask raster(std::wstring_view text,Face face,int em) {
    const auto& f=*source();
    auto* font=f.faces[size_t(face)].Get();
    // Sprite cells contain one character. PC labels use one run per line,
    // preserving proportional advances, punctuation and a common baseline.
    std::array<u32,128> codes;
    std::array<u16,128> indices;
    require(!text.empty() && text.size()<=codes.size() && em>0 && em<=256,"UI glyph run size");
    const auto count=u32(text.size());
    std::copy(text.begin(),text.end(),codes.begin());
    if(FAILED(font->GetGlyphIndices(codes.data(),count,indices.data())) ||
       std::find(indices.begin(),indices.begin()+count,0)!=indices.begin()+count) return {};
    DWRITE_GLYPH_RUN run{font,float(em),count,indices.data()};
    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    constexpr auto type=DWRITE_TEXTURE_CLEARTYPE_3x1;
    RECT box{};
    require(SUCCEEDED(f.factory->CreateGlyphRunAnalysis(&run,1,nullptr,DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
            DWRITE_MEASURING_MODE_NATURAL,0,0,&analysis)) &&
            SUCCEEDED(analysis->GetAlphaTextureBounds(type,&box)),"CJK glyph bounds");
    int w=box.right-box.left,h=box.bottom-box.top;
    if(w<=0 || h<=0) return {};
    require(w<4*em*int(count) && h<4*em,"CJK glyph dimensions");
    Buffer rgb(3*w*h);
    require(SUCCEEDED(analysis->CreateAlphaTexture(type,&box,rgb.data(),u32(rgb.size()))),"CJK glyph mask");
    // Convert subpixel coverage to neutral grayscale before scaling. Trim
    // DirectWrite's side padding so consecutive characters share a baseline.
    int l=w,t=h,r=0,b=0;
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        int i=y*w+x;
        rgb[i]=u8((rgb[3*i]+rgb[3*i+1]+rgb[3*i+2]+1)/3);
        if(rgb[i]<32) continue;
        l=std::min(l,x);r=std::max(r,x+1);t=std::min(t,y);b=std::max(b,y+1);
    }
    if(r<=l || b<=t) return {};
    Mask glyph{r-l,b-t,Buffer((r-l)*(b-t))};
    for(int y=t;y<b;++y) std::memcpy(glyph.alpha.data()+(y-t)*glyph.w,rgb.data()+y*w+l,glyph.w);
    return glyph;
}

// Average the source area covered by each output texel. A simple point
// sample here would drop thin strokes of complex characters at 720p.
void blit(const Mask& g,Buffer& out,int stride,int x,int y,int width,int height) {
    if(!g.w || !g.h || !width || !height) return;
    require(x>=0 && y>=0 && x+width<=stride && size_t(y+height)*stride<=out.size(),"font atlas bounds");
    const float dx=float(g.w)/width,dy=float(g.h)/height;
    for(int j=0;j<height;++j) for(int i=0;i<width;++i) {
        float l=i*dx,r=(i+1)*dx,t=j*dy,b=(j+1)*dy,ink=0;
        for(int v=int(t);v<g.h && v<b;++v) {
            const float wy=std::min(b,float(v+1))-std::max(t,float(v));
            for(int u=int(l);u<g.w && u<r;++u)
                ink+=g.alpha[v*g.w+u]*wy*(std::min(r,float(u+1))-std::max(l,float(u)));
        }
        out[(y+j)*stride+x+i]=u8(std::clamp(ink/(dx*dy)+.5f,0.f,255.f));
    }
}
}
