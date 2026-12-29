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
#include <cstdio>
#include <string>
struct EpdBus{};struct EpdiyDriver{void deepSleep(EpdBus&);};
bool g_started=true,locked=false,pending=true;int g_lock=1;constexpr int portMAX_DELAY=-1;std::string calls;
void finish(){pending=false;calls+='F';}
void xSemaphoreTake(int,int){assert(!pending && !locked);locked=true;calls+='L';}
void xSemaphoreGive(int){assert(locked);locked=false;calls+='U';}
void epd_poweroff(){assert(locked);calls+='P';}
namespace metalioplus{void holdPanelBusForSleep(){assert(locked);calls+='H';}}
"""+fn('void EpdiyDriver::deepSleep(')+r"""
int main(){EpdBus bus;EpdiyDriver driver;driver.deepSleep(bus);assert(calls=="FLPHU" && !pending && !locked);
calls.clear();g_started=false;driver.deepSleep(bus);assert(calls=="F");
puts("Vendor sleep: drain the pending frame before power-off and bus parking; no sleep image redraw");}
"""
run(code)
