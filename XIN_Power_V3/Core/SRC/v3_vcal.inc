/* V3 Persistent Voltage Calibration Engine (W25Q256 @ OTA_CAL_BASE).
 * Supports two reference sources:
 *   1 = Internal INA226 (automatic sweep & active DAC convergence)
 *   2 = External Multimeter / DMM (fits INA226 gain/offset + DAC table) */

#define V3_VCAL_MAGIC       0x4C414356UL /* "VCAL" */
#define V3_VCAL_VERSION     1U
#define V3_VCAL_MAX_PTS     12U
#define V3_VCAL_GAIN_MIN    900000L
#define V3_VCAL_GAIN_MAX    1100000L
#define V3_VCAL_OFFSET_MIN  (-2000L)
#define V3_VCAL_OFFSET_MAX  2000L

typedef struct
{
    uint32_t magic;
    uint32_t version;
    int32_t vout_gain_ppm;
    int32_t vout_offset_dmv; /* 0.1 mV units */
    uint8_t ref_source;      /* 0=factory, 1=INA226, 2=DMM */
    uint8_t point_count;     /* 0 or 2..12 */
    uint16_t reserved;
    uint16_t pt_mv[V3_VCAL_MAX_PTS];
    uint16_t pt_code[V3_VCAL_MAX_PTS];
    uint32_t crc32;
} V3VcalRecord;

_Static_assert(sizeof(V3VcalRecord) <= 256U, "vcal record fits in one page");

static V3VcalRecord vcal;
static uint16_t vcalStageMv[V3_VCAL_MAX_PTS];
static uint16_t vcalStageCode[V3_VCAL_MAX_PTS];
static unsigned voRaw;
static bool vcalHold;

static uint32_t vcalCrc(const V3VcalRecord *r)
{
    return OtaStorage_Crc32Update(0xFFFFFFFFUL,
                                  (const uint8_t *)r,
                                  offsetof(V3VcalRecord, crc32)) ^ 0xFFFFFFFFUL;
}

static void vcalResetDefaults(void)
{
    (void)memset(&vcal, 0, sizeof(vcal));
    vcal.magic = V3_VCAL_MAGIC;
    vcal.version = V3_VCAL_VERSION;
    vcal.vout_gain_ppm = 1000000L;
    vcal.vout_offset_dmv = 0L;
    vcal.ref_source = 0U;
    vcal.point_count = 0U;
}

static bool vcalTableValid(const uint16_t *mvs, const uint16_t *codes, unsigned n)
{
    if (n == 0U) { return true; }
    if (n < 2U || n > V3_VCAL_MAX_PTS) { return false; }
    for (unsigned i = 0U; i < n; i++)
    {
        if (mvs[i] < 1500U || mvs[i] > 33000U || codes[i] > 4095U) { return false; }
        if (i > 0U && (mvs[i] <= mvs[i - 1U] || codes[i] >= codes[i - 1U])) { return false; }
    }
    return true;
}

static bool vcalValid(const V3VcalRecord *r)
{
    if (r->magic != V3_VCAL_MAGIC || r->version != V3_VCAL_VERSION) { return false; }
    if (r->crc32 != vcalCrc(r)) { return false; }
    if (r->vout_gain_ppm < V3_VCAL_GAIN_MIN || r->vout_gain_ppm > V3_VCAL_GAIN_MAX) { return false; }
    if (r->vout_offset_dmv < V3_VCAL_OFFSET_MIN || r->vout_offset_dmv > V3_VCAL_OFFSET_MAX) { return false; }
    if (r->ref_source > 2U) { return false; }
    return vcalTableValid(r->pt_mv, r->pt_code, r->point_count);
}

static void vcalLoad(void)
{
    vcalResetDefaults();
    if (!otaFlashEnter()) { return; }
    V3VcalRecord tmp;
    if (W25Q256_Read(OTA_CAL_BASE, (uint8_t *)&tmp, sizeof(tmp)) && vcalValid(&tmp))
    {
        vcal = tmp;
    }
    otaFlashExit();
}

static bool vcalSave(void)
{
    if (!otaFlashEnter()) { return false; }
    vcal.magic = V3_VCAL_MAGIC;
    vcal.version = V3_VCAL_VERSION;
    vcal.crc32 = vcalCrc(&vcal);
    V3VcalRecord rb;
    bool ok = W25Q256_EraseSector(OTA_CAL_BASE) &&
              W25Q256_Write(OTA_CAL_BASE, (const uint8_t *)&vcal, sizeof(vcal)) &&
              W25Q256_Read(OTA_CAL_BASE, (uint8_t *)&rb, sizeof(rb)) &&
              (memcmp(&rb, &vcal, sizeof(vcal)) == 0);
    otaFlashExit();
    return ok;
}

static unsigned vcalApplyVout(unsigned raw_mv)
{
    int64_t val = (int64_t)raw_mv * (int64_t)vcal.vout_gain_ppm;
    val += (int64_t)vcal.vout_offset_dmv * 100000LL;
    if (val >= 0) { val = (val + 500000LL) / 1000000LL; }
    else { val = 0; }
    if (val < 0) { val = 0; }
    if (val > 40000) { val = 40000; }
    return (unsigned)val;
}

static unsigned rangeCV(unsigned mv)
{
    if (vcal.point_count < 2U)
    {
        return factoryRangeCV(mv);
    }
    unsigned n = vcal.point_count;
    unsigned i = 0U;
    if (mv <= vcal.pt_mv[0])
    {
        i = 0U;
    }
    else if (mv >= vcal.pt_mv[n - 1U])
    {
        i = n - 2U;
    }
    else
    {
        for (i = 0U; i < n - 1U; i++)
        {
            if (mv <= vcal.pt_mv[i + 1U]) { break; }
        }
    }
    int64_t x0 = vcal.pt_mv[i];
    int64_t x1 = vcal.pt_mv[i + 1U];
    int64_t y0 = vcal.pt_code[i];
    int64_t y1 = vcal.pt_code[i + 1U];
    int64_t dx = x1 - x0;
    if (dx <= 0) { return factoryRangeCV(mv); }
    int64_t num = ((int64_t)mv - x0) * (y1 - y0);
    int64_t y = y0 + ((num >= 0) ? ((num + dx / 2) / dx) : ((num - dx / 2) / dx));
    if (y < 0) { y = 0; }
    if (y > 4095) { y = 4095; }
    return (unsigned)y;
}

static bool vcalParseSigned32(const char *s, int32_t *out, const char **endp)
{
    bool neg = false;
    while (*s == ' ') { ++s; }
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') { ++s; }
    uint32_t mag = 0U;
    if (!otaParseDec32(s, &mag, endp)) { return false; }
    if (mag > 0x7FFFFFFFUL) { return false; }
    *out = neg ? -(int32_t)mag : (int32_t)mag;
    return true;
}

static bool vcalHandleCommand(uint8_t port, const char *cmd)
{
    if (strncmp(cmd, "CAL", 3) != 0 || (cmd[3] != ' ' && cmd[3] != '\0'))
    {
        return false;
    }
    if (port == xpPort)
    {
        xpWdtLast = HAL_GetTick();
        beat = xpWdtLast;
    }
    char out[280];
    if (strcmp(cmd, "CAL INFO") == 0)
    {
        (void)snprintf(out, sizeof(out),
            "@CAL,INFO,src=%u,pts=%u,gain_ppm=%ld,offset_dmv=%ld,raw_mv=%u,cal_mv=%u,dac=%u,hold=%u,out=%u\r\n",
            (unsigned)vcal.ref_source,
            (unsigned)vcal.point_count,
            (long)vcal.vout_gain_ppm,
            (long)vcal.vout_offset_dmv,
            voRaw,
            vo,
            code,
            vcalHold ? 1U : 0U,
            running ? 1U : 0U);
        otaReply(port, out);
        return true;
    }
    if (strcmp(cmd, "CAL DUMP") == 0)
    {
        int pos = snprintf(out, sizeof(out), "@CAL,DUMP,pts=%u,pairs=", (unsigned)vcal.point_count);
        for (unsigned i = 0U; i < vcal.point_count && pos < (int)sizeof(out) - 16; i++)
        {
            pos += snprintf(out + pos, sizeof(out) - (unsigned)pos,
                            "%s%u:%u", i ? ";" : "",
                            (unsigned)vcal.pt_mv[i],
                            (unsigned)vcal.pt_code[i]);
        }
        (void)snprintf(out + pos, sizeof(out) - (unsigned)pos, "\r\n");
        otaReply(port, out);
        return true;
    }
    if (strcmp(cmd, "CAL VMEAS") == 0)
    {
        int ioutMa = ((running ? shownHalf : io) * 500 - zeroUa + 500) / 1000;
        if (ioutMa < 0) { ioutMa = 0; }
        (void)snprintf(out, sizeof(out),
            "@CAL,VMEAS,raw_mv=%u,cal_mv=%u,dac=%u,target=%u,demand=%u,iout=%d,out=%u,mode=%s,fault=%s\r\n",
            voRaw,
            vo,
            code,
            target,
            demand,
            ioutMa,
            running ? 1U : 0U,
            xpModeStr(),
            fault ? (const char *)fault : "NONE");
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "CAL HOLD ", 9) == 0)
    {
        uint32_t en = 0U;
        const char *p = cmd + 9;
        if (!otaParseDec32(p, &en, &p) || *p != '\0' || en > 1U)
        {
            otaReply(port, "@CAL,ERR,ARGS\r\n");
            return true;
        }
        vcalHold = (en == 1U);
        (void)snprintf(out, sizeof(out), "@CAL,OK,HOLD,%lu\r\n", (unsigned long)en);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "CAL VTRIM ", 10) == 0)
    {
        int32_t delta = 0;
        const char *p = cmd + 10;
        if (!vcalParseSigned32(p, &delta, &p) || *p != '\0' || delta < -16 || delta > 16)
        {
            otaReply(port, "@CAL,ERR,ARGS\r\n");
            return true;
        }
        if (!running || !remote || !vcalHold)
        {
            otaReply(port, "@CAL,ERR,STATE\r\n");
            return true;
        }
        int next = (int)code + delta;
        if (next < 0 || next > 4095 || !moveCV((unsigned)next))
        {
            otaReply(port, "@CAL,ERR,LIMIT\r\n");
            return true;
        }
        (void)snprintf(out, sizeof(out), "@CAL,OK,VTRIM,%u\r\n", code);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "CAL VADC ", 9) == 0)
    {
        if (running)
        {
            otaReply(port, "@CAL,ERR,RUNNING\r\n");
            return true;
        }
        int32_t gain = 0, off = 0;
        const char *p = cmd + 9;
        if (!vcalParseSigned32(p, &gain, &p) || !vcalParseSigned32(p, &off, &p) || *p != '\0')
        {
            otaReply(port, "@CAL,ERR,ARGS\r\n");
            return true;
        }
        if (gain < V3_VCAL_GAIN_MIN || gain > V3_VCAL_GAIN_MAX ||
            off < V3_VCAL_OFFSET_MIN || off > V3_VCAL_OFFSET_MAX)
        {
            otaReply(port, "@CAL,ERR,RANGE\r\n");
            return true;
        }
        vcal.vout_gain_ppm = gain;
        vcal.vout_offset_dmv = off;
        (void)snprintf(out, sizeof(out), "@CAL,OK,VADC,%ld,%ld\r\n", (long)gain, (long)off);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "CAL VPT ", 8) == 0)
    {
        if (running)
        {
            otaReply(port, "@CAL,ERR,RUNNING\r\n");
            return true;
        }
        uint32_t idx = 0U, mv = 0U, dac = 0U;
        const char *p = cmd + 8;
        if (!otaParseDec32(p, &idx, &p) || !otaParseDec32(p, &mv, &p) ||
            !otaParseDec32(p, &dac, &p) || *p != '\0')
        {
            otaReply(port, "@CAL,ERR,ARGS\r\n");
            return true;
        }
        if (idx >= V3_VCAL_MAX_PTS || mv < 1500U || mv > 33000U || dac > 4095U)
        {
            otaReply(port, "@CAL,ERR,RANGE\r\n");
            return true;
        }
        vcalStageMv[idx] = (uint16_t)mv;
        vcalStageCode[idx] = (uint16_t)dac;
        (void)snprintf(out, sizeof(out), "@CAL,OK,VPT,%lu,%lu,%lu\r\n",
                       (unsigned long)idx, (unsigned long)mv, (unsigned long)dac);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "CAL VCOMMIT ", 12) == 0)
    {
        if (running)
        {
            otaReply(port, "@CAL,ERR,RUNNING\r\n");
            return true;
        }
        if (nvStage)
        {
            otaReply(port, "@CAL,ERR,BUSY\r\n");
            return true;
        }
        uint32_t src = 0U, cnt = 0U;
        const char *p = cmd + 12;
        if (!otaParseDec32(p, &src, &p) || !otaParseDec32(p, &cnt, &p) || *p != '\0')
        {
            otaReply(port, "@CAL,ERR,ARGS\r\n");
            return true;
        }
        if (src > 2U || !vcalTableValid(vcalStageMv, vcalStageCode, cnt))
        {
            otaReply(port, "@CAL,ERR,RANGE\r\n");
            return true;
        }
        vcal.ref_source = (uint8_t)src;
        vcal.point_count = (uint8_t)cnt;
        (void)memset(vcal.pt_mv, 0, sizeof(vcal.pt_mv));
        (void)memset(vcal.pt_code, 0, sizeof(vcal.pt_code));
        for (unsigned i = 0U; i < cnt; i++)
        {
            vcal.pt_mv[i] = vcalStageMv[i];
            vcal.pt_code[i] = vcalStageCode[i];
        }
        if (!vcalSave())
        {
            otaReply(port, "@CAL,ERR,FLASH\r\n");
            return true;
        }
        (void)setPreset(target, limitMa, HAL_GetTick());
        (void)snprintf(out, sizeof(out), "@CAL,OK,VCOMMIT,%lu,%lu\r\n",
                       (unsigned long)src, (unsigned long)cnt);
        otaReply(port, out);
        return true;
    }
    if (strcmp(cmd, "CAL RESET") == 0)
    {
        if (running)
        {
            otaReply(port, "@CAL,ERR,RUNNING\r\n");
            return true;
        }
        if (nvStage)
        {
            otaReply(port, "@CAL,ERR,BUSY\r\n");
            return true;
        }
        vcalResetDefaults();
        if (otaFlashEnter())
        {
            (void)W25Q256_EraseSector(OTA_CAL_BASE);
            otaFlashExit();
        }
        (void)setPreset(target, limitMa, HAL_GetTick());
        otaReply(port, "@CAL,OK,RESET\r\n");
        return true;
    }
    otaReply(port, "@CAL,ERR,CMD\r\n");
    return true;
}
