bool KnownExe() {
 wchar_t path[MAX_PATH]{};if(!GetModuleFileNameW(nullptr,path,MAX_PATH))return false;
 std::ifstream stream(path,std::ios::binary);if(!stream)return false;
 BCRYPT_ALG_HANDLE algorithm{};BCRYPT_HASH_HANDLE hash{};
 if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
 DWORD bytes=0,written=0;bool ok=BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&bytes),sizeof(bytes),&written,0)>=0;
 std::vector<unsigned char> object(bytes);
 if(ok)ok=BCryptCreateHash(algorithm,&hash,object.data(),bytes,nullptr,0,0)>=0;
 std::array<char,65536> chunk{};
 while(ok&&stream){stream.read(chunk.data(),chunk.size());if(stream.gcount()>0)ok=BCryptHashData(hash,reinterpret_cast<PUCHAR>(chunk.data()),static_cast<ULONG>(stream.gcount()),0)>=0;}
 std::array<unsigned char,32> digest{};
 if(ok)ok=BCryptFinishHash(hash,digest.data(),static_cast<ULONG>(digest.size()),0)>=0;
 if(hash)BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(algorithm,0);
 char hex[65]{};for(size_t i=0;i<digest.size();++i)sprintf_s(hex+2*i,3,"%02x",digest[i]);
 return ok&&strcmp(hex,"bfe9066cf13db3b72fb1017a385260ac2337442f82c4acc96fca40cb7ff306ef")==0;
}
bool Signatures() {
 const unsigned char sort[]={0x40,0x55,0x41,0x54,0x41,0x56,0x48,0x81,0xec,0x40,0x04,0x00,0x00};
 const unsigned char call[]={0x49,0x63,0xd7,0x4c,0x8d,0x0d,0xfb,0xfa,0xff,0xff,0x41,0xb8,0x30,0,0,0,0x48,0x8d,0x4c,0x24,0x50,0xe8,0x3b,0xd3,0x84,0};
 const unsigned char asset[]={0x8b,0xd1,0x4c,0x8d,0x0d,0xb7,0xd9,0xdf,0x26,0x81,0xe2,0xff,0xff,0x03,0x00};
 const unsigned char current[]={0x48,0x8b,0x05,0x39,0xd5,0xe5,0x26,0x48,0x85,0xc0,0x75,0x08,0x48,0x8d,0x05};
 // Original allocation consumes the selected header's dataSize before adding
 // the native 0x60 instance prefix. No allocated RUI header is edited.
 const unsigned char allocation[]={0x0f,0xb7,0x48,0x44,0x83,0xc1,0x60};
 return memcmp(image+0x11BBEE0,sort,sizeof(sort))==0&&memcmp(image+0x96EB8B,call,sizeof(call))==0
  &&memcmp(image+0x442170,asset,sizeof(asset))==0&&memcmp(image+0x1FE4B0,current,sizeof(current))==0
  &&memcmp(image+0x96EBF5,allocation,sizeof(allocation))==0;
}
