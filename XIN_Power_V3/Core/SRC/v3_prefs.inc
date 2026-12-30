/* V3, two reserved settings sectors. First page reserved for V2.
 * Append 32-byte records, erase only a full inactive V3 sector. */
#include "w25q256.h"
#include "ota_layout.h"
#include <stddef.h>
typedef struct {
    uint16_t mv,ma,sleep;
    int16_t zero;
    uint8_t light,sound,rotate,step;
} V3Prefs;
typedef struct {
    uint32_t magic,seq;
    V3Prefs prefs;
    uint32_t reserved[2],crc;
} V3Record;
_Static_assert(sizeof(V3Record)==32,"settings format");
extern void UI_V3ReadPrefs(uint8_t*,uint8_t*,uint8_t*,uint8_t*);
extern void UI_V3RestorePrefs(unsigned,unsigned,unsigned,unsigned);
extern void UI_V3SaveStatus(unsigned);
static V3Prefs savedPrefs={3300,1000,0,0,80,1,0,1},pendingPrefs;
static uint8_t savedFanStartC=POWER_CFG_FAN_START_DEFAULT_C,pendingFanStartC=POWER_CFG_FAN_START_DEFAULT_C;
static uint8_t savedFanStopC=POWER_CFG_FAN_STOP_DEFAULT_C,pendingFanStopC=POWER_CFG_FAN_STOP_DEFAULT_C;
static uint8_t savedOtpC=POWER_CFG_OTP_DEFAULT_C,pendingOtpC=POWER_CFG_OTP_DEFAULT_C;
static uint8_t nvClampStopC(uint8_t fs,uint8_t fc){
    if(fs==0U)fs=(fc>POWER_CFG_FAN_HYST_C)?(uint8_t)(fc-POWER_CFG_FAN_HYST_C):POWER_CFG_FAN_STOP_MIN_C;
    if(fs<POWER_CFG_FAN_STOP_MIN_C)fs=POWER_CFG_FAN_STOP_MIN_C;
    if(fs>=fc)fs=(fc>POWER_CFG_FAN_STOP_MIN_C)?(uint8_t)(fc-POWER_CFG_FAN_MIN_GAP_C):POWER_CFG_FAN_STOP_MIN_C;
    if(fs>POWER_CFG_FAN_STOP_MAX_C)fs=POWER_CFG_FAN_STOP_MAX_C;
    return fs;
}
static V3Record nvWrite;
static unsigned nvNext[2],nvActive=1,nvDest,nvStage,nvStatus;
static bool nvError,nvLegacy[2],nvCal;
static uint32_t nvSeq,nvChanged,nvSince,nvPoll;
static uint32_t nvCrc(const V3Record *r){
    const uint8_t *p=(const uint8_t*)r;
    uint32_t c=~0U;
    for(unsigned i=0;i<offsetof(V3Record,crc);i++){
        c^=p[i];
        for(unsigned j=0;j<8;j++)c=(c>>1)^((c&1U)?0xEDB88320U:0U);
    }
    return ~c;
}
static bool nvValid(const V3Record *r){
    const V3Prefs *p=&r->prefs;
    unsigned t=p->sleep;
    return r->magic==0x33504E58U && r->crc==nvCrc(r) &&
        p->mv>=POWER_CFG_VOLTAGE_MIN_MV && p->mv<=POWER_CFG_VOLTAGE_MAX_MV &&
        p->ma>=POWER_CFG_CURRENT_MIN_MA && p->ma<=POWER_CFG_CURRENT_MAX_MA &&
        p->zero>=-5000 && p->zero<=5000 && p->step<3 &&
        p->light>=10 && p->light<=100 && p->light%10==0 && p->sound<=1 && p->rotate<=1 &&
        (t==0 || t==30 || t==60 || t==120 || t==300 || t==600);
}
static uint32_t nvBase(unsigned slot){return OTA_SETTINGS_START+slot*4096U;}
static bool nvMode(bool flash){
    DacIdle();
    __HAL_SPI_DISABLE(&hspi2);
    hspi2.Init.CLKPhase=flash?SPI_PHASE_1EDGE:SPI_PHASE_2EDGE;
    hspi2.Init.BaudRatePrescaler=flash?SPI_BAUDRATEPRESCALER_32:SPI_BAUDRATEPRESCALER_256;
    return HAL_SPI_Init(&hspi2)==HAL_OK;
}
static void nvLeave(void){
    if(!nvMode(false)){dac_fault=true;nvError=true;stopOutput("DAC_SPI");}
}
static unsigned nvSr;
static unsigned nvReg(uint8_t cmd){
    uint8_t req[]={cmd,255},reply[]={0,0};
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_RESET);
    HAL_StatusTypeDef rc=HAL_SPI_TransmitReceive(&hspi2,req,reply,2,4);
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_SET);
    return rc==HAL_OK?reply[1]:255;
}
static bool nvSend(uint8_t *frame,unsigned size){
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_RESET);
    HAL_StatusTypeDef rc=HAL_SPI_Transmit(&hspi2,frame,size,8);
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_SET);
    return rc==HAL_OK;
}
static bool nvAddress(bool four){
    uint8_t cmd=four?0xB7:0xE9;
    if(!nvSend(&cmd,1))return false;
    unsigned sr=nvReg(0x15);
    return sr!=255 && (sr&1U)==(unsigned)four;
}
static bool nvRead(uint32_t addr,void *data,unsigned len){
    uint8_t h[]={3,addr>>24,addr>>16,addr>>8,addr};
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_RESET);
    bool ok=HAL_SPI_Transmit(&hspi2,h,5,8)==HAL_OK &&
        HAL_SPI_Receive(&hspi2,data,len,10)==HAL_OK;
    HAL_GPIO_WritePin(GPIOB,FLA_CS_Pin,GPIO_PIN_SET);
    return ok;
}
static bool nvScan(void){
    if(!W25Q256_Init())return false;
    uint8_t wrdi=4;
    if(!nvSend(&wrdi,1) || !nvAddress(true))return false;
    for(unsigned a=0;a<2;a++){
        V3Record page[8];
        nvNext[a]=256;
        for(unsigned off=0;off<4096;off+=256){
            if(!nvRead(nvBase(a)+off,page,sizeof page))return false;
            for(unsigned i=0;i<8;i++){
                V3Record *r=page+i;
                unsigned k=0;
                while(k<sizeof *r && ((uint8_t*)r)[k]==255)k++;
                if(k==sizeof *r)continue;
                if(!off){nvLegacy[a]=true;continue;}
                nvNext[a]=off+(i+1)*32;
                if(nvValid(r) && (!nvStatus || (int32_t)(r->seq-nvSeq)>0)){
                    nvStatus=1;nvActive=a;nvSeq=r->seq;savedPrefs=r->prefs;
                    uint8_t fc=(uint8_t)(r->reserved[0]&0xFFU);
                    uint8_t fs=(uint8_t)((r->reserved[0]>>8U)&0xFFU);
                    uint8_t ot=(uint8_t)((r->reserved[0]>>16U)&0xFFU);
                    savedFanStartC=(fc>=POWER_CFG_FAN_START_MIN_C && fc<=POWER_CFG_FAN_START_MAX_C)?fc:POWER_CFG_FAN_START_DEFAULT_C;
                    savedFanStopC=nvClampStopC(fs,savedFanStartC);
                    savedOtpC=(ot>=POWER_CFG_OTP_MIN_C && ot<=POWER_CFG_OTP_MAX_C)?ot:POWER_CFG_OTP_DEFAULT_C;
                }
            }
        }
    }
    return true;
}
static void nvLoad(void){
    if(dac_fault || (GPIOC->IDR&GPIO_PIN_13)){nvError=true;return;}
    nvError=!nvMode(true);
    if(!nvError){
        nvError=!nvScan();
        if(!nvAddress(false))nvError=true;
    }
    nvLeave();
    pendingPrefs=savedPrefs;
    pendingFanStartC=savedFanStartC;
    pendingFanStopC=savedFanStopC;
    pendingOtpC=savedOtpC;
    otpTripC=savedOtpC;
    FanControl_SetThresholdsC(savedFanStartC,savedFanStopC);
}
static unsigned nvDebug,nvWord;
static bool nvProgram(uint32_t addr){
    uint8_t cmd=6,frame[5+sizeof nvWrite]={0x02,addr>>24,addr>>16,addr>>8,addr};
    memcpy(frame+5,&nvWrite,sizeof nvWrite);
    if(!nvSend(&cmd,1) || (nvReg(5)&3)!=2)return false;
    return nvSend(frame,sizeof frame);
}
static bool nvAdvance(uint32_t now){
    bool busy;
    nvDebug=10+nvStage;
    if(!W25Q256_IsBusy(&busy) || now-nvSince>3000U)return false;
    if(busy)return true;
    if(!nvAddress(true))return false;
    uint32_t addr=nvBase(nvDest)+nvNext[nvDest];
    if(nvStage==1 && nvNext[nvDest]>=4096){
        uint32_t base=nvBase(nvDest);
        uint8_t cmd=6,e[]={0x20,base>>24,base>>16,base>>8,base};
        if(nvLegacy[nvDest] || !nvSend(&cmd,1) || (nvReg(5)&3)!=2 || !nvSend(e,5))return false;
        nvNext[nvDest]=256;nvStage=2;return true;
    }
    if(nvStage<=2){
        nvDebug=20;
        nvSr=nvReg(5)<<8;
        if(!nvProgram(addr))return false;
        nvSr|=nvReg(5);
        nvStage=3;return true;
    }
    V3Record readback;
    nvDebug=30;
    if(!nvRead(addr,&readback,sizeof readback))return false;
    nvWord=readback.magic;nvDebug=31;
    if(!nvValid(&readback) ||
       memcmp(&readback,&nvWrite,sizeof readback))return false;
    nvNext[nvDest]+=32;nvActive=nvDest;nvSeq=readback.seq;
    savedPrefs=readback.prefs;
    savedFanStartC=(uint8_t)(readback.reserved[0]&0xFFU);
    savedFanStopC=nvClampStopC((uint8_t)((readback.reserved[0]>>8U)&0xFFU),savedFanStartC);
    uint8_t ot=(uint8_t)((readback.reserved[0]>>16U)&0xFFU);
    savedOtpC=(ot>=POWER_CFG_OTP_MIN_C && ot<=POWER_CFG_OTP_MAX_C)?ot:POWER_CFG_OTP_DEFAULT_C;
    nvStage=0;
    return true;
}
/* A latched VIN fault never permits a start. Allow preferences only
   with the gate low, no load current and a recent discharged output. */
static bool nvOffline(void){
    return fault && !strcmp((const char*)fault,"VIN") && !running && !armed &&
        !dac_fault && !(GPIOC->IDR&GPIO_PIN_13) && vo<100 && abs(io)<=20 &&
        HAL_GetTick()-sampled<20U;
}
static void nvService(uint32_t now,unsigned sleep){
    V3Prefs p={target,limitMa,sleep,zeroUa,0,0,0,0};
    uint8_t fc=FanControl_GetStartTempC();
    uint8_t fs=FanControl_GetStopTempC();
    uint8_t ot=clampOtpC(otpTripC);
    UI_V3ReadPrefs(&p.light,&p.sound,&p.rotate,&p.step);
    if(memcmp(&p,&pendingPrefs,sizeof p) || fc!=pendingFanStartC || fs!=pendingFanStopC || ot!=pendingOtpC){
        pendingPrefs=p;pendingFanStartC=fc;pendingFanStopC=fs;pendingOtpC=ot;nvChanged=now;
    }
    bool dirty=memcmp(&savedPrefs,&p,sizeof p)!=0 || savedFanStartC!=fc || savedFanStopC!=fs || savedOtpC!=ot;
    if(!nvError && !running && !armed && (!fault || nvOffline()) && !calibrating &&
       !(GPIOC->IDR&GPIO_PIN_13) && !pending && !used && now-nvPoll>=5U &&
       (nvStage || (dirty && (ready || nvOffline()) && now-nvChanged>=1200U))){
        nvPoll=now;
        if(!nvStage){
            nvDest=nvActive^1U;nvSince=now;
            nvWrite=(V3Record){.magic=0x33504E58U,.seq=nvSeq+1U,.prefs=p,.reserved={(uint32_t)fc|((uint32_t)fs<<8U)|((uint32_t)ot<<16U),0U}};
            nvWrite.crc=nvCrc(&nvWrite);
            nvStage=1;
        }
        nvDebug=1;
        nvError=!nvValid(&nvWrite) || !nvMode(true);
        if(!nvError){
            nvError=!nvAdvance(now);
            if(nvError || !nvStage){
                uint8_t disable=4;
                if(!nvSend(&disable,1) || !nvAddress(false))nvError=true;
            }
        }
        nvLeave();
        if(nvError)nvStage=0;
    }
    dirty=memcmp(&savedPrefs,&p,sizeof p)!=0 || savedFanStartC!=fc || savedFanStopC!=fs || savedOtpC!=ot;
    nvStatus=nvError?4:nvStage?3:dirty?2:nvSeq?1:0;
    UI_V3SaveStatus(nvStatus);
    if(nvCal && (nvError || (!nvStage && !dirty))){
        nvCal=false;
        UI_SetCalibrationStatus(nvError?UI_CALIBRATION_FAILED:UI_CALIBRATION_SAVED);
    }
}
