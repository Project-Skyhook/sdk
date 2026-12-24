#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace arenas::overhead_policy {
constexpr size_t recordBytes=48,headerOffset=40,maxRecords=128;
static_assert(sizeof(void*)==8&&headerOffset+sizeof(void*)==recordBytes,"Exact x64 native record contract required");
inline bool IsArena(const char* name) {
 return name&&(std::strcmp(name,"survival_arenas")==0||std::strcmp(name,"survival_arenas_solo")==0||std::strcmp(name,"survival_arenas_duels")==0);
}
inline bool Qualified(uintptr_t caller,uintptr_t expectedCaller,uintptr_t compare,uintptr_t expectedCompare,size_t width,size_t count) {
 return caller==expectedCaller&&compare==expectedCompare&&width==recordBytes&&count>0&&count<=maxRecords;
}
inline bool RedirectRecord(void* record,bool arena,bool player,const void* source,const void* target,bool validTarget) {
 if(!record||!arena||!player||!source||!target||source==target||!validTarget)return false;
 auto* bytes=static_cast<unsigned char*>(record);const void* current{};
 std::memcpy(&current,bytes+headerOffset,sizeof(current));
 if(current!=source)return false;
 std::memcpy(bytes+headerOffset,&target,sizeof(target));return true;
}
inline uint64_t NonHeaderFingerprint(const void* base,size_t count) {
 uint64_t value=1469598103934665603ull;
 for(size_t row=0;row<count;++row)for(size_t i=0;i<headerOffset;++i) {
  value^=static_cast<const unsigned char*>(base)[row*recordBytes+i];value*=1099511628211ull;
 }
 return value;
}
}
