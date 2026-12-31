#!/usr/bin/env python3
"""Run production Fast draw + shutdown handoff on two real host threads."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'src/driver/EpdiyDriver.cpp').read_text()
def function(signature):
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'

code = r'''
#include <cassert>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
using namespace std::chrono_literals;
#define CONFIG_PM_ENABLE 1
constexpr int ESP_OK=0,ESP_PM_NO_LIGHT_SLEEP=1;
struct PmLock{std::atomic<int> depth{0};};using esp_pm_lock_handle_t=PmLock*;
esp_pm_lock_handle_t g_shutdownPmLock=nullptr;
bool failPmCreate=false,failPmAcquire=false;
int esp_pm_lock_create(int,int,const char*,PmLock** out){if(failPmCreate)return -1;*out=new PmLock;return ESP_OK;}
int esp_pm_lock_acquire(PmLock* p){if(failPmAcquire)return -1;++p->depth;return ESP_OK;}
void esp_pm_lock_release(PmLock* p){assert(p->depth.fetch_sub(1)==1);}
void esp_pm_lock_delete(PmLock* p){assert(p->depth==0);delete p;}
constexpr int portMAX_DELAY=-1,pdTRUE=1,pdPASS=1;
struct Semaphore {bool mutex=false,ready=false;std::mutex lock;std::condition_variable cv;std::thread::id owner;};
using SemaphoreHandle_t=Semaphore*;
Semaphore displayLock{true};SemaphoreHandle_t g_lock=&displayLock,g_shutdownDone=nullptr;
int xSemaphoreTake(Semaphore* s,int wait){
 std::unique_lock lock(s->lock);
 if(wait==0 && (s->mutex?s->owner!=std::thread::id{}:!s->ready))return 0;
 s->cv.wait(lock,[&]{return s->mutex?s->owner==std::thread::id{}:s->ready;});
 if(s->mutex)s->owner=std::this_thread::get_id();else s->ready=false;
 return pdTRUE;
}
void xSemaphoreGive(Semaphore* s){std::lock_guard lock(s->lock);
 if(s->mutex){assert(s->owner==std::this_thread::get_id());s->owner={};}else{assert(!s->ready);s->ready=true;}s->cv.notify_one();}
bool ownsLock(){std::lock_guard lock(displayLock.lock);return displayLock.owner==std::this_thread::get_id();}
bool failSemaphore=false,failTask=false;
Semaphore* xSemaphoreCreateBinary(){return failSemaphore?nullptr:new Semaphore;}
void vSemaphoreDelete(Semaphore* s){delete s;}
struct Stop{};
struct Task {std::mutex lock;std::condition_variable cv;bool notified=false,stop=false;std::thread thread;};
using TaskHandle_t=Task*;TaskHandle_t g_shutdownTask=nullptr;
thread_local Task* currentTask=nullptr;
int xTaskCreatePinnedToCore(void(*entry)(void*),const char*,int stack,void*,int priority,Task** out,int core){
 assert(stack>=4096&&priority<24&&core==0);if(failTask)return 0;
 *out=new Task;Task* t=*out;t->thread=std::thread([=]{currentTask=t;try{entry(nullptr);}catch(Stop&){};});return pdPASS;}
void xTaskNotifyGive(Task* t){std::lock_guard lock(t->lock);assert(!t->notified);t->notified=true;t->cv.notify_one();}
unsigned ulTaskNotifyTake(int,int){auto* t=currentTask;std::unique_lock lock(t->lock);
 t->cv.wait(lock,[&]{return t->stop||t->notified;});if(t->stop)throw Stop{};t->notified=false;return 1;}
struct EpdBus{};struct EpdRect{int16_t x,y,width,height;};
enum class RefreshMode{Fast,Half,Full};
enum EpdDrawError{EPD_DRAW_SUCCESS,EPD_DRAW_EMPTY_LINE_QUEUE};
enum EpdDrawMode{MODE_DU=1,MODE_GC16=2,MODE_GL16=5,MODE_BALANCED_FEED=0x10000,MODE_SPATIAL_WIPE_GL=0x1000,MODE_PACKING_1PPB_DIFFERENCE=0x40};
struct EpdWaveform{} MY_WAVEFORM,fastWave;
struct Request{bool full,gray,spatial;const EpdRect* window=nullptr;};
struct DrawCompletion{const char* mode;const char* reason;int64_t powerOnStart,scanStart,scanEnd;EpdDrawError result;};
DrawCompletion g_shutdownJob{};
std::atomic<bool> g_shutdownBusy{false};bool g_shutdownPending=false;
bool g_started=true,g_glassMatchesFront=true,g_basePending=false,g_resyncPending=false,g_bootCleanPending=false;
bool g_textAaWipeReverse=false;uint8_t g_textAaAnimation=0,g_textAaAnimationSpeed=1,g_idleDiagnosticStep=0;
uint32_t g_idleDiagnosticAt=0,cpuMhz=80;
uint8_t front[8],back[8],diff[16],columns[2];bool lines[4];
struct State{uint8_t* front_fb=front;uint8_t* back_fb=back;uint8_t* difference_fb=diff;bool* dirty_lines=lines;uint8_t* dirty_columns=columns;}g_hl;
std::atomic<int> scans{0},expansions{0},powerOns{0},powerOffs{0},sleepHolds{0};
std::atomic<bool> rails{false};bool scanFail=false;
std::mutex gateLock;std::condition_variable gateCv;bool blockShutdown=false,shutdownEntered=false,releaseShutdown=false;
void epd_poweron(){assert(ownsLock()&&cpuMhz==320&&!rails);rails=true;++powerOns;}
void epd_poweroff(){assert(ownsLock());
 {std::unique_lock lock(gateLock);shutdownEntered=true;gateCv.notify_all();if(blockShutdown)gateCv.wait(lock,[]{return releaseShutdown;});}
 rails=false;++powerOffs;}
namespace metalioplus{bool panelPowerGood(){return true;}void holdPanelBusForSleep(){assert(!rails&&ownsLock());++sleepHolds;}}
struct Logger{template<class... A>void printf(const char*,A...){}}logger;
#define INX_SERIAL logger
unsigned long millis(){return 100;}
int64_t esp_timer_get_time(){return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
uint32_t getCpuFrequencyMhz(){return cpuMhz;}bool setCpuFrequencyMhz(uint32_t mhz){cpuMhz=mhz;return true;}
void delay(unsigned){}
int epd_width(){return 4;}int epd_height(){return 4;}EpdRect epd_full_screen(){return {0,0,4,4};}
uint32_t expandFrame(const uint8_t* fb){++expansions;bool changed=memcmp(front,fb,8);memcpy(front,fb,8);return changed;}
const EpdWaveform* my_waveform_conditioned_du(){return &MY_WAVEFORM;}
const EpdWaveform* my_waveform_fast_paper_finish(){return &fastWave;}
const EpdWaveform* my_waveform_gray8(){return &MY_WAVEFORM;}
const EpdWaveform* my_waveform_wipe_gl(int){return &MY_WAVEFORM;}
const EpdWaveform* my_waveform_text_aa_none(){return &MY_WAVEFORM;}
const EpdWaveform* active=nullptr;void epd_hl_waveform(State*,const EpdWaveform* w){active=w;}
EpdDrawError scan(){assert(ownsLock()&&rails&&cpuMhz==320);++scans;
 if(scanFail)return EPD_DRAW_EMPTY_LINE_QUEUE;memcpy(back,front,8);return EPD_DRAW_SUCCESS;}
EpdDrawError epd_hl_update_screen_full(State*,EpdDrawMode mode,int){if(mode==MODE_DU)assert(active==&fastWave);return scan();}
EpdDrawError epd_hl_update_screen(State*,EpdDrawMode,int){return scan();}
EpdDrawError epd_clear_checked(){return scan();}
EpdDrawError epd_hl_update_screen_from_white(State*,EpdDrawMode,int){return scan();}
EpdDrawError epd_draw_base(EpdRect,uint8_t*,EpdRect,EpdDrawMode,int,void*,void*,const EpdWaveform*,const EpdRect*){return scan();}
void epd_difference_image_cropped(uint8_t*,uint8_t*,EpdRect,uint8_t*,bool*,uint8_t*){}
struct EpdiyDriver {
 bool supportsAsyncDisplay()const;bool asyncDisplayBusy()const;
 bool displayStart(EpdBus&,const uint8_t*,const uint8_t*,RefreshMode,bool);void displayFinish(EpdBus&,const uint8_t*);
 void display(EpdBus&,const uint8_t*,const uint8_t*,RefreshMode,bool);void deepSleep(EpdBus&);
};
'''
for signature in ['bool acquireShutdownPmLock()', 'void releaseShutdownPmLock()',
                  'void finish()', 'void completeDraw(', 'void shutdownWorker(', 'void beginShutdownWorker()',
                  'void draw(Request request', 'bool prepare(', 'bool EpdiyDriver::supportsAsyncDisplay()',
                  'bool EpdiyDriver::asyncDisplayBusy()', 'bool EpdiyDriver::displayStart(',
                  'void EpdiyDriver::displayFinish(', 'void EpdiyDriver::display(EpdBus&',
                  'void EpdiyDriver::deepSleep(']:
    code += function(signature)
code += r'''
void arm(){std::lock_guard lock(gateLock);blockShutdown=true;shutdownEntered=releaseShutdown=false;}
void entered(){std::unique_lock lock(gateLock);assert(gateCv.wait_for(lock,2s,[]{return shutdownEntered;}));}
void release(){std::lock_guard lock(gateLock);releaseShutdown=true;blockShutdown=false;gateCv.notify_all();}
int main(){
 EpdiyDriver driver;EpdBus bus;uint8_t frame[8]={};
 failPmCreate=true;beginShutdownWorker();assert(!driver.supportsAsyncDisplay()&&!g_shutdownPmLock);
 failPmCreate=false;
 failSemaphore=true;beginShutdownWorker();assert(!driver.supportsAsyncDisplay()&&!g_shutdownDone);
 failSemaphore=false;failTask=true;beginShutdownWorker();assert(!driver.supportsAsyncDisplay()&&!g_shutdownDone);
 failTask=false;beginShutdownWorker();assert(driver.supportsAsyncDisplay());
 for(int i=1;i<=25;++i){
  memset(frame,i,8);arm();int before=scans;
  assert(driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false));
  // The full scan is complete, input is no longer referenced, CPU restored,
  // but shutdown is still pending and its worker owns its own display mutex.
  entered();assert(scans==before+1&&driver.asyncDisplayBusy()&&g_shutdownPending&&cpuMhz==80&&g_shutdownPmLock->depth==1);
  memset(frame,255,8);for(auto value:back)assert(value==i);
  std::atomic<bool> joined{false};
  std::thread waiter([&]{driver.displayFinish(bus,frame);joined=true;});
  std::this_thread::sleep_for(2ms);assert(!joined);
  release();waiter.join();assert(!driver.asyncDisplayBusy()&&!g_shutdownPending&&!rails&&g_shutdownPmLock->depth==0);
  before=powerOffs;driver.displayFinish(bus,frame);assert(powerOffs==before);
 }
 // A quick next submission must not expand or power the next frame until
 // the old shutdown completes, even though normal host drawing is allowed.
 memset(frame,42,8);arm();assert(driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false));entered();
 int beforeExpand=expansions,beforePower=powerOns;memset(frame,43,8);
 std::thread next([&]{driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false);});
 std::this_thread::sleep_for(2ms);assert(expansions==beforeExpand&&powerOns==beforePower);
 release();next.join();driver.displayFinish(bus,frame);assert(expansions==beforeExpand+1);
 // Sleep joins the same shutdown before powering off again or parking bus.
 memset(frame,44,8);arm();assert(driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false));entered();
 std::thread sleep([&]{driver.deepSleep(bus);});std::this_thread::sleep_for(2ms);assert(!sleepHolds);
 release();sleep.join();assert(sleepHolds==1&&!rails&&!g_shutdownPending);
 // Boot, explicit Full, failed Fast and blocking display never defer.
 g_bootCleanPending=true;assert(!driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false));assert(!rails);
 assert(!driver.displayStart(bus,frame,nullptr,RefreshMode::Full,false)&&!rails);
 memset(frame,45,8);scanFail=true;assert(!driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false)&&!rails);
 scanFail=false;driver.display(bus,frame,nullptr,RefreshMode::Fast,false);assert(!rails&&!g_shutdownPending);
 memset(frame,46,8);failPmAcquire=true;
 assert(!driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false)&&!rails&&g_shutdownPmLock->depth==0);
 failPmAcquire=false;
 int previous=scans;assert(!driver.displayStart(bus,frame,nullptr,RefreshMode::Fast,false)&&scans==previous);
 assert(!driver.displayStart(bus,nullptr,nullptr,RefreshMode::Fast,false));
 {std::lock_guard lock(g_shutdownTask->lock);g_shutdownTask->stop=true;g_shutdownTask->cv.notify_one();}
 g_shutdownTask->thread.join();delete g_shutdownTask;g_shutdownTask=nullptr;vSemaphoreDelete(g_shutdownDone);
 esp_pm_lock_delete(g_shutdownPmLock);
 puts("Fast handoff: 25 real-thread shutdown cycles; scan complete before return, owned mutex, immutable native history, next-frame/sleep joins, no-op/error/boot/full/blocking and allocation fallbacks passed");
}
'''
with tempfile.TemporaryDirectory(prefix='metalio-shutdown-') as directory:
    path = Path(directory)
    (path / 'test.cpp').write_text(code)
    subprocess.run(['c++','-std=c++20','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers',
                    '-fsanitize=address,undefined','-pthread',str(path/'test.cpp'),'-o',str(path/'test')],check=True)
    subprocess.run([str(path/'test')],check=True,timeout=20)
