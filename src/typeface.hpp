#pragma once
#include "base.hpp"

namespace sg::zh {
enum class Face {SC,TC};
constexpr string_view name(Face face) {
    return face==Face::TC?"SourceHanSansTC-Regular":"SourceHanSansSC-Regular";
}
bool enabled();
const Buffer& outline(Face face);
struct Mask {
    int w=0,h=0;
    Buffer alpha;
};
Mask raster(std::wstring_view text,Face face,int em);
void blit(const Mask&,Buffer& out,int stride,int x,int y,int width,int height);
}
