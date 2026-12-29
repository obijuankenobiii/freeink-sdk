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
enum class RefreshMode{Fast,Half,Full};struct Request{bool full,gray,spatial;};
bool g_started=true,g_glassMatchesFront=true,g_resyncPending=false,g_basePending=false,g_bootCleanPending=false;
uint32_t changed=1;int expansions=0;uint32_t expandFrame(const uint8_t*){++expansions;return changed;}
"""+fn('bool prepare(')+r"""
int main(){uint8_t fb=0;Request r;
assert(prepare(&fb,RefreshMode::Fast,r) && !r.full && !r.gray && !r.spatial);
changed=0;assert(!prepare(&fb,RefreshMode::Fast,r));
g_bootCleanPending=true;assert(prepare(&fb,RefreshMode::Fast,r));g_bootCleanPending=false;
g_resyncPending=true;assert(prepare(&fb,RefreshMode::Fast,r));g_resyncPending=false;
g_glassMatchesFront=false;assert(prepare(&fb,RefreshMode::Fast,r));g_glassMatchesFront=true;
assert(prepare(&fb,RefreshMode::Half,r) && r.full);assert(prepare(&fb,RefreshMode::Full,r) && r.full);
g_basePending=true;changed=1;assert(prepare(&fb,RefreshMode::Fast,r) && !g_basePending);
int old=expansions;assert(!prepare(nullptr,RefreshMode::Fast,r) && expansions==old);
g_started=false;assert(!prepare(&fb,RefreshMode::Fast,r) && expansions==old);
puts("Vendor refresh policy: Fast/full/unchanged/resync/staged-base selection and invalid inputs passed");}
"""
run(code)
