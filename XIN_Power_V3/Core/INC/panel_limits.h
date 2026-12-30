#ifndef PANEL_LIMITS_H
#define PANEL_LIMITS_H
/* Nominal CC DAC transfer helper retained for calibratedCC().
 * 3.0001 V reference, VI = 200 mV + 250 mV/A. */
static inline unsigned panel_cc(unsigned ma){
 return (unsigned)(((200000LL+250LL*ma)*4096+1500050)/3000100);
}
#endif

