#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace atx::refinement {
using Delta = std::array<double,15>; // row-major R, original center C, translation u
using Table = std::vector<Delta>;
inline bool usable(const Delta& a) {
    for (double v:a) if (!std::isfinite(v)) return false;
    for (int i=0;i<3;i++) for (int j=0;j<3;j++) {
        double dot=0;
        for(int k=0;k<3;k++)dot+=a[3*i+k]*a[3*j+k];
        if(std::abs(dot-double(i==j))>1e-8)return false;
    }
    const double det=a[0]*(a[4]*a[8]-a[5]*a[7])-a[1]*(a[3]*a[8]-a[5]*a[6])
                     +a[2]*(a[3]*a[7]-a[4]*a[6]);
    return std::abs(det-1.)<1e-8 && a[0]+a[4]+a[8]>=2.99725906 &&
            std::hypot(a[9],a[10],a[11])<1.e4 && std::hypot(a[12],a[13],a[14])<=.12000001;
}
// Desktop and iOS candidates use little-endian IEEE doubles. SHA-256 of the
// entire sidecar is checked separately by the manifest loader.
inline bool load(const void* buffer,size_t size,std::string_view mapSHA,Table& out) {
    out.clear();
    if(!buffer||size<76||mapSHA.size()!=64)return false;
    const auto* p=static_cast<const uint8_t*>(buffer);
    if(std::memcmp(p,"ATXREF01",8)||std::memcmp(p+12,mapSHA.data(),64))return false;
    for(char c:mapSHA)if(!((c>='0' && c<='9')||(c>='a'&&c<='f')))return false;
    uint32_t n=0;std::memcpy(&n,p+8,4);
    static_assert(sizeof(Delta)==120);
    if(!n||n>8192||size!=76+sizeof(Delta)*n)return false;
    Table temp(n);
    std::memcpy(temp.data(),p+76,sizeof(Delta)*n);
    for(const auto& a:temp)if(!usable(a))return false;
    out.swap(temp);
    return true;
}
inline bool point(const Table& t,int index,float& x,float& y,float& z) {
    if(index<0 || size_t(index)>=t.size())return false;
    const auto& a=t[index];
    const double dx=x-a[9],dy=y-a[10],dz=z-a[11];
    auto axis=[&](int i){return (a[i*3]*dx+a[i*3+1]*dy+a[i*3+2]*dz)+(a[9+i]+a[12+i]);};
    x=float(axis(0));y=float(axis(1));z=float(axis(2));
    return std::isfinite(x)&&std::isfinite(y)&&std::isfinite(z);
}
}
