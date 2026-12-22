#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include "recorder.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <deque>
#include <functional>
#include <condition_variable>
#include <atomic>
#include <algorithm>
using namespace geode::prelude;
namespace {
long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
}

#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/general.hpp>
#include <sstream>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <windows.h>
#undef min
#undef max
#include <wincrypt.h>
#include <Geode/utils/file.hpp>
#include "upgrade.hpp"
#pragma comment(lib, "crypt32.lib")
namespace echo {
using namespace geode::utils;
const std::string host="https://gd-echo-web-production.up.railway.app";
std::string token,who,status="Ready to link",ticket,proof,match;
bool verified=false;
bool loaded=false,busy=false,paused=false;
long long expires=0,next=0;
struct Session {int deaths=0,clears=0,best=0;std::string last="Play a classic level";};
Session sessions[3];
int lastMode=0;
std::filesystem::path file(std::string name){
    auto dir=std::filesystem::path(std::getenv("LOCALAPPDATA"))/"GDEcho";
    std::filesystem::create_directories(dir); return dir/name;
}
std::string protect(std::string input,bool save){
    DATA_BLOB in{static_cast<DWORD>(input.size()),reinterpret_cast<BYTE*>(input.data())},out{};
    BOOL ok=save?CryptProtectData(&in,L"GD Echo",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out):
        CryptUnprotectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out);
    if(!ok)return {};
    std::string s(reinterpret_cast<char*>(out.pbData),out.cbData);LocalFree(out.pbData);return s;
}
void load(){
    if(loaded)return;
    loaded=true;
    try{
        std::ifstream f(file("railway-link.dat"),std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(f)),{});
        if(!data.empty()){
            auto raw=protect(data,false);
            if(raw.size()>33&&raw[32]==' '){
                token=raw.substr(0,32);who=raw.substr(33);
                paused=std::filesystem::exists(file("paused"));
                status="Checking connection";
            }
        }
    }catch(...){status="Check local storage";}
}
void forget(){
    verified=false;token.clear();who.clear();paused=false;status="Disconnected";
    try{std::filesystem::remove(file("railway-link.dat"));std::filesystem::remove(file("paused"));}catch(...){}
}
template<class F> void request(std::string path,std::string body,F done){
    busy=true;
    web::WebRequest req;
    req.followRedirects(false).header("Content-Type","application/json").bodyString(body);
    if(!token.empty())req.header("Authorization","Bearer "+token);
    async::spawn(req.post(host+path),[done](web::WebResponse r){
        busy=false;
        try{auto j=r.json().unwrapOr(matjson::Value{});done(r.code(),j);}
        catch(...){status="Check GD Echo connection";}
    });
}
void connectPC(){
    if(!ticket.empty()&&nowMs()<expires){web::openLinkInBrowser(host+"/#link="+ticket);return;}
    if(busy)return;
    status="Opening browser...";
    request("/device/start","{}",[](int code,matjson::Value& j){
        if(code!=200){status="Server unavailable - retry";return;}
        ticket=j["ticket"].asString().unwrapOr("");proof=j["proof"].asString().unwrapOr("");
        match=j["match"].asString().unwrapOr("");
        if(ticket.size()!=32||proof.size()!=32){ticket.clear();status="Invalid response - retry";return;}
        expires=nowMs()+295000;next=0;status="Match "+match+" in browser";
        web::openLinkInBrowser(host+"/#link="+ticket);
    });
}
void poll(){
    if(ticket.empty()||busy||nowMs()<next)return;
    if(nowMs()>expires){ticket.clear();proof.clear();status="Expired. Try again";return;}
    next=nowMs()+3000;
    request("/device/poll","{\"proof\":\""+proof+"\"}",[](int code,matjson::Value& j){
        if(code==202)return;
        if(code==410){ticket.clear();proof.clear();status="Link expired or canceled";return;}
        if(code!=200){status="Network issue - retrying";return;}
        auto key=j["device"].asString().unwrapOr("");auto user=j["name"].asString().unwrapOr("");
        ticket.clear();proof.clear();
        if(key.size()!=32||user.empty()){status="Try connecting again";return;}
        auto enc=protect(key+" "+user,true);
        if(enc.empty()){status="Windows storage unavailable";return;}
        std::ofstream f(file("railway-link.dat"),std::ios::binary|std::ios::trunc);f<<enc;f.close();
        if(!f){status="Could not save link";return;}
        std::filesystem::remove(file("paused"));
        verified=true;token=key;who=user;paused=false;status="Connected";next=0;
    });
}
std::string queueName(){return "railway-pending-"+who+".jsonl";}
// Run writes and acknowledged queue compaction in FIFO order. Never hold the
// submission lock during filesystem operations. Stats counters stay on GD's thread.
struct Journal {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool running=false;
    std::atomic<bool> failed=false;
    void drain(){
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        std::unique_lock lock(mutex);
        for(;;){
            if(!wake.wait_for(lock,std::chrono::seconds(5),[this]{return !jobs.empty();})){
                running=false;return;
            }
            auto work=std::move(jobs.front());jobs.pop_front();
            lock.unlock();
            try{work();}catch(...){failed=true;}
            lock.lock();
        }
    }
    void submit(std::function<void()> job){
        std::lock_guard lock(mutex);
        jobs.push_back(std::move(job));
        if(!running){
            std::thread([this]{drain();}).detach();
            running=true;
        }else wake.notify_one();
    }
};
Journal& journal(){static auto p=new Journal;return *p;}
void sync(){
    load();
    if(journal().failed.exchange(false)){status="Check local storage";return;}
    if(token.empty()||busy||nowMs()<next)return;
    if(!verified){
        next=nowMs()+12000;
        request("/device/status","{}",[](int code,matjson::Value& j){
            if(code==401){forget();status="Reconnect this PC";return;}
            if(code!=200||j["name"].asString().unwrapOr("")!=who){status="Offline - retrying";return;}
            verified=true;status=paused?"Sync paused":"Connected";next=0;
        });
        return;
    }
    if(paused)return;
    next=nowMs()+10000;
    try{
        auto queue=queueName();
        auto owner=who;
        busy=true;
        journal().submit([queue,owner]{
            std::string row,body="[";
            int n=0;
            try{
                std::ifstream f(file(queue));
                while(n<30&&std::getline(f,row)){if(row.empty())continue;if(n++)body+=",";body+=row;}
            }catch(...){journal().failed=true;n=0;}
            geode::Loader::get()->queueInMainThread([queue,owner,body=std::move(body),n]{
                busy=false;
                if(!n||paused||token.empty()||who!=owner||!verified)return;
                status="Syncing...";
                request("/sync",body+"]",[queue,n](int code,matjson::Value& j){
                    if(code==401){forget();status="Link revoked";return;}
                    if(code!=200||!j.contains("added")){status="Queued - retrying";return;}
                    journal().submit([queue,n]{
                        auto path=file(queue),tmp=file(queue+".tmp");
                        std::ifstream src(path);std::ofstream dest(tmp);
                        if(!src||!dest){journal().failed=true;return;}
                        std::string line;int i=0;
                        while(std::getline(src,line))if(!line.empty()&&i++>=n)dest<<line<<"\n";
                        bool ok=src.eof();src.close();dest.close();
                        if(ok&&dest)std::filesystem::rename(tmp,path);
                        else journal().failed=true;
                    });
                    status=paused?"Sync paused":"Up to date";
                });
            });
        });
    }catch(...){busy=false;status="Check local storage";}
}
void record(std::string name,long long session,int seq,long long at,int lid,int mode,int start,int end,long long ms,int reason){
    load();
    if(reason==0)return;
    lastMode=mode;
    auto& sessionStats=sessions[mode];
    if(reason==1)sessionStats.deaths++;else sessionStats.clears++;
    sessionStats.best=std::max(sessionStats.best,end);
    sessionStats.last=name+"   "+std::to_string(start)+"-"+std::to_string(end)+"%";
    auto queue=token.empty()||paused?std::string{}:queueName();
    journal().submit([=]() mutable {
        std::ofstream out(file("runs.tsv"),std::ios::app|std::ios::binary);
        out<<session<<'\t'<<seq<<'\t'<<at<<'\t'<<lid<<'\t'<<mode<<'\t'<<start<<'\t'<<end<<'\t'<<ms<<'\t'<<reason<<'\t'<<name<<'\n';
        out.close();if(!out)journal().failed=true;
        if(queue.empty())return;
        if(name.size()>96)name="Level "+std::to_string(lid);
        std::ofstream f(file(queue),std::ios::app);
        f<<"["<<session<<","<<seq<<","<<at<<","<<lid<<","<<mode<<","<<start<<","<<end<<","<<ms<<","<<reason<<","<<matjson::Value(name).dump()<<"]\n";
        f.close();if(!f)journal().failed=true;
    });
}
class Pump : public CCObject {
public:
    void step(float){poll();sync();}
    static void start(){
        static auto pump=new Pump();
        CCDirector::sharedDirector()->getScheduler()->scheduleSelector(schedule_selector(Pump::step),pump,1.f,false);
    }
};
std::string presetMessage="Use Load to apply website settings";
std::string packOptions(){
    auto& o=::clips::options;
    std::ostringstream s;
    s<<o.height<<" "<<o.fps<<" "<<o.length<<" "<<o.policy<<" "<<o.threshold<<" "<<o.clean<<" "<<o.gain<<" "<<o.game;
    return s.str();
}
bool applyOptions(std::string const& raw){
    auto copy=::clips::options;
    std::istringstream s(raw);
    if(!(s>>copy.height>>copy.fps>>copy.length>>copy.policy>>copy.threshold>>copy.clean>>copy.gain>>copy.game))return false;
    if((copy.height!=720&&copy.height!=1080&&copy.height!=1440)||(copy.fps!=30&&copy.fps!=60&&copy.fps!=120)||
        (copy.length!=0&&copy.length!=30&&copy.length!=60&&copy.length!=180)||copy.policy<0||copy.policy>2||
        copy.threshold<5||copy.threshold>95||copy.threshold%5||copy.clean<0||copy.clean>2||
        copy.gain<25||copy.gain>200||copy.gain%25||copy.game<0||copy.game>100||copy.game%10)return false;
    ::clips::options=copy;return true;
}
void savePreset(){
    try{std::ofstream f(file("mix-v1.txt"));f<<packOptions()<<"\n";}catch(...){}
}
void restorePreset(){
    static bool restored=false;if(restored)return;restored=true;
    try{std::ifstream f(file("mix-v1.txt"));std::string raw;if(std::getline(f,raw))applyOptions(raw);}catch(...){}
}
void preset(bool upload){
    if(token.empty()){presetMessage="Connect in the main Echo panel";return;}
    if(busy){presetMessage="Sync busy - tap again";return;}
    presetMessage=upload?"Sending preset...":"Loading preset...";
    auto data=upload?std::string("{\"preset\":\"")+packOptions()+"\"}":"{}";
    request("/device/preset",data,[upload](int code,matjson::Value& j){
        if(code==401){forget();presetMessage="Reconnect this PC";return;}
        if(code!=200){presetMessage="Preset unavailable - try again";return;}
        if(upload){presetMessage="Preset sent to your account";return;}
        auto raw=j["preset"].asString().unwrapOr("");
        if(!applyOptions(raw)){presetMessage="Save a website preset first";return;}
        savePreset();presetMessage="Loaded for your next attempt";
    });
}
// Reuse the game's replay sprite at runtime. The nameplate distinguishes
// Echo from the level restart button, including when using texture packs.
CCNode* echoButton(float size){
    auto root=CCNode::create();
    root->setContentSize({size,size});
    if(auto frame=CCSpriteFrameCache::sharedSpriteFrameCache()->spriteFrameByName("GJ_replayBtn_001.png")){
        auto icon=CCSprite::createWithSpriteFrame(frame);
        icon->setScale(size*.94f/icon->getContentSize().height);
        icon->setPosition({size*.5f,size*.56f});
        root->addChild(icon);
    }
    auto bar=NineSlice::create("square02b_001.png");
    bar->setScale(.35f);
    bar->setContentSize({size*2.75f,size*.91f});
    bar->setColor(ccc3(12,22,46));
    bar->setPosition({size*.5f,size*.16f});
    root->addChild(bar);
    auto name=CCLabelBMFont::create("ECHO","bigFont.fnt");
    name->limitLabelWidth(size*.8f,.36f,.12f);
    name->setColor(ccc3(107,255,221));
    name->setPosition({size*.5f,size*.16f});
    root->addChild(name);
    return root;
}
NineSlice* surface(CCNode* parent,float x,float y,float w,float h,ccColor3B tint,int z=0){
    auto bg=NineSlice::create("square02b_001.png");
    bg->setScale(.5f);
    bg->setContentSize({2*w,2*h});
    bg->setPosition({x,y});
    bg->setColor(tint);
    parent->addChild(bg,z);
    return bg;
}
#include "updates.inc"
class Studio : public geode::Popup {
    CCLabelBMFont* labels[12]{};
    NineSlice* plates[12]{};
    CCLabelBMFont* captions[6]{};
    NineSlice* cursor=nullptr;
    CCLabelBMFont *detail=nullptr,*source=nullptr,*stateLabel=nullptr;
    int tab=0;
    bool inLevel=false;
    std::string action;
    long long until=0;
    CCLabelBMFont* text(const char* s,float x,float y,float scale,float width,ccColor3B color){
        auto l=CCLabelBMFont::create(s,"bigFont.fnt");l->limitLabelWidth(width,scale,.1f);
        l->setColor(color);l->setPosition({x,y});m_mainLayer->addChild(l,4);return l;
    }
    void key(int i,float x,float y){
        bool setting=i>=3&&i<9;
        float w=i<3?91.f:setting?132.f:121.f;
        float h=setting?39.f:32.f;
        auto base=CCNode::create();base->setContentSize({w,h});
        plates[i]=surface(base,w/2,h/2,w,h,{35,46,78});
        if(setting){
            auto cap=CCLabelBMFont::create(" ","bigFont.fnt");
            cap->setPosition({w/2,28});cap->setColor(ccc3(149,192,229));
            base->addChild(cap,1);captions[i-3]=cap;
        }
        auto l=CCLabelBMFont::create(" ","bigFont.fnt");
        l->setPosition({w/2,setting?13.f:h/2});base->addChild(l,1);labels[i]=l;
        auto b=CCMenuItemSpriteExtra::create(base,this,menu_selector(Studio::choose));
        b->setID("studio-key-"_spr+std::to_string(i));
        b->setTag(i);b->setPosition({x,y});m_buttonMenu->addChild(b);
    }
    void feedback(std::string s){action=s;until=nowMs()+2200;}
    void choose(CCObject* sender){
        auto& o=::clips::options;
        int i=static_cast<CCNode*>(sender)->getTag();
        until=0;
        if(i<3){
            tab=i;
            cursor->stopAllActions();
            cursor->runAction(CCEaseSineOut::create(CCMoveTo::create(.16f,{16.f,187.f-i*44.f})));
            for(int n=3;n<9;n++){
                auto l=labels[n];l->stopAllActions();l->setOpacity(40);
                l->runAction(CCFadeTo::create(.16f,255));
            }
        }else if(i>=9){
            if(!inLevel){
                if(i==9){o.armed=!o.armed;if(!o.armed)::clips::cancel();}
                if(i==10)::clips::preview();
                if(i==11){
                    if(tab==0){o.height=720;o.fps=30;savePreset();feedback("Low impact: 720p / 30 FPS");}
                    else ::clips::folder();
                }
            }else if(i==9){
                auto layer=PlayLayer::get();
                if(layer&&::clips::live()){::clips::saveNow(std::clamp(int(layer->getCurrentPercent()),0,99));feedback("Saving this take now");}
                else feedback("Wait for REC before saving");
            }else if(i==10){
                if(::clips::micLive()){::clips::toggleMute();feedback(::clips::muted()?"Muted in recording":"Mic back in mix");}
                else feedback("Enable Mic for your next attempt");
            }else{
                o.armed=!o.armed;
                if(!o.armed){::clips::cancel();feedback("Recorder stopped");}
                else feedback("Armed for next attempt");
            }
        }else if(tab==0){
            switch(i){
                case 3:o.height=o.height==720?1080:o.height==1080?1440:720;break;
                case 4:o.fps=o.fps==30?60:o.fps==60?120:30;break;
                case 5:o.length=o.length==30?60:o.length==60?180:o.length==180?0:30;break;
                case 6:o.policy=(o.policy+1)%3;break;
                case 7:o.threshold=o.threshold>=95?5:o.threshold+5;o.policy=2;break;
                case 8:o.inputs=!o.inputs;break;
            }
            savePreset();
        }else if(tab==1){
            switch(i){
                case 3:o.mic=!o.mic;break;
                case 4: ::clips::nextInput();break;
                case 5:o.clean=(o.clean+1)%3;break;
                case 6:o.gain=o.gain>=200?25:o.gain+25;break;
                case 7:o.game=o.game>=100?0:o.game+10;break;
                case 8:o.clean=1;o.gain=100;o.game=70;break;
            }
            savePreset();
        }else{
            if(i==3||i==4)preset(i==4);
            if(i==5){if(token.empty())presetMessage="Connect from main menu";else if(paused)presetMessage="Resume sync in Echo first";else if(!busy){verified=false;next=0;sync();presetMessage="Checking PC link";}}
            if(i>=6){
                if(::clips::live())feedback("Save or stop before leaving GD");
                else if(i==6)web::openLinkInBrowser(host+"/#statistics");
                else if(i==7)web::openLinkInBrowser(host+"/#recording");
                else ::clips::folder();
            }
        }
        refreshClips(0);
    }
    static void update(CCLabelBMFont* l,std::string const& s,float w,float scale){
        if(std::string_view(l->getString())==s)return;
        l->setString(s.c_str());l->limitLabelWidth(w,scale,.12f);
    }
    void refreshClips(float){
        auto& o=::clips::options;
        bool live=::clips::live();
        std::string vals[12]={"Capture","Audio","Account"};
        std::string top,bottom;
        if(tab==0){
            vals[3]=std::to_string(o.height)+"p";vals[4]=std::to_string(o.fps)+" FPS";vals[5]=o.length?std::to_string(o.length)+" sec":"Full run";
            vals[6]=o.policy==0?"Clears":o.policy==1?"Clears + PB":"Clears + target";vals[7]="Target "+std::to_string(o.threshold)+"%";vals[8]=o.inputs?"Inputs ON":"Inputs OFF";
            top="Normal + StartPos   /   F8 keeps your run";
            bottom=inLevel?"Settings apply next attempt. Pause still records.": ::clips::status();
        }else if(tab==1){
            vals[3]=o.mic?"Mic ON":"Mic OFF";vals[4]="Next input";vals[5]=o.clean==0?"Raw":o.clean==1?"Clean":"Strong";
            vals[6]="Mic "+std::to_string(o.gain)+"%";vals[7]="Game "+std::to_string(o.game)+"%";vals[8]="Reset mix";
            top=::clips::inputName();
            bottom=inLevel?"Next attempt settings. Mute below affects this take.":"Clean reduces background noise and evens out speech";
        }else{
            vals[3]="Load preset";vals[4]="Send preset";vals[5]="Check link";vals[6]="Stats";vals[7]="Web player";vals[8]="Folder";
            top=token.empty()?"Not connected":("@"+who+"   /   "+status);
            bottom=presetMessage;
        }
        vals[9]=inLevel?"Save now":o.armed?"Disarm":"Arm recorder";
        vals[10]=inLevel?(::clips::micLive()?(::clips::muted()?"Unmute":"Mute mic"):"No live mic"):"Preview";
        vals[11]=inLevel?(o.armed?"Stop":"Arm next"):tab==0?"Low impact":"Folder";
        if(nowMs()<until)bottom=action;
        std::string state=live?(::clips::micLive()?(::clips::muted()?"REC / MUTED":"REC + MIC"):"REC"):o.armed?"ARMED":"OFF";
        update(stateLabel,state,143,.42f);stateLabel->setColor(live?ccc3(255,118,151):o.armed?ccc3(91,241,206):ccc3(159,172,214));
        update(source,top,366,.39f);update(detail,bottom,368,.32f);
        static constexpr const char* titles[][6]={
            {"Resolution","Frame rate","Keep","Auto-save","Save from","Click data"},
            {"Microphone","Device","Noise filter","Mic level","Game level","Defaults"},
            {"From website","To website","Connection","Dashboard","Watch","Local clips"}
        };
        for(int i=0;i<6;++i)update(captions[i],titles[tab][i],116,.26f);
        for(int i=0;i<12;i++){
            update(labels[i],vals[i],i<3?79:110,i<3?.39f:.42f);
            bool active=i==tab||i==9||(tab==1&&((i==3&&o.mic)||(i==5&&o.clean)))||(tab==0&&i==8&&o.inputs);
            plates[i]->setColor(i==11&&inLevel&&o.armed?ccc3(142,39,68):
                i==9?ccc3(12,133,125):active?ccc3(27,85,105):
                i>=9?ccc3(67,63,139):i<3?ccc3(22,31,57):ccc3(34,46,79));
            labels[i]->setColor(active&&i!=9?ccc3(113,255,225):ccc3(245,249,255));
        }
    }
public:
    static void openStudio(bool inGame=false){
        auto p=new Studio();if(!p->init(414.f,278.f)){delete p;return;}
        p->autorelease();p->inLevel=inGame;p->setID("studio"_spr);
        p->m_bgSprite->setColor(ccc3(12,18,37));
        surface(p->m_mainLayer,207,139,405,269,{12,18,37});
        p->text("ECHO",65,253,.6f,75,{99,255,219});
        p->text(inGame?"PAUSED":"STUDIO",142,253,.4f,73,{180,197,245});
        surface(p->m_mainLayer,332,253,128,23,{29,39,66});
        p->stateLabel=p->text(" ",332,253,.4f,110,{100,238,204});
        p->source=p->text(" ",207,224,.39f,366,{216,229,255});
        p->detail=p->text(" ",207,65,.32f,368,{180,202,237});
        p->cursor=surface(p->m_mainLayer,16,187,4,24,{88,250,207},3);
        for(int i=0;i<3;++i)p->key(i,67,187-44*i);
        for(int i=0;i<6;++i)p->key(i+3,190+140*(i%2),187-44*(i/2));
        for(int i=0;i<3;++i)p->key(i+9,78+129*i,32);
        p->refreshClips(0);p->schedule(schedule_selector(Studio::refreshClips),.25f);p->show();
    }
};
class Panel : public geode::Popup {
    CCLabelBMFont *state=nullptr,*mainLabel=nullptr,*account=nullptr,*hint=nullptr,*last=nullptr,*stats[3]{};
    CCMenuItemSpriteExtra *primaryBtn=nullptr,*siteBtn=nullptr,*clipBtn=nullptr;
    bool confirming=false;
    int displayed=-1;
    int mode=0;
    CCLabelBMFont* modeLabel=nullptr;
    CCLayerColor* fill=nullptr;
    CCLabelBMFont* updateLabel=nullptr;
    void updates(CCObject*){upgrade::Updates::open();}
    void cycle(CCObject*){mode=(mode+1)%3;tick(0);}
    void clips(CCObject*){Studio::openStudio();}
    CCMenuItemSpriteExtra *unlink=nullptr;
    CCLabelBMFont* label(std::string s,float x,float y,float scale,float width,ccColor3B color){
        auto l=CCLabelBMFont::create(s.c_str(),"bigFont.fnt");l->limitLabelWidth(width,scale,.12f);
        l->setColor(color);l->setPosition({x,y});m_mainLayer->addChild(l,4);return l;
    }
    CCMenuItemSpriteExtra* button(float x,float y,float w,const char* text,SEL_MenuHandler cb,bool primary=false){
        auto base=CCNode::create();base->setContentSize({w,31});
        bool studio=std::string_view(text)=="Clips";
        bool danger=std::string_view(text)=="Unlink";
        surface(base,w/2,15.5f,w,31,studio?ccc3(12,137,123):danger?ccc3(58,30,57):primary?ccc3(66,60,147):ccc3(36,48,82));
        auto l=CCLabelBMFont::create(text,"bigFont.fnt");
        l->setPosition({w/2,15.5f});l->limitLabelWidth(w-10,.4f,.14f);base->addChild(l,1);
        if(danger)l->setColor(ccc3(255,167,187));
        if(primary)mainLabel=l;
        if(std::string_view(text)=="Updates")updateLabel=l;
        if(std::string_view(text)=="Normal")modeLabel=l;
        auto b=CCMenuItemSpriteExtra::create(base,this,cb);
        b->setID("panel-"_spr+std::string(text));
        b->setPosition({x,y});m_buttonMenu->addChild(b);return b;
    }
    void tick(float){
        auto up=upgrade::phase==upgrade::Phase::installed?"Restart":upgrade::pending()?"Update!":"Updates";
        if(std::string_view(updateLabel->getString())!=up){updateLabel->setString(up);updateLabel->limitLabelWidth(69,.36f,.12f);}
        updateLabel->setColor(upgrade::pending()?ccc3(255,210,95):ccc3(128,235,255));
        bool linked=!token.empty(),waiting=!ticket.empty();
        if(!linked)confirming=false;
        account->setString(linked?("@"+who).c_str():"PRIVATE SYNC");
        account->limitLabelWidth(163,.43f,.12f);
        auto remaining=std::max(0LL,(expires-nowMs())/1000);
        std::string msg=confirming?"Disconnect this PC?":waiting?("Match   "+match):status;
        std::string detail=confirming?"Unlink again to confirm. Back to cancel.":waiting?
            ("Approve in your browser   /   "+std::to_string(remaining/60)+":"+(remaining%60<10?"0":"")+std::to_string(remaining%60)):
            linked?(paused?"New attempts stay local":"Classic attempts   /   Private stats only"):"Connect once with your GD Echo account";
        state->setString(msg.c_str());state->limitLabelWidth(349,.43f,.16f);
        state->setColor(confirming||paused||waiting?ccc3(255,207,123):linked&&verified?ccc3(97,247,207):ccc3(146,217,255));
        hint->setString(detail.c_str());hint->limitLabelWidth(354,.31f,.12f);
        auto& st=sessions[mode];
        modeLabel->setString(mode==0?"Normal":mode==1?"StartPos":"Practice");modeLabel->limitLabelWidth(91,.39f,.13f);
        if(displayed!=st.best){
            displayed=st.best;fill->stopAllActions();
            fill->runAction(CCEaseSineOut::create(CCScaleTo::create(.32f,st.best/100.f,1.f)));
        }
        last->setString(st.last.c_str());last->limitLabelWidth(354,.38f,.12f);
        std::string vals[]={std::to_string(st.deaths),std::to_string(st.best)+"%",std::to_string(st.clears)};
        for(int i=0;i<3;i++){stats[i]->setString(vals[i].c_str());stats[i]->limitLabelWidth(102,i==1?.82f:.61f,.14f);}
        primaryBtn->setPositionX(linked?256.f:317.f);
        siteBtn->setPositionX(linked?162.f:207.f);
        mainLabel->setString(confirming?"Back":linked?(paused?"Resume":"Pause sync"):waiting?"Browser":busy?"Wait...":"Connect");
        mainLabel->limitLabelWidth(89,.37f,.18f);
        clipBtn->setPositionX(linked?69.f:97.f);unlink->setVisible(linked);
    }
    void toggle(CCObject*){
        if(confirming){confirming=false;tick(0);return;}
        if(token.empty()){connectPC();return;}
        if(busy)return;
        try{
            if(!paused){std::ofstream flag(file("paused"));flag<<"1";flag.close();if(!flag)return;}
            else std::filesystem::remove(file("paused"));
            paused=!paused;status=paused?"Sync paused":"Connected";next=0;
        }catch(...){status="Check local storage";}
    }
    void off(CCObject*){
        if(busy||token.empty())return;
        if(!confirming){confirming=true;tick(0);return;}
        confirming=false;status="Disconnecting...";
        request("/device/revoke","{}",[](int code,matjson::Value&){if(code==200||code==401)forget();else status="Retry disconnect";});
    }
    void site(CCObject*){web::openLinkInBrowser(host+"/#statistics");}
public:
    static void showEcho(){
        load();
        auto p=new Panel();
        if(!p->init(414.f,278.f)){delete p;return;}
        p->autorelease();p->mode=lastMode;p->setID("session-panel"_spr);
        p->m_bgSprite->setColor(ccc3(12,18,37));
        surface(p->m_mainLayer,207,139,405,269,{12,18,37});
        p->label("GD",49,251,.59f,38,{247,250,255});
        p->label("ECHO",105,251,.59f,70,{100,255,220});
        p->button(185,251,78,"Updates",menu_selector(Panel::updates));
        p->account=p->label("PRIVATE SYNC",312,251,.42f,163,{177,191,255});
        p->label("This session",90,215,.44f,135,{226,234,255});
        p->label("Mode",248,215,.32f,48,{146,171,217});
        p->button(338,215,112,"Normal",menu_selector(Panel::cycle));
        const char* names[]={"Deaths","Best","Clears"};
        ccColor3B colors[]={{255,156,181},{104,255,218},{184,177,255}};
        float x[]={79,207,335};
        for(int i=0;i<3;++i){
            surface(p->m_mainLayer,x[i],162,120,61,i==1?ccc3(16,62,74):ccc3(29,40,70));
            p->label(names[i],x[i],180,.33f,100,colors[i]);
            p->stats[i]=p->label("0",x[i],154,.57f,102,{255,255,255});
        }
        auto track=CCLayerColor::create({50,66,99,255},372,4);
        track->setPosition({21,124});p->m_mainLayer->addChild(track,2);
        p->fill=CCLayerColor::create({90,246,203,255},372,4);
        p->fill->setScaleX(0);p->fill->setAnchorPoint({0,0});p->fill->setPosition({21,124});p->m_mainLayer->addChild(p->fill,3);
        p->last=p->label("",207,110,.38f,354,{222,231,255});
        surface(p->m_mainLayer,207,75,376,41,{21,31,55});
        p->state=p->label(status,207,83,.43f,349,{111,236,210});
        p->hint=p->label("",207,66,.31f,354,{189,202,226});
        p->clipBtn=p->button(69,31,99,"Clips",menu_selector(Panel::clips));
        p->siteBtn=p->button(162,31,75,"Stats",menu_selector(Panel::site));
        p->primaryBtn=p->button(256,31,100,"Connect",menu_selector(Panel::toggle),true);
        p->unlink=p->button(354,31,82,"Unlink",menu_selector(Panel::off));
        p->tick(0);p->schedule(schedule_selector(Panel::tick),.5f);p->show();
    }
};
}
class $modify(EchoMenu,MenuLayer){
    struct Fields { CCNode* news=nullptr; };
    void echoNews(float){
        if(m_fields->news)m_fields->news->setVisible(echo::upgrade::pending());
        if(!echo::upgrade::working()&&!echo::upgrade::pending())unschedule(schedule_selector(EchoMenu::echoNews));
    }
    bool init(){
        if(!MenuLayer::init())return false;

        echo::upgrade::check(true);
        auto circle=echo::echoButton(42);
        auto badge=CCNode::create();badge->setPosition({36,36});circle->addChild(badge,8);
        echo::surface(badge,0,0,17,17,{238,59,96});
        auto mark=CCLabelBMFont::create("!","bigFont.fnt");mark->setScale(.39f);badge->addChild(mark,2);
        m_fields->news=badge;badge->setVisible(echo::upgrade::pending());
        if(echo::upgrade::working())schedule(schedule_selector(EchoMenu::echoNews),.5f);
        auto b=CCMenuItemSpriteExtra::create(circle,this,menu_selector(EchoMenu::onEcho));
        b->setID("echo-connect"_spr);
        if(auto menu=typeinfo_cast<CCMenu*>(getChildByID("bottom-menu"));menu&&menu->getLayout()){menu->addChild(b);menu->updateLayout();}
        else {auto m=CCMenu::create();m->setID("home-fallback"_spr);m->setPosition({30,105});m->addChild(b);addChild(m,10);}
        echo::restorePreset();echo::Pump::start();echo::sync();return true;
    }
    void onEcho(CCObject*){schedule(schedule_selector(EchoMenu::echoNews),.5f);echo::Panel::showEcho();}
};

class $modify(EchoPause,PauseLayer){
    void customSetup(){
        PauseLayer::customSetup();
        auto layer=PlayLayer::get();
        if(!layer||layer->m_isPlatformer)return;
        auto icon=echo::echoButton(36);
        auto b=CCMenuItemSpriteExtra::create(icon,this,menu_selector(EchoPause::showPanel));
        b->setID("pause-studio"_spr);
        auto menu=typeinfo_cast<CCMenu*>(getChildByID("right-button-menu"));
        if(menu&&menu->getLayout()){menu->addChild(b);menu->updateLayout();}
        else{
            auto m=CCMenu::create();auto size=CCDirector::sharedDirector()->getWinSize();
            m->setID("pause-fallback"_spr);m->setPosition({size.width-32, size.height*.38f});m->addChild(b);addChild(m,25);
        }
    }
    void showPanel(CCObject*){echo::Studio::openStudio(true);}
};

class $modify(EchoInput,GJBaseGameLayer){
    void handleButton(bool down,int button,bool p1){
        if(button==1)clips::jump(down,!p1);
        GJBaseGameLayer::handleButton(down,button,p1);
    }
};

class $modify(EchoLayer, PlayLayer) {
    struct Fields {
        bool active=false,ended=false;
        int transitioning=0;
        int start=0, best=0, mode=0;
        double seconds=0;
        float hudTimer=0;
        long long session=nowMs();
        int seq=0,previous=0;
        CCLabelBMFont* badge=nullptr;
    };
    int echoMode(){return m_isPracticeMode ? 2 : m_startPosObject ? 1 : 0;}
    int echoPercent(){return std::clamp(static_cast<int>(getCurrentPercent()),0,99);}
    void echoFinish(int reason){
        auto f=m_fields.operator->();
        if (!f->active || !m_level) return;
        f->active=false;
        if(reason==0||f->ended||f->transitioning)return;
        f->ended=true;
        clips::finish(reason==2,f->mode==0&&f->best>f->previous,reason==2?100:f->best);
        if(f->badge)f->badge->setVisible(false);
        try {
            std::string name=m_level->m_levelName.c_str();
            for(auto& c:name) if((unsigned char)c<32) c=' ';
            if(name.empty()) name="Unnamed";
            echo::record(name,f->session,++f->seq,nowMs(),static_cast<int>(m_level->m_levelID),f->mode,f->start,reason==2?100:f->best,static_cast<long long>(f->seconds*1000),reason);
        } catch(...) { log::warn("GD Echo could not save this attempt"); }
    }
    void resetLevel(){
        auto f=m_fields.operator->();
        clips::cancel();
        ++f->transitioning;
        f->active=false;
        PlayLayer::resetLevel();
        f->ended=false;
        --f->transitioning;
    }
    void loadFromCheckpoint(CheckpointObject* cp){
        auto f=m_fields.operator->();
        clips::cancel();
        ++f->transitioning;
        f->active=false;
        PlayLayer::loadFromCheckpoint(cp);
        f->ended=false;
        --f->transitioning;
    }
    void postUpdate(float dt){
        PlayLayer::postUpdate(dt);
        if(m_isPlatformer || !m_level || !m_player1 || m_player1->m_isDead || m_levelEndAnimationStarted) return;
        auto f=m_fields.operator->();
        if(f->ended||f->transitioning)return;
        if(f->active && f->mode!=echoMode()){clips::cancel();f->active=false;}
        int p=echoPercent();
        if(!f->active){
            f->mode=echoMode();
            f->start=f->mode?p:0;
            f->active=true;
            f->seconds=0;
            f->best=f->start;
            f->previous=static_cast<int>(m_level->m_normalPercent);
            clips::begin(f->mode,f->start,static_cast<int>(m_level->m_levelID));
            if(clips::options.armed&&f->mode!=2&&!f->badge){
                auto b=CCLabelBMFont::create("REC","bigFont.fnt");
                b->setScale(.3f);b->setAnchorPoint({0,1});b->setPosition({7,CCDirector::sharedDirector()->getWinSize().height-7});
                b->setColor(ccc3(255,100,125));addChild(b,10000);f->badge=b;
            }
        }
        if(clips::options.armed)clips::tick();
        f->hudTimer-=dt;
        if(f->badge&&(!f->seconds||f->hudTimer<=0)){
            f->hudTimer=.1f;
            f->badge->setVisible(clips::options.armed&&f->mode!=2);
            auto label=clips::live()?(clips::micLive()?(clips::muted()?"REC / MUTED":"REC + MIC"):"REC"):"ARMED";
            if(std::string_view(f->badge->getString())!=label)f->badge->setString(label);
        }
        f->best=std::max(f->best,p);
        if(dt>0 && dt<1) f->seconds+=dt;
    }
    void destroyPlayer(PlayerObject* player,GameObject* cause){
        bool alive=player&&!player->m_isDead&&(player==m_player1||player==m_player2);
        PlayLayer::destroyPlayer(player,cause);
        if(alive && player->m_isDead && !m_levelEndAnimationStarted) echoFinish(1);
    }
    void levelComplete(){ echoFinish(2); PlayLayer::levelComplete(); }
    void onQuit(){ clips::cancel();m_fields->active=false;m_fields->ended=true; PlayLayer::onQuit(); }
};
