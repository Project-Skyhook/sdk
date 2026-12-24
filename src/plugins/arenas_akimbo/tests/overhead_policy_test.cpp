#include "overhead_policy.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr,"CHECK failed at line %d: %s\n",__LINE__,#condition); std::abort(); } } while (false)
using namespace arenas::overhead_policy;
using Row=std::array<unsigned char,48>;
int source,target,other;
int Compare(const void* a,const void* b) {
 float x{},y{};std::memcpy(&x,static_cast<const unsigned char*>(a)+32,4);std::memcpy(&y,static_cast<const unsigned char*>(b)+32,4);
 return (x>y)-(x<y);
}
Row Make(unsigned seed,float depth) {
 Row row{};for(size_t i=0;i<row.size();++i)row[i]=static_cast<unsigned char>(i*31+seed);
 const void* ptr=&source;std::memcpy(row.data()+40,&ptr,8);std::memcpy(row.data()+32,&depth,4);return row;
}
int main() {
 unsigned cases=0;
 for(const char* name: {"survival_arenas","survival_arenas_solo","survival_arenas_duels"}){CHECK(IsArena(name));++cases;}
 for(const char* name: std::array<const char*,6>{nullptr,"survival_dev","SURVIVAL_ARENAS","survival_arenas_duels_extra","xsurvival_arenas",""}){CHECK(!IsArena(name));++cases;}
 CHECK(Qualified(1,1,2,2,48,1));++cases;CHECK(Qualified(1,1,2,2,48,128));++cases;
 for(auto count:{size_t(0),size_t(129),size_t(-1)}){CHECK(!Qualified(1,1,2,2,48,count));++cases;}
 for(size_t width:{size_t(0),size_t(40),size_t(56)}){CHECK(!Qualified(1,1,2,2,width,1));++cases;}
 CHECK(!Qualified(9,1,2,2,48,1));CHECK(!Qualified(1,1,9,2,48,1));cases+=2;
 for(unsigned mask=0;mask<128;++mask) {
  const bool arena=(mask&1)!=0,player=(mask&2)!=0,valid=(mask&4)!=0;
  const void* s=(mask&8)?nullptr:&source;const void* t=(mask&16)?nullptr:&target;
  auto row=Make(mask,4);if(mask&32){const void* p=&other;std::memcpy(row.data()+40,&p,8);}if(mask&64)t=s;
  const auto before=row;const bool expected=arena&&player&&valid&&s&&t&&s!=t&&!(mask&32);
  CHECK(RedirectRecord(row.data(),arena,player,s,t,valid)==expected);
  CHECK(std::memcmp(before.data(),row.data(),40)==0);
  if(!expected)CHECK(before==row);else{const void* actual{};std::memcpy(&actual,row.data()+40,8);CHECK(actual==t);}
  ++cases;
 }
 CHECK(!RedirectRecord(nullptr,true,true,&source,&target,true));++cases;
 std::array<Row,5> before{Make(7,4),Make(11,1),Make(15,5),Make(23,2),Make(33,3)};
 auto after=before;const auto fingerprint=NonHeaderFingerprint(after.data(),after.size());
 for(size_t i=0;i<after.size();++i)CHECK(RedirectRecord(after[i].data(),true,true,&source,&target,true));
 CHECK(fingerprint==NonHeaderFingerprint(after.data(),after.size()));++cases;
 std::qsort(before.data(),before.size(),48,Compare);std::qsort(after.data(),after.size(),48,Compare);
 for(size_t i=0;i<after.size();++i){CHECK(std::memcmp(before[i].data(),after[i].data(),40)==0);++cases;}
 std::array<unsigned char,80> guarded{};guarded.fill(0xA7);auto row=Make(19,8);std::memcpy(guarded.data()+16,row.data(),48);const auto old=guarded;
 CHECK(RedirectRecord(guarded.data()+16,true,true,&source,&target,true));
 for(size_t i=0;i<guarded.size();++i)if(i<56||i>=64)CHECK(guarded[i]==old[i]);++cases;
 // The runtime invariant must detect every single-byte body change while
 // intentionally ignoring every byte in the only permitted pointer field.
 const auto pristine=Make(71,3);
 for(size_t i=0;i<48;++i){auto changed=pristine;changed[i]^=0x80;CHECK((NonHeaderFingerprint(changed.data(),1)==NonHeaderFingerprint(pristine.data(),1))==(i>=40));++cases;}
 std::array<Row,128> maximumBatch{};
 for(size_t i=0;i<maximumBatch.size();++i)maximumBatch[i]=Make(static_cast<unsigned>(i),static_cast<float>(i%9));
 auto sortedOriginal=maximumBatch;const auto maximumFingerprint=NonHeaderFingerprint(maximumBatch.data(),maximumBatch.size());
 for(auto& batchRow:maximumBatch)CHECK(RedirectRecord(batchRow.data(),true,true,&source,&target,true));
 CHECK(maximumFingerprint==NonHeaderFingerprint(maximumBatch.data(),maximumBatch.size()));++cases;
 std::qsort(sortedOriginal.data(),sortedOriginal.size(),48,Compare);std::qsort(maximumBatch.data(),maximumBatch.size(),48,Compare);
 for(size_t i=0;i<maximumBatch.size();++i){CHECK(std::memcmp(sortedOriginal[i].data(),maximumBatch[i].data(),40)==0);++cases;}
 std::printf("%u overhead guard, refusal, byte-preservation, sort and canary cases passed\n",cases);
}
