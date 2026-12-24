// CLIENT-only, exact native build. Only transient record+40 is writable.
#include "core/stdafx.h"
#include "overhead_redirect.h"
#include "overhead_policy.h"
#include <array>
#include <atomic>
#include <fstream>
#include <intrin.h>
namespace {
using Compare=int (*)(const void*,const void*);
using Sort=void (*)(void*,size_t,size_t,Compare);
using Asset=void* (*)(uint64_t);
using Playlist=const char* (*)();
using Query=bool (*)(void*);
unsigned char* image{};
Sort originalSort{};
arenas::overhead_redirect::Trace traceSink{};
std::atomic<unsigned> frames{},snapshots{},previousState{~0u};
std::atomic<bool> mutationFault{};
bool installed{};
struct Route{uint64_t source,target;const char* name;uint16_t bytes,jobs;};
constexpr Route routes[]={
 {0x8EBA4AF7B7073900ull,0x6391F72005F6FFACull,"arenas_s25_targetinfo_pilot_survival",648,13},
 {0x1ADB0B5061C0B35Full,0x6391F72005F6FFACull,"arenas_s25_targetinfo_pilot_survival",648,13},
 {0xF5AEF24DCE34FF46ull,0x23E7FE3A1C644AA8ull,"arenas_s25_targetinfo_survival_friendly",644,12},
};
template<class T>T Read(const void* p,size_t offset){T out{};memcpy(&out,static_cast<const unsigned char*>(p)+offset,sizeof(out));return out;}
void Log(const char* format,...){
 if(!traceSink)return;char line[1024]{};va_list args;va_start(args,format);_vsnprintf_s(line,sizeof(line),_TRUNCATE,format,args);va_end(args);traceSink(line);
}
#include "known_native.inc"
bool Arena(){return arenas::overhead_policy::IsArena(reinterpret_cast<Playlist>(image+0x1FE4B0)());}
bool Player(void* entity){if(!entity)return false;auto table=Read<const unsigned char*>(entity,0);return Read<Query>(table,0x4b8)(entity);}
bool ValidTarget(const void* header,const Route& row){
 if(!header)return false;const char* name=Read<const char*>(header,0);
 return name&&strcmp(name,row.name)==0&&Read<uint16_t>(header,0x44)==row.bytes&&Read<uint16_t>(header,0x4c)==row.jobs;
}
__declspec(noinline) void RedirectSort(void* base,size_t count,size_t width,Compare compare){
 using namespace arenas::overhead_policy;
 if(Qualified(reinterpret_cast<uintptr_t>(_ReturnAddress()),reinterpret_cast<uintptr_t>(image)+0x96EBA5,
  reinterpret_cast<uintptr_t>(compare),reinterpret_cast<uintptr_t>(image)+0x96E690,width,count)){
  const unsigned frame=frames.fetch_add(1);const bool arena=Arena();const auto find=reinterpret_cast<Asset>(image+0x442170);
  std::array<void*,3> sources{},targets{};std::array<bool,3> valid{};std::array<void*,maxRecords> originalHeaders{};
  unsigned ready=0,players=0,matched=0,redirected=0;
  for(size_t i=0;i<3;++i){sources[i]=find(routes[i].source);targets[i]=find(routes[i].target);valid[i]=ValidTarget(targets[i],routes[i]);if(valid[i])++ready;}
  const uint64_t before=NonHeaderFingerprint(base,count);
  for(size_t i=0;i<count;++i){
   auto* record=static_cast<unsigned char*>(base)+i*recordBytes;void* current=Read<void*>(record,headerOffset);originalHeaders[i]=current;
   const bool player=Player(Read<void*>(record,0));if(player)++players;
   for(size_t row=0;row<3;++row)if(player&&current&&current==sources[row]){
    ++matched;if(RedirectRecord(record,arena&&!mutationFault.load(),player,sources[row],targets[row],valid[row]))++redirected;break;
   }
  }
  const bool preserved=before==NonHeaderFingerprint(base,count);
  if(!preserved){
   // Never repair or rewrite body/flags. Fail closed by restoring only our
   // exact header field and refusing future writes if this invariant fails.
   for(size_t i=0;i<count;++i)memcpy(static_cast<unsigned char*>(base)+i*recordBytes+headerOffset,&originalHeaders[i],8);
   redirected=0;mutationFault=true;
  }
  const unsigned state=(arena?1u:0u)|(ready<<1)|(redirected?16u:0u)|(matched?32u:0u)|(preserved?64u:0u);
  const bool changed=previousState.exchange(state)!=state;
  if((changed||frame<3||frame==300||frame==1200||frame==3600||frame==7200)&&snapshots.fetch_add(1)<40)
   Log("[OverheadRedirect] frame=%u count=%zu players=%u matched=%u ready=%u arena=%d redirected=%u nonHeaderUnchanged=%d mutationFault=%d\n",frame,count,players,matched,ready,arena,redirected,preserved,mutationFault.load());
 }
 originalSort(base,count,width,compare);
}

}
namespace arenas::overhead_redirect {
bool Install(Trace sink){
 if(installed||!sink)return false;traceSink=sink;if(!KnownExe())return false;
 image=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));if(!Signatures())return false;
 HMODULE pinned{};if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCSTR>(&frames),&pinned))return false;
 originalSort=reinterpret_cast<Sort>(image+0x11BBEE0);
 if(DetourTransactionBegin()!=NO_ERROR)return false;LONG error=DetourUpdateThread(GetCurrentThread());
 if(error==NO_ERROR)error=DetourAttach(reinterpret_cast<PVOID*>(&originalSort),reinterpret_cast<PVOID>(&RedirectSort));
 if(error!=NO_ERROR){DetourTransactionAbort();return false;}if(DetourTransactionCommit()!=NO_ERROR)return false;
 installed=true;Log("[OverheadRedirect] exact client ABI verified; Arena-only preallocation frame-header selection.\n");return true;
}
bool Remove(){
 if(!installed)return true;if(DetourTransactionBegin()!=NO_ERROR)return false;LONG error=DetourUpdateThread(GetCurrentThread());
 if(error==NO_ERROR)error=DetourDetach(reinterpret_cast<PVOID*>(&originalSort),reinterpret_cast<PVOID>(&RedirectSort));
 if(error!=NO_ERROR){DetourTransactionAbort();return false;}if(DetourTransactionCommit()!=NO_ERROR)return false;installed=false;return true;
}
}
