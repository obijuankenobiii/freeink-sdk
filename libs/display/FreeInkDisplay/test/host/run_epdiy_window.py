#!/usr/bin/env python3
"""Exercise real EPDiy window conversion and facade history with odd edges."""
from pathlib import Path
import subprocess
import tempfile

lib = Path(__file__).resolve().parents[2]
driver = (lib/'src/driver/EpdiyDriver.cpp').read_text()
facade = (lib/'src/FreeInkDisplay.cpp').read_text()
def function(source, signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'

code = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#define FREEINK_DRIVER_EPDIY 1
struct EpdBus {};
struct EpdRect { int16_t x,y,width,height; };
struct Request {bool full,gray,spatial;const EpdRect* window=nullptr;};
struct Geometry { uint16_t width=16,height=8; };
uint8_t nativeFront[64],nativeBack[64];
struct State { uint8_t* front_fb=nativeFront;uint8_t* back_fb=nativeBack; }g_hl;
bool g_started=true,g_basePending=false,g_bootCleanPending=false,g_resyncPending=false,g_glassMatchesFront=true;
unsigned draws=0,fullDraws=0;bool fail=false;EpdRect drawn{};
void finish(){}
unsigned long millis(){return 0;}
struct Logger {template<class... T>void printf(const char*,T...){}}logger;
#define INX_SERIAL logger
void draw(Request r){
 ++draws;
 if(r.window)drawn=*r.window;else ++fullDraws;
 g_glassMatchesFront=!fail;
 if(!fail){memcpy(nativeBack,nativeFront,64);g_bootCleanPending=g_resyncPending=false;}
}
struct EpdiyDriver {
 Geometry geometry()const{return {};}
 void displayWindow(EpdBus&,const uint8_t*,const uint8_t*,uint16_t,uint16_t,uint16_t,uint16_t,bool);
};
EpdiyDriver& epdiyDriver(){static EpdiyDriver driver;return driver;}
struct DisplayPmLock {};
struct FreeInkDisplay {
 uint8_t data[16],active[16];uint8_t* frameBuffer=data;uint8_t* frameBufferActive=active;
 EpdiyDriver* _driver=&epdiyDriver();EpdBus _bus;
 bool _inverted=false,_inversionDirty=false,_shadowValid=true;unsigned fullFallback=0;
 enum { FAST_REFRESH };
 unsigned getDisplayWidth()const{return 16;}unsigned getDisplayHeight()const{return 8;}
 void cancelGrayscalePass(){}void syncPendingAsync(){}
 void displayBuffer(int,bool){++fullFallback;}
 void displayWindow(uint16_t,uint16_t,uint16_t,uint16_t,bool=true);
 void syncWriteBufferFromActive(){
#ifndef EINK_DISPLAY_SINGLE_BUFFER_MODE
 memcpy(data,active,16);
#endif
 }
};
'''+function(driver,'void EpdiyDriver::displayWindow(')+function(facade,'void FreeInkDisplay::displayWindow(')+r'''
unsigned level(unsigned pixel){return (nativeFront[pixel/2]>>((pixel&1)*4))&15;}
void reset(FreeInkDisplay& d){
 for(unsigned i=0;i<64;++i)nativeFront[i]=nativeBack[i]=uint8_t((i*11)%256);
 memset(d.data,255,16);memset(d.active,255,16);
 draws=fullDraws=0;fail=false;g_started=g_glassMatchesFront=true;
 g_basePending=g_bootCleanPending=g_resyncPending=false;
}
int main(){
 FreeInkDisplay d;reset(d);uint8_t before[64];memcpy(before,nativeFront,64);
 // Odd x and width cross byte/nibble edges. Only the timer window changes.
 d.data[4]=0;d.data[5]=0;d.data[6]=0;d.data[7]=0;
 d.data[0]=0; // unrelated prepared edit must not enter the completed baseline
 d.displayWindow(3,2,10,2);
 assert(draws==1 && fullDraws==0 && drawn.x==3 && drawn.y==2 && drawn.width==10 && drawn.height==2);
 for(unsigned y=0;y<8;++y)for(unsigned x=0;x<16;++x){
  unsigned pixel=y*16+x;
  if(y>=2 && y<4 && x>=3 && x<13)assert(level(pixel)==0);
  else assert(level(pixel)==((before[pixel/2]>>((pixel&1)*4))&15));
 }
 assert(memcmp(nativeFront,nativeBack,64)==0);
#ifndef EINK_DISPLAY_SINGLE_BUFFER_MODE
 assert(d.active[4]==0xE0 && d.active[5]==0x07 && d.active[6]==0xE0 && d.active[7]==0x07);
 assert(d.active[0]==255);
 d.syncWriteBufferFromActive();assert(d.data[4]==0xE0 && d.data[0]==255);
#else
 assert(!d._shadowValid);
#endif
 d.displayWindow(3,2,10,2);assert(draws==1); // no drive on unchanged timer
 // Repeated progress changes retain native gray values and previous white/black history.
 for(int i=0;i<25;++i){
  d.data[4]=(i&1)?255:0;d.displayWindow(3,2,5,1);
  assert(memcmp(nativeFront,nativeBack,64)==0);
  assert(level(0)==(before[0]&15));
 }
 unsigned saved=draws;
 for(auto invalid : {EpdRect{0,0,0,1},EpdRect{16,0,1,1},EpdRect{0,8,1,1},EpdRect{15,0,2,1},EpdRect{0,7,1,2}})
  d.displayWindow(invalid.x,invalid.y,invalid.width,invalid.height);
 epdiyDriver().displayWindow(d._bus,nullptr,nullptr,0,0,1,1,true);assert(draws==saved);
 g_started=false;d.displayWindow(0,0,1,1);assert(draws==saved);g_started=true;
 // Boot/resync/unknown state use complete retained image, not a partial dirty diff.
 for(int policy=0;policy<3;++policy){
  reset(d);g_bootCleanPending=policy==0;g_resyncPending=policy==1;g_glassMatchesFront=policy!=2;
  d.displayWindow(3,2,10,2);assert(draws==1 && fullDraws==1 && g_glassMatchesFront);
 }
 // Abandoned gray staging must not publish edits outside this window.
 reset(d);memcpy(before,nativeBack,64);memset(nativeFront,0,64);g_basePending=true;
 d.displayWindow(3,2,10,2);assert(!g_basePending && level(0)==(before[0]&15));
 // A failed bounded scan is retried with full coverage, with no automatic GC16 request.
 reset(d);fail=true;d.displayWindow(3,2,10,2);assert(!g_glassMatchesFront && fullDraws==0);
 fail=false;d.displayWindow(3,2,10,2);assert(g_glassMatchesFront && fullDraws==1);
 d._inverted=true;d.displayWindow(3,2,10,2);assert(d.fullFallback==1);
 puts("EPDiy windows: odd edges, retained native grays, facade history, 25 updates, no-op/invalid, boot/resync/error fallbacks, abandoned staging");
}
'''
code=code.replace('#include <cstdio>','#include <cstdio>\n#include <initializer_list>')
with tempfile.TemporaryDirectory(prefix='epdiy-window-') as directory:
    path=Path(directory);(path/'test.cpp').write_text(code)
    for single in (False,True):
        cmd=['c++','-std=c++20','-Wall','-Wextra','-Werror','-Wno-unused-variable',
             '-fsanitize=address,undefined']
        if single:cmd+=['-DEINK_DISPLAY_SINGLE_BUFFER_MODE=1']
        subprocess.run(cmd+[str(path/'test.cpp'),'-o',str(path/'test')],check=True)
        subprocess.run([str(path/'test')],check=True)
