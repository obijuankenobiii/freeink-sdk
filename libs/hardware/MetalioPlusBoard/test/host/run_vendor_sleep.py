#!/usr/bin/env python3
"""Run production PMIC shutdown/parking against recording hardware calls."""
from pathlib import Path
import re,subprocess,tempfile
source=(Path(__file__).resolve().parents[2]/'src/MetalioPlusEpdBoard.cpp').read_text()
def fn(sig):
 a=source.index(sig);b=source.index('{',a)+1;depth=1
 while depth:
  depth+=(source[b]=='{')-(source[b]=='}');b+=1
 return source[a:b]+'\n'
pins=source[source.index('constexpr gpio_num_t PIN_DATA'):source.index('bool expanderOk')]
code='#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <initializer_list>\nusing gpio_num_t=int;\n'
for n in sorted(set(re.findall(r'GPIO_NUM_(\d+)',pins)),key=int):code+=f'constexpr int GPIO_NUM_{n}={n};\n'
code+=pins+r'''
#define ESP_LOGE(...) ((void)0)
constexpr int GPIO_MODE_OUTPUT=1,GPIO_FLOATING=0,PIN_SCREEN_POWER=5,PIN_RADIO_POWER=12;
bool tpsVcomCtrl=true,tpsPwrup=true,tpsWakeup=true,tpsOk=true,held[64]={},lcd=true,supply=true;
int levels[64],writes=0;uint32_t us=0;
struct epd_ctrl_state_t{bool ep_output_enable=true,ep_mode=true,ep_stv=true;}control;
void gpio_set_level(int p,int v){assert(!held[p]);levels[p]=v;}
void gpio_hold_dis(int p){held[p]=false;}
void gpio_reset_pin(int p){assert(!held[p]);levels[p]=-1;}
void gpio_set_direction(int,int){}void gpio_set_pull_mode(int,int){}
void gpio_hold_en(int p){assert(levels[p]==0);held[p]=true;}
bool writeTpsLines(){
 ++writes;
 if(!tpsPwrup)assert(levels[PIN_XOE]==0 && levels[PIN_MODE]==0 && us>=12);
 return true;
}
void esp_rom_delay_us(unsigned n){us+=n;}void delay(unsigned n){us+=n*1000;}
void epd_lcd_deinit(){assert(us>=121012 && !tpsWakeup && !tpsPwrup && !tpsVcomCtrl);lcd=false;}
bool setOutput(uint8_t p,bool high){
 assert((p==PIN_SCREEN_POWER || p==PIN_RADIO_POWER) && !high && !lcd);for(int pin:BUS_PINS)assert(held[pin] && levels[pin]==0);
 supply=false;return true;
}
'''+fn('void boardSetCtrl(')+fn('void boardPowerOff(')+fn('void holdPanelBusForSleepImpl()')+r'''
int main(){for(int pin:BUS_PINS)levels[pin]=1;
boardPowerOff(&control);assert(writes==3 && us==1012 && !tpsOk && !tpsWakeup && !tpsPwrup && !tpsVcomCtrl && lcd && supply);
holdPanelBusForSleepImpl();assert(!lcd && !supply && us==121012);
puts("Vendor board adapter: XOE/MODE gating, 12-us lead, PMIC control order, 120-ms standby, complete bus parking and P05/P14 cut passed");}
'''
with tempfile.TemporaryDirectory(prefix='vendor-board-') as tmp:
 p=Path(tmp);(p/'test.cpp').write_text(code)
 subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)
