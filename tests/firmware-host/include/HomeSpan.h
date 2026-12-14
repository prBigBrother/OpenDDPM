#pragma once
#include <cstdint>
#include <cstdlib>
using boolean=bool;
enum class StatusCode {OK,Unable};
struct TLV8 {void add(int){}void add(int,int,uint8_t*){}};
struct SpanCharacteristic {
 int value=0;StatusCode status=StatusCode::OK;
 template<typename T>explicit SpanCharacteristic(T){}SpanCharacteristic()=default;
 bool updated(){return false;}template<typename T=int>T getNewVal(){return value;}template<typename T=int>T getVal(){return value;}
 void setVal(int v){value=v;}void setTLV(TLV8&){}unsigned getIID(){return 1;}void setReadStatus(StatusCode s){status=s;}
};
struct SpanService {virtual ~SpanService()=default;virtual boolean update(){return true;}void setPrimary(){}void addLink(SpanService*){}unsigned getIID(){return 1;}};
namespace Service {struct Television:SpanService{};struct InputSource:SpanService{};struct AccessoryInformation:SpanService{};}
namespace Characteristic {
#define CHR(name) struct name:SpanCharacteristic {using SpanCharacteristic::SpanCharacteristic;};
CHR(ConfiguredName) CHR(SleepDiscoveryMode) CHR(Active) CHR(ActiveIdentifier) CHR(RemoteKey) CHR(DisplayOrder) CHR(Identifier) CHR(InputSourceType) CHR(IsConfigured) CHR(CurrentVisibilityState) CHR(TargetVisibilityState) CHR(Identify) CHR(Name) CHR(Manufacturer) CHR(Model) CHR(SerialNumber) CHR(FirmwareRevision)
#undef CHR
}
struct SpanAccessory {explicit SpanAccessory(int){}};
enum class Category {Television};
struct FakeSpan {
 template<typename T>FakeSpan &setLogLevel(T){return *this;}template<typename T>FakeSpan &setSerialInputDisable(T){return *this;}
 template<typename T>FakeSpan &setPortNum(T){return *this;}template<typename T>FakeSpan &setHostNameSuffix(T){return *this;}
 void setWifiCredentials(const char*,const char*){}void setPairingCode(const char*){}void setQRID(const char*){}
 template<typename T>void setPairCallback(T){}template<typename T>void setConnectionCallback(T){}template<typename T>void setGetCharacteristicsCallback(T){}
 void begin(Category,const char*,const char*,const char*){}void deleteAccessory(int){}void resetIID(unsigned){}void updateDatabase(){}
} inline homeSpan;
struct HapQR {const char *get(unsigned,const char*,int){return "X-HM://000000000TEST";}};
