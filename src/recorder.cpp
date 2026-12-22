#define NOMINMAX
#include "recorder.hpp"
#include "voice.hpp"
#include <propsys.h>
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <wrl.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <memory>
#include <vector>
#include <stdexcept>
#include <cstdio>
namespace clips {
using winrt::check_hresult;
using winrt::com_ptr;
using namespace winrt::Windows::Graphics::Capture;
namespace dx = winrt::Windows::Graphics::DirectX;
namespace fs = std::filesystem;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
struct Press { long long ms; bool down,second; };
struct Take {
    Options opt;
    HWND window{};
    int mode=0,start=0,level=0,end=0;
    std::atomic<bool> mute=false,stop=false,save=false,started=false,failed=false;
    Clock::time_point origin;
    std::vector<Press> events;
    bool held[2]{};
};
struct State {
    std::mutex guard,encoder;
    std::condition_variable wake;
    std::shared_ptr<Take> pending;
    bool running=false;
    std::string message="Ready to arm";
    fs::path last;
    std::shared_ptr<Take> current;
};
static State& state(){static auto s=new State;return *s;}
static void note(std::string text){std::lock_guard lock(state().guard);state().message=text;}
std::string status(){std::lock_guard lock(state().guard);return state().message;}
static fs::path directory(){
    auto root=_wgetenv(L"LOCALAPPDATA");
    if(!root)throw std::runtime_error("No local folder");
    auto p=fs::path(root)/L"GDEcho"/L"Clips";
    fs::create_directories(p);return p;
}
static void openLocal(fs::path p){
    if((INT_PTR)ShellExecuteW(nullptr,L"open",p.c_str(),nullptr,nullptr,SW_SHOWNORMAL)<=32)note("Cannot open clip or folder");
}
void folder(){try{openLocal(directory());}catch(...){note("Cannot open folder");}}
void preview(){
    fs::path p;
    {std::lock_guard lock(state().guard);p=state().last;}
    if(p.empty())folder();else openLocal(p);
}
struct Activated final: Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler,Microsoft::WRL::FtmBase> {
    HANDLE done=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    HRESULT result=E_FAIL;
    com_ptr<IAudioClient> client;
    ~Activated(){if(done)CloseHandle(done);}
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        com_ptr<IUnknown> obj;
        HRESULT hr=op->GetActivateResult(&result,obj.put());
        if(FAILED(hr))result=hr;
        if(SUCCEEDED(result)&&obj)result=obj->QueryInterface(__uuidof(IAudioClient),client.put_void());
        SetEvent(done);return S_OK;
    }
};
static std::string selected="Windows default";
std::string inputName(){return selected;}
void nextInput(){
    try{
        HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        struct Cleanup{bool owned;~Cleanup(){if(owned)CoUninitialize();}} cleanup{SUCCEEDED(hr)};
        com_ptr<IMMDeviceEnumerator> devices;
        check_hresult(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,__uuidof(IMMDeviceEnumerator),devices.put_void()));
        com_ptr<IMMDeviceCollection> list;
        check_hresult(devices->EnumAudioEndpoints(eCapture,DEVICE_STATE_ACTIVE,list.put()));
        UINT count=0;check_hresult(list->GetCount(&count));
        bool pick=options.input.empty();
        for(UINT i=0;i<count;i++){
            com_ptr<IMMDevice> d;check_hresult(list->Item(i,d.put()));
            LPWSTR ptr=nullptr;check_hresult(d->GetId(&ptr));
            std::wstring id=ptr;CoTaskMemFree(ptr);
            if(!pick){pick=id==options.input;continue;}
            com_ptr<IPropertyStore> props;check_hresult(d->OpenPropertyStore(STGM_READ,props.put()));
            const PROPERTYKEY key={{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
            PROPVARIANT name{};std::string label="Mic "+std::to_string(i+1);
            if(SUCCEEDED(props->GetValue(key,&name))&&name.vt==VT_LPWSTR&&name.pwszVal){
                auto text=winrt::to_string(winrt::hstring(name.pwszVal));
                if(!text.empty())label=text;
            }
            PropVariantClear(&name);
            for(auto& c:label)if((unsigned char)c>=127||c<32)c=' ';
            selected=label.substr(0,55);options.input=id;return;
        }
        selected="Windows default";options.input.clear();
    }catch(...){note("Cannot list microphones");}
}
struct Audio {
    com_ptr<IAudioClient> client;
    com_ptr<IAudioCaptureClient> capture;
    std::deque<short> samples;
    void init(bool mic,std::wstring const& input=L""){
        if(mic){
            com_ptr<IMMDeviceEnumerator> devices;
            check_hresult(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,__uuidof(IMMDeviceEnumerator),devices.put_void()));
            com_ptr<IMMDevice> device;
            if(input.empty())check_hresult(devices->GetDefaultAudioEndpoint(eCapture,eConsole,device.put()));
            else check_hresult(devices->GetDevice(input.c_str(),device.put()));
            check_hresult(device->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,client.put_void()));
        }else{
            AUDIOCLIENT_ACTIVATION_PARAMS params{};
            params.ActivationType=AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
            params.ProcessLoopbackParams.TargetProcessId=GetCurrentProcessId();
            params.ProcessLoopbackParams.ProcessLoopbackMode=PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
            PROPVARIANT v{};v.vt=VT_BLOB;v.blob.cbSize=sizeof(params);v.blob.pBlobData=(BYTE*)&params;
            auto handler=Microsoft::WRL::Make<Activated>();
            com_ptr<IActivateAudioInterfaceAsyncOperation> op;
            check_hresult(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,__uuidof(IAudioClient),&v,handler.Get(),op.put()));
            if(WaitForSingleObject(handler->done,3000)!=WAIT_OBJECT_0)throw std::runtime_error("Game audio timeout");
            check_hresult(handler->result);client=handler->client;
            if(!client)throw std::runtime_error("No game audio");
        }
        WAVEFORMATEX format{WAVE_FORMAT_PCM,2,48000,192000,4,16,0};
        DWORD flags=AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM|(mic?0:AUDCLNT_STREAMFLAGS_LOOPBACK);
        check_hresult(client->Initialize(AUDCLNT_SHAREMODE_SHARED,flags,2000000,0,&format,nullptr));
        check_hresult(client->GetService(__uuidof(IAudioCaptureClient),capture.put_void()));
        check_hresult(client->Start());
    }
    void read(){
        if(!capture)return;
        UINT32 count=0;
        for(int n=0;n<64;++n){
            check_hresult(capture->GetNextPacketSize(&count));if(!count)break;
            BYTE* bytes=nullptr;DWORD flags=0;
            check_hresult(capture->GetBuffer(&bytes,&count,&flags,nullptr,nullptr));
            if(flags&AUDCLNT_BUFFERFLAGS_SILENT)samples.insert(samples.end(),count*2,0);
            else if(bytes)samples.insert(samples.end(),(short*)bytes,(short*)bytes+2*count);
            check_hresult(capture->ReleaseBuffer(count));
        }
        while(samples.size()>24000)samples.pop_front();
    }
    int pop(){if(samples.empty())return 0;int s=samples.front();samples.pop_front();return s;}
    void close(){if(client)client->Stop();capture=nullptr;client=nullptr;}
    ~Audio(){close();}
};
// Older Windows builds and SDKs may lack the capture interval property.
template<class Session> static void paceCapture(Session const& session,int fps){
    auto interval=winrt::Windows::Foundation::TimeSpan{10000000/fps};
    if constexpr(requires { session.MinUpdateInterval(interval); }){
        try{
            if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession",L"MinUpdateInterval"))
                session.MinUpdateInterval(interval);
        }catch(winrt::hresult_error const&){}
    }
}
struct Video {
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    com_ptr<ID3D11Texture2D> copy;
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    int w,h,sw,sh;
    std::vector<BYTE> pixels;
    std::vector<int> offsets;
    void init(HWND hwnd,int height,int fps){
        if(!GraphicsCaptureSession::IsSupported())throw std::runtime_error("Window capture unsupported");
        auto factory=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        check_hresult(factory->CreateForWindow(hwnd,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));
        auto size=item.Size();sw=size.Width;sh=size.Height;
        if(sw<16||sh<16)throw std::runtime_error("Restore game window");
        h=height;w=std::clamp((sw*h/sh)&~1,128,3840);
        check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        com_ptr<IInspectable> wrap;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),wrap.put()));
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(wrap.as<dx::Direct3D11::IDirect3DDevice>(),dx::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        paceCapture(session,fps);
        session.StartCapture();
    }
    void frame(){
        auto f=pool.TryGetNextFrame();if(!f)return;
        auto size=f.ContentSize();
        if(size.Width!=sw||size.Height!=sh)throw std::runtime_error("Window resized - retry");
        auto surface=f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> src;
        check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D),src.put_void()));
        if(!copy){
            D3D11_TEXTURE2D_DESC d{};src->GetDesc(&d);
            if(d.Width<(UINT)sw||d.Height<(UINT)sh)throw std::runtime_error("Invalid frame");
            d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.BindFlags=d.MiscFlags=0;
            check_hresult(device->CreateTexture2D(&d,nullptr,copy.put()));
            pixels.resize(w*h*3/2);
            offsets.resize(w);
            for(int x=0;x<w;x++)offsets[x]=4*(x*sw/w);
        }
        context->CopyResource(copy.get(),src.get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check_hresult(context->Map(copy.get(),0,D3D11_MAP_READ,0,&map));
        // Convert BGRA to limited-range BT.601 NV12 for the H.264 encoder.
        for(int y=0;y<h;y++){
            auto row=(BYTE*)map.pData+(y*sh/h)*map.RowPitch;
            for(int x=0;x<w;x++){
                auto p=row+offsets[x];
                int b=p[0],g=p[1],r=p[2];
                pixels[y*w+x]=16+((66*r+129*g+25*b+128)>>8);
                if(((x|y)&1)==0){
                    auto uv=pixels.data()+w*h+(y/2)*w+x;
                    uv[0]=128+((-38*r-74*g+112*b+128)>>8);
                    uv[1]=128+((112*r-94*g-18*b+128)>>8);
                }
            }
        }
        context->Unmap(copy.get(),0);
    }
    void close(){if(session){session.Close();session=nullptr;}if(pool){pool.Close();pool=nullptr;}}
    ~Video(){try{close();}catch(...){}}
};
static com_ptr<IMFMediaType> media(GUID major,GUID sub){
    com_ptr<IMFMediaType> t;check_hresult(MFCreateMediaType(t.put()));
    check_hresult(t->SetGUID(MF_MT_MAJOR_TYPE,major));check_hresult(t->SetGUID(MF_MT_SUBTYPE,sub));return t;
}
struct Writer{
    com_ptr<IMFSinkWriter> sink;
    DWORD video=0,audio=0;
    void init(fs::path const& path,int w,int h,int fps){
        com_ptr<IMFAttributes> attrs;check_hresult(MFCreateAttributes(attrs.put(),2));
        check_hresult(attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE));
        check_hresult(MFCreateSinkWriterFromURL(path.c_str(),nullptr,attrs.get(),sink.put()));
        auto videoType=[&](GUID sub){
            auto t=media(MFMediaType_Video,sub);
            check_hresult(t->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive));
            check_hresult(MFSetAttributeSize(t.get(),MF_MT_FRAME_SIZE,w,h));
            check_hresult(MFSetAttributeRatio(t.get(),MF_MT_FRAME_RATE,fps,1));
            check_hresult(MFSetAttributeRatio(t.get(),MF_MT_PIXEL_ASPECT_RATIO,1,1));return t;
        };
        auto v=videoType(MFVideoFormat_H264);
        check_hresult(v->SetUINT32(MF_MT_AVG_BITRATE,std::clamp(w*h*(fps/10),3000000,35000000)));
        check_hresult(sink->AddStream(v.get(),&video));
        auto audioType=[](GUID sub,int rate){
            auto t=media(MFMediaType_Audio,sub);
            check_hresult(t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2));
            check_hresult(t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,48000));
            check_hresult(t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16));
            check_hresult(t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,rate));return t;
        };
        auto a=audioType(MFAudioFormat_AAC,24000);
        check_hresult(a->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE,0));
        check_hresult(sink->AddStream(a.get(),&audio));
        auto pcm=audioType(MFAudioFormat_PCM,192000);
        check_hresult(pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,4));
        check_hresult(sink->SetInputMediaType(video,videoType(MFVideoFormat_NV12).get(),nullptr));
        check_hresult(sink->SetInputMediaType(audio,pcm.get(),nullptr));
        check_hresult(sink->BeginWriting());
    }
    void put(DWORD stream,const void* data,DWORD bytes,LONGLONG time,LONGLONG duration){
        com_ptr<IMFMediaBuffer> b;check_hresult(MFCreateMemoryBuffer(bytes,b.put()));
        BYTE* p=nullptr;check_hresult(b->Lock(&p,nullptr,nullptr));
        memcpy(p,data,bytes);check_hresult(b->Unlock());check_hresult(b->SetCurrentLength(bytes));
        com_ptr<IMFSample> sample;check_hresult(MFCreateSample(sample.put()));
        check_hresult(sample->AddBuffer(b.get()));check_hresult(sample->SetSampleTime(time));check_hresult(sample->SetSampleDuration(duration));
        check_hresult(sink->WriteSample(stream,sample.get()));
    }
};
// Remux at a clean point, without decoding the movie or duplicating frames.
static long long tail(fs::path const& src,fs::path const& dst,long long target){
    com_ptr<IMFSourceReader> reader;check_hresult(MFCreateSourceReaderFromURL(src.c_str(),nullptr,reader.put()));
    com_ptr<IMFSinkWriter> out;check_hresult(MFCreateSinkWriterFromURL(dst.c_str(),nullptr,nullptr,out.put()));
    DWORD tracks[2]{},vid=2;
    for(DWORD i=0;i<2;i++){
        com_ptr<IMFMediaType> type;check_hresult(reader->GetCurrentMediaType(i,type.put()));
        GUID major{};check_hresult(type->GetGUID(MF_MT_MAJOR_TYPE,&major));if(major==MFMediaType_Video)vid=i;
        check_hresult(out->AddStream(type.get(),&tracks[i]));
        check_hresult(out->SetInputMediaType(tracks[i],type.get(),nullptr));
    }
    check_hresult(out->BeginWriting());
    PROPVARIANT seek{};seek.vt=VT_I8;seek.hVal.QuadPart=target;
    check_hresult(reader->SetCurrentPosition(GUID_NULL,seek));
    LONGLONG base=-1;
    bool eos[2]{};
    while(!eos[0]||!eos[1]){
        DWORD stream=0,flags=0;LONGLONG ts=0;com_ptr<IMFSample> sample;
        check_hresult(reader->ReadSample(MF_SOURCE_READER_ANY_STREAM,0,&stream,&flags,&ts,sample.put()));
        if(stream>1||(flags&MF_SOURCE_READERF_ERROR))throw std::runtime_error("Cannot trim clip");
        if(flags&MF_SOURCE_READERF_ENDOFSTREAM){eos[stream]=true;check_hresult(reader->SetStreamSelection(stream,FALSE));continue;}
        if(!sample)continue;
        if(base<0){
            if(stream!=vid||!MFGetAttributeUINT32(sample.get(),MFSampleExtension_CleanPoint,0))continue;
            base=ts;
        }
        if(ts<base)continue;
        check_hresult(sample->SetSampleTime(ts-base));
        UINT64 dts=0;if(SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp,&dts)))
            sample->SetUINT64(MFSampleExtension_DecodeTimestamp,dts>UINT64(base)?dts-base:0);
        check_hresult(out->WriteSample(tracks[stream],sample.get()));
    }
    if(base<0)throw std::runtime_error("No keyframe");
    check_hresult(out->Finalize());return base;
}
struct Scratch{
    fs::path path;
    ~Scratch(){std::error_code ec;fs::remove(path,ec);}
};
static void run(Take& take,const char*& stage){
    auto const opt=take.opt;
    stage="Check clip storage";
    auto dir=directory();
    if(fs::space(dir).available<536870912)throw std::runtime_error("Less than 512 MB free");
    auto key=std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    Scratch tmp{dir/("pending-"+key+".mp4")},cut{dir/("cut-"+key+".mp4")};
    Video screen;Audio game,mic;Writer writer;
    stage="Game capture failed";screen.init(take.window,opt.height,opt.fps);
    if(take.stop)return;
    stage="Try 720p / 30 FPS";writer.init(tmp.path,screen.w,screen.h,opt.fps);
    if(take.stop)return;
    stage="Game audio failed";game.init(false);
    if(opt.mic&&!take.stop){stage="Check mic permission";mic.init(true,opt.input);}
    stage="No GD frames";
    for(int i=0;i<200&&!take.stop&&screen.pixels.empty();i++){
        screen.frame();if(screen.pixels.empty())std::this_thread::sleep_for(5ms);
    }
    if(take.stop)return;
    if(screen.pixels.empty())throw std::runtime_error("No video frames");
    game.read();mic.read();game.samples.clear();mic.samples.clear();
    take.origin=Clock::now();take.started=true;
    LONGLONG nextVideo=0,audioFrames=0,elapsed=0,checkSpace=0;
    const LONGLONG period=10000000/opt.fps;
    VoiceMix mixer;
    VoiceMix::Block mix{},voice{};
    auto flushAudio=[&](LONGLONG until){
        while((audioFrames+480)*10000000/48000<=until){
            for(int i=0;i<960;i++){mix[i]=short(game.pop());voice[i]=short(mic.pop());}
            mixer.render(mix,voice,opt.clean,opt.gain,opt.game,!opt.mic||take.mute.load());
            writer.put(writer.audio,mix.data(),1920,audioFrames*10000000/48000,100000);
            audioFrames+=480;
        }
    };
    stage="Recording error";
    while(!take.stop){
        if(GetForegroundWindow()!=take.window||IsIconic(take.window))throw std::runtime_error("Focus lost - take discarded");
        elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-take.origin).count()/100;
        if(elapsed>checkSpace){
            if(fs::space(dir).available<268435456)throw std::runtime_error("Disk nearly full");
            checkSpace=elapsed+20000000;
        }
        game.read();mic.read();
        if(elapsed>=nextVideo){
            screen.frame();
            writer.put(writer.video,screen.pixels.data(),(DWORD)screen.pixels.size(),elapsed,period);
            nextVideo=(elapsed/period+1)*period;
        }
        // Allow up to 50 ms of device packet jitter before inserting silence.
        flushAudio(elapsed-500000);
        // Skip missed video slots instead of chasing them with a burst of encodes.
        auto now=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-take.origin).count()/100;
        if(now>nextVideo)nextVideo=(now/period+1)*period;
        std::this_thread::sleep_for(std::chrono::microseconds(std::clamp<long long>((nextVideo-now)/10,500,5000)));
    }
    if(take.save){game.read();mic.read();flushAudio(elapsed);}
    screen.close();game.close();mic.close();
    if(!take.save)return;
    stage="Cannot finish MP4";
    check_hresult(writer.sink->Finalize());writer.sink=nullptr;
    long long base=0;
    auto path=tmp.path;
    if(opt.length&&elapsed>opt.length*10000000LL){
        stage="Cannot trim MP4";
        base=tail(tmp.path,cut.path,elapsed-opt.length*10000000LL);
        path=cut.path;
    }
    auto prefix="GD-"+std::to_string(take.level)+"-"+std::to_string(take.start)+"-"+std::to_string(take.end)+"-"+key;
    auto output=dir/(prefix+".mp4");
    fs::rename(path,output);
    if(opt.inputs){
        std::ofstream file(dir/(prefix+".json"));
        file<<"{\"version\":1,\"events\":[";
        bool first=true,held[2]{};
        auto emit=[&](long long t,bool down,bool second){
            if(!first)file<<",";
            first=false;file<<"["<<t<<","<<int(down)<<","<<int(second)<<"]";
        };
        for(auto e:take.events)if(e.ms<base/10000)held[e.second]=e.down;
        for(int i=0;i<2;i++)if(held[i])emit(0,true,i);
        for(auto e:take.events)if(e.ms>=base/10000)emit(e.ms-base/10000,e.down,e.second);
        file<<"]}";
    }
    {std::lock_guard lock(state().guard);state().last=output;state().message="Saved - Preview to watch";}
}
static void worker(std::shared_ptr<Take> t){
    if(t->stop){if(t->save)note("Take too short");return;}
    const char* stage="Media startup failed";
    bool apartment=false,mf=false;
    try{
        winrt::init_apartment(winrt::apartment_type::multi_threaded);apartment=true;
        check_hresult(MFStartup(MF_VERSION));mf=true;
        run(*t,stage);
        if(t->save&&!t->started)note("Take ended before ready");
    }catch(winrt::hresult_error const& err){
        char msg[100]{};std::snprintf(msg,sizeof(msg),"%s %08X",stage,(unsigned)err.code().value);
        note(msg);t->failed=true;
    }catch(std::runtime_error const& e){note(e.what());t->failed=true;}
    catch(...){note(stage);t->failed=true;}
    if(mf)MFShutdown();
    if(apartment)winrt::uninit_apartment();
}
// One active capture and at most one waiting attempt, even during reset spam.
// The lock is released before touching devices, encoding or saving a clip.
static void drain(){
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    auto& s=state();
    std::unique_lock lock(s.encoder);
    for(;;){
        if(!s.wake.wait_for(lock,3s,[&]{return bool(s.pending);})){
            s.running=false;
            return;
        }
        auto t=std::move(s.pending);
        lock.unlock();
        worker(std::move(t));
        lock.lock();
    }
}
void cancel(){
    auto t=state().current;if(!t)return;
    t->stop=true;state().current.reset();
}
void begin(int mode,int start,int level){
    cancel();if(!options.armed||mode==2)return;
    HWND hwnd=GetForegroundWindow();DWORD pid=0;
    if(!hwnd||!GetWindowThreadProcessId(hwnd,&pid)||pid!=GetCurrentProcessId())return;
    try{
        auto t=std::make_shared<Take>();t->opt=options;t->window=hwnd;
        t->mode=mode;t->start=start;t->level=level;
        state().current=t;
        auto& s=state();
        std::lock_guard lock(s.encoder);
        s.pending=t;
        if(!s.running){
            std::thread(drain).detach();
            s.running=true;
        }else s.wake.notify_one();
    }catch(...){cancel();options.armed=false;note("Cannot start recorder");}
}
bool live(){auto t=state().current;return t&&t->started&&!t->stop&&!t->failed;}
bool micLive(){auto t=state().current;return t&&t->opt.mic&&live();}
bool muted(){auto t=state().current;return t&&t->mute.load();}
void toggleMute(){auto t=state().current;if(t&&micLive())t->mute=!t->mute.load();}
void saveNow(int end){
    auto t=state().current;
    if(!t||!live()){note("No live take");return;}
    t->end=end;t->save=true;note("Saving clip");cancel();
}
void finish(bool clear,bool personal,int end){
    auto t=state().current;if(!t)return;
    if(t->failed){options.armed=false;cancel();return;}
    t->end=end;
    if(clear||(t->opt.policy==1&&personal)||(t->opt.policy==2&&end>=t->opt.threshold)){
        t->save=true;note("Saving clip");
    }
    cancel();
}
void tick(){
    auto const& t=state().current;if(!t)return;
    if(t->failed){options.armed=false;cancel();return;}
    if(GetForegroundWindow()!=t->window){cancel();options.armed=false;note("Focus lost - rearm");return;}
    bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
    if(f8&&t->started&&!t->save.exchange(true))note("Marked for saving");
}
void jump(bool down,bool second){
    auto t=state().current;
    if(!t||!t->opt.inputs||!live()||t->held[second]==down||t->events.size()>=200000)return;
    t->held[second]=down;
    auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-t->origin).count();
    t->events.push_back({ms,down,second});
}
}
