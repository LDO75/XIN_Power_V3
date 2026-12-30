/* V3 Unified Dual-UART Control Protocol ("XP ...") for USB-C (USART1),
 * J3 Expansion/Wireless (USART2), PC Host GUI, and AI MCP Server. */

static uint8_t xpPort;
static uint32_t xpWdtMs, xpWdtLast;
static uint32_t xpStreamMs[2], xpStreamNext[2];

static const char *xpModeStr(void)
{
    if (fault) { return "FAULT"; }
    if (!running) { return "OFF"; }
    return ccActive ? "CC" : "CV";
}

static const char *xpSrcStr(void)
{
    if (!running) { return "NONE"; }
    if (!remote) { return "LOCAL"; }
    return (xpPort == 1U) ? "J3" : "USB";
}

static void xpSendStat(uint8_t port)
{
    char out[256];
    int ioutMa = ((running ? shownHalf : io) * 500 - zeroUa + 500) / 1000;
    if (ioutMa < 0) { ioutMa = 0; }
    int iinMa = (ii > 0) ? ((ii + 1) / 2) : 0;
    unsigned voutMv = running ? shownMv : vo;
    uint32_t poutMw = (uint32_t)(((uint64_t)voutMv * (uint32_t)ioutMa + 500ULL) / 1000ULL);
    unsigned tripV = (fault && !strcmp((const char *)fault, "OVP")) ? tripOvpMv :
                     (fault && !strcmp((const char *)fault, "LOW")) ? tripLowMv :
                     (fault && !strcmp((const char *)fault, "VIN")) ? tripVinMv : peak;
    int tripI = (tripHalfMa >= 0) ? ((tripHalfMa + 1) / 2) : (tripHalfMa / 2);
    (void)snprintf(out, sizeof(out),
        "@XP,STAT,out=%u,mode=%s,src=%s,vset=%u,iset=%u,vin=%u,iin=%d,vout=%u,iout=%d,pout=%lu,temp=%d,fan=%u,fault=%s,mah=%lu,mwh=%lu,trip_v=%u,trip_i=%d\r\n",
        running ? 1U : 0U,
        xpModeStr(),
        xpSrcStr(),
        target,
        limitMa,
        vin,
        iinMa,
        voutMv,
        ioutMa,
        (unsigned long)poutMw,
        temp,
        (unsigned)FanControl_GetDutyPercent(),
        fault ? (const char *)fault : "NONE",
        (unsigned long)(chargeUAh / 1000ULL),
        (unsigned long)(energyUWh / 1000ULL),
        tripV,
        tripI);
    otaReply(port, out);
}

static void xpService(uint32_t now)
{
    if (otaActive) { return; }
    if (running && remote && xpActive && xpWdtMs > 0U && (now - xpWdtLast >= xpWdtMs))
    {
        stopOutput("LINK");
    }
    for (uint8_t p = 0U; p < 2U; p++)
    {
        if (xpStreamMs[p] > 0U && (int32_t)(now - xpStreamNext[p]) >= 0)
        {
            xpStreamNext[p] = now + xpStreamMs[p];
            xpSendStat(p);
        }
    }
}

static bool xpHandleCommand(uint8_t port, const char *cmd)
{
    if (strncmp(cmd, "XP", 2) != 0 || (cmd[2] != ' ' && cmd[2] != '\0'))
    {
        return false;
    }
    char out[192];
    uint32_t now = HAL_GetTick();
    if (port == xpPort) { xpWdtLast = now; beat = now; }

    if (strcmp(cmd, "XP INFO") == 0)
    {
        (void)snprintf(out, sizeof(out),
            "@XP,INFO,ver=%s,hw=%s,proto=1,vmin=%u,vmax=%u,imin=%u,imax=%u,bl=%u,fan_start=%u,fan_stop=%u,otp=%u,wdt=%lu,rst=%s\r\n",
            XIN_POWER_FIRMWARE_VERSION,
            XIN_POWER_HARDWARE_ID,
            (unsigned)POWER_CFG_VOLTAGE_MIN_MV,
            (unsigned)POWER_CFG_VOLTAGE_MAX_MV,
            (unsigned)POWER_CFG_CURRENT_MIN_MA,
            (unsigned)POWER_CFG_CURRENT_MAX_MA,
            OtaStorage_BootloaderPresent() ? 1U : 0U,
            (unsigned)FanControl_GetStartTempC(),
            (unsigned)FanControl_GetStopTempC(),
            (unsigned)otpTripC,
            (unsigned long)xpWdtMs,
            resetCauseStr());
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "XP OTP ", 7) == 0)
    {
        uint32_t oc = 0U;
        const char *p = cmd + 7;
        if (!otaParseDec32(p, &oc, &p) || *p != '\0' ||
            oc < POWER_CFG_OTP_MIN_C || oc > POWER_CFG_OTP_MAX_C)
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        otpTripC = clampOtpC((uint8_t)oc);
        Buzzer_Beep(18U);
        (void)snprintf(out, sizeof(out), "@XP,OK,OTP,%u\r\n", (unsigned)otpTripC);
        otaReply(port, out);
        return true;
    }
    if (strcmp(cmd, "XP STAT") == 0)
    {
        xpSendStat(port);
        return true;
    }
    if (strcmp(cmd, "XP PING") == 0)
    {
        if (!running || !xpActive || port == xpPort)
        {
            xpWdtLast = now;
            beat = now;
        }
        otaReply(port, "@XP,OK,PONG\r\n");
        return true;
    }
    if (strncmp(cmd, "XP SET ", 7) == 0)
    {
        uint32_t mv = 0U, ma = 0U;
        const char *p = cmd + 7;
        if (!otaParseDec32(p, &mv, &p) || !otaParseDec32(p, &ma, &p) || *p != '\0')
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        if (mv < POWER_CFG_VOLTAGE_MIN_MV || mv > POWER_CFG_VOLTAGE_MAX_MV ||
            ma < POWER_CFG_CURRENT_MIN_MA || ma > POWER_CFG_CURRENT_MAX_MA)
        {
            otaReply(port, "@XP,ERR,RANGE\r\n");
            return true;
        }
        if (otaActive || calibrating)
        {
            otaReply(port, "@XP,ERR,BUSY\r\n");
            return true;
        }
        UI_V3HostActivity(now);
        if (running)
        {
            target = (unsigned)mv;
            hostMa = (unsigned)ma;
            adjustLiveCurrent((unsigned)ma);
            UI_SetVoltageSetpoint(target);
            UI_SetCurrentLimit((unsigned)ma);
        }
        else if (nvOffline())
        {
            target = (unsigned)mv;
            limitMa = (unsigned)ma;
            UI_SetVoltageSetpoint(target);
            UI_SetCurrentLimit(limitMa);
        }
        else if (!fault)
        {
            if (!setPreset((unsigned)mv, (unsigned)ma, now))
            {
                otaReply(port, "@XP,ERR,DAC\r\n");
                return true;
            }
            UI_SetVoltageSetpoint(target);
            UI_SetCurrentLimit(limitMa);
        }
        else
        {
            otaReply(port, "@XP,ERR,FAULT\r\n");
            return true;
        }
        if (!vcalHold) { Buzzer_Beep(18U); }
        (void)snprintf(out, sizeof(out), "@XP,OK,SET,%lu,%lu\r\n",
                       (unsigned long)mv, (unsigned long)ma);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "XP OUT ", 7) == 0)
    {
        uint32_t en = 0U;
        const char *p = cmd + 7;
        if (!otaParseDec32(p, &en, &p) || *p != '\0' || en > 1U)
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        if (en == 0U)
        {
            bool wasOn = running;
            offEpoch++;
            if (running) { localOff(now); }
            armed = false;
            xpActive = false;
            UI_SetOutputRequested(false);
            if (wasOn) { Buzzer_Beep(28U); }
            otaReply(port, "@XP,OK,OUT,0\r\n");
            return true;
        }
        if (otaActive || calibrating || nvStage)
        {
            otaReply(port, "@XP,ERR,BUSY\r\n");
            return true;
        }
        if (fault)
        {
            otaReply(port, "@XP,ERR,FAULT\r\n");
            return true;
        }
        if (!ready)
        {
            otaReply(port, "@XP,ERR,NOT_READY\r\n");
            return true;
        }
        if (vin < VIN_WORK_MIN_MV || vin > VIN_WORK_MAX_MV)
        {
            otaReply(port, "@XP,ERR,VIN\r\n");
            return true;
        }
        if (!running)
        {
            /* Ensure a fresh sample (<6 ms) before enableOutput(), matching panelStartTap(). */
            uint32_t t0 = HAL_GetTick();
            while ((HAL_GetTick() - sampled >= 5U) && (HAL_GetTick() - t0 < 20U))
            {
                V3ServiceSamples();
                if (fault || !ready) { break; }
            }
            if (fault || !ready)
            {
                otaReply(port, fault ? "@XP,ERR,FAULT\r\n" : "@XP,ERR,NOT_READY\r\n");
                return true;
            }
            peak = negativeCount = reverseRun = maxGap = 0U;
            minI = maxI = 0;
            xpPort = port;
            xpActive = true;
            xpWdtLast = HAL_GetTick();
            enableOutput(true);
            if (!running)
            {
                xpActive = false;
                otaReply(port, "@XP,ERR,START\r\n");
                return true;
            }
            UI_V3HostActivity(now);
            UI_SetOutputRequested(true);
            Buzzer_Beep(28U);
        }
        otaReply(port, "@XP,OK,OUT,1\r\n");
        return true;
    }
    if (strcmp(cmd, "XP CLEAR") == 0)
    {
        if (running)
        {
            otaReply(port, "@XP,ERR,RUNNING\r\n");
            return true;
        }
        UI_ForceOutputOff();
        if (!monitorFault() && (HAL_GetTick() - sampled >= 20U))
        {
            V3ServiceSamples();
        }
        const char *reject = acknowledgePanelEx(true);
        UI_SetOutputRequested(false);
        if (!fault)
        {
            Buzzer_Beep(24U);
            otaReply(port, "@XP,OK,CLEAR\r\n");
        }
        else
        {
            (void)snprintf(out, sizeof(out), "@XP,ERR,FAULT_ACTIVE,%s\r\n", reject ? reject : "ACTIVE");
            otaReply(port, out);
        }
        return true;
    }
    if (strncmp(cmd, "XP WDT ", 7) == 0)
    {
        uint32_t ms = 0U;
        const char *p = cmd + 7;
        if (!otaParseDec32(p, &ms, &p) || *p != '\0' || (ms != 0U && (ms < 500U || ms > 60000U)))
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        xpWdtMs = ms;
        xpWdtLast = now;
        (void)snprintf(out, sizeof(out), "@XP,OK,WDT,%lu\r\n", (unsigned long)ms);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "XP STREAM ", 10) == 0)
    {
        uint32_t ms = 0U;
        const char *p = cmd + 10;
        if (!otaParseDec32(p, &ms, &p) || *p != '\0' || (ms != 0U && (ms < 40U || ms > 5000U)))
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        xpStreamMs[port] = ms;
        xpStreamNext[port] = now;
        if (port == 0U) { xpLegacySilent = (ms > 0U); }
        (void)snprintf(out, sizeof(out), "@XP,OK,STREAM,%lu\r\n", (unsigned long)ms);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "XP LEGACY ", 10) == 0)
    {
        uint32_t en = 0U;
        const char *p = cmd + 10;
        if (!otaParseDec32(p, &en, &p) || *p != '\0' || en > 1U)
        {
            otaReply(port, "@XP,ERR,ARGS\r\n");
            return true;
        }
        xpLegacySilent = (en == 0U);
        (void)snprintf(out, sizeof(out), "@XP,OK,LEGACY,%lu\r\n", (unsigned long)en);
        otaReply(port, out);
        return true;
    }
    otaReply(port, "@XP,ERR,CMD\r\n");
    return true;
}

static bool btHandleCommand(uint8_t port, const char *cmd)
{
    if (strncmp(cmd, "BT", 2) != 0 || (cmd[2] != ' ' && cmd[2] != '\0'))
    {
        return false;
    }
    if (running || armed || otaActive)
    {
        otaReply(port, "@BT,ERR,BUSY\r\n");
        return true;
    }
    char out[160];
    if (strncmp(cmd, "BT BAUD ", 8) == 0)
    {
        uint32_t baud = 0U;
        const char *p = cmd + 8;
        if (!otaParseDec32(p, &baud, &p) || *p != '\0' || baud < 9600U || baud > 115200U)
        {
            otaReply(port, "@BT,ERR,ARGS\r\n");
            return true;
        }
        uint32_t t0 = HAL_GetTick();
        while (uartTxBusy(1U) && (HAL_GetTick() - t0 < 50U)) { IWDG->KR = 0xAAAAU; }
        USART2->CR1 &= ~USART_CR1_RXNEIE;
        husart2.Init.BaudRate = baud;
        if (HAL_UART_Init(&husart2) != HAL_OK)
        {
            USART2->CR1 |= USART_CR1_RXNEIE;
            otaReply(port, "@BT,ERR,INIT\r\n");
            return true;
        }
        (void)USART2->SR;
        (void)USART2->DR;
        rxUsed[1] = 0U;
        USART2->CR1 |= USART_CR1_RXNEIE;
        (void)snprintf(out, sizeof(out), "@BT,OK,BAUD,%lu\r\n", (unsigned long)baud);
        otaReply(port, out);
        return true;
    }
    if (strncmp(cmd, "BT AT ", 6) == 0)
    {
        const char *payload = cmd + 6;
        while (*payload == ' ') { ++payload; }
        unsigned plen = (unsigned)strlen(payload);
        if (plen == 0U || plen > 100U)
        {
            otaReply(port, "@BT,ERR,ARGS\r\n");
            return true;
        }
        uint32_t t0 = HAL_GetTick();
        while (uartTxBusy(1U) && (HAL_GetTick() - t0 < 50U)) { IWDG->KR = 0xAAAAU; }
        USART2->CR1 &= ~USART_CR1_RXNEIE;
        while (USART2->SR & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE))
        {
            (void)USART2->DR;
        }
        uint8_t txbuf[104];
        memcpy(txbuf, payload, plen);
        txbuf[plen] = '\r';
        txbuf[plen + 1U] = '\n';
        (void)HAL_UART_Transmit(&husart2, txbuf, (uint16_t)(plen + 2U), 50U);

        char resp[124];
        unsigned rlen = 0U;
        uint32_t start = HAL_GetTick();
        uint32_t lastRx = start;
        while ((HAL_GetTick() - start) < 350U)
        {
            IWDG->KR = 0xAAAAU;
            uint32_t sr = USART2->SR;
            if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE))
            {
                uint8_t ch = (uint8_t)(USART2->DR & 0xFFU);
                lastRx = HAL_GetTick();
                if (rlen < (sizeof(resp) - 1U))
                {
                    if (ch == '\r' || ch == '\n')
                    {
                        if (rlen > 0U && resp[rlen - 1U] != '|') { resp[rlen++] = '|'; }
                    }
                    else if (ch >= 32U && ch <= 126U)
                    {
                        resp[rlen++] = (char)ch;
                    }
                }
            }
            else if (rlen > 0U && (HAL_GetTick() - lastRx) >= 60U)
            {
                break;
            }
        }
        while (rlen > 0U && resp[rlen - 1U] == '|') { rlen--; }
        resp[rlen] = '\0';
        rxUsed[1] = 0U;
        USART2->CR1 |= USART_CR1_RXNEIE;

        (void)snprintf(out, sizeof(out), "@BT,RESP,%s\r\n", (rlen > 0U) ? resp : "<NONE>");
        otaReply(port, out);
        return true;
    }
    otaReply(port, "@BT,ERR,CMD\r\n");
    return true;
}
