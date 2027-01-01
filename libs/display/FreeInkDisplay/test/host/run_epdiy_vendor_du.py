#!/usr/bin/env python3
"""Test the INX adapter's production calls into the complete vendor engine."""
from pathlib import Path
import os,subprocess,tempfile
source=(Path(__file__).resolve().parents[2]/'src/driver/EpdiyDriver.cpp').read_text()
def function(sig):
 a=source.index(sig);b=source.index('{',a)+1;depth=1
 while depth:
  depth+=(source[b]=='{')-(source[b]=='}');b+=1
 return source[a:b]+'\n'
code=r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <atomic>
struct EpdRect{int16_t x,y,width,height;};
struct EpdWaveform{} MY_WAVEFORM,vendorWave,fastControlWave,grayWave,spatialWave,aaWave;
static uint8_t front[8],back[8],diff[16];static bool lines[4];static uint8_t columns[2];
struct State{uint8_t* front_fb=front;uint8_t* back_fb=back;uint8_t* difference_fb=diff;bool* dirty_lines=lines;uint8_t* dirty_columns=columns;}g_hl;
enum EpdDrawError{EPD_DRAW_SUCCESS=0,EPD_DRAW_EMPTY_LINE_QUEUE=1,FAILED=2};
enum EpdDrawMode{MODE_DU=1,MODE_GC16=2,MODE_GL16=5,MODE_EQUALIZE_BLACK=0x20000,MODE_BALANCED_FEED=0x10000,MODE_SPATIAL_WIPE_GL=0x1000,MODE_PACKING_1PPB_DIFFERENCE=0x40};
struct Request{bool full,gray,spatial;const EpdRect* window=nullptr;};
struct DrawCompletion {const char* mode;const char* reason;int64_t powerOnStart,scanStart,scanEnd;EpdDrawError result;};
static int g_shutdownTask=0;
static bool g_shutdownPending=false;
static std::atomic<bool> g_shutdownBusy{false};
static DrawCompletion g_shutdownJob{};
void xTaskNotifyGive(int){assert(false);}
bool acquireShutdownPmLock(){assert(false);return false;}
static uint32_t g_idleDiagnosticAt=0;static uint8_t g_idleDiagnosticStep=0;
static bool g_bootCleanPending=false,g_resyncPending=false,g_glassMatchesFront=true,g_textAaWipeReverse=false;
static uint8_t g_textAaAnimation=0,g_textAaAnimationSpeed=1;
static int g_lock=1;constexpr int portMAX_DELAY=-1;
static bool locked=false,rails=false,powerGood=true,boostReady=true;
static uint32_t cpuMhz=80;static int failures=0;static std::string calls;
static const EpdWaveform* active=nullptr;
struct Logger{template<class... A>void printf(const char*,A...){}}logger;
#define INX_SERIAL logger
void delay(unsigned ms){assert(ms==20);}
unsigned long millis(){return 0;}int64_t esp_timer_get_time(){return 0;}
uint32_t getCpuFrequencyMhz(){return cpuMhz;}bool setCpuFrequencyMhz(uint32_t n){if(!boostReady)return false;cpuMhz=n;return true;}
void xSemaphoreTake(int,int){assert(!locked);locked=true;}void xSemaphoreGive(int){assert(locked);locked=false;}
const EpdWaveform* my_waveform_wipe_gl(int){return &spatialWave;}
const EpdWaveform* my_waveform_text_aa_none(){return &aaWave;}
const EpdWaveform* my_waveform_gray8(){return &grayWave;}
const EpdWaveform* my_waveform_conditioned_du(){return &vendorWave;}
const EpdWaveform* my_waveform_fast_paper_finish(){return &fastControlWave;}
void epd_hl_waveform(State*,const EpdWaveform* w){active=w;}
void epd_poweron(){assert(locked && cpuMhz==320);rails=true;calls+='+';}
void epd_poweroff(){assert(locked);rails=false;calls+='-';}
namespace metalioplus{bool panelPowerGood(){return powerGood;}}
int epd_width(){return 4;}int epd_height(){return 4;}EpdRect epd_full_screen(){return {0,0,4,4};}
EpdDrawError result(char call){assert(locked && rails);calls+=call;if(failures){--failures;return FAILED;}memcpy(back,front,8);return EPD_DRAW_SUCCESS;}
EpdDrawError epd_hl_update_screen(State*,EpdDrawMode m,int){
 if(m==MODE_DU){assert(active==&fastControlWave);return result('B');}
 assert(m==MODE_GL16);
 assert(!g_textAaAnimation && active==&grayWave);
 return result('G');
}
EpdDrawError epd_hl_update_screen_full(State*,EpdDrawMode m,int){
 if(m==(MODE_GL16|MODE_BALANCED_FEED) && g_textAaAnimation==3 && !g_bootCleanPending){assert(active==&aaWave);return result('A');}
 if(m==MODE_DU){assert(active==&fastControlWave);return result('D');}
 // HQ wallpapers must share post-prefill rows too; plain GL16 reproduced
 // an empty core-1 FIFO while core 0 still had rows waiting on dense images.
 assert((m==MODE_GC16 || m==(MODE_GL16|MODE_BALANCED_FEED)) && active==&MY_WAVEFORM);
 return result(m==MODE_GC16?'F':'H');
}
EpdDrawError epd_clear_checked(){return result('C');}
EpdDrawError epd_hl_update_screen_from_white(State*,EpdDrawMode,int){return result('W');}
EpdDrawError epd_draw_base(EpdRect,uint8_t*,EpdRect,EpdDrawMode mode,int,void*,void*,const EpdWaveform* waveform,const EpdRect*){
 const bool vertical=g_textAaAnimation==1;
 const unsigned orientation=vertical?(g_textAaWipeReverse?2:1):(g_textAaWipeReverse?0:3);
 assert(unsigned(mode)==unsigned(MODE_GL16|MODE_SPATIAL_WIPE_GL|MODE_BALANCED_FEED|
                                MODE_PACKING_1PPB_DIFFERENCE|(orientation<<13)));
 assert(waveform==&spatialWave);
 return result('S');
}
void epd_difference_image_cropped(uint8_t*,uint8_t*,EpdRect,uint8_t*,bool*,uint8_t*){}
"""+function('void completeDraw(')+function('void draw(Request request')+r"""
void reset(){calls.clear();g_bootCleanPending=false;g_resyncPending=false;g_glassMatchesFront=true;g_textAaAnimation=0;powerGood=boostReady=true;failures=0;cpuMhz=80;}
int main(){
 for(int i=0;i<25;++i){reset();memset(front,i,8);draw({false,false,false});assert(calls=="+D-" && !rails && !locked && cpuMhz==80 && memcmp(front,back,8)==0);}
 reset();draw({true,false,false});assert(calls=="+F-");
 EpdRect window={1,2,2,1};reset();draw({false,false,false,&window});assert(calls=="+B-");
 reset();g_bootCleanPending=true;draw({false,false,false,&window});assert(calls=="+F-");
 reset();g_resyncPending=true;draw({false,false,false,&window});assert(calls=="+F-");
 reset();failures=1;draw({false,false,false,&window});assert(calls=="+B-" && !g_glassMatchesFront);
 reset();draw({true,true,false});assert(calls=="+H-");
 reset();failures=1;draw({true,true,false});assert(calls=="+H-" && !g_glassMatchesFront);
 calls.clear();draw({true,true,false});assert(calls=="+H-" && g_glassMatchesFront);
 reset();g_resyncPending=true;draw({true,true,false});assert(calls=="+F-");
 reset();g_bootCleanPending=true;draw({true,true,false});assert(calls=="+F-" && !g_bootCleanPending);
 reset();draw({false,true,false});assert(calls=="+G-");
 reset();draw({false,true,true});assert(calls=="+S-");
 reset();g_resyncPending=true;draw({false,false,false});assert(calls=="+F-" && !g_resyncPending);
 reset();failures=1;draw({false,false,false});assert(calls=="+D-" && !g_glassMatchesFront && !g_resyncPending);
 calls.clear();draw({false,false,false});assert(calls=="+D-" && g_glassMatchesFront);
 reset();g_glassMatchesFront=false;draw({false,false,false});assert(calls=="+D-");
 reset();failures=1;draw({true,false,false});assert(calls=="+FCW-" && g_glassMatchesFront);
 reset();failures=2;draw({true,false,false});assert(calls=="+FC-+CW-" && g_glassMatchesFront);
 reset();failures=3;draw({true,false,false});assert(calls=="+FC-+C-" && !g_glassMatchesFront);
 for(uint8_t animation=1;animation<=3;++animation) {
   reset();g_textAaAnimation=animation;g_resyncPending=true;
   draw({true,true,animation!=3});assert(calls==(animation==3?"+A-":"+S-") && !g_resyncPending);
   calls.clear();failures=1;draw({false,true,animation!=3});
   assert(calls==(animation==3?"+A-":"+S-") && !g_glassMatchesFront && !g_resyncPending);
   calls.clear();draw({false,true,animation!=3});assert(calls==(animation==3?"+A-":"+S-"));
 }
 for(uint8_t speed=0;speed<3;++speed) {
   for(uint8_t animation=1;animation<=2;++animation)for(bool reverse:{false,true}) {
     reset();g_textAaAnimationSpeed=speed;g_textAaAnimation=animation;g_textAaWipeReverse=reverse;
     draw({false,true,true});assert(calls=="+S-");
   }
 }
 reset();powerGood=false;draw({false,false,false});assert(calls=="+-" && !g_glassMatchesFront);
 reset();boostReady=false;draw({false,false,false});assert(calls.empty() && !locked && !g_glassMatchesFront);
 boostReady=true;draw({false,false,false});assert(calls=="+D-");
 for(uint8_t animation=0;animation<=3;++animation) {
   reset();g_bootCleanPending=true;g_textAaAnimation=animation;
   draw({false,animation!=0,animation==1 || animation==2});
   assert(calls=="+F-" && !g_bootCleanPending && !g_resyncPending);
   calls.clear();draw({false,animation!=0,animation==1 || animation==2});
   assert(calls==(animation==0?"+D-":animation==3?"+A-":"+S-"));
 }
 reset();g_bootCleanPending=true;powerGood=false;draw({false,false,false});
 assert(calls=="+-" && g_bootCleanPending);
 calls.clear();powerGood=true;g_textAaAnimation=3;draw({false,true,false});
 assert(calls=="+F-" && !g_bootCleanPending);
 reset();g_bootCleanPending=true;failures=3;draw({false,false,false});
 assert(calls=="+FC-+C-" && g_bootCleanPending);
 calls.clear();draw({false,false,false});assert(calls=="+F-" && !g_bootCleanPending);
 puts("Vendor adapter: balanced HQ wallpaper scans; one boot GC16 for Fast/all AA modes; failed startup retains cleanup; later Fast/AA never append clear/GC16; explicit Full recovery passed");
}
"""
with tempfile.TemporaryDirectory(prefix='epdiy-vendor-adapter-') as tmp:
 p=Path(tmp);(p/'test.cpp').write_text(code)
 subprocess.run(['c++','-std=c++20','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True,env={**os.environ,'UBSAN_OPTIONS':'halt_on_error=1'})
