#!/usr/bin/env python3
"""Exercise native/overlay AA commits and staged-base cancellation in the driver."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'src/driver/EpdiyDriver.cpp').read_text()


def function(signature):
    begin = source.index(signature)
    end = source.index('{', begin) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[begin:end] + '\n'


code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
struct EpdBus {};
enum class RefreshMode { Fast,Half,Full };
struct Geometry { uint16_t width=4,height=4; };
struct Request { bool full,gray,spatial; } submitted;
uint8_t front[8]; struct State { uint8_t* front_fb=front; } g_hl;
bool g_started=true,g_basePending=false,g_resyncPending=false,g_glassMatchesFront=true,g_bootCleanPending=false;
uint8_t g_textAaAnimation=0;
constexpr uint8_t kGrayLight=5;
int draws=0,expansions=0;
void finish() {}
uint32_t expandFrame(const uint8_t*) { ++expansions;return 1; }
void draw(Request request) { submitted=request;++draws; }
bool overlayGrayArea(uint16_t,uint16_t,uint16_t,uint16_t,uint8_t) { return true; }
struct EpdiyDriver {
  Geometry geometry() const { return {}; }
  void displayGrayscaleBase(EpdBus&,const uint8_t*,RefreshMode,bool);
  void displayGray(EpdBus&,const uint8_t*,bool,const unsigned char*,bool);
  bool displayGrayBufferWindow(EpdBus&,const uint8_t*,bool,const unsigned char*,bool,uint16_t,uint16_t,uint16_t,uint16_t);
  bool displayGray16ImageWindow(EpdBus&,const uint8_t*,bool,bool,uint16_t,uint16_t,uint16_t,uint16_t);
};
''' + function('bool prepare(') + function('void EpdiyDriver::displayGrayscaleBase(') + function('void EpdiyDriver::displayGray(') + function('bool EpdiyDriver::displayGrayBufferWindow(') + function('bool EpdiyDriver::displayGray16ImageWindow(') + r'''
int main() {
  EpdiyDriver driver;EpdBus bus;uint8_t bw[2]={0xAA,0x55};
  const uint8_t image[8]={0x0F,0x1E,0x2D,0x3C,0x4B,0x5A,0x69,0x78};
  for(uint8_t animation=0;animation<=3;++animation) for(int fast=0;fast<2;++fast) {
    g_textAaAnimation=animation;draws=0;
    assert(driver.displayGray16ImageWindow(bus,image,true,fast,0,0,4,4));
    assert(draws==1 && submitted.full==(!fast && !animation));
    assert(submitted.gray);
    assert(submitted.spatial==(animation==1 || animation==2));
    for(int i=0;i<8;++i) assert(front[i]==uint8_t((15-(image[i]>>4)) | ((15-(image[i]&15))<<4)));
  }
  // Staging a HALF base must not force a following native AA or unrelated Fast draw to GC16.
  for(auto fallback : {RefreshMode::Half,RefreshMode::Full,RefreshMode::Fast}) {
    g_resyncPending=false;draws=0;driver.displayGrayscaleBase(bus,bw,fallback,false);
    assert(draws==0 && g_basePending && !g_resyncPending);
    Request next;assert(prepare(bw,RefreshMode::Fast,next));
    assert(!next.full && !g_basePending && !g_resyncPending);
    driver.displayGrayscaleBase(bus,bw,fallback,false);g_textAaAnimation=3;
    assert(driver.displayGray16ImageWindow(bus,image,true,false,0,0,4,4));
    assert(!submitted.full && submitted.gray && !g_basePending && !g_resyncPending);
  }
  for(uint8_t animation=0;animation<=3;++animation) {
    g_textAaAnimation=animation;
    driver.displayGray(bus,nullptr,true,nullptr,true);
    assert(submitted.full==(animation==0) && submitted.gray);
    assert(driver.displayGrayBufferWindow(bus,nullptr,true,nullptr,true,0,0,2,2));
    assert(submitted.full==(animation==0) && submitted.gray);
  }
  draws=0;assert(!driver.displayGray16ImageWindow(bus,image,true,false,3,0,2,2));
  assert(!driver.displayGray16ImageWindow(bus,nullptr,true,false,0,0,4,4) && draws==0);
  std::puts("Driver submissions: native/overlay AA stay gray for quality requests; staged HALF does not arm Fast cleanup; native pixels preserved");
}
'''
code = code.replace('#include <cstdio>', '#include <cstdio>\n#include <initializer_list>')
with tempfile.TemporaryDirectory(prefix='epdiy-submission-') as directory:
    path = Path(directory)
    (path / 'test.cpp').write_text(code)
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True)
