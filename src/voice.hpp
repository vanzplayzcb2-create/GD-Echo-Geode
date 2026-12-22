#pragma once
#include <cmath>
#include <algorithm>
#include <array>
namespace clips {
// 10 ms of 48 kHz stereo. Measure before applying gain and process voice only.
struct VoiceMix {
    float prev=0,hp=0,low[3]{},gain[4]{1,1,1,1},comp=1,limit=1;
    int hang=0;
    using Block=std::array<short,960>;
    void render(Block& game,Block const& mic,int clean,int voiceLevel,int gameLevel,bool mute){
        float band[4][480]{},power[4]{},energy=0,vl=0,vr=0,corr=0;
        for(int i=0;i<960;i+=2){
            float l=mic[i],r=mic[i+1];vl+=l*l;vr+=r*r;corr+=l*r;
        }
        for(int i=0;i<480;i++){
            float l=mic[2*i],r=mic[2*i+1];
            float x=mute?0.f:(vl>4*vr?l:vr>4*vl?r:corr<0?l:(l+r)*.5f)/32768.f;
            if(!clean){band[0][i]=x;continue;}
            hp=.989f*(hp+x-prev);prev=x;
            energy+=hp*hp;
            // Complementary bands below 250, 1250, 5000 and above 5000 Hz.
            constexpr float k[]={.0322f,.151f,.4803f};
            float last=0;
            for(int j=0;j<4;j++){
                float value=hp;
                if(j<3){low[j]+=k[j]*(hp-low[j]);value=low[j];}
                float v=value-last;last=value;band[j][i]=v;power[j]+=v*v;
            }
        }
        const float rms=std::sqrt(energy/480.f);
        const float floor=clean==2?.013f:.005f;
        if(rms>floor*1.5f)hang=14;else if(hang>0)--hang;
        float target[4]{};
        for(int j=0;j<4;j++){
            float noise=floor*(j==3?.34f:j==0?.85f:.55f);
            float level=std::sqrt(power[j]/480.f);
            float ratio=std::clamp((level/noise-.35f)/1.5f,0.f,1.f);
            float minGain=hang?(clean==2?.58f:.82f):(clean==2?.06f:.19f);
            target[j]=clean?minGain+(1-minGain)*ratio:1;
        }
        float desired=clean&&rms>.14f?std::pow(.14f/rms,.65f):1.f;
        float mixed[960],peak=0;
        for(int i=0;i<480;i++){
            float speech=0;
            for(int j=0;j<4;j++){
                gain[j]+=(target[j]-gain[j])*(target[j]>gain[j]?.015f:.0007f);
                speech+=gain[j]*band[j][i];
            }
            comp+=(desired-comp)*(desired<comp?.005f:.00015f);
            for(int c=0;c<2;c++){
                int idx=i*2+c;
                float value=game[idx]*(gameLevel*.01f/32768.f)+(mute?0.f:speech*comp*voiceLevel*.01f);
                mixed[idx]=value;peak=std::max(peak,std::abs(value));
            }
        }
        // One gain for both channels, immediate protection and gradual recovery.
        float cap=peak>.88f?.88f/peak:1.f;
        limit=std::min(cap,limit+.065f*(1.f-limit));
        for(int i=0;i<960;i++)game[i]=static_cast<short>(mixed[i]*limit*32767.f);
    }
};
}
