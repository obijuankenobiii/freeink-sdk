#!/usr/bin/env python3
"""Exercise production idle-off, restart, discharge and sleep against hardware spies."""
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
code+=pins+r"""
#define ESP_LOGE(...) ((void)0)
constexpr int GPIO_MODE_OUTPUT=1,GPIO_FLOATING=0,PIN_SCREEN_POWER=5,PIN_RADIO_POWER=12;
constexpr int PIN_TPS_PWR_GOOD=7;
constexpr uint16_t TPS_LINES=7;
constexpr uint8_t TPS_DWNSEQ1=12,TPS_REVID=16,TPS_ENABLE=1,TPS_PG=15,TPS_VCOM1=3,TPS_VCOM2=4;
constexpr uint8_t TPS_UPSEQ0=9,TPS_UPSEQ1=10,TPS_UPSEQ0_VALUE=0xE4,TPS_UPSEQ1_VALUE=0x55;
constexpr uint8_t TPS_ENABLE_ALL_RAILS=0x3F,TPS_ENABLE_LOGIC=0x20,TPS_PG_ALL_GOOD=0xFA;
bool tpsVcomCtrl=true,tpsPwrup=true,tpsWakeup=true,tpsOk=true,lcd=true,lcdBusParked=false;
bool screenSupply=true,logicSupply=true,biasGood=true,held[64]={};
bool sequenceOk=true,responds=true,failEnableRead=false,failPgRead=false,failDisableWrite=false,failPowerGood=false;
int levels[64],deinits=0,inits=0,switchWrites=0;unsigned reads=0;uint64_t us=0,offStart=0;
unsigned expectedWait=201;uint8_t sequence=0xE0,enableReg=0x3F,pgReg=0xFA;int vcomMv=1200;
struct Logger{template<class... A>void printf(const char*,A...){}}Serial;
struct epd_ctrl_state_t{bool ep_output_enable=true,ep_mode=true,ep_stv=true,ep_sth=true;}control;
void expectLow(){for(int pin:BUS_PINS)assert(levels[pin]==0);}
void gpio_set_level(int p,int v){
 assert(!held[p]);
 if(p==PIN_XOE && v)assert(lcd && logicSupply && biasGood && !lcdBusParked);
 levels[p]=v;
}
void gpio_hold_dis(int p){held[p]=false;}
void gpio_reset_pin(int p){assert(!held[p] && !lcd);levels[p]=-1;}
void gpio_set_direction(int,int){}void gpio_set_pull_mode(int,int){}
void gpio_hold_en(int p){assert(levels[p]==0);held[p]=true;}
void esp_rom_delay_us(unsigned n){us+=n;}void delay(unsigned n){us+=uint64_t(n)*1000;}
unsigned long millis(){return us/1000;}
void expectDischarged(){assert(us>=offStart+12+(1+expectedWait)*1000);}
void epd_lcd_deinit(){assert(lcd);expectDischarged();lcd=false;++deinits;}
void epd_lcd_park_io(bool parked){
 assert(lcd);
 if(parked){expectDischarged();for(int pin:BUS_PINS)levels[pin]=0;}
 else{assert(!biasGood && logicSupply && tpsWakeup && !tpsPwrup);levels[PIN_SPV]=levels[PIN_XSTL]=levels[PIN_XLE]=1;}
 lcdBusParked=parked;
}
bool setOutput(uint8_t p,bool high){
 if(high){assert(p==PIN_SCREEN_POWER);screenSupply=true;return true;}
 assert((p==PIN_SCREEN_POWER || p==PIN_RADIO_POWER) && !lcd);
 expectLow();for(int pin:BUS_PINS)assert(held[pin]);screenSupply=false;return true;
}
bool readInputs(uint16_t& out){out=(screenSupply?1u<<PIN_SCREEN_POWER:0);return true;}
bool writeTpsLines(){
 if(!tpsPwrup){
  assert(levels[PIN_XOE]==0 && levels[PIN_MODE]==0);
  if(!tpsWakeup)assert(levels[PIN_SPV]==0);
  biasGood=false;pgReg=0;enableReg&=0x20;
 }else{assert(logicSupply && !lcdBusParked);biasGood=true;pgReg=0xFA;enableReg|=0x1F;}
 return true;
}
bool tpsRead(uint8_t reg,uint8_t& out){
 ++reads;
 if(reg==TPS_DWNSEQ1){if(sequenceOk)out=sequence;return sequenceOk;}
 if(!tpsWakeup && !responds)return false;
 if(reg==TPS_REVID)out=0x65;
 else if(reg==TPS_ENABLE){if(failEnableRead)return false;out=enableReg;}
 else if(reg==TPS_PG){if(failPgRead)return false;out=pgReg;}
 else if(reg==TPS_VCOM1)out=0x78;
 else{assert(reg==TPS_VCOM2);out=0;}
 return true;
}
bool tpsWrite(uint8_t reg,uint8_t value){
 assert(lcd);
 if(reg==TPS_ENABLE){
  if(value==0){
   expectDischarged();expectLow();assert(!biasGood && lcdBusParked);
   if(failDisableWrite)return false;
   ++switchWrites;logicSupply=false;
  }else if(value==TPS_ENABLE_LOGIC){
   assert(tpsWakeup && !tpsPwrup && !biasGood);logicSupply=true;
  }else{assert(value==0x3F && tpsWakeup && !lcdBusParked && logicSupply);}
  enableReg=value;
 }
 else assert(reg==TPS_UPSEQ0 || reg==TPS_UPSEQ1 || reg==TPS_VCOM1 || reg==TPS_VCOM2);
 return true;
}
bool waitPowerGoodPin(uint32_t){return biasGood;}
bool waitRailsGood(uint32_t){return biasGood && logicSupply && !failPowerGood;}
"""
for sig in ['uint32_t powerDownWaitMs(','void logPowerDownState(','void disablePanelLogicAfterDischarge(','void boardSetCtrl(',
            'void boardPowerOff(','bool powerOnOnce(','void holdPanelBusForSleepImpl()']:
 code+=fn(sig)
code+=r"""
void reset(uint8_t seq=0xE0,unsigned wait=201,bool readOk=true){
 sequence=seq;expectedWait=wait;sequenceOk=readOk;responds=true;
 failEnableRead=failPgRead=failDisableWrite=failPowerGood=false;
 us=offStart=0;deinits=inits=switchWrites=reads=0;
 tpsVcomCtrl=tpsPwrup=tpsWakeup=tpsOk=lcd=screenSupply=logicSupply=biasGood=true;
 lcdBusParked=false;enableReg=0x3F;pgReg=0xFA;control={true,true,true,true};
 for(int pin:BUS_PINS){held[pin]=false;levels[pin]=1;}
}
int main(){
 assert(powerDownWaitMs(0xE0)==201 && powerDownWaitMs(0)==141 && powerDownWaitMs(0xFF)==2430);
 for(int trial=0;trial<5;++trial){
  if(trial==0)reset();if(trial==1)reset(0,141);if(trial==2)reset(0xFF,2430);if(trial==3)reset(0,2430,false);
  if(trial==4){reset();responds=false;}
  boardPowerOff(&control);
  assert(lcd && logicSupply==(trial==4) && !biasGood && !tpsOk && screenSupply && switchWrites==(trial==4?0:1) && !deinits);
  assert(levels[PIN_SPV]==0 && levels[PIN_XOE]==0 && levels[PIN_MODE]==0);
  assert(us==12+(1+expectedWait)*1000);
  auto before=us;auto readsBefore=reads;auto writesBefore=switchWrites;boardPowerOff(&control);
  assert(us==before+1012 && reads==readsBefore && !deinits && switchWrites==writesBefore);
  holdPanelBusForSleepImpl();assert(!screenSupply && deinits==1);expectLow();
 }
 reset();
 for(int frame=0;frame<25;++frame){
  offStart=us;boardPowerOff(&control);assert(lcd && lcdBusParked && !logicSupply && !deinits && switchWrites==frame+1);expectLow();
  assert(powerOnOnce(&control));assert(lcd && !lcdBusParked && logicSupply && !deinits && switchWrites==frame+1);
  assert(levels[PIN_XOE]==1);
 }
 offStart=us;boardPowerOff(&control);failPowerGood=true;
 assert(!powerOnOnce(&control) && !lcdBusParked && !deinits && switchWrites==26);
 // Unknown/live rails or a failed write must leave the logic switch alone.
 for(int failure=0;failure<5;++failure){
  reset();offStart=us;us=12+(1+expectedWait)*1000;biasGood=false;lcdBusParked=true;
  for(int pin:BUS_PINS)levels[pin]=0;
  enableReg=failure==3?0x21:0x20;pgReg=failure==4?0x80:0;
  failEnableRead=failure==0;failPgRead=failure==1;failDisableWrite=failure==2;
  disablePanelLogicAfterDischarge();assert(logicSupply && !switchWrites);
 }
 std::puts("Logic-off idle: full discharge/all-low before logic cutoff; 25 restart cycles restore logic and pads before HV; LCD resources retained; failed-read/write/live-HV guards and sleep passed");
}
"""
with tempfile.TemporaryDirectory(prefix='metalio-idle-off-') as tmp:
 p=Path(tmp);(p/'test.cpp').write_text(code)
 subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)
