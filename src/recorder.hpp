#pragma once
#include <string>
namespace clips {
struct Options {
    bool armed=false, mic=false, inputs=false;
    int clean=1,gain=100,game=70;
    std::wstring input;
    int height=720, fps=60, length=60, policy=0, threshold=80;
};
inline Options options;
std::string status();
void begin(int mode,int start,int level);
void finish(bool clear,bool personal,int end);
void cancel();
void tick();
void jump(bool down,bool second);
bool live();
void nextInput();
std::string inputName();
bool micLive();
void toggleMute();
bool muted();
void saveNow(int end);
void folder();
void preview();
}
