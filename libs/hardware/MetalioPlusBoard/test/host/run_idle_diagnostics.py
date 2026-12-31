#!/usr/bin/env python3
"""Verify diagnostic snapshots are read-only, rate-limited and display-locked."""
from pathlib import Path
import subprocess
import tempfile

sdk = Path(__file__).resolve().parents[5]
board = (sdk/'libs/hardware/MetalioPlusBoard/src/MetalioPlusEpdBoard.cpp').read_text()
driver = (sdk/'libs/display/FreeInkDisplay/src/driver/EpdiyDriver.cpp').read_text()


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
#include <cstdio>
#include <initializer_list>
#include <atomic>
using gpio_num_t=int;
constexpr int BUS_PINS[]={8,9,10,11,12,13,14,15,16,17,18,19,4,35,37,40};
constexpr int TPS_ENABLE=1,TPS_PG=15;
bool tpsWakeup=false,tpsPwrup=false,tpsVcomCtrl=false;
struct Reg{uint32_t val;};
struct{Reg out{0},out1{0},enable{0xffffffff},enable1{0xffffffff};}GPIO;
uint32_t now=1000;
unsigned long millis(){return now;}
bool g_started=true,available=true,held=false,readOk=true;
std::atomic<bool> g_shutdownBusy{false};
uint32_t g_idleDiagnosticAt=1000;
uint8_t g_idleDiagnosticStep=0;
int g_lock=1,reads=0,snapshots=0,prints=0;
constexpr int pdTRUE=1;
int xSemaphoreTake(int,int wait){assert(wait==0);if(!available)return 0;assert(!held);held=true;return 1;}
void xSemaphoreGive(int){assert(held);held=false;}
struct Logger{template<class... Args>void printf(const char*,Args...){assert(held);++prints;}}Serial;
bool tpsRead(uint8_t reg,uint8_t& out){assert(held && (reg==1||reg==15));++reads;out=reg==1?0x20:0;return readOk;}
bool readInputs(uint16_t& out){assert(held);++reads;out=0x8400;return readOk;}
bool readRegister(uint8_t reg,uint16_t& out){assert(held && (reg==2||reg==6));++reads;out=0xFFFF;return readOk;}
namespace metalioplus {
'''
code += function(board, 'void logPanelIdleDiagnostics(')
code += r'''
}
struct EpdiyDriver{void pollIdleDiagnostics();};
'''
code += function(driver, 'void EpdiyDriver::pollIdleDiagnostics(')
code += r'''
int main(){
 EpdiyDriver driver;
 g_shutdownBusy=true;now=181000;driver.pollIdleDiagnostics();assert(!reads&&!held);
 g_shutdownBusy=false;
 for(uint32_t age:{0,14999}){now=1000+age;driver.pollIdleDiagnostics();assert(!reads);}
 for(uint32_t age:{15000,60000,180000}){
  now=1000+age;available=false;driver.pollIdleDiagnostics();int previous=reads;
  available=true;driver.pollIdleDiagnostics();assert(reads==previous+3 && !held);
  driver.pollIdleDiagnostics();assert(reads==previous+3 && !held);
 }
 assert(g_idleDiagnosticStep==3 && prints==3);
 // A new draw resets the schedule; failed reads never trigger writes/refresh.
 g_idleDiagnosticAt=now;g_idleDiagnosticStep=0;readOk=false;
 driver.pollIdleDiagnostics();assert(prints==3);
 now+=15000;driver.pollIdleDiagnostics();assert(prints==4 && !held);
 // Awake diagnostics can read the TPS, but never change its control state.
 held=true;tpsWakeup=true;int priorReads=reads;
 metalioplus::logPanelIdleDiagnostics(0);assert(reads==priorReads+5);
 tpsWakeup=false;held=false;
 assert(!tpsWakeup && !tpsPwrup && !tpsVcomCtrl && GPIO.out.val==0 && GPIO.out1.val==0);
 g_started=false;now+=180000;int previous=reads;driver.pollIdleDiagnostics();assert(reads==previous);
 puts("Idle snapshots: read-only at 15/60/180s, nonblocking display lock, rate-limited, restart after draw and safe failed read; no GPIO/rail/frame mutation");
}
'''
with tempfile.TemporaryDirectory(prefix='metalio-idle-diag-') as directory:
    path = Path(directory)
    (path/'test.cpp').write_text(code)
    subprocess.run(['c++','-std=c++20','-Wall','-Wextra','-Werror',
                    '-fsanitize=address,undefined',str(path/'test.cpp'),'-o',str(path/'test')],check=True)
    subprocess.run([str(path/'test')],check=True)
