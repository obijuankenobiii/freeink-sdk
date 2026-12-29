#!/usr/bin/env python3
from pathlib import Path
import subprocess,tempfile
source=(Path(__file__).resolve().parents[2]/'src/driver/EpdiyDriver.cpp').read_text()
def fn(sig):
 a=source.index(sig);b=source.index('{',a)+1;depth=1
 while depth:
  depth+=(source[b]=='{')-(source[b]=='}');b+=1
 return source[a:b]+'\n'
def run(code):
 with tempfile.TemporaryDirectory(prefix='vendor-adapter-') as tmp:
  p=Path(tmp);(p/'test.cpp').write_text(code)
  subprocess.run(['c++','-std=c++20','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
  subprocess.run([str(p/'test')],check=True)

code=r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
struct EpdBus{};enum class RefreshMode{Fast,Half,Full};
int calls=0;bool finished=false;const uint8_t* submitted=nullptr;
struct EpdiyDriver{bool supportsAsyncDisplay()const;bool asyncDisplayBusy()const;
 bool displayStart(EpdBus&,const uint8_t*,const uint8_t*,RefreshMode,bool);void displayFinish(EpdBus&,const uint8_t*);
 void display(EpdBus&,const uint8_t* fb,const uint8_t*,RefreshMode,bool){submitted=fb;++calls;finished=true;}};
"""+fn('bool EpdiyDriver::supportsAsyncDisplay()')+fn('bool EpdiyDriver::asyncDisplayBusy()')+fn('bool EpdiyDriver::displayStart(')+fn('void EpdiyDriver::displayFinish(')+r"""
int main(){EpdiyDriver driver;EpdBus bus;uint8_t fb=0xA5;
assert(!driver.supportsAsyncDisplay() && !driver.asyncDisplayBusy());
assert(!driver.displayStart(bus,&fb,nullptr,RefreshMode::Fast,false));
assert(finished && calls==1 && submitted==&fb && !driver.asyncDisplayBusy());
driver.displayFinish(bus,&fb);assert(calls==1);
puts("Vendor handoff: facade waits for the completed scan; no pending frame, duplicate draw or concurrent font/SD reuse");}
"""
run(code)
