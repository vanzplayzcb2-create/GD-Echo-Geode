namespace upgrade {
// Only our public repository is trusted. The feed cannot supply a URL, path or command.
constexpr char root[]="https://raw.githubusercontent.com/vanzplayzcb2-create/GD-Echo-Geode/main/";
constexpr char current[]=ECHO_VERSION;
enum class Phase { idle, checking, ready, downloading, installed, failed, manual };
struct Release { std::string version,hash,first,second; };
Release offer;
Phase phase=Phase::idle;
std::string message="Check for a new version";
bool launched=false;
bool enabled(){return Mod::get()->getSavedValue<bool>("check-updates",true);}
bool pending(){return phase==Phase::ready||phase==Phase::installed||phase==Phase::manual;}
bool working(){return phase==Phase::checking||phase==Phase::downloading;}
void check(bool startup=false){
    if(startup){
        if(launched)return;
        launched=true;
        if(!enabled())return;
    }
    if(working()||phase==Phase::installed||PlayLayer::get())return;
    phase=Phase::checking;message="Checking GitHub...";offer={};
    web::WebRequest req;
    req.followRedirects(false).timeout(asp::Duration::fromSecs(12));
    async::spawn(req.get(std::string(root)+"updates/windows.json"),[](web::WebResponse r){
        try{
            if(r.code()!=200||r.data().size()>4096)throw std::runtime_error("Offline");
            auto j=r.json().unwrapOr(matjson::Value{});
            auto field=[&](char const* key){return j[key].asString().unwrapOr("");};
            Release candidate{field("version"),field("sha256"),field("first"),field("second")};
            if(field("id")!="okad8m.gdecho"||!validHash(candidate.hash)||
               candidate.first.size()>70||candidate.second.size()>70)
                throw std::runtime_error("Bad release");
            if(parse(candidate.version)<=parse(current)){
                message="You are up to date";phase=Phase::idle;return;
            }
            offer=candidate;
            if(field("gd")!="2.2091"||field("geode")!="6.1.0"){
                phase=Phase::manual;message="Check compatibility on the website";return;
            }
            message="Available  /  "+offer.version;phase=Phase::ready;
        }catch(...){phase=Phase::failed;message="Check failed. Try again later.";}
    });
}
bool looksRight(Bytes const& bytes,std::string const& version){
    auto zip=geode::utils::file::Unzip::create(geode::ByteSpan(bytes.data(),bytes.size()));
    if(!zip)return false;
    auto archive=std::move(zip).unwrap();
    if(!archive.hasEntry("okad8m.gdecho.dll"))return false;
    auto meta=archive.extract("mod.json");
    if(!meta||meta.unwrap().size()>65536)return false;
    auto raw=std::move(meta).unwrap();
    auto j=matjson::parse(std::string(raw.begin(),raw.end())).unwrapOr(matjson::Value{});
    return j["id"].asString().unwrapOr("")=="okad8m.gdecho"&&j["version"].asString().unwrapOr("")==version&&
           j["gd"]["win"].asString().unwrapOr("")=="2.2091"&&j["geode"].asString().unwrapOr("")=="6.1.0";
}
void install(){
    if(phase!=Phase::ready||PlayLayer::get())return;
    phase=Phase::downloading;message="Downloading "+offer.version;
    web::WebRequest req;
    req.followRedirects(false).timeout(asp::Duration::fromSecs(45));
    auto url=std::string(root)+"downloads/"+offer.version+"/okad8m.gdecho.geode";
    async::spawn(req.get(url),[release=offer](web::WebResponse r){
        if(PlayLayer::get()){phase=Phase::ready;message="Back in menu? Retry update.";return;}
        if(r.code()!=200||r.data().empty()||r.data().size()>limit){
            phase=Phase::failed;message="Download failed. Check again.";return;
        }
        message="Verifying and backing up...";
        try{
            auto path=std::filesystem::u8path(Mod::get()->getPackagePath().string());
            std::thread([path,release,data=std::move(r).data()]{
                std::string result;
                try{
                    if(parse(release.version)<=parse(current)||digest(data)!=release.hash||
                       !looksRight(data,release.version))throw std::runtime_error("Invalid download");
                    auto old=readPackage(path);
                    if(!looksRight(old,current))throw std::runtime_error("Wrong installed version");
                    replacePackage(path,old,data,release.hash);
                }catch(std::runtime_error const& err){
                    result=std::string_view(err.what())=="Restore the .bak in geode/mods"?err.what():"Update failed. Check again or use website.";
                }catch(...){result="Could not install. Use website.";}
                geode::Loader::get()->queueInMainThread([result]{
                    phase=result.empty()?Phase::installed:Phase::failed;
                    message=result.empty()?"Installed! Restart Geometry Dash.":result;
                });
            }).detach();
        }catch(...){phase=Phase::failed;message="Could not start update";}
    });
}
class Updates : public geode::Popup {
    CCLabelBMFont *statusText=nullptr,*first=nullptr,*second=nullptr,*go=nullptr,*automatic=nullptr;
    CCLabelBMFont* line(const char* str,float y,float scale,ccColor3B color){
        auto l=CCLabelBMFont::create(str,"bigFont.fnt");
        l->setColor(color);l->setPosition({182,y});l->limitLabelWidth(326,scale,.12f);
        m_mainLayer->addChild(l,3);return l;
    }
    CCLabelBMFont* button(int tag,float x,float y,float w,ccColor3B color){
        auto n=CCNode::create();n->setContentSize({w,31});
        surface(n,w/2,15.5f,w,31,color);
        auto l=CCLabelBMFont::create(" ","bigFont.fnt");l->setPosition({w/2,15.5f});n->addChild(l,1);
        auto b=CCMenuItemSpriteExtra::create(n,this,menu_selector(Updates::action));
        b->setID("update-action-"_spr+std::to_string(tag));b->setTag(tag);b->setPosition({x,y});
        m_buttonMenu->addChild(b);return l;
    }
    void action(CCObject* sender){
        int tag=static_cast<CCNode*>(sender)->getTag();
        if(tag==1)Mod::get()->setSavedValue("check-updates",!enabled());
        else if(tag==2||phase==Phase::manual)web::openLinkInBrowser(host+"/download");
        else if(phase==Phase::ready)install();
        else if(phase==Phase::installed){onClose(nullptr);return;}
        else check();
        refresh(0);
    }
    void refresh(float){
        auto set=[](CCLabelBMFont* l,std::string const& str,float w,float scale){
            if(std::string_view(l->getString())==str)return;
            l->setString(str.c_str());l->limitLabelWidth(w,scale,.12f);
        };
        set(statusText,message,324,.48f);
        set(first,offer.version.empty()?"Checks GitHub once at startup.":offer.first,322,.34f);
        set(second,offer.version.empty()?"Only Update now replaces the mod.":offer.second,322,.34f);
        set(go,working()?"Please wait":phase==Phase::installed?"Done":phase==Phase::ready?"Update now":
            phase==Phase::manual?"View requirements":"Check now",140,.41f);
        set(automatic,enabled()?"Auto check ON":"Auto check OFF",140,.36f);
    }
public:
    static void open(){
        auto p=new Updates();if(!p->init(364,244)){delete p;return;}
        p->autorelease();p->setID("echo-updates"_spr);
        p->m_bgSprite->setColor(ccc3(12,18,37));
        surface(p->m_mainLayer,182,122,354,234,{12,18,37});
        p->line("ECHO   /   " ECHO_VERSION,218,.5f,{242,247,255});
        p->statusText=p->line(" ",187,.48f,{100,255,220});
        surface(p->m_mainLayer,182,145,332,49,{26,40,68});
        p->first=p->line(" ",155,.34f,{221,236,255});
        p->second=p->line(" ",136,.34f,{194,211,242});
        p->line("Wait for Installed before closing GD.",106,.30f,{180,195,227});
        p->go=p->button(0,99,76,155,{12,137,123});
        p->automatic=p->button(1,265,76,155,{59,57,119});
        auto site=p->button(2,182,33,154,{36,48,82});
        site->setString("Download page");site->limitLabelWidth(138,.36f,.12f);
        p->refresh(0);p->schedule(schedule_selector(Updates::refresh),.25f);p->show();
    }
};
}
