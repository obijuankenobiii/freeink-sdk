#!/usr/bin/env python3
"""Run production DU/quality/sleep handoffs with recording scan and RAM adapters."""
from pathlib import Path
import subprocess,tempfile
p=Path(__file__).resolve();s=(p.parents[2]/'src/driver/EpdiyDriver.cpp').read_text()
def part(a,b):
 i=s.index(a);return s[i:s.index(b,i)]
code=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
struct EpdRect{int16_t x,y,width,height;};
struct EpdWaveformPhases{int phases=48;} phase;
static const EpdWaveformPhases* ranges[]={&phase};
struct EpdWaveformMode{const EpdWaveformPhases** range_data=ranges;} wfMode;
static const EpdWaveformMode* modes[]={&wfMode};
struct EpdWaveform{const EpdWaveformMode** mode_data=modes;};
static EpdWaveform MY_WAVEFORM,duWave,fastWave,grayWave;
static uint8_t front[8],back[8],observedBack[8],diff[16],columns[2];static bool lines[4];
struct State{uint8_t* front_fb=front;uint8_t* back_fb=back;uint8_t* difference_fb=diff;
 bool* dirty_lines=lines;uint8_t* dirty_columns=columns;const EpdWaveform* waveform=nullptr;}g_hl;
struct Geometry{uint16_t width=4,height=4;uint32_t bufferSize=2;};
using PanelGeometry=Geometry;
struct Driver{Geometry geometry(){return {};}};
static Driver& epdiyDriver(){static Driver d;return d;}
enum class RefreshMode{Full,Half,Fast};
static bool g_started=true,g_forceAllPixels,g_resyncPending,g_firstFrameAllPixels,g_forceNextFrameFull;
static bool g_basePending,g_glassMatchesFront=true,g_deepInk,g_builtinInk;
static RefreshMode g_baseMode=RefreshMode::Fast;
static bool g_powered,locked,skip=true,powerGood=true,asyncDrained,g_tuned;
constexpr uint8_t kHighQualityGrayLight=10;
constexpr uint8_t kGrayLight=5;
constexpr uint8_t kInkLevel[16]={15,14,13,12,10,9,8,7,6,5,4,3,2,2,1,0};
static size_t committed;static bool allWindow;
static int g_powerLock,g_powerOffTimer;static int64_t nowUs;
static std::string calls;static bool failQuality;static unsigned duFailures;
enum EpdDrawError{EPD_DRAW_SUCCESS=0,EPD_DRAW_EMPTY_LINE_QUEUE=1,FAILED=2};
enum EpdDrawMode{MODE_GC16=2,MODE_DU=1,MODE_GL16=5,MODE_PACKING_1PPB_DIFFERENCE=0x100,MODE_SKIP_UNCHANGED=0x200};
#define portMAX_DELAY 0
#define LOG_ERR(...) ((void)0)
#define LOG_INF(tag, ...) ((void)std::printf(__VA_ARGS__))
struct Logger{template<class... A>void printf(const char*,A...){}} logger;
#define INX_SERIAL logger
static void xSemaphoreTake(int,int){assert(!locked);locked=true;}
static void xSemaphoreGive(int){assert(locked);locked=false;}
static void esp_timer_stop(int){}
static int64_t esp_timer_get_time(){return nowUs;}
static unsigned millis(){return 0;}
static void epd_poweron(){assert(locked);calls+='+';}
static void epd_poweroff(){assert(locked);calls+='-';}
namespace metalioplus{static bool panelPowerGood(){return powerGood;}}
static int epd_ambient_temperature(){return 25;}
static bool epd_get_leading_skip(){return skip;}
static void epd_set_leading_skip(bool b){skip=b;}
static EpdRect epd_full_screen(){return {0,0,4,4};}
static uint32_t expandFrame(const uint8_t* f){uint32_t n=0;for(int i=0;i<8;++i)n+=front[i]!=f[i];memcpy(front,f,8);return n;}
static const EpdWaveform* my_waveform_fast(){return &fastWave;}
static const EpdWaveform* my_waveform_fast_du(){return &duWave;}
static const EpdWaveform* my_waveform_gray8(){return &grayWave;}
static const EpdWaveform* my_waveform_matrix(){return nullptr;}
static void epd_hl_waveform(State* st,const EpdWaveform* w){st->waveform=w;}
static EpdDrawError epd_hl_update_screen_full(State* st,int mode,int){
 memcpy(observedBack,back,8);
 if(mode==MODE_GL16){
  assert(skip && st->waveform==&grayWave);calls+='G';
  if(failQuality)return FAILED;
  memcpy(back,front,8);return EPD_DRAW_SUCCESS;
 }
 if(mode==MODE_DU){
  assert(skip && st->waveform==&duWave);calls+='F';
  if(duFailures){--duFailures;return EPD_DRAW_EMPTY_LINE_QUEUE;}
  memcpy(back,front,8);return EPD_DRAW_SUCCESS;
 }
 assert(!skip && mode==MODE_GC16 && st->waveform==&MY_WAVEFORM);calls+='Q';
 if(failQuality)return FAILED;memcpy(back,front,8);return EPD_DRAW_SUCCESS;
}
static EpdDrawError epd_hl_update_screen(State* st,int mode,int){
 assert(skip && mode==MODE_DU && st->waveform==&duWave);calls+='F';memcpy(back,front,8);return EPD_DRAW_SUCCESS;
}
static EpdDrawError epd_hl_update_screen_from_white(State*,int,int){return FAILED;}
static EpdDrawError epd_hl_update_area(State*,int,int,EpdRect){return FAILED;}
static EpdDrawError epd_clear_once_checked(){calls+='C';return EPD_DRAW_SUCCESS;}
static int epd_width(){return 4;}static int epd_height(){return 4;}
static int epd_last_leading_skip(){return 0;}static int epd_last_trailing_skip(){return 0;}
static void epd_lcd_get_timing(int*,int*,int*){}static int epd_lcd_get_scan_time_us(){return 0;}
static void completeAsyncDraw(){calls+='A';asyncDrained=true;}
static bool overlayGrayArea(uint16_t,uint16_t,uint16_t,uint16_t,uint8_t){assert(asyncDrained);return true;}
static uint8_t* epd_hl_get_framebuffer(State*){return front;}
static void checkedHistoryCopy(void* to,const void* from,size_t n){assert(n==4*4/2);committed=n;std::memcpy(to,from,n);}
static void epd_difference_image_cropped(const uint8_t* fr,const uint8_t* bk,EpdRect a,uint8_t* d,bool*,uint8_t*){
 assert(a.width==4 && a.height==4);
 for(int i=0;i<8;++i){d[2*i]=((fr[i]&15)<<4)|(bk[i]&15);d[2*i+1]=(fr[i]&240)|(bk[i]>>4);}
}
static EpdDrawError epd_draw_base(EpdRect a,const uint8_t* d,EpdRect,int mode,int,bool* rows,uint8_t* cols,const EpdWaveform*){
 assert(!skip && a.width==4 && !(mode&MODE_SKIP_UNCHANGED));calls+='W';
 if(allWindow){for(int i=0;i<4;++i)assert(rows[i]);assert(cols[0]==255 && cols[1]==255);}
 else{assert(rows[0]==false && rows[1] && rows[2] && !rows[3]);assert(cols[0]==240 && cols[1]==15);}
 // Retained previous gray is used for the first odd-edge pixel.
 assert((d[5]&15)==(back[2]>>4));
 return failQuality?FAILED:EPD_DRAW_SUCCESS;
}
struct EpdBus{};struct EpdiyDriver{void deepSleep(EpdBus&);Geometry geometry(){return {};}
 bool refreshRetainedFrame();
 void requestResync(uint8_t);
 void displayGray(EpdBus&,const uint8_t*,bool,const unsigned char*,bool);
 void displayGrayscaleBase(EpdBus&,const uint8_t*,RefreshMode,bool);
 bool displayGrayBufferWindow(EpdBus&,const uint8_t*,bool,const unsigned char*,bool,uint16_t,uint16_t,uint16_t,uint16_t);
 bool displayGray16ImageWindow(EpdBus&,const uint8_t*,bool,bool,uint16_t,uint16_t,uint16_t,uint16_t);
};
''' + part('enum class Draw','struct AsyncDrawRequest') + part('void powerOffLocked()','void powerOffTimerFired') + part('bool prepareFrame(','void completeAsyncDraw()') + part('void EpdiyDriver::requestResync(', 'void EpdiyDriver::skipInitialResync(') + part('void EpdiyDriver::deepSleep(','void EpdiyDriver::display(') + part('void EpdiyDriver::displayGray(', 'void EpdiyDriver::cleanupGrayscaleBuffers(') + part('bool EpdiyDriver::displayGrayBufferWindow(', 'void EpdiyDriver::displayGrayscaleBase(') + part('void EpdiyDriver::displayGrayscaleBase(', 'bool EpdiyDriver::setGray16Levels(') + part('bool EpdiyDriver::displayGray16ImageWindow(', '\nPanelDriver& epdiyDriver()').replace('memcpy(g_hl.back_fb, g_hl.front_fb, bytes);','checkedHistoryCopy(g_hl.back_fb, g_hl.front_fb, bytes);') + r'''
static void reset(){
 memset(front,255,8);memset(back,255,8);calls.clear();g_started=g_glassMatchesFront=skip=powerGood=true;
 g_forceAllPixels=g_resyncPending=g_firstFrameAllPixels=g_forceNextFrameFull=false;
 g_basePending=g_deepInk=g_builtinInk=g_powered=locked=failQuality=false;
 asyncDrained=g_tuned=allWindow=false;committed=duFailures=0;
}
int main(){
 const uint8_t old[8]={0x12,0x34,0x56,0x78,0x9A,0xBC,0xDE,0xFF};
 const uint8_t grayRamp[8]={0x10,0x32,0x54,0x76,0x98,0xBA,0xDC,0xFE};
 const uint8_t target[8]={255,0,255,0,255,0,255,0};Draw how;uint32_t changed;
 // Manual refresh must keep the native AA levels, not expand a 1-bpp base.
 reset();memcpy(front,grayRamp,8);memcpy(back,grayRamp,8);
 EpdiyDriver retainedDriver;
 assert(retainedDriver.refreshRetainedFrame() && calls=="A+Q");
 assert(memcmp(front,grayRamp,8)==0 && memcmp(back,grayRamp,8)==0);
 calls.clear();g_basePending=true;assert(!retainedDriver.refreshRetainedFrame() && calls=="A");
 g_basePending=false;g_glassMatchesFront=false;calls.clear();
 assert(!retainedDriver.refreshRetainedFrame() && calls=="A");
 // Button refresh of an AA page must also resync the following AA overlay.
 reset();memcpy(front,grayRamp,8);memcpy(back,grayRamp,8);
 EpdBus manualBus;EpdiyDriver manualDriver;manualDriver.requestResync(1);
 assert(prepareFrame(target,RefreshMode::Half,how,changed) && how==Draw::Gc16All);
 drawFront(how);assert(calls=="+Q" && g_forceNextFrameFull);
 manualDriver.displayGrayscaleBase(manualBus,target,RefreshMode::Fast,false);
 memcpy(front,grayRamp,8);completeAsyncDraw();calls.clear();
 manualDriver.displayGray(manualBus,nullptr,false,nullptr,false);
 assert(calls=="Q" && !g_forceNextFrameFull && memcmp(back,grayRamp,8)==0);
 // The next page resumes fast GL using the actual AA frame as its old image.
 manualDriver.displayGrayscaleBase(manualBus,target,RefreshMode::Fast,false);
 calls.clear();manualDriver.displayGray(manualBus,nullptr,false,nullptr,false);
 assert(calls=="G" && memcmp(observedBack,grayRamp,8)==0);
 reset();memcpy(back,old,8);assert(prepareFrame(target,RefreshMode::Fast,how,changed) && how==Draw::FastDu);
 assert(memcmp(back,old,8)==0); // Fast DU must retain real gray/white history.
 drawFront(how);assert(calls=="+F" && g_powered && memcmp(observedBack,old,8)==0);
 calls.clear();drawFront(Draw::FastDu);assert(calls=="F" && skip);
 // The accepted image-stable profile skips an identical white frame.
 const uint8_t white[8]={255,255,255,255,255,255,255,255};
 reset();assert(!prepareFrame(white,RefreshMode::Fast,how,changed));
 for(int i=0;i<8;++i)assert(back[i]==255);
 // A failed fast draw must preserve actual history for recovery.
 reset();memcpy(back,old,8);duFailures=2;
 assert(prepareFrame(target,RefreshMode::Fast,how,changed));drawFront(how);
 assert(calls=="+FF" && g_resyncPending && !g_glassMatchesFront && memcmp(back,old,8)==0);
 assert(prepareFrame(target,RefreshMode::Fast,how,changed) && how==Draw::Gc16All);
 calls.clear();drawFront(how);assert(calls=="Q" && memcmp(observedBack,old,8)==0);
 // A force-all request on its own must select the recovery waveform.
 reset();g_forceAllPixels=true;assert(prepareFrame(target,RefreshMode::Fast,how,changed) && how==Draw::Gc16All);
 reset();g_powered=true;
 // Full GC16 keeps its own complete waveform; no separate neutral scans.
 calls.clear();drawFront(Draw::Gc16All);assert(calls=="Q" && skip && g_glassMatchesFront);
 calls.clear();drawFront(Draw::Gc16All);assert(calls=="Q");
 for(auto mode:{RefreshMode::Full,RefreshMode::Half}){
  reset();memcpy(back,old,8);g_forceAllPixels=g_resyncPending=true;
  assert(prepareFrame(target,mode,how,changed) && how==Draw::Gc16All && memcmp(back,old,8)==0);
 }
 reset();memcpy(front,grayRamp,8);memcpy(back,target,8);
 drawFront(Draw::Gray8Gl);assert(calls=="+G" && memcmp(observedBack,target,8)==0 && memcmp(back,grayRamp,8)==0);
 reset();memcpy(front,grayRamp,8);memcpy(back,target,8);failQuality=true;
 drawFront(Draw::Gray8Gl);assert(calls=="+G" && !g_glassMatchesFront && memcmp(back,target,8)==0);
 reset();memcpy(front,target,8);memcpy(back,old,8);
 EpdRect rect={1,1,2,2};drawFront(Draw::Gc16QualityWindow,0,&rect);assert(calls=="+W");
 for(int i=0;i<8;++i){uint8_t mask=(i==2||i==4)?240:(i==3||i==5)?15:0;
  assert(back[i]==static_cast<uint8_t>((old[i]&~mask)|(target[i]&mask)));}
 EpdBus sleepBus;EpdiyDriver sleepDriver;
 assert(!g_deepInk);calls.clear();sleepDriver.deepSleep(sleepBus);
 assert(calls=="AQ-"); // A partial HQ window still needs whole-panel sleep cleanup.
 reset();allWindow=true;memcpy(front,target,8);memcpy(back,old,8);
 const EpdRect fullWindow={0,0,4,4};drawFront(Draw::Gc16QualityWindow,0,&fullWindow);
 assert(calls=="+W" && g_deepInk);calls.clear();sleepDriver.deepSleep(sleepBus);
 assert(calls=="A-"); // Full-screen HQ must not run a second GC16 waveform.
 reset();drawFront(Draw::Gc16All);calls.clear();sleepDriver.deepSleep(sleepBus);
 assert(calls=="A-"); // Native full-screen HQ follows the same rule.
 reset();failQuality=true;drawFront(Draw::Gc16All);assert(calls=="+Q" && !g_glassMatchesFront && skip);
 reset();skip=false;drawFront(Draw::Gc16All);assert(!skip && calls=="+Q");
 reset();drawFront(Draw::FastDu);calls.clear();EpdBus bus;EpdiyDriver{}.deepSleep(bus);
 assert(calls=="AQ-" && !g_powered);
 reset();memcpy(front,target,8);memcpy(back,old,8);
 assert(EpdiyDriver{}.displayGrayBufferWindow(bus,nullptr,false,nullptr,true,1,1,2,2));
 assert(calls=="A+W" && asyncDrained);
 reset();allWindow=true;memcpy(back,old,8);const uint8_t image[8]={};
 assert(EpdiyDriver{}.displayGray16ImageWindow(bus,image,false,false,0,0,4,4));
 assert(committed==8 && asyncDrained);
 for(int i=0;i<8;++i)assert(back[i]==255);
 reset();allWindow=true;failQuality=true;memcpy(back,old,8);
 assert(!EpdiyDriver{}.displayGray16ImageWindow(bus,image,false,false,0,0,4,4));
 assert(committed==0 && memcmp(back,old,8)==0);
 puts("EPDiy handoff: fast draw coordination/power unchanged; actual GC16 history; complete quality phases; exact image masks; failures and sleep passed");
}
'''
with tempfile.TemporaryDirectory(prefix='epdiy-handoff-') as t:
 q=Path(t);(q/'test.cpp').write_text(code)
 subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(q/'test.cpp'),'-o',str(q/'test')],check=True)
 subprocess.run([str(q/'test')],check=True)
