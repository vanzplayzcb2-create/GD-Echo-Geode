#include "voice.hpp"
#include <cstdio>
int main(){
    using M=clips::VoiceMix;
    M a,b,c;
    M::Block g{},v{},raw{},clean{};
    v.fill(80);
    for(int i=0;i<60;i++){clean.fill(0);a.render(clean,v,1,100,100,false);}
    if(std::abs(clean[900])>10)return 1;
    for(int i=0;i<480;i++){v[2*i]=short(3200*std::sin(i*.16));v[2*i+1]=0;}
    b.render(raw,v,0,100,100,false);
    if(std::abs(raw[20]-v[20])>2||raw[20]!=raw[21])return 2;
    g.fill(32000);v.fill(32000);c.render(g,v,1,200,100,false);
    for(auto sample:g)if(std::abs(int(sample))>28840)return 3;
    g.fill(0);c.render(g,v,1,200,100,true);
    for(auto sample:g)if(sample)return 4;
    M d;g.fill(0);g[0]=15000;g[1]=-15000;
    d.render(g,v,2,100,50,true);
    if(g[0]!=7499||g[1]!=-7499)return 5;
    std::puts("Echo audio checks passed: rumble, mono, peak control, mute, stereo balance");
}
