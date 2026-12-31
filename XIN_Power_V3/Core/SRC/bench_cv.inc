extern void UI_V3ShowRemoteLimit(uint16_t ma,uint16_t mv);
static unsigned rangeCV(unsigned mv);
static unsigned vcalApplyVout(unsigned raw_mv);
static unsigned voRaw;
static bool vcalHold;
static unsigned displayStage, displayMs;
static unsigned tripLowMv, tripOvpMv, tripVinMv;
static int tripVi,tripHalfMa;
/* Design target: 2.40-32.00 V / 0.10-8.00 A.
   Input protection tuned for Cuktech 140 W (28 V 5 A) PD3.1 & 20 V 100 W PD3.0. */
static unsigned limitMa=1000,calN,hostMa;
static uint8_t otpTripC=POWER_CFG_OTP_DEFAULT_C;
static uint8_t clampOtpC(uint8_t c){
    if(c<POWER_CFG_OTP_MIN_C)return POWER_CFG_OTP_MIN_C;
    if(c>POWER_CFG_OTP_MAX_C)return POWER_CFG_OTP_MAX_C;
    return c;
}
uint8_t V3_GetOtpTempC(void){return otpTripC;}
void V3_SetOtpTempC(uint8_t c){otpTripC=clampOtpC(c);}
#define HC_STAGE_MA POWER_CFG_CURRENT_MAX_MA
#define HC_STAGE_MV POWER_CFG_VOLTAGE_MAX_MV
#define HC_MIN_MV   POWER_CFG_VOLTAGE_MIN_MV
/* INA current counts are 0.5 mA. Compare in milliwatts. */
#define VIN_WORK_MIN_MV        10000U  /* 10.0 V floor tolerates 12 V adapter droop under load */
#define VIN_WORK_MAX_MV        31500U  /* 31.5 V ceiling (below 35 V cap / 36 V INA226) */
#define VIN_ABS_MIN_MV          9000U  /* Instant VIN undervoltage cutoff */
#define VIN_ABS_MAX_MV         33500U  /* Instant VIN overvoltage cutoff */
#define VIN_DEBOUNCE_MS           50U  /* Soft VIN excursion debounce */
#define VOUT_LOW_TRIP_MV        1000U  /* Only trip LOW if non-CC output collapses <1.0 V */
#define VOUT_LOW_DELAY_MS        500U
#define SAMPLE_STALE_MS          200U  /* INA226 pair freshness timeout (analog CC protects us-level) */
#define VOUT_OVP_ABS_MV        34800U  /* 34.8 V instant ceiling (below 35 V cap / 36 V INA226) */
#define VOUT_OVP_SUST_MV       33500U  /* 33.5 V sustained ceiling */
#define OVP_ABS_DELAY_MS          80U  /* Sustained absolute OVP confirmation */
#define OVP_TRACK_DELAY_MS        60U  /* Sustained tracking OVP confirmation */
#define OVP_DOWN_GRACE_MS       1500U  /* Bleed-down grace when lowering voltage setpoint */
#define OPP_DELAY_MS             150U  /* Over-power debounce (tolerates cap inrush) */
#define VI_FAULT_DELAY_MS         40U  /* INA240 VI_RAW fault debounce */
#define IOUT_REV_TRIP_HALF_MA  (-3000) /* -1.500 A sustained output sink/reverse limit */
#define IOUT_REV_DELAY_MS         50U
#define MAX_OUT_MW_28V        128000  /* 128 W max output on 28 V 140 W PD */
#define MAX_IN_MW_28V         132000  /* 132 W max input (below 140 W PD OCP) */
#define MAX_OUT_MW_20V         92000  /* 92 W max output on 20 V 100 W PD */
#define MAX_IN_MW_20V          95000  /* 95 W max input (below 100 W PD OCP) */
#define HARD_IOUT_MAX_HALF_MA 17600   /* 8.800 A instant hardware-safety ceiling */
#define HARD_IIN_MAX_HALF_MA   9600   /* 4.800 A instant input current ceiling (below 5 A PD OCP) */
#define CC_FAIL_MARGIN_MIN_MA    80   /* Low-current floor (0.1-0.5 A -> +80 mA) */
#define CC_FAIL_MARGIN_MAX_MA   400   /* High-current ceiling (>=2.7 A -> +400 mA) */
#define CC_FAIL_MARGIN_PCT       15   /* 15% proportional margin above limitMa */
#define CC_FAIL_DELAY_MS        200U  /* Sustained overcurrent confirmation window */
static int ccFailMarginMa(unsigned ma){
    int m = (int)(ma * CC_FAIL_MARGIN_PCT / 100U);
    if(m < CC_FAIL_MARGIN_MIN_MA) return CC_FAIL_MARGIN_MIN_MA;
    if(m > CC_FAIL_MARGIN_MAX_MA) return CC_FAIL_MARGIN_MAX_MA;
    return m;
}
static int measuredMw(unsigned mv,int halfMa){
    return ((int)mv*halfMa)/2000;
}
#define HV_REMOTE_MV 32000U
#if HC_STAGE_MA > 8000U
#error Invalid current stage
#endif
/* VI transfer: 200 mV + 250 mV/A (2.20 V at 8 A). Coarse hard-fault backstop only. */
enum {VI_ZERO_MV=200, VI_MV_PER_A=250, VI_HARD_MIN_MV=100, VI_HARD_MAX_MV=2650};
static unsigned viPeakRaw;
static int ioutPeakHalf;
static uint32_t overStartMs,overMaxMs;
/* Monitor only. Rolling 32-sample average for telemetry. */
static unsigned viSum,viCount,viPos;
static uint16_t viWindow[32];
static int viMean,viMin32,viMax32;
static void viMonitor(int mv){
    if(viCount==32U)viSum-=viWindow[viPos];
    else viCount++;
    viWindow[viPos]=(uint16_t)mv;
    viPos=(viPos+1U)&31U;
    viSum+=(unsigned)mv;
    viMean=(int)((viSum+viCount/2U)/viCount);
    if(viCount==32U){
        if(mv<viMin32)viMin32=mv;
        if(mv>viMax32)viMax32=mv;
    }
}
static int viLast;
static unsigned busAddr,busError,busReg,busRetries,busFailures;
static bool haveIn,haveOut;
static volatile unsigned stopCount;
volatile unsigned v3UiStep;
static unsigned inputAt,inputMax,inputCount;
static bool paintingStartup;
#include "panel_limits.h"
#include <string.h>
static volatile bool running, remote;
static volatile const char *volatile fault;
static volatile uint32_t sampled, started, beat;
static unsigned target=3300, demand=3300, code=0;
static unsigned vin, vo, peak, negativeCount, reverseRun, maxGap;
static int ii, io, vi, temp, minI, maxI;
static bool ready, fanOK;
static unsigned rise99,firstDisplay;
static bool fullCheck=true;
static unsigned idleFrames;
static uint32_t checkingSince;
static uint32_t goodSince, lastStep, trimAt, armAt;
static bool armed;
static volatile unsigned offEpoch;
extern void UI_SetOutChecking(bool value);
static volatile unsigned pending;
#define V3_RX_MAX 320U
#define V3_TX_RING 1024U
static char rx[V3_RX_MAX],tx[512];
static char frames[4][V3_RX_MAX];
static char rxBuild[2][V3_RX_MAX];
static uint8_t framePort[4];
static volatile unsigned wrFrame,rdFrame;
static volatile unsigned used,rxUsed[2];
static uint8_t txRing[2][V3_TX_RING];
static volatile uint16_t txHead[2],txTail[2];

static void uartTxWrite(uint8_t port, const char *s, unsigned len){
    USART_TypeDef *u = (port == 1U) ? USART2 : USART1;
    uint32_t key = __get_PRIMASK();
    __disable_irq();
    for(unsigned i = 0U; i < len; i++){
        uint16_t next = (uint16_t)((txHead[port] + 1U) & (V3_TX_RING - 1U));
        if(next == txTail[port]) break;
        txRing[port][txHead[port]] = (uint8_t)s[i];
        txHead[port] = next;
    }
    u->CR1 |= USART_CR1_TXEIE;
    __set_PRIMASK(key);
}
static bool uartTxBusy(uint8_t port){
    return txHead[port] != txTail[port];
}
static void stopOutput(const char *reason){
    uint32_t key=__get_PRIMASK();
    __disable_irq();
    GPIOC->BSRR=(uint32_t)GPIO_PIN_13<<16;
    running=false;
    armed=false;
    ready=false;
    vcalHold=false;
    stopCount++;
    if(!fault)fault=reason;
    __set_PRIMASK(key);
}
static bool otaActive,xpActive,xpLegacySilent;
void BenchTick(void){
    if(!running)return;
    uint32_t now=HAL_GetTick();
    if(now-sampled>=SAMPLE_STALE_MS)stopOutput("STALE");
    else if(remote && !xpActive && now-beat>=450)stopOutput("LINK");
    /* Host output is supervised by the live link. */
}
void BenchSerialPort(USART_TypeDef *uart, uint8_t port){
    uint32_t status=uart->SR;
    if(status&(USART_SR_RXNE|USART_SR_ORE|USART_SR_FE|USART_SR_NE)){
        unsigned b=(uint8_t)uart->DR;
        bool legacyHost=(port==0U && remote && !xpActive && running);
        if(status&(USART_SR_ORE|USART_SR_FE|USART_SR_NE)){
            rxUsed[port]=0;
            if(legacyHost)stopOutput("UART");
        }else if(b==0 || (b<32 && b!='\n' && b!='\r') || b>126){
            rxUsed[port]=0;
            if(legacyHost)stopOutput("UART");
        }else if(pending>=4 || rxUsed[port]>=V3_RX_MAX-1U){
            rxUsed[port]=0;
            if(legacyHost)stopOutput("RX");
        }else if(b=='\n'){
            if(rxUsed[port]>0U){
                memcpy(frames[wrFrame],rxBuild[port],rxUsed[port]);
                frames[wrFrame][rxUsed[port]]=0;
                framePort[wrFrame]=port;
                rxUsed[port]=0;
                wrFrame=(wrFrame+1U)&3U;
                __DMB();pending++;
            }
        }else if(b!='\r'){
            rxBuild[port][rxUsed[port]++]=(char)b;
        }
        used=rxUsed[0]+rxUsed[1];
    }
    if((status&USART_SR_TXE)&&(uart->CR1&USART_CR1_TXEIE)){
        if(txTail[port]!=txHead[port]){
            uart->DR=txRing[port][txTail[port]];
            txTail[port]=(uint16_t)((txTail[port]+1U)&(V3_TX_RING-1U));
        }else{
            uart->CR1&=~USART_CR1_TXEIE;
        }
    }
}
static void i2c1DelayUs(unsigned n){
    for(volatile unsigned i=0;i<n*16U;i++){__NOP();}
}
static void i2c1Recover(void){
    GPIO_InitTypeDef g={0};
    (void)HAL_I2C_DeInit(&hi2c1);
    __HAL_RCC_GPIOB_CLK_ENABLE();
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_6|GPIO_PIN_7,GPIO_PIN_SET);
    g.Pin=GPIO_PIN_6|GPIO_PIN_7;
    g.Mode=GPIO_MODE_OUTPUT_OD;
    g.Pull=GPIO_PULLUP;
    g.Speed=GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOB,&g);
    i2c1DelayUs(10U);
    for(unsigned i=0;i<9U;i++){
        HAL_GPIO_WritePin(GPIOB,GPIO_PIN_6,GPIO_PIN_RESET);
        i2c1DelayUs(8U);
        HAL_GPIO_WritePin(GPIOB,GPIO_PIN_6,GPIO_PIN_SET);
        i2c1DelayUs(8U);
    }
    /* Generate STOP: SDA LOW -> SCL HIGH -> SDA HIGH */
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_7,GPIO_PIN_RESET);
    i2c1DelayUs(8U);
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_6,GPIO_PIN_SET);
    i2c1DelayUs(8U);
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_7,GPIO_PIN_SET);
    i2c1DelayUs(8U);
    Studio_I2C1_Init();
}
static bool configureMonitor(unsigned addr){
    uint16_t id,die,config;
    uint8_t bytes[]={0x40,0xa7};
    return Reg16(addr,0xfe,&id)&&id==0x5449&&Reg16(addr,0xff,&die)&&(die&0xfffe)==0x2260&&
        HAL_I2C_Mem_Write(&hi2c1,addr<<1,0,I2C_MEMADD_SIZE_8BIT,bytes,2,3)==HAL_OK&&
        Reg16(addr,0,&config)&&config==0x40a7;
}
static bool resetAndConfigureMonitor(unsigned addr){
    uint8_t rst[]={0x80,0x00};
    (void)HAL_I2C_Mem_Write(&hi2c1,addr<<1,0,I2C_MEMADD_SIZE_8BIT,rst,2,3);
    i2c1DelayUs(200U);
    return configureMonitor(addr);
}
/* Up to 3 recovery retries per register read while sampling budget remains.
   Never publish half a pair or extend the independent 200 ms STALE watchdog. */
static unsigned i2cConsecFail[2];
static bool monitorRead(unsigned addr,unsigned reg,uint16_t *out,bool *retried){
    if(Reg16(addr,reg,out))return true;
    busAddr=addr;busReg=reg;busError=HAL_I2C_GetError(&hi2c1);
    for(unsigned attempt=0U; attempt<3U && (!running || HAL_GetTick()-sampled<120U); attempt++){
        *retried=true;
        i2c1Recover();
        i2c1DelayUs(80U);
        if(Reg16(addr,reg,out)){busRetries++;return true;}
        busError=HAL_I2C_GetError(&hi2c1);
    }
    busFailures++;
    haveIn=haveOut=false;
    return false;
}
static bool readPair(unsigned addr,unsigned *mv,int *halfMa){
    uint16_t shunt,bus;
    bool retried=false;
    unsigned idx=(addr==0x45U)?1U:0U;
    if(!monitorRead(addr,1,&shunt,&retried)){
        if(++i2cConsecFail[idx]>=6U)stopOutput("I2C");
        return false;
    }
    retried=false;
    if(!monitorRead(addr,2,&bus,&retried)){
        if(++i2cConsecFail[idx]>=6U)stopOutput("I2C");
        return false;
    }
    /* Per INA226 datasheet, Bus Voltage Reg 0x02 bit 15 is always 0.
       If set, the read was corrupted by EMI/floating SDA. */
    if(bus & 0x8000U){
        retried=false;
        if(!monitorRead(addr,2,&bus,&retried) || (bus & 0x8000U)){
            if(++i2cConsecFail[idx]>=6U)stopOutput("I2C");
            return false;
        }
    }
    i2cConsecFail[idx]=0U;
    unsigned rawMv=(bus*5U+2)/4;
    if(addr==0x45U){
        voRaw=rawMv;
        *mv=vcalApplyVout(rawMv);
    }else{
        *mv=rawMv;
    }
    *halfMa=(int16_t)shunt;
    return true;
}
static bool monitorFault(void){
    const char *f=(const char*)fault;
    return f && (!strcmp(f,"BUS") || !strcmp(f,"I2C") || !strcmp(f,"INA"));
}
static const char *panelFault(void){
    const char *f=(const char*)fault;
    if(!f)return "FLT";
    if(monitorFault())return "BUS";
    if(!strcmp(f,"OUTPUT"))return "OCP";
    if(!strcmp(f,"INPUT"))return "INP";
    if(!strcmp(f,"TEMP"))return "TMP";
    if(!strcmp(f,"REVERSE"))return "REV";
    if(!strcmp(f,"TRACK"))return "TRK";
    if(!strcmp(f,"STALE"))return "ADC";
    if(!strcmp(f,"LINK"))return "LNK";
    if(!strcmp(f,"STOP"))return "STP";
    if(!strcmp(f,"UART") || !strcmp(f,"RX") || !strcmp(f,"COMMAND"))return "COM";
    if(!strncmp(f,"DAC",3))return "DAC";
    if(!strcmp(f,"TOUCH"))return "TCH";
    if(!strcmp(f,"WATCHDOG"))return "WDT";
    if(!strcmp(f,"GATE"))return "EN";
    if(!strcmp(f,"INIT"))return "INI";
    return strlen(f)<=3U?f:"FLT";
}
static bool panelCanAck(void){
    const char *f=(const char*)fault;
    return f && (monitorFault() || !strcmp(f,"VI") || !strcmp(f,"OVP") ||
        !strcmp(f,"OUTPUT") || !strcmp(f,"INPUT") || !strcmp(f,"LOW") ||
        !strcmp(f,"TEMP") || !strcmp(f,"VIN") || !strcmp(f,"TRACK") ||
        !strcmp(f,"REVERSE") || !strcmp(f,"LINK") || !strcmp(f,"STOP") ||
        !strcmp(f,"COMMAND") || !strcmp(f,"UART") || !strcmp(f,"RX") ||
        !strcmp(f,"STALE") || !strcmp(f,"TOUCH") || !strcmp(f,"WATCHDOG") ||
        !strcmp(f,"DAC_V") || !strcmp(f,"DAC_I") ||
        !strcmp(f,"DAC_STEP") || !strcmp(f,"DAC_TRIM"));
}
static uint32_t lastIncrease;
static bool moveCV(unsigned next){
    unsigned lo=rangeCV(HC_STAGE_MV+300U);
    unsigned hi=rangeCV(1800U);
    if(vcalHold){
        lo=(lo>120U)?(lo-120U):0U;
        hi=(hi+120U<=4095U)?(hi+120U):4095U;
    }
    if(!running || next<lo || next>hi ||
        abs((int)next-(int)code)>16 || !(GPIOC->IDR&GPIO_PIN_13) ||
        !HAL_GPIO_ReadPin(GPIOB,FLA_CS_Pin) || !HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_12) ||
        !HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_11))return false;
    uint32_t bsyT0=HAL_GetTick();
    while(__HAL_SPI_GET_FLAG(&hspi2,SPI_FLAG_BSY)){
        if(HAL_GetTick()-bsyT0>=2U)return false;
    }
    uint8_t frame[]={(uint8_t)(next>>6),(uint8_t)(next<<2)};
    HAL_StatusTypeDef rc=HAL_ERROR;
    for(unsigned tries=0U;tries<2U;tries++){
        HAL_GPIO_WritePin(GPIOA,GPIO_PIN_11,GPIO_PIN_RESET);
        rc=HAL_SPI_Transmit(&hspi2,frame,2,10);
        HAL_GPIO_WritePin(GPIOA,GPIO_PIN_11,GPIO_PIN_SET);
        if(rc==HAL_OK && !__HAL_SPI_GET_FLAG(&hspi2,SPI_FLAG_BSY))break;
    }
    if(rc!=HAL_OK || __HAL_SPI_GET_FLAG(&hspi2,SPI_FLAG_BSY))return false;
    code=next;
    return true;
}
/* At 28 V, approach 3.3 V from below to reduce startup overshoot. */
static unsigned presetCV(unsigned mv){
    return rangeCV(mv)+((vin>=27000U && mv==3300U)?14U:0U);
}
/* Direct DAC counts, 28 V / 8.52 ohm sweep. 200 and 610 mA are
   nominal transition anchors. Interpolation preserves monotonicity. */
static unsigned calibratedCC(unsigned ma){
    static const uint16_t knots[][2]={
        {200,341},{250,357},{275,366},{300,374},{325,383},
        {350,391},{375,400},{400,408},{425,417},{450,426},
        {475,434},{500,443},{550,460},{560,464},{600,477},{610,481}
    };
    if(ma>1000U){
        /* Blend to nominal at 2 A; analog CC loop handles regulation. */
        return panel_cc(ma)-(ma<=1900U?3U:ma>=2000U?0U:(2000U-ma)*3U/100U);
    }
    if(ma<200U)return panel_cc(ma);
    if(ma>610U){
        /* ~+4 mA measured bias above 610 mA. Retain margin at the
           independent 1000 mA monitor trip. */
        unsigned ref=panel_cc(ma);
        if(ref>481U)ref--;
        return ref>611U?611U:ref;
    }
    for(unsigned k=1;k<sizeof knots/sizeof knots[0];k++){
        if(ma<=knots[k][0]){
            unsigned span=knots[k][0]-knots[k-1][0];
            unsigned delta=knots[k][1]-knots[k-1][1];
            return knots[k-1][1]+((ma-knots[k-1][0])*delta+span/2U)/span;
        }
    }
    return panel_cc(ma);
}

static unsigned startOffset;
static unsigned ovpCeilingMv, ovpPrevRefMv;
static uint32_t ovpGraceUntil;
static void enableOutput(bool host){
    if(otaActive || limitMa>HC_STAGE_MA || target<HC_MIN_MV || target>HC_STAGE_MV ||
       vin<VIN_WORK_MIN_MV || vin>VIN_WORK_MAX_MV){stopOutput("COMMAND");return;}
    unsigned requestedMa=limitMa;
    uint32_t now=HAL_GetTick();
    if(!((host || (!pending && !used)) && !running && ready && !fault &&
         now-sampled<15U && vo<=target+1000U && !(GPIOC->IDR&GPIO_PIN_13))){
        return;
    }
    /* Restore CV DAC from 0 V idle park with interrupts enabled so
       HAL_SPI_Transmit's 10 ms HAL_GetTick() timeout always functions. */
    if(!DacWrite(0,code)){stopOutput("DAC_V");return;}
    uint32_t settle=HAL_GetTick();
    while(HAL_GetTick()-settle<2U){IWDG->KR=0xAAAAU;}
    uint32_t key=__get_PRIMASK();
    __disable_irq();
    now=HAL_GetTick();
    if(!((host || (!pending && !used)) && !fault && !running && ready &&
         now-sampled<15U && vo<=target+1000U && !(GPIOC->IDR&GPIO_PIN_13))){
        __set_PRIMASK(key);
        (void)DacWrite(0,0U);
        return;
    }
    startOffset=code>rangeCV(demand)?code-rangeCV(demand):0;
    ovpPrevRefMv=ovpCeilingMv=(target>demand)?target:demand;
    ovpGraceUntil=0U;
    tripLowMv=tripOvpMv=tripVinMv=0;tripVi=tripHalfMa=0;viPeakRaw=0;
    ioutPeakHalf=0;overStartMs=0;overMaxMs=0;
    viSum=viCount=viPos=0;viMin32=3300;viMax32=0;
    lastIncrease=now;
    viLast=0;
    hostMa=requestedMa;
    remote=host;
    armed=false;
    rise99=firstDisplay=0;
    beat=started=lastStep=trimAt=now;
    running=true;
    GPIOC->BSRR=GPIO_PIN_13;
    __set_PRIMASK(key);
}

static int calSum,zeroUa;
static unsigned calFrame;
static bool calibrating,v3PanelActive;
static void localOff(uint32_t now){
    uint32_t key=__get_PRIMASK();
    __disable_irq();
    GPIOC->BSRR=(uint32_t)GPIO_PIN_13<<16;
    if(remote && target>HC_STAGE_MV)target=HC_STAGE_MV;
    running=false;remote=false;xpActive=false;vcalHold=false;ready=false;armed=false;idleFrames=0;goodSince=now;
    __set_PRIMASK(key);
    hostMa=limitMa;
    demand=target<3300?target:3300;
    code=presetCV(demand);
    /* Park CV DAC at 0 V while OFF to eliminate ~25 mV FB_CTRL->R32->VOUT leakage. */
    if(!DacWrite(0,0U))stopOutput("DAC_V");
}
extern void UI_V3HostActivity(uint32_t now);
extern void UI_V3PresentStartup(void);
extern void UI_V3SetFaultLabel(const char *label);
extern unsigned UI_V3StepIndex(void);
extern bool UI_V3TouchBusy(void);
extern bool LCD_PanelHealthy(void);
static bool setPreset(unsigned mv,unsigned ma,uint32_t now){
    (void)now;
    if(ma<POWER_CFG_CURRENT_MIN_MA || ma>HC_STAGE_MA || mv<HC_MIN_MV || mv>HC_STAGE_MV)return false;
    unsigned base=mv<3300?mv:3300;
    if(ma!=limitMa && !DacWrite(1,calibratedCC(ma))){stopOutput("DAC_I");return false;}
    demand=base;code=presetCV(base);
    target=mv;limitMa=ma;
    return true;
}
#include "v3_prefs.inc"
#include "v3_ota.inc"
/* Parse a complete preset, never a prefix or partial pair. */
static bool serialPreset(unsigned *mv,unsigned *ma){
    unsigned a=0,b=0,n=0;
    if(strncmp(rx,"SET V310 ",9))return false;
    const char *p=rx+9;
    while(*p>='0' && *p<='9'){
        if(++n>5)return false;
        a=a*10U+(*p++-'0');
    }
    if(!n || *p++!=' ')return false;
    n=0;
    while(*p>='0' && *p<='9'){
        if(++n>4)return false;
        b=b*10U+(*p++-'0');
    }
    if(*p || a<HC_MIN_MV || a>HC_STAGE_MV || b<POWER_CFG_CURRENT_MIN_MA || b>HC_STAGE_MA)return false;
    *mv=a;*ma=b;return true;
}
/* Handle link safety even while V2 is drawing. UI state is synced outside paint. */
static void acknowledgePanel(void);
static bool fanHandleCommand(uint8_t port, const char *cmd){
    if(strncmp(cmd,"FAN",3)!=0 || (cmd[3]!=' ' && cmd[3]!='\0'))return false;
    char out[128];
    if(strcmp(cmd,"FAN INFO")==0){
        int8_t man=FanControl_GetManualDuty();
        (void)snprintf(out,sizeof(out),
            "@FAN,INFO,mode=%s,duty=%u,start_c=%u,stop_c=%u,otp_c=%u,freq=%u,temp_decic=%d\r\n",
            man>=0?"MANUAL":"AUTO",
            (unsigned)FanControl_GetDutyPercent(),
            (unsigned)FanControl_GetStartTempC(),
            (unsigned)FanControl_GetStopTempC(),
            (unsigned)otpTripC,
            (unsigned)FanControl_GetFrequencyHz(),
            temp);
        otaReply(port,out);
        return true;
    }
    if(strncmp(cmd,"FAN OTP ",8)==0){
        uint32_t oc=0U; const char *end=NULL;
        if(!otaParseDec32(cmd+8,&oc,&end) || *end!='\0' ||
           oc<POWER_CFG_OTP_MIN_C || oc>POWER_CFG_OTP_MAX_C){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        otpTripC=clampOtpC((uint8_t)oc);
        (void)snprintf(out,sizeof(out),"@FAN,OK,OTP,%u\r\n",(unsigned)otpTripC);
        otaReply(port,out);
        return true;
    }
    if(strncmp(cmd,"FAN FREQ ",9)==0){
        uint32_t hz=0U; const char *end=NULL;
        if(!otaParseDec32(cmd+9,&hz,&end) || *end!='\0' || hz<20U || hz>25000U){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        FanControl_SetFrequencyHz((uint16_t)hz);
        (void)snprintf(out,sizeof(out),"@FAN,OK,FREQ,%u\r\n",(unsigned)FanControl_GetFrequencyHz());
        otaReply(port,out);
        return true;
    }
    if(strcmp(cmd,"FAN AUTO")==0){
        FanControl_SetManualDuty(-1);
        FanControl_UpdateAt(temp,temp!=-999,HAL_GetTick());
        otaReply(port,"@FAN,OK,AUTO\r\n");
        return true;
    }
    if(strncmp(cmd,"FAN SET ",8)==0){
        uint32_t pct=0U; const char *end=NULL;
        if(!otaParseDec32(cmd+8,&pct,&end) || *end!='\0' || pct>100U){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        FanControl_SetManualDuty((int8_t)pct);
        FanControl_UpdateAt(temp,temp!=-999,HAL_GetTick());
        (void)snprintf(out,sizeof(out),"@FAN,OK,SET,%lu\r\n",(unsigned long)FanControl_GetDutyPercent());
        otaReply(port,out);
        return true;
    }
    if(strncmp(cmd,"FAN START ",10)==0){
        uint32_t sc=0U; const char *end=NULL;
        if(!otaParseDec32(cmd+10,&sc,&end) || *end!='\0' ||
           sc<POWER_CFG_FAN_START_MIN_C || sc>POWER_CFG_FAN_START_MAX_C){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        FanControl_SetStartTempC((uint8_t)sc);
        FanControl_UpdateAt(temp,temp!=-999,HAL_GetTick());
        (void)snprintf(out,sizeof(out),"@FAN,OK,START,%u\r\n",(unsigned)FanControl_GetStartTempC());
        otaReply(port,out);
        return true;
    }
    if(strncmp(cmd,"FAN STOP ",9)==0){
        uint32_t sc=0U; const char *end=NULL;
        if(!otaParseDec32(cmd+9,&sc,&end) || *end!='\0' ||
           sc<POWER_CFG_FAN_STOP_MIN_C || sc>POWER_CFG_FAN_STOP_MAX_C ||
           sc>=FanControl_GetStartTempC()){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        FanControl_SetStopTempC((uint8_t)sc);
        FanControl_UpdateAt(temp,temp!=-999,HAL_GetTick());
        (void)snprintf(out,sizeof(out),"@FAN,OK,STOP,%u\r\n",(unsigned)FanControl_GetStopTempC());
        otaReply(port,out);
        return true;
    }
    if(strncmp(cmd,"FAN RANGE ",10)==0){
        uint32_t start_c=0U, stop_c=0U; const char *end=cmd+10;
        if(!otaParseDec32(end,&start_c,&end) || !otaParseDec32(end,&stop_c,&end) || *end!='\0' ||
           start_c<POWER_CFG_FAN_START_MIN_C || start_c>POWER_CFG_FAN_START_MAX_C ||
           stop_c<POWER_CFG_FAN_STOP_MIN_C || stop_c>POWER_CFG_FAN_STOP_MAX_C ||
           stop_c>=start_c){
            otaReply(port,"@FAN,ERR,ARGS\r\n");
            return true;
        }
        FanControl_SetThresholdsC((uint8_t)start_c,(uint8_t)stop_c);
        FanControl_UpdateAt(temp,temp!=-999,HAL_GetTick());
        (void)snprintf(out,sizeof(out),"@FAN,OK,RANGE,%u,%u\r\n",
                       (unsigned)FanControl_GetStartTempC(),
                       (unsigned)FanControl_GetStopTempC());
        otaReply(port,out);
        return true;
    }
    otaReply(port,"@FAN,ERR,CMD\r\n");
    return true;
}
static bool xpHandleCommand(uint8_t port, const char *cmd);
static bool vcalHandleCommand(uint8_t port, const char *cmd);
static bool btHandleCommand(uint8_t port, const char *cmd);
static void serviceHost(uint32_t now,bool allowStart){
    if(armed && now-armAt>=2000)armed=false;
    if(!pending)return;
    __DMB();
    memcpy(rx,frames[rdFrame],sizeof rx);
    uint8_t port=framePort[rdFrame];
    if(strncmp(rx,"OTA",3)==0 && (rx[3]==' ' || rx[3]=='\0')){
        if(!allowStart)return;
        uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
        (void)otaHandleCommand(port,rx);
        return;
    }
    if(strncmp(rx,"FAN",3)==0 && (rx[3]==' ' || rx[3]=='\0')){
        if(!allowStart)return;
        uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
        (void)fanHandleCommand(port,rx);
        return;
    }
    if(strncmp(rx,"CAL",3)==0 && (rx[3]==' ' || rx[3]=='\0')){
        if(!allowStart)return;
        uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
        (void)vcalHandleCommand(port,rx);
        return;
    }
    if(strncmp(rx,"XP",2)==0 && (rx[2]==' ' || rx[2]=='\0')){
        if(!allowStart)return;
        uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
        (void)xpHandleCommand(port,rx);
        return;
    }
    if(strncmp(rx,"BT",2)==0 && (rx[2]==' ' || rx[2]=='\0')){
        if(!allowStart)return;
        uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
        (void)btHandleCommand(port,rx);
        return;
    }
    /* Foreground only. Consume one explicit remote fault acknowledgement.
       No queued start, no automatic restart, no local fault clearing. */
    bool ack=false;
    if(!strcmp(rx,"ACK V310")){
        if(!allowStart)return;
        const char *f=(const char *)fault;
        ack=remote && !running && !armed && f && pending==1 && !used &&
            (!strcmp(f,"LOW") || !strcmp(f,"OVP") || !strcmp(f,"VI") || !strcmp(f,"TRACK"));
    }else if(!strcmp(rx,"OFF V310")){
        offEpoch++;
        if(running)localOff(now);
        armed=false;
    }else if(remote && running && !strncmp(rx,"SET V310 ",9)){
        unsigned mv,ma;
        if(serialPreset(&mv,&ma) && (mv==target || (ma==limitMa && hostMa==limitMa))){
            target=mv;hostMa=ma;
        }
        else stopOutput("COMMAND");
        /* Foreground syncs the UI. No rendering inside LCD callbacks. */
    }else if(remote && running && !strcmp(rx,"PING")){
        beat=now;
    }else{
        if(!allowStart)return;
        unsigned mv,ma;
        bool idle=UI_GetCurrentPage()==UI_PAGE_NUMERIC && !calibrating && !UI_V3TouchBusy();
        if(!strcmp(rx,"ARM V310") || !strncmp(rx,"SET V310 ",9))UI_V3HostActivity(now);
        if(idle && nvOffline() && serialPreset(&mv,&ma)){
            UI_SetVoltageSetpoint(mv);UI_SetCurrentLimit(ma);
            target=mv;limitMa=ma;
        }else if(!armed && !fault && serialPreset(&mv,&ma)){
            if(!running && idle){
                if(setPreset(mv,ma,now)){
                    UI_SetVoltageSetpoint(target);UI_SetCurrentLimit(limitMa);
                }
            }else if(running && remote && ma==limitMa){target=mv;UI_SetVoltageSetpoint(target);}
        }else if(idle && !strcmp(rx,"ARM V310") && ready && !nvStage && !running && !fault &&
                 demand==(target<3300?target:3300) && code==presetCV(demand)){
            armed=true;armAt=now;
        }else if(idle && armed && now-armAt>=100 && !strcmp(rx,"GO V310")){
            peak=negativeCount=reverseRun=maxGap=0;minI=maxI=0;
            enableOutput(true);
        }else if(running && remote){
            if(!strcmp(rx,"UP100") && target<=HC_STAGE_MV-100U && demand==target){target+=100;UI_SetVoltageSetpoint(target);}
            else if(!strcmp(rx,"DN100") && target>=HC_MIN_MV+100U && demand==target){target-=100;UI_SetVoltageSetpoint(target);}
            else stopOutput("COMMAND");
        }
    }
    uint32_t key=__get_PRIMASK();__disable_irq();rdFrame=(rdFrame+1U)&3U;pending--;__set_PRIMASK(key);
    if(ack){
        UI_ForceOutputOff();
        acknowledgePanel();
        UI_SetOutputRequested(false);
    }
}
static bool ccActive,overPending;
static uint32_t ccSince,overSince,modeSession;
static unsigned shownMv;
static bool ccPending;
/* Fresh INA226 pairs only. Pure physics-based CC observation with no 1.9 V floor. */
static void ccObserve(uint32_t now){
    int thr = 2 * (int)limitMa - (ccActive ? 80 : 60); /* 40 mA exit / 30 mA enter */
    int pct = (int)limitMa * (ccActive ? 190 : 194) / 100;
    if(thr < pct) thr = pct;
    int maxHalf = 2 * ((int)limitMa + ccFailMarginMa(limitMa));
    bool near = (io > 0) && (io >= thr) && (io <= maxHalf) && !overPending;
    if(!near || vo + (ccActive ? 55U : 80U) >= demand){
        ccPending=ccActive=false;
    }else if(!ccActive){
        if(!ccPending){ccSince=now;ccPending=true;}
        if(now-ccSince>=20U){ccActive=true;ccPending=false;}
    }
}
static bool lowPending;
static uint32_t lowSince,lowSession;
static bool lowFault(uint32_t now){
    /* Commercial bench behavior: never trip LOW during normal CC current limiting
       or active load pull-down. Only trip if output collapses <1.0 V while near zero current. */
    if(lowSession!=started){lowSession=started;lowPending=false;}
    int ccNearHalfMa=(int)limitMa*7/5; /* 70% of limitMa in 0.5 mA units */
    if(now-started<=500U || vo>=VOUT_LOW_TRIP_MV ||
       ccActive || ccPending || io>200 || io>=ccNearHalfMa){
        lowPending=false;return false;
    }
    if(!lowPending){lowPending=true;lowSince=now;}
    return now-lowSince>=VOUT_LOW_DELAY_MS;
}
static int shownHalf,uiHalfQ;
static unsigned uiMvQ;
static void updateCC(uint32_t now){
    if(modeSession!=started || now-started<16U){
        modeSession=started;ccPending=false;ccActive=overPending=false;
        shownMv=vo;shownHalf=io;uiMvQ=vo*32U;uiHalfQ=io*32;
        return;
    }
    /* Display-only one-pole average. Never feed it to the DAC or trips. */
    uiMvQ=(7U*uiMvQ+vo*32U+4U)/8U;
    shownMv=(uiMvQ+16U)/32U;
    uiHalfQ+=(io*32-uiHalfQ)/8;
    shownHalf=(uiHalfQ+16)/32;
    ccObserve(now);
}
/* Tier-2 sustained overcurrent guard: protects against analog CC loop failure
   without cutting off normal CV->CC transient overshoot. */
static bool sustainedOver(uint32_t now){
    if(io>ioutPeakHalf)ioutPeakHalf=io;
    /* Track transient overshoot duration above limitMa + 40 mA for diagnostics. */
    if(io>2*((int)limitMa+40)){
        if(!overStartMs)overStartMs=now;
        uint32_t dur=now-overStartMs;
        if(dur>overMaxMs)overMaxMs=dur;
    }else{
        overStartMs=0;
    }
    if(io<=2*((int)limitMa+ccFailMarginMa(limitMa))){
        overPending=false;return false;
    }
    if(!overPending){overPending=true;overSince=now;}
    return now-overSince>=CC_FAIL_DELAY_MS;
}
/* Unified live current adjustment for both local panel and remote host. */
static unsigned stepCurrent(unsigned from,unsigned to){
    if(to>from+50U)return from+50U;
    if(from>to+50U)return from-50U;
    return to;
}
static void adjustLiveCurrent(unsigned requested){
    static unsigned lastFrame;
    if(requested==limitMa || !running || fault || lastFrame==sampled)return;
    if(requested<POWER_CFG_CURRENT_MIN_MA || requested>HC_STAGE_MA){stopOutput("COMMAND");return;}
    uint32_t now=HAL_GetTick();
    if(now-sampled>=6U || startOffset || now-lastIncrease<10U)return;
    lastFrame=sampled;
    unsigned next=stepCurrent(limitMa,requested);
    unsigned dac=calibratedCC(next);
    if(dac>4095U || !(GPIOC->IDR&GPIO_PIN_13) ||
       !HAL_GPIO_ReadPin(GPIOB,FLA_CS_Pin) || !HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_12) ||
       !HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_11) || __HAL_SPI_GET_FLAG(&hspi2,SPI_FLAG_BSY)){
        stopOutput("DAC_I");return;
    }
    uint8_t frame[2]={(uint8_t)(dac>>6),(uint8_t)(dac<<2)};
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_12,GPIO_PIN_RESET);
    HAL_StatusTypeDef rc=HAL_SPI_Transmit(&hspi2,frame,2,10);
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_12,GPIO_PIN_SET);
    if(rc!=HAL_OK || __HAL_SPI_GET_FLAG(&hspi2,SPI_FLAG_BSY)){
        stopOutput("DAC_I");return;
    }
    lastIncrease=now;
    limitMa=next;
}
/* Clean CV ramp and gentle steady-state CV trim.
   Analog CC loop owns constant-current regulation completely. */
static void regulate(uint32_t now){
    static unsigned sum,n;
    static uint32_t session;
    if(session!=started){session=started;sum=n=0;}
    if(now-started<16U)return;
    if(startOffset){
        unsigned step=startOffset>3U?3U:startOffset;
        if(!moveCV(code-step)){stopOutput("DAC_STEP");return;}
        startOffset-=step;lastStep=now;
        return;
    }
    unsigned goal=target;
    if(demand!=goal){
        bool up=goal>demand;
        /* Only pause upward CV ramp if overcurrent protection is actively counting.
           Normal CC lets CV DAC reach target so analog CC regulates Vout cleanly. */
        if(up && overPending){
            sum=n=0;trimAt=lastStep=now;
            return;
        }
        if(now-lastStep<(up?4U:10U))return;
        int increment=(int)goal-(int)demand;
        if(increment>100)increment=100;
        if(increment<-50)increment=-50;
        int delta=(int)rangeCV(demand+increment)-(int)rangeCV(demand);
        while(abs(delta)>16 && abs(increment)>1){
            increment/=2;
            delta=(int)rangeCV(demand+increment)-(int)rangeCV(demand);
        }
        if(delta>16)delta=16;
        if(delta<-16)delta=-16;
        if(delta && !moveCV(code+delta)){stopOutput("DAC_STEP");return;}
        demand+=increment;
        sum=n=0;trimAt=lastStep=now;
        return;
    }
    /* Freeze CV trim during calibration hold, CC, or within 15 mA of current limit. */
    if(vcalHold || now-started<150U || ccActive || ccPending || overPending ||
       io >= 2 * (int)limitMa - 30){
        sum=n=0;trimAt=now;return;
    }
    sum+=vo;n++;
    if(now-trimAt<120U)return;
    int error=(int)(sum/n)-(int)demand;
    n=sum=0;trimAt=now;
    if(ii<-10 || abs(error)<8)return;
    int next=(int)code+(error>0?1:-1);
    if(abs(next-(int)rangeCV(demand))<=20 && !moveCV(next))stopOutput("DAC_TRIM");
}
/* Integrate valid output samples only. uA*ms / 3600000 = uAh.
   Use uint64_t remainders so 280 W * 49 ms never overflows 32-bit math. */
static uint32_t chargeUAh,energyUWh;
static uint64_t chargeRem,energyRem;
static void sessionSample(unsigned ms,int halfMa,unsigned mv,int offset){
    int ua=halfMa*500-offset;
    if(ua<=0 || ms==0 || ms>=SAMPLE_STALE_MS || mv>HV_REMOTE_MV+1000U || halfMa>HARD_IOUT_MAX_HALF_MA)return;
    uint64_t uw=((uint64_t)(uint32_t)ua*(uint64_t)mv+500ULL)/1000ULL;
    chargeRem+=(uint64_t)(uint32_t)ua*(uint64_t)ms;
    energyRem+=uw*(uint64_t)ms;
    uint32_t dq=(uint32_t)(chargeRem/3600000ULL),dw=(uint32_t)(energyRem/3600000ULL);
    chargeRem%=3600000ULL;energyRem%=3600000ULL;
    chargeUAh=UINT32_MAX-chargeUAh<dq?UINT32_MAX:chargeUAh+dq;
    energyUWh=UINT32_MAX-energyUWh<dw?UINT32_MAX:energyUWh+dw;
}
/* Triggered RAM trace. Drain only with RUN low, never block acquisition. */
typedef struct {uint32_t ms; uint16_t req,dac,in,out; int16_t ia,oa,raw;} CvFrame;
static CvFrame traceCV[96];
static unsigned traceHead,traceSize,traceTail,traceSession;
static void updateOvpCeiling(uint32_t now){
    unsigned ref=(target>demand)?target:demand;
    if(ref<ovpPrevRefMv){
        ovpGraceUntil=now+OVP_DOWN_GRACE_MS;
    }
    ovpPrevRefMv=ref;
    if(ref>=ovpCeilingMv){
        ovpCeilingMv=ref;
        return;
    }
    if(ovpGraceUntil==0U || (int32_t)(now-ovpGraceUntil)>=0){
        ovpCeilingMv=ref;
        ovpGraceUntil=0U;
        return;
    }
    /* Follow capacitor bleed-down smoothly without false OVP on downward step. */
    if(vo+400U<ovpCeilingMv){
        unsigned track=vo+400U;
        ovpCeilingMv=(track>ref)?track:ref;
    }
}
static bool confirmOvpInstant(void){
    uint16_t bus2=0U;
    if(!Reg16(0x45U,2U,&bus2) || (bus2 & 0x8000U))return false;
    unsigned raw2=(bus2*5U+2U)/4U;
    unsigned v2=vcalApplyVout(raw2);
    voRaw=raw2;vo=v2;
    if(v2>=VOUT_OVP_ABS_MV || v2>ovpCeilingMv+2500U){
        tripOvpMv=v2;
        return true;
    }
    return false;
}
static bool confirmShunt(uint8_t addr,int *halfMaOut){
    uint16_t sh2=0U;
    if(!Reg16(addr,1U,&sh2))return false;
    *halfMaOut=(int16_t)sh2;
    return true;
}
static bool confirmVin(void){
    uint16_t bus2=0U;
    if(!Reg16(0x40U,2U,&bus2) || (bus2 & 0x8000U))return false;
    vin=(bus2*5U+2U)/4U;
    return true;
}
static void checkSample(uint32_t now){
    uint32_t gap=now-sampled;
    if(running && gap>maxGap)maxGap=gap;
    if(running && gap>=SAMPLE_STALE_MS)stopOutput("STALE");
    sampled=now;
    if(fault)return;
    /* Support 12-31 V PD or DC input with re-read confirmation & 15 ms spike debounce. */
    static uint32_t vinBadSince;
    static bool vinBadPending;
    bool vinOk = (vin>=VIN_WORK_MIN_MV && vin<=VIN_WORK_MAX_MV);
    if(vinOk){
        vinBadPending=false;
    }else{
        if(!running && vin<VIN_WORK_MIN_MV){
            vinBadPending=false;ready=armed=false;idleFrames=0;goodSince=now;fullCheck=true;return;
        }
        if(!confirmVin() || (vin>=VIN_WORK_MIN_MV && vin<=VIN_WORK_MAX_MV)){
            vinBadPending=false;
        }else if(vin>=VIN_ABS_MAX_MV || (running && vin<VIN_ABS_MIN_MV)){
            tripVinMv=vin;vinBadPending=false;stopOutput("VIN");return;
        }else{
            if(!vinBadPending){vinBadPending=true;vinBadSince=now;}
            if(now-vinBadSince>=VIN_DEBOUNCE_MS){
                tripVinMv=vin;vinBadPending=false;stopOutput("VIN");return;
            }
        }
    }
    if(temp<0 || temp>=(int)otpTripC*10){stopOutput("TEMP");return;}
    if(!running){
        /* Commercial idle tolerance: allow pre-biased caps up to target+1V and
           slight thermal bias drift on INA240 VI_RAW. */
        if(vo>target+1000U || abs(ii)>250 || abs(io)>100 || vi<100 || vi>320){
            goodSince=now;idleFrames=0;ready=false;armed=false;
        }else{
            if(gap>80U){idleFrames=0;goodSince=now;}
            if(idleFrames<2U)idleFrames++;
            ready=idleFrames>=1U;
            if(ready)fullCheck=false;
        }
        return;
    }
    if(traceSession!=started){traceSession=started;traceHead=traceSize=traceTail=0;}
    if(remote && demand>=19800U && traceTail<12U){
        traceCV[traceHead]=(CvFrame){now,demand,code,vin,vo,ii,io,vi};
        traceHead=(traceHead+1U)%96U;
        if(traceSize<96U)traceSize++;
        if(traceTail || vo>demand+120U)traceTail++;
    }
    updateOvpCeiling(now);
    updateCC(now);
    if(vo>peak)peak=vo;
    if(!rise99 && vo*100>=target*99)rise99=now-started;
    if(ii<minI)minI=ii;
    if(ii>maxI)maxI=ii;
    /* Synchronous Buck-Boost naturally pulls brief reverse current during load-dump
       or downward voltage slewing. Only trip on severe or sustained conditions. */
    static uint32_t revSince,revSession,ovpAbsSince,ovpTrkSince,ovpSession;
    static uint32_t pinOverSince,poutOverSince,ioutRevSince,viBadSince,guardSession;
    static bool revPending,ovpAbsPending,ovpTrkPending;
    static bool pinOverPending,poutOverPending,ioutRevPending,viBadPending;
    if(revSession!=started){revSession=started;revPending=false;}
    if(ovpSession!=started){ovpSession=started;ovpAbsPending=false;ovpTrkPending=false;}
    if(guardSession!=started){
        guardSession=started;
        pinOverPending=poutOverPending=ioutRevPending=viBadPending=false;
    }
    if(ii < -1000){
        negativeCount++;
        if(!revPending){revPending=true;revSince=now;}
    }else{
        revPending=false;
    }
    if(vo >= VOUT_OVP_SUST_MV){
        if(!ovpAbsPending){ovpAbsPending=true;ovpAbsSince=now;}
    }else{
        ovpAbsPending=false;
    }
    unsigned ovpMargin = ovpCeilingMv * 10U / 100U;
    if(ovpMargin < 1000U) ovpMargin = 1000U;
    bool ovpTrk = (vo > ovpCeilingMv + ovpMargin);
    if(ovpTrk){
        if(!ovpTrkPending){ovpTrkPending=true;ovpTrkSince=now;}
    }else{
        ovpTrkPending=false;
    }
    /* Tier-1 hard safety limits + Tier-2 debounced commercial-grade guards. */
    int pinMax = (vin >= 23000U) ? MAX_IN_MW_28V : MAX_IN_MW_20V;
    int poutMax = (vin >= 23000U) ? MAX_OUT_MW_28V : MAX_OUT_MW_20V;
    if(measuredMw(vin,ii) > pinMax){
        if(!pinOverPending){pinOverPending=true;pinOverSince=now;}
    }else{
        pinOverPending=false;
    }
    if(measuredMw(vo,io) > poutMax){
        if(!poutOverPending){poutOverPending=true;poutOverSince=now;}
    }else{
        poutOverPending=false;
    }
    if(io < IOUT_REV_TRIP_HALF_MA){
        if(!ioutRevPending){ioutRevPending=true;ioutRevSince=now;}
    }else{
        ioutRevPending=false;
    }
    if(vi < VI_HARD_MIN_MV || vi > VI_HARD_MAX_MV){
        if(!viBadPending){viBadPending=true;viBadSince=now;}
    }else{
        viBadPending=false;
    }
    if((ii < -6000 && confirmShunt(0x40U,&ii) && ii < -6000) ||
       (revPending && now - revSince >= 30U))stopOutput("REVERSE");
    else if((ii>HARD_IIN_MAX_HALF_MA && confirmShunt(0x40U,&ii) && ii>HARD_IIN_MAX_HALF_MA) ||
            (pinOverPending && now - pinOverSince >= OPP_DELAY_MS))stopOutput("INPUT");
    else if((vo>=VOUT_OVP_ABS_MV || vo>ovpCeilingMv+2500U) && confirmOvpInstant())stopOutput("OVP");
    else if(ovpAbsPending && now-ovpAbsSince>=OVP_ABS_DELAY_MS){tripOvpMv=vo;stopOutput("OVP");}
    else if(ovpTrkPending && now-ovpTrkSince>=OVP_TRACK_DELAY_MS){tripOvpMv=vo;stopOutput("OVP");}
    else if((io>HARD_IOUT_MAX_HALF_MA && confirmShunt(0x45U,&io) && io>HARD_IOUT_MAX_HALF_MA) ||
            (ioutRevPending && now-ioutRevSince>=IOUT_REV_DELAY_MS) ||
            (poutOverPending && now-poutOverSince>=OPP_DELAY_MS)){
        tripHalfMa=io;tripVi=vi;stopOutput("OUTPUT");
    }
    else if(viBadPending && now-viBadSince>=VI_FAULT_DELAY_MS){
        tripVi=vi;tripHalfMa=io;stopOutput("VI");
    }
    else if(sustainedOver(now)){
        tripHalfMa=io;tripVi=vi;stopOutput("OUTPUT");
    }
    else if(lowFault(now)){
        tripVi=vi;tripHalfMa=io;tripLowMv=vo;stopOutput("LOW");
    }
    else {
        sessionSample(now-started<gap?now-started:gap,io,vo,zeroUa);
        regulate(now);
    }
}
static const char *mode(void){
    if(fault)return (const char*)fault;
    if(running)return remote?"HOST":"LOCAL";
    if(armed)return "ARMED";
    return ready?"READY":"CHECK";
}
extern volatile uint32_t v3TouchIrqs;
extern uint32_t v3TouchReads,v3TouchDowns,v3TouchUps,v3TouchErrors;
extern uint16_t v3TouchX,v3TouchY;
static uint32_t bootResetCsr, faultClearGuardUntil;
static const char *resetCauseStr(void){
    if(bootResetCsr & RCC_CSR_IWDGRSTF)return "IWDG";
    if(bootResetCsr & RCC_CSR_WWDGRSTF)return "WWDG";
    if(bootResetCsr & RCC_CSR_SFTRSTF)return "SFT";
    if(bootResetCsr & RCC_CSR_PWRRSTF)return "PWR";
    if(bootResetCsr & RCC_CSR_PINRSTF)return "PIN";
    if(bootResetCsr & RCC_CSR_LPWRRSTF)return "LPWR";
    if(bootResetCsr & RCC_CSR_OBLRSTF)return "OBL";
    return "UNK";
}
static void publish(uint32_t now){
    if(otaActive || xpLegacySilent || uartTxBusy(0U))return;
    static uint32_t nextBootLog;
    int len;
    static bool sentTrace;
    if(!running && !(GPIOC->IDR&GPIO_PIN_13) && traceSize && !sentTrace){
        len=0;
        for(unsigned j=0;j<6U && traceSize;j++){
            const CvFrame *r=&traceCV[(traceHead+96U-traceSize)%96U];
            len+=snprintf(tx+len,sizeof tx-len,"CVT %u %u %u %u %d %u %d %d\r\n",
                (unsigned)r->ms,r->req,r->dac,r->in,r->ia,r->out,r->oa,r->raw);
            traceSize--;
        }
        sentTrace=true;
    }else if(running && now-started>600U && (int32_t)(now-nextBootLog)>=0){
        nextBootLog=now+1000U;
        len=snprintf(tx,sizeof tx,"LCD RUN loops=%u max=%u age=%u ui=%u viRaw=%d viAvg=%d rawRange=%d,%d rawMax=%u cc=%u oc=%u iPeak=%d overMs=%lu\r\n",
            inputCount,inputMax,(unsigned)(HAL_GetTick()-inputAt),(unsigned)v3UiStep,
            viLast,viMean,viMin32,viMax32,viPeakRaw,(unsigned)ccActive,(unsigned)overPending,ioutPeakHalf,(unsigned long)overMaxMs);
        inputMax=0;
    }else if(!running && (int32_t)(now-nextBootLog)>=0){
        nextBootLog=now+2000U;
        len=snprintf(tx,sizeof tx,"LCD BOOT stage=%u ms=%u touch=%u pwm=%u en=%u irq=%u reads=%u down=%u up=%u errors=%u xy=%u,%u ui=%u page=%u step=%u lowMv=%u tripVI=%d halfMa=%d rawMax=%u bus=%02X/%X reg=%02X recovered=%u failed=%u nv=%u seq=%u zero=%d id=%06X d=%u/%X/%u/%u sr=%08X rst=%s\r\n",
          displayStage,displayMs,CST836U_IsReady()?1U:0U,(unsigned)htim1.Instance->CCR1,
          (htim1.Instance->CCER&TIM_CCER_CC1E) && (htim1.Instance->BDTR&TIM_BDTR_MOE)?1U:0U,
          (unsigned)v3TouchIrqs,(unsigned)v3TouchReads,(unsigned)v3TouchDowns,
          (unsigned)v3TouchUps,(unsigned)v3TouchErrors,(unsigned)v3TouchX,(unsigned)v3TouchY,(unsigned)v3UiStep,(unsigned)UI_GetCurrentPage(),UI_V3StepIndex(),tripLowMv,tripVi,tripHalfMa,viPeakRaw,busAddr,busError,busReg,busRetries,busFailures,nvStatus,(unsigned)nvSeq,zeroUa,(unsigned)flashJedec,nvDebug,nvWord,nvNext[0],nvNext[1],nvSr,resetCauseStr());
    }else len=snprintf(tx,sizeof tx,"V310 %s %u %u %u %u %u %d %u %d %d %d %u %d %d %u %u %u %u %u %u\r\n",
        mode(),!!(GPIOC->IDR&GPIO_PIN_13),target,demand,code,vin,ii,vo,io,(running && viCount)?viMean:vi,temp,peak,minI,maxI,negativeCount,maxGap,(unsigned)now,limitMa,rise99,firstDisplay);
    if(!strncmp(tx,"V310 ",5))sentTrace=false;
    if(len>0 && len<(int)sizeof tx){
        uartTxWrite(0U, tx, (unsigned)len);
    }
}
static unsigned sampleCount;
static void V3ServiceSamples(void){

    static uint32_t fanAt,report,nextPoll;
    uint32_t now=HAL_GetTick();
    if(!running)GPIOC->BSRR=(uint32_t)GPIO_PIN_13<<16;
    if(!!(GPIOC->IDR&GPIO_PIN_13)!=running)stopOutput("GATE");
    /* The V2 renderer calls this hook many times per frame. Do not submit
       a new I2C transfer for every scanline or glyph. Running samples
       retain the original freshness watchdog and trip thresholds. */
    if((int32_t)(now-nextPoll)>=0){
        bool pairDone=false;
        nextPoll=now+5U;
        if(!haveOut)haveOut=readPair(0x45,&vo,&io);
        if(haveOut && running && (vo>=VOUT_OVP_ABS_MV || vo>ovpCeilingMv+2500U) && confirmOvpInstant())stopOutput("OVP");
        if(!haveIn)haveIn=readPair(0x40,&vin,&ii);
        if(haveIn && haveOut){
            pairDone=true;
            haveIn=haveOut=false;
            temp=Temp10(Analog(ADC_CHANNEL_0,ADC_SAMPLETIME_41CYCLES_5));
            int otpDeciC=(int)otpTripC*10;
            if(temp>=otpDeciC && temp<otpDeciC+10 && HAL_GetTick()-sampled<8U){
                int a=Temp10(Analog(ADC_CHANNEL_0,ADC_SAMPLETIME_41CYCLES_5));
                int b=Temp10(Analog(ADC_CHANNEL_0,ADC_SAMPLETIME_41CYCLES_5));
                if(a>=0 && b>=0 && a<otpDeciC && b<otpDeciC)temp=a>b?a:b;
            }
            int raw=Analog(ADC_CHANNEL_1,ADC_SAMPLETIME_239CYCLES_5);
            if(!running && raw>=124 && raw<=397){
                int total=raw;
                for(unsigned k=1;k<8;k++){
                    int v=Analog(ADC_CHANNEL_1,ADC_SAMPLETIME_239CYCLES_5);
                    if(v<124 || v>397){raw=v;break;}
                    total+=v;
                    if(k==7)raw=(total+4)/8;
                }
            }
            vi=raw<0?-1:(raw*3300+2047)/4095;
            if(running){
                viLast=vi;
                if(vi>0 && (unsigned)vi>viPeakRaw)viPeakRaw=(unsigned)vi;
            }
            now=HAL_GetTick();
            checkSample(now);
            if(running && vi>=VI_HARD_MIN_MV && vi<=VI_HARD_MAX_MV)viMonitor(vi);
            sampleCount++;
            if(fanOK && now-fanAt>=100){fanAt=now;FanControl_UpdateAt(temp,temp!=-999,now);}
            static uint32_t monCheckAt;
            static uint8_t monCheckIdx;
            if((int32_t)(now-monCheckAt)>=0){
                monCheckAt=now+100U;
                unsigned addr=(monCheckIdx&1U)?0x40U:0x45U;
                monCheckIdx++;
                uint16_t cfg=0U, flg=0U;
                if(Reg16(addr,0U,&cfg) && Reg16(addr,6U,&flg)){
                    if(cfg!=0x40A7U || !(flg&8U)){
                        if(resetAndConfigureMonitor(addr))busRetries++;
                    }
                }
            }
        }
        /* Leave rendering time after blocking I2C, never catch up in a tight loop. */
        if(running)nextPoll=HAL_GetTick()+(pairDone?2U:1U);
    }
    serviceHost(now,false);
    IWDG->KR=0xAAAAU;
    if(now-report>=((remote && running && now-started<600)?12U:40U)){report=now;publish(now);}
}
/* Explicit acknowledgement only. No automatic restart. Returns NULL on success. */
static const char *acknowledgePanelEx(bool fromHost){
    (void)fromHost;
    if(!fault)return NULL;
    if(otaActive || nvStage)return "BUSY";
    if(!panelCanAck())return "UNRECOVERABLE";
    if(running || (GPIOC->IDR&GPIO_PIN_13))return "RUNNING";
    if(!fanOK || !diag_lcd || dac_fault || !LCD_PanelHealthy())return "HW_FAULT";
    if(!monitorFault()){
        if(HAL_GetTick()-sampled>=20U)V3ServiceSamples();
        if(!fault)return NULL;
        if(HAL_GetTick()-sampled>=150U)return "SAMPLE_STALE";
        if(vo>=target+1000U)return "VOUT_HIGH";
        if(abs(io)>100 || abs(ii)>250)return "CURRENT_ACTIVE";
        if(vi<100 || vi>320)return "VI_BIAS";
        if(temp<0)return "NTC_OPEN";
        if(temp>=(int)otpTripC*10)return "TEMP_HIGH";
        if(vin<VIN_WORK_MIN_MV || vin>VIN_WORK_MAX_MV)return "VIN_RANGE";
    }
    unsigned epoch=stopCount;
    haveIn=haveOut=false;
    ready=armed=remote=false;
    if(monitorFault()){
        i2cConsecFail[0]=i2cConsecFail[1]=0U;
        i2c1Recover();
        if(!configureMonitor(0x40) || !configureMonitor(0x45))return "I2C_FAIL";
    }
    localOff(HAL_GetTick());
    if(epoch!=stopCount)return "DAC_FAIL";
    if(!DacWrite(1,calibratedCC(limitMa))){stopOutput("DAC_I");return "DAC_FAIL";}
    uint32_t key=__get_PRIMASK();
    __disable_irq();
    bool cleared=false;
    if(epoch==stopCount && !running && !(GPIOC->IDR&GPIO_PIN_13)){
        fullCheck=true;idleFrames=0;
        fault=NULL;
        s_reset_csr &= ~RCC_CSR_IWDGRSTF;
        goodSince=HAL_GetTick();
        faultClearGuardUntil=goodSince+400U;
        cleared=true;
    }
    __set_PRIMASK(key);
    return cleared ? NULL : "RETRY";
}
static void acknowledgePanel(void){
    (void)acknowledgePanelEx(false);
}
/* A tap may arrive between samples. Only bridge that gap, never queue
   a start across a fault, an OFF command or a readiness holdoff. */
static void panelStartTap(void){
    uint32_t begin=HAL_GetTick();
    unsigned epoch=offEpoch;
    if(nvStage || !ready || fault || armed || calibrating || pending || used ||
       (int32_t)(begin - faultClearGuardUntil) < 0)return;
    while(HAL_GetTick()-sampled>=6U){
        if(HAL_GetTick()-begin>=20U || pending || used)return;
        V3ServiceSamples();
        if(!ready || fault || epoch!=offEpoch || armed || running)return;
    }
    if(HAL_GetTick()-begin>=20U || epoch!=offEpoch)return;
    peak=negativeCount=reverseRun=maxGap=0;minI=maxI=0;
    enableOutput(false);
    if(running)Buzzer_Beep(28U);
}
#include "v3_proto.inc"
#include "v3_vcal.inc"
static void RunPowerPanel(void){
    bootResetCsr=s_reset_csr;
    DacIdle();
    code=factoryRangeCV(demand);
    (void)DacWrite(0,0U); /* Park CV DAC at 0 V while OFF to eliminate idle Vout leakage. */
    nvLoad();
    vcalLoad();
    code=rangeCV(demand);
    otaBootCheck();
    (void)CST836U_Init(); /* Non-fatal UI peripheral; auto-retried every 1 s without locking power */
    CST836U_SetTransform(CST836U_TRANSFORM_ROTATE_90_CW);
    Studio_TIM3_Init();
    fanOK=FanControl_Init();
    if(!fanOK || !diag_lcd || dac_fault)stopOutput("INIT");
    /* Record IWDG reset cause for diagnostics (`rst=IWDG`), but boot cleanly into safe OFF standby. */
    s_reset_csr &= ~RCC_CSR_IWDGRSTF;
    i2c1Recover();
    if(!configureMonitor(0x40)||!configureMonitor(0x45))stopOutput("INA");
 HAL_NVIC_SetPriority(USART1_IRQn,2,0);
 HAL_NVIC_EnableIRQ(USART1_IRQn);
 (void)USART1->SR;(void)USART1->DR;
 USART1->CR1|=USART_CR1_RXNEIE;
 HAL_NVIC_SetPriority(USART2_IRQn,2,0);
 HAL_NVIC_EnableIRQ(USART2_IRQn);
 (void)USART2->SR;(void)USART2->DR;
 USART2->CR1|=USART_CR1_RXNEIE;
 /* Backstop for true CPU lockup (~3.0 s nominal at 40 kHz LSI). */
 RCC->CSR|=RCC_CSR_LSION;
 uint32_t wait=HAL_GetTick();
 while(!(RCC->CSR&RCC_CSR_LSIRDY))if(HAL_GetTick()-wait>100)Error_Handler();
 IWDG->KR=0xCCCCU;IWDG->KR=0x5555U;IWDG->PR=5U;IWDG->RLR=937U;
 wait=HAL_GetTick();
 while(IWDG->SR)if(HAL_GetTick()-wait>100)Error_Handler();
 IWDG->KR=0xAAAAU;
    goodSince=sampled=HAL_GetTick();
    v3PanelActive=true;
    uint32_t frameStart=HAL_GetTick();
    /* No startup draw may enable output. Prime sensors once and give the
       renderer exclusive foreground time until the first frame is complete. */
    V3ServiceSamples();
    displayStage=1;
    paintingStartup=true;
    UI_Init(CST836U_IsReady());
    if(!nvError){
        UI_V3RestorePrefs(savedPrefs.light,savedPrefs.sound,savedPrefs.rotate,savedPrefs.step);
        UI_SetScreenSleepSeconds(savedPrefs.sleep);
        zeroUa=savedPrefs.zero;
        if(fault){
            target=savedPrefs.mv;limitMa=savedPrefs.ma;
            UI_SetVoltageSetpoint(target);UI_SetCurrentLimit(limitMa);
        }else if(setPreset(savedPrefs.mv,savedPrefs.ma,HAL_GetTick())){
            UI_SetVoltageSetpoint(target);UI_SetCurrentLimit(limitMa);
        }
    }
    displayStage=2;
    UI_V3SetFaultLabel(panelFault());
    UI_SetPowerFault(fault!=NULL);
    unsigned bootMa=io>0?(unsigned)(io+1)/2:0;
    UI_SetMeasurements(vin,vo,bootMa,(vo*bootMa+500)/1000,temp,false);
    UI_V3PresentStartup();
    bool startupBeepPending = !fault;
    uint32_t startupBeepAt = HAL_GetTick() + 120U;
    paintingStartup=false;
    displayStage=LCD_PanelHealthy()?3:4;
    displayMs=HAL_GetTick()-frameStart;
    if(displayStage==4 && !fault)stopOutput("LCD");
    uint32_t touchRetry=HAL_GetTick(), nextReadout=touchRetry;
    for(;;){
        IWDG->KR=0xAAAAU;
        if(otaActive){
            serviceHost(HAL_GetTick(),true);
            otaService(HAL_GetTick());
            continue;
        }
        V3ServiceSamples();
        uint32_t now=HAL_GetTick();
        if(startupBeepPending && (int32_t)(now - startupBeepAt) >= 0){
            startupBeepPending = false;
            if(!fault)Buzzer_Beep(40U);
        }
        /* Board has no physical buttons: retry touch every 1 s without dropping transient glitches,
           but shut off standalone local output if touch remains dead >= 3.5 s continuously. */
        static uint32_t touchLostSince=0U;
        if(CST836U_IsReady()){
            touchLostSince=0U;
        }else{
            if(now-touchRetry>=1000U){
                touchRetry=now;
                CST836U_TryRecover();
            }
            if(running && !remote){
                if(!touchLostSince)touchLostSince=now;
                else if(now-touchLostSince>=3500U){
                    touchLostSince=0U;
                    stopOutput("TOUCH");
                }
            }else{
                touchLostSince=0U;
            }
        }
        UI_SetTouchAvailable(CST836U_IsReady());
        if(!LCD_PanelHealthy() && !fault)stopOutput("LCD");
        static uint32_t vinOkSince=0U;
        if(!running && fault){
            bool autoClear=false;
            if(!strcmp((const char *)fault,"TEMP") &&
               temp>=0 && temp<=((int)otpTripC-(int)POWER_CFG_OTP_RECOVER_HYST_C)*10){
                autoClear=true;
            }else if(!strcmp((const char *)fault,"VIN") &&
                     vin>=VIN_WORK_MIN_MV+300U && vin<=VIN_WORK_MAX_MV-500U){
                if(!vinOkSince)vinOkSince=now;
                if(now-vinOkSince>=500U){autoClear=true;vinOkSince=0U;}
            }else if(!strcmp((const char *)fault,"TOUCH") && CST836U_IsReady()){
                autoClear=true;
            }else{
                vinOkSince=0U;
            }
            if(autoClear){
                UI_ForceOutputOff();
                (void)acknowledgePanelEx(true);
                UI_SetOutputRequested(false);
            }
        }else{
            vinOkSince=0U;
        }
        UI_V3SetFaultLabel(panelFault());
        UI_SetPowerFault(fault!=NULL);
        /* Synchronize remote state before processing the next local gesture. */
        UI_V3ShowRemoteLimit(running && remote && !xpActive && limitMa>1000U?(uint16_t)limitMa:0U,running && remote && !xpActive?(uint16_t)target:0U);
        UI_SetOutputRequested(running);
        bool wasRunning=running;
        if(inputCount && now-inputAt>inputMax)inputMax=now-inputAt;
        inputAt=now;inputCount++;
        v3UiStep=10;UI_ProcessInput(now);v3UiStep=11;
        UI_ControlRequest_t q;
        UI_GetControlRequest(&q);
        if(UI_TakeFaultClearRequest()){
            UI_ForceOutputOff();
            q.output_requested=false;
            acknowledgePanel();
            /* Acknowledgement consumes the gesture even if it failed. */
            UI_SetOutputRequested(false);
        }
        if(!q.output_requested && running){localOff(now);Buzzer_Beep(28U);}
        if(UI_TakeCurrentZeroCalibrationRequest()){
            if(!running && !nvStage && ready && vo<100){calibrating=true;calSum=calN=0;}
            else UI_SetCalibrationStatus(UI_CALIBRATION_OUTPUT_MUST_BE_OFF);
        }
        if(calibrating && calFrame!=sampleCount){
            calFrame=sampleCount;
            if(fault || running || !ready || vo>=100 || abs(io)>10){
                calibrating=false;UI_SetCalibrationStatus(UI_CALIBRATION_FAILED);
            }else{
                calSum+=io;
                if(++calN==128){zeroUa=calSum*500/128;calibrating=false;nvCal=true;}
            }
        }
        if(!fault){
            if(running){
                if(!remote || xpActive){
                    target=q.voltage_setpoint_mv;hostMa=q.current_limit_ma;
                    adjustLiveCurrent(q.current_limit_ma);
                }else{
                    adjustLiveCurrent(hostMa);
                    UI_SetVoltageSetpoint(target);UI_SetCurrentLimit(limitMa);
                }
            }else if(!armed && !calibrating){
                setPreset(q.voltage_setpoint_mv,q.current_limit_ma,now);
                if(q.output_requested && !wasRunning){
                    panelStartTap();
                }
            }else{UI_SetVoltageSetpoint(target);UI_SetCurrentLimit(limitMa);}
        }
        if(nvOffline()){
            target=q.voltage_setpoint_mv;limitMa=q.current_limit_ma;
        }
        serviceHost(HAL_GetTick(),true);
        otaService(HAL_GetTick());
        xpService(HAL_GetTick());
        if(otaActive){IWDG->KR=0xAAAAU;continue;}
        nvService(HAL_GetTick(),q.screen_sleep_seconds);
        bool checking=!running && !fault && (armed || calibrating);
        if(!checking)checkingSince=HAL_GetTick();
        UI_SetOutChecking(checking);
        UI_V3ShowRemoteLimit(running && remote && !xpActive && limitMa>1000U?(uint16_t)limitMa:0U,running && remote && !xpActive?(uint16_t)target:0U);
        UI_SetOutputRequested(running);
        unsigned uiMv=running?shownMv:vo;
        int ma=((running?shownHalf:io)*500-zeroUa+500)/1000;
        if(ma<0)ma=0;
        /* Match V2's crisp 50 Hz (20 ms) UI readout cadence. */
        if((int32_t)(now-nextReadout)>=0){
            nextReadout=now+20U;
            uint32_t pinMw=(running && ii>0)?(uint32_t)(((uint64_t)vin*(uint32_t)ii+1000ULL)/2000ULL):0U;
            UI_SetAccumulatedValues(chargeUAh,energyUWh);
            UI_SetInputPower(pinMw);
            UI_SetMeasurements((vin+5U)/10U*10U,uiMv,ma,(uiMv*ma+500)/1000,temp/10*10,running && ccActive);
        }
        v3UiStep=12;UI_Render(HAL_GetTick());v3UiStep=13;
    }
}
