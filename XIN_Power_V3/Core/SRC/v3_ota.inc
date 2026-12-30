/* V3 Dual-UART OTA staging & trial-boot confirmation engine.
 * Shares W25Q256 (SPI2) safely with DAC7311 via nvMode()/nvLeave(). */
#include "ota_storage.h"
#include "firmware_version.h"

#define V3_OTA_CHUNK_MAX 128U
#define V3_OTA_IDLE_TIMEOUT_MS 30000U

static bool otaActive, otaVerified, otaTrialPending, otaResetPending;
static uint8_t otaPort, otaLastPct;
static uint32_t otaLen, otaCrc, otaVer, otaRx, otaErasedTo;
static uint32_t otaTrialSince, otaTrialLast, otaResetAt, otaLastActivityMs;

static void otaReply(uint8_t port, const char *s)
{
    unsigned n = 0U;
    while (s[n]) { ++n; }
    uartTxWrite(port, s, n);
}

static bool otaFlashEnter(void)
{
    if (running || armed || calibrating || nvStage ||
        (GPIOC->IDR & GPIO_PIN_13) || dac_fault)
    {
        return false;
    }
    if (!nvMode(true))
    {
        nvLeave();
        return false;
    }
    if (!W25Q256_IsReady() && !W25Q256_Init())
    {
        nvLeave();
        return false;
    }
    return true;
}

static void otaFlashExit(void)
{
    nvLeave();
}

static void otaBootCheck(void)
{
    OtaMetadata_t m;
    otaTrialPending = false;
    if (!otaFlashEnter()) { return; }
    if (OtaStorage_ReadMetadata(&m) && (m.state == OTA_STATE_TRIAL))
    {
        otaTrialPending = true;
        otaTrialSince = HAL_GetTick();
        otaTrialLast = otaTrialSince;
    }
    otaFlashExit();
}

static void otaService(uint32_t now)
{
    if (otaTrialPending && !running && !armed && !fault && !nvStage &&
        !otaActive && ((now - otaTrialSince) >= 2000U) &&
        ((now - otaTrialLast) >= 500U))
    {
        otaTrialLast = now;
        if (otaFlashEnter())
        {
            OtaMetadata_t m;
            if (OtaStorage_ReadMetadata(&m) && (m.state == OTA_STATE_TRIAL))
            {
                m.state = OTA_STATE_CONFIRMED;
                if (OtaStorage_WriteMetadata(&m))
                {
                    otaTrialPending = false;
                }
            }
            else
            {
                otaTrialPending = false;
            }
            otaFlashExit();
        }
    }
    if (otaActive && !otaResetPending && ((now - otaLastActivityMs) >= V3_OTA_IDLE_TIMEOUT_MS))
    {
        otaActive = false;
        otaVerified = false;
        UI_ExitOtaProgress();
    }
    if (otaResetPending && ((now - otaResetAt) >= 250U))
    {
        GPIOC->BSRR = (uint32_t)GPIO_PIN_13 << 16;
        NVIC_SystemReset();
    }
}

static int otaHexNib(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

static bool otaParseHex32(const char *s, uint32_t *out, const char **endp)
{
    uint32_t v = 0U;
    unsigned digits = 0U;
    while (*s == ' ') { ++s; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; }
    while (digits < 8U)
    {
        int n = otaHexNib(*s);
        if (n < 0) { break; }
        v = (v << 4U) | (uint32_t)n;
        ++s;
        ++digits;
    }
    if (digits == 0U || (*s != '\0' && *s != ' ')) { return false; }
    *out = v;
    if (endp) { *endp = s; }
    return true;
}

static bool otaParseDec32(const char *s, uint32_t *out, const char **endp)
{
    uint32_t v = 0U;
    unsigned digits = 0U;
    while (*s == ' ') { ++s; }
    while (*s >= '0' && *s <= '9')
    {
        uint32_t d = (uint32_t)(*s - '0');
        if (v > (0xFFFFFFFFUL - d) / 10U) { return false; }
        v = v * 10U + d;
        ++s;
        ++digits;
    }
    if (digits == 0U || (*s != '\0' && *s != ' ')) { return false; }
    *out = v;
    if (endp) { *endp = s; }
    return true;
}

static bool otaHandleCommand(uint8_t port, const char *cmd)
{
    if (strncmp(cmd, "OTA", 3) != 0 || (cmd[3] != ' ' && cmd[3] != '\0'))
    {
        return false;
    }
    char out[160];
    if (strcmp(cmd, "OTA INFO") == 0)
    {
        (void)snprintf(out, sizeof(out),
            "@OTA,INFO,ver=%s,hw=%08lX,bl=%u,app_base=%08lX,max_len=%lu,active=%u,trial=%u\r\n",
            XIN_POWER_FIRMWARE_VERSION,
            (unsigned long)OTA_HARDWARE_ID,
            OtaStorage_BootloaderPresent() ? 1U : 0U,
            (unsigned long)OTA_APP_BASE,
            (unsigned long)OTA_APP_SIZE,
            otaActive ? 1U : 0U,
            otaTrialPending ? 1U : 0U);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "OTA BEGIN ", 10) == 0)
    {
        uint32_t len = 0U, crc = 0U, ver = 0U;
        const char *p = cmd + 10;
        if (!otaParseDec32(p, &len, &p) ||
            !otaParseHex32(p, &crc, &p) ||
            !otaParseHex32(p, &ver, &p))
        {
            otaReply(port, "@OTA,ERR,ARGS\r\n");
            return true;
        }
        if (len < 8U || len > OTA_APP_SIZE || ver == 0U)
        {
            otaReply(port, "@OTA,ERR,RANGE\r\n");
            return true;
        }
        if (running || armed || calibrating || nvStage ||
            (GPIOC->IDR & GPIO_PIN_13) || otaTrialPending)
        {
            otaReply(port, "@OTA,ERR,BUSY\r\n");
            return true;
        }
        if (!otaFlashEnter())
        {
            otaReply(port, "@OTA,ERR,FLASH\r\n");
            return true;
        }
        OtaMetadata_t m;
        bool blocked = OtaStorage_ReadMetadata(&m) &&
            (m.state == OTA_STATE_COPYING || m.state == OTA_STATE_TRIAL);
        otaFlashExit();
        if (blocked)
        {
            otaReply(port, "@OTA,ERR,STATE\r\n");
            return true;
        }
        otaActive = true;
        otaVerified = false;
        otaPort = port;
        otaLen = len;
        otaCrc = crc;
        otaVer = ver;
        otaRx = 0U;
        otaErasedTo = 0U;
        otaLastPct = 255U;
        otaLastActivityMs = HAL_GetTick();
        UI_ShowOtaProgress(0U, 0U, otaLen, "Uploading");
        otaLastPct = 0U;
        otaReply(port, "@OTA,OK,BEGIN\r\n");
        return true;
    }
    if (strncmp(cmd, "OTA DATA ", 9) == 0)
    {
        if (!otaActive || otaVerified || port != otaPort)
        {
            otaReply(port, "@OTA,ERR,STATE\r\n");
            return true;
        }
        uint32_t off = 0U, chunkCrc = 0U;
        const char *p = cmd + 9;
        if (!otaParseHex32(p, &off, &p))
        {
            otaReply(port, "@OTA,ERR,ARGS\r\n");
            return true;
        }
        while (*p == ' ') { ++p; }
        uint8_t buf[V3_OTA_CHUNK_MAX];
        uint32_t n = 0U;
        while (*p != '\0' && *p != ' ')
        {
            if (n >= V3_OTA_CHUNK_MAX)
            {
                otaReply(port, "@OTA,ERR,LEN\r\n");
                return true;
            }
            int hi = otaHexNib(p[0]);
            int lo = otaHexNib(p[1]);
            if (hi < 0 || lo < 0)
            {
                otaReply(port, "@OTA,ERR,HEX\r\n");
                return true;
            }
            buf[n++] = (uint8_t)((hi << 4) | lo);
            p += 2;
        }
        if (n == 0U || !otaParseHex32(p, &chunkCrc, &p))
        {
            otaReply(port, "@OTA,ERR,ARGS\r\n");
            return true;
        }
        uint32_t calc = OtaStorage_Crc32Update(0xFFFFFFFFUL, buf, n) ^ 0xFFFFFFFFUL;
        if (calc != chunkCrc)
        {
            otaReply(port, "@OTA,ERR,CRC\r\n");
            return true;
        }
        if (off > otaRx || n > (otaLen - off))
        {
            otaReply(port, "@OTA,ERR,OFF\r\n");
            return true;
        }
        if (!otaFlashEnter())
        {
            otaReply(port, "@OTA,ERR,FLASH\r\n");
            return true;
        }
        bool ok = true;
        const char *failStep = "NONE";
        uint8_t verify[V3_OTA_CHUNK_MAX];
        if (off < otaRx)
        {
            if (n > otaRx - off) { ok = false; failStep = "RETRY_LEN"; }
            else if (!W25Q256_Read(OTA_STAGE_BASE + off, verify, n)) { ok = false; failStep = "RETRY_RD"; }
            else if (memcmp(buf, verify, n) != 0) { ok = false; failStep = "RETRY_CMP"; }
        }
        else
        {
            while (ok && otaErasedTo < off + n)
            {
                if (!W25Q256_EraseSector(OTA_STAGE_BASE + otaErasedTo))
                {
                    ok = false;
                    failStep = "ERASE";
                    break;
                }
                otaErasedTo += OTA_W25_SECTOR_SIZE;
            }
            if (ok)
            {
                if (!W25Q256_Write(OTA_STAGE_BASE + off, buf, n)) { ok = false; failStep = "PROG"; }
                else if (!W25Q256_Read(OTA_STAGE_BASE + off, verify, n)) { ok = false; failStep = "READ"; }
                else if (memcmp(buf, verify, n) != 0) { ok = false; failStep = "CMP"; }
                else { otaRx += n; }
            }
        }
        otaFlashExit();
        if (!ok)
        {
            (void)snprintf(out, sizeof(out),
                "@OTA,ERR,WRITE,%s,jedec=%06lX,v0=%02X%02X,b0=%02X%02X\r\n",
                failStep, (unsigned long)flashJedec,
                (unsigned)verify[0], (unsigned)verify[1],
                (unsigned)buf[0], (unsigned)buf[1]);
            otaReply(port, out);
            return true;
        }
        otaLastActivityMs = HAL_GetTick();
        uint8_t pct = (uint8_t)((otaRx * 100ULL) / (otaLen ? otaLen : 1U));
        if (pct != otaLastPct)
        {
            otaLastPct = pct;
            UI_ShowOtaProgress(pct, otaRx, otaLen, "Uploading");
        }
        (void)snprintf(out, sizeof(out), "@OTA,OK,DATA,%06lX\r\n", (unsigned long)off);
        otaReply(port, out);
        return true;
    }
    if (strcmp(cmd, "OTA END") == 0)
    {
        if (!otaActive || otaVerified || port != otaPort || otaRx != otaLen)
        {
            otaReply(port, "@OTA,ERR,STATE\r\n");
            return true;
        }
        UI_ShowOtaProgress(100U, otaLen, otaLen, "Verifying CRC32...");
        if (!otaFlashEnter())
        {
            otaReply(port, "@OTA,ERR,FLASH\r\n");
            return true;
        }
        bool ok = OtaStorage_ValidateImage(OTA_STAGE_BASE, otaLen, otaCrc);
        if (ok)
        {
            OtaMetadata_t m;
            (void)memset(&m, 0, sizeof(m));
            m.state = OTA_STATE_VERIFIED;
            m.version_code = otaVer;
            m.image_length = otaLen;
            m.image_crc32 = otaCrc;
            ok = OtaStorage_WriteMetadata(&m);
        }
        otaFlashExit();
        if (!ok)
        {
            UI_ShowOtaProgress(100U, otaLen, otaLen, "Verify failed");
            otaReply(port, "@OTA,ERR,VERIFY\r\n");
            return true;
        }
        otaVerified = true;
        otaLastActivityMs = HAL_GetTick();
        UI_ShowOtaProgress(100U, otaLen, otaLen, "Verified OK");
        otaReply(port, "@OTA,OK,END\r\n");
        return true;
    }
    if (strcmp(cmd, "OTA APPLY") == 0)
    {
        if (!otaActive || !otaVerified || port != otaPort || otaResetPending)
        {
            otaReply(port, "@OTA,ERR,STATE\r\n");
            return true;
        }
        if (!OtaStorage_BootloaderPresent())
        {
            otaReply(port, "@OTA,ERR,NOBL\r\n");
            return true;
        }
        if (!otaFlashEnter())
        {
            otaReply(port, "@OTA,ERR,FLASH\r\n");
            return true;
        }
        OtaMetadata_t m;
        bool ok = OtaStorage_ReadMetadata(&m) &&
                  (m.state == OTA_STATE_VERIFIED) &&
                  (m.image_length == otaLen) &&
                  (m.image_crc32 == otaCrc) &&
                  (m.version_code == otaVer);
        if (ok)
        {
            m.state = OTA_STATE_STAGED;
            ok = OtaStorage_WriteMetadata(&m);
        }
        otaFlashExit();
        if (!ok)
        {
            otaReply(port, "@OTA,ERR,STAGE\r\n");
            return true;
        }
        otaResetPending = true;
        otaResetAt = HAL_GetTick();
        otaLastActivityMs = otaResetAt;
        UI_ShowOtaProgress(100U, otaLen, otaLen, "Flashing in BL...");
        otaReply(port, "@OTA,OK,APPLY\r\n");
        return true;
    }
    if (strcmp(cmd, "OTA ABORT") == 0)
    {
        if (otaVerified && otaFlashEnter())
        {
            OtaMetadata_t m;
            if (OtaStorage_ReadMetadata(&m) &&
                (m.state == OTA_STATE_VERIFIED || m.state == OTA_STATE_STAGED))
            {
                m.state = OTA_STATE_CANCELLED;
                (void)OtaStorage_WriteMetadata(&m);
            }
            otaFlashExit();
        }
        otaActive = false;
        otaVerified = false;
        otaResetPending = false;
        UI_ExitOtaProgress();
        otaReply(port, "@OTA,OK,ABORT\r\n");
        return true;
    }
    otaReply(port, "@OTA,ERR,CMD\r\n");
    return true;
}
