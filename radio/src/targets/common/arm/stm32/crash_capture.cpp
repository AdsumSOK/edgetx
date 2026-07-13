/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include "crash_capture.h"

#include <stdio.h>
#include <string.h>

#include "stm32_hal.h"
#include "hal/abnormal_reboot.h"

#include "ff.h"
#include "fw_version.h"

#define CRASH_RAM_MAGIC  0xCAFED1A6
#define CRASH_BKP_MAGIC  0xC7A54ED1
#define USB_MARKER_BASE  0x55B00000

#if !defined(STM32F4)
// Diagnostic instrumentation only implemented for F4 (TX16S & co)
extern "C" void crashCheckpoint(uint32_t id) {}
extern "C" void crashUsbIsrTick(void) {}
extern "C" void crashCaptureFault(uint32_t, const uint32_t*) {}
extern "C" void crashDumpIfAny(void) {}
extern "C" void crashIsrPrioCheck(uint32_t) {}
#else

// Fault record kept in normal SRAM: not part of .bss/.data, so it
// survives watchdog and software resets (lost on power cycle).
struct CrashData {
  uint32_t magic;
  uint32_t fault_type;
  uint32_t ipsr;
  uint32_t r0, r1, r2, r3, r12, lr, pc, xpsr;
  uint32_t cfsr, hfsr, bfar, mmfar;
  uint32_t checkpoint;
  uint32_t checkpoint_seq;
  uint32_t usb_isr_count;
  // main (interrupt) stack diagnostics
  uint32_t msp;
  uint32_t stack_low;   // lowest painted address found overwritten
  uint32_t cpacr;
  uint32_t fpccr;
  uint32_t control;
};

#define STACK_PAINT_PATTERN 0xA5A5A5A5

// Provided by the linker script (stm32f429_sdram only); weak so that
// other F4 targets still link - painting is skipped there.
extern "C" uint32_t _stack_paint_start[] __attribute__((weak));
extern "C" uint32_t _estack[];

static void _stack_paint(void)
{
  uint32_t* from = _stack_paint_start;
  if (!from) return;
  // leave the top 2 words alone: _reboot_cmd lives at _estack - 4
  uint32_t* to = _estack - 2;

  uint32_t primask = __get_PRIMASK();
  __disable_irq();
  // with interrupts masked the main stack is idle (we run on a task stack)
  for (uint32_t* p = from; p < to; ++p) *p = STACK_PAINT_PATTERN;
  __set_PRIMASK(primask);
}

static uint32_t _stack_lowest_used(void)
{
  uint32_t* p = _stack_paint_start;
  if (!p) return 0;
  uint32_t* to = _estack - 2;
  while (p < to && *p == STACK_PAINT_PATTERN) ++p;
  return (uint32_t)p;
}

__attribute__((section(".ram"), used))
static CrashData _crash_data;

static uint32_t _usb_isr_count = 0;
static uint32_t _ckpt_seq = 0;

// Mirror of the essentials in RTC backup registers: powered by the
// coin cell, survives even a full power cycle (e.g. after the
// bootloader dropped into DFU and the user unplugged everything).
// BKP10R: fault magic          BKP15R: HFSR
// BKP11R: fault_type|ipsr<<16  BKP16R: BFAR
// BKP12R: PC                   BKP17R: live checkpoint
// BKP13R: LR                   BKP18R: live USB marker + ISR count
// BKP14R: CFSR                 BKP19R: xPSR

extern "C" void crashCheckpoint(uint32_t id)
{
  _crash_data.checkpoint = id;
  _crash_data.checkpoint_seq = ++_ckpt_seq;
  RTC->BKP17R = id;
  if (id == CKPT_USB_START_ENTER) {
    _usb_isr_count = 0;
    RTC->BKP18R = USB_MARKER_BASE;
  } else if (id == CKPT_USB_STOP) {
    RTC->BKP18R = 0;
  }
}

extern "C" void crashIsrPrioCheck(uint32_t site)
{
  uint32_t ipsr = __get_IPSR() & 0x1FF;
  if (ipsr < 16) return;  // thread mode or system exception
  uint32_t irqn = ipsr - 16;
  uint32_t prio = NVIC_GetPriority((IRQn_Type)irqn);
  if (prio >= 5) return;  // legal caller

  // BKP8R/BKP9R: [31:8] hit count, [7:0] last offending IRQ number
  volatile uint32_t* reg = (site == 0) ? &RTC->BKP8R : &RTC->BKP9R;
  uint32_t cnt = ((*reg >> 8) + 1) & 0xFFFFFF;
  *reg = (cnt << 8) | (irqn & 0xFF);
}

extern "C" void crashUsbIsrTick(void)
{
  ++_usb_isr_count;
  // keep the live marker + a truncated count in the backup domain
  if ((RTC->BKP18R & 0xFFFF0000) == USB_MARKER_BASE)
    RTC->BKP18R = USB_MARKER_BASE | (_usb_isr_count & 0xFFFF);
}

extern "C" void pwrOff();

// Release the power latch and reset: with USB plugged the radio comes
// back up in ROM DFU (BOOT0 path), where the bench can flash it.
static void _bench_power_drop(void)
{
  pwrOff();
  for (volatile uint32_t i = 0; i < 2000000; ++i);  // let the latch drop
  NVIC_SystemReset();
  while (1);
}

extern "C" void benchSessionDone(void)
{
  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;
  RTC->BKP5R = *(volatile uint32_t*)BENCH_NONCE_ADDR;  // consume nonce
  RTC->BKP4R = 1;                                      // gate closed
}

extern "C" int benchShouldPowerOn(void)
{
  uint32_t nonce = *(volatile uint32_t*)BENCH_NONCE_ADDR;

  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;

  // fresh nonce from the bench: new session
  if (nonce != 0xFFFFFFFF && nonce != RTC->BKP5R) {
    RTC->BKP4R = 0;  // gate open for this session
    return 1;
  }
  // mid-session crash recovery: resume unless the gate was closed
  if (RTC->BKP4R == 0 && WAS_RESET_BY_WATCHDOG_OR_SOFTWARE())
    return 1;
  return 0;
}

// Called from the 1ms timer ISR: hard power-off after the test window,
// even if the main loop never came up (blocking popup, init hang...).
extern "C" void crashAutotestTick1ms(void)
{
#if defined(DIAG_AUTOTEST)
  // 2 min after the clean boardOff() path: only fires if the main
  // loop is stuck (blocking popup, init hang...)
  static uint32_t ms;
  if (++ms > DIAG_AUTOTEST_OFF_MS + 2 * 60 * 1000) {
    benchSessionDone();
    _bench_power_drop();
  }
#endif
}

extern "C" void crashCaptureFault(uint32_t fault_type,
                                  const uint32_t* stacked_frame)
{
  CrashData* cd = &_crash_data;

  cd->fault_type = fault_type;
  cd->ipsr = __get_IPSR();

  if (stacked_frame) {
    cd->r0   = stacked_frame[0];
    cd->r1   = stacked_frame[1];
    cd->r2   = stacked_frame[2];
    cd->r3   = stacked_frame[3];
    cd->r12  = stacked_frame[4];
    cd->lr   = stacked_frame[5];
    cd->pc   = stacked_frame[6];
    cd->xpsr = stacked_frame[7];
  } else {
    cd->r0 = cd->r1 = cd->r2 = cd->r3 = 0;
    cd->r12 = cd->lr = cd->pc = cd->xpsr = 0;
  }

  cd->cfsr  = SCB->CFSR;
  cd->hfsr  = SCB->HFSR;
  cd->bfar  = SCB->BFAR;
  cd->mmfar = SCB->MMFAR;
  cd->usb_isr_count = _usb_isr_count;
  cd->msp = __get_MSP();
  cd->stack_low = _stack_lowest_used();
  cd->cpacr = SCB->CPACR;
  cd->fpccr = FPU->FPCCR;
  cd->control = __get_CONTROL();
  cd->magic = CRASH_RAM_MAGIC;

  // Make sure backup domain writes are allowed (cheap, idempotent)
  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;

  RTC->BKP10R = CRASH_BKP_MAGIC;
  RTC->BKP11R = (fault_type & 0xFFFF) | (cd->ipsr << 16);
  RTC->BKP12R = cd->pc;
  RTC->BKP13R = cd->lr;
  RTC->BKP14R = cd->cfsr;
  RTC->BKP15R = cd->hfsr;
  RTC->BKP16R = cd->stack_low;  // more useful than BFAR for this hunt
  RTC->BKP19R = cd->xpsr;

  // Boot-crash-loop breaker: BKP7R counts consecutive faults (cleared
  // by a successful boot dump). After 3, end the bench session: the
  // radio drops to DFU where the test bench can reflash it.
  uint32_t crash_streak = RTC->BKP7R + 1;
  RTC->BKP7R = crash_streak;
  if (crash_streak >= 3) {
    benchSessionDone();
    _bench_power_drop();
  }
}

static void _append_line(FIL* f, const char* line)
{
  UINT written = 0;
  f_write(f, line, strlen(line), &written);
}

extern "C" void crashDumpIfAny(void)
{
  bool ram_valid = (_crash_data.magic == CRASH_RAM_MAGIC);
  bool bkp_valid = (RTC->BKP10R == CRASH_BKP_MAGIC);
  uint32_t usb_marker = RTC->BKP18R;
  bool usb_session_open = ((usb_marker & 0xFFFF0000) == USB_MARKER_BASE);
  // a leftover checkpoint alone means the previous session died (or was
  // powered off) somewhere on the USB path without a CPU fault: dump it too
  bool ckpt_pending = (RTC->BKP17R != 0);

  if (!ram_valid && !bkp_valid && !usb_session_open && !ckpt_pending) {
    _stack_paint();
    return;
  }

  FIL f;
  if (f_open(&f, "/crash.log", FA_OPEN_ALWAYS | FA_WRITE | FA_OPEN_APPEND) !=
      FR_OK) {
    _stack_paint();
    return;  // keep the record, retry next boot
  }

  char buf[120];

  _append_line(&f, "==== crash record ====\n");
  snprintf(buf, sizeof(buf), "fw: %s\n", vers_stamp);
  _append_line(&f, buf);
  snprintf(buf, sizeof(buf), "reset cause: %lu (1=WDG 2=SW)\n",
           (unsigned long)abnormalRebootGetCause());
  _append_line(&f, buf);
  snprintf(buf, sizeof(buf), "flash_acr: %08lX\n",
           (unsigned long)FLASH->ACR);
  _append_line(&f, buf);

  if (ram_valid) {
    const CrashData* cd = &_crash_data;
    snprintf(buf, sizeof(buf), "[ram] fault=%lu ipsr=%lu\n",
             (unsigned long)cd->fault_type, (unsigned long)cd->ipsr);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf), "[ram] pc=%08lX lr=%08lX xpsr=%08lX\n",
             (unsigned long)cd->pc, (unsigned long)cd->lr,
             (unsigned long)cd->xpsr);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf),
             "[ram] cfsr=%08lX hfsr=%08lX bfar=%08lX mmfar=%08lX\n",
             (unsigned long)cd->cfsr, (unsigned long)cd->hfsr,
             (unsigned long)cd->bfar, (unsigned long)cd->mmfar);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf),
             "[ram] r0=%08lX r1=%08lX r2=%08lX r3=%08lX r12=%08lX\n",
             (unsigned long)cd->r0, (unsigned long)cd->r1,
             (unsigned long)cd->r2, (unsigned long)cd->r3,
             (unsigned long)cd->r12);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf), "[ram] ckpt=%lu seq=%lu usb_isr=%lu\n",
             (unsigned long)cd->checkpoint,
             (unsigned long)cd->checkpoint_seq,
             (unsigned long)cd->usb_isr_count);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf),
             "[ram] msp=%08lX stack_low=%08lX (paint %08lX..%08lX)\n",
             (unsigned long)cd->msp, (unsigned long)cd->stack_low,
             (unsigned long)(uintptr_t)_stack_paint_start,
             (unsigned long)(uintptr_t)(_estack - 2));
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf),
             "[ram] cpacr=%08lX fpccr=%08lX control=%08lX\n",
             (unsigned long)cd->cpacr, (unsigned long)cd->fpccr,
             (unsigned long)cd->control);
    _append_line(&f, buf);
  }

  if (bkp_valid) {
    snprintf(buf, sizeof(buf), "[bkp] fault=%lu ipsr=%lu\n",
             (unsigned long)(RTC->BKP11R & 0xFFFF),
             (unsigned long)(RTC->BKP11R >> 16));
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf), "[bkp] pc=%08lX lr=%08lX xpsr=%08lX\n",
             (unsigned long)RTC->BKP12R, (unsigned long)RTC->BKP13R,
             (unsigned long)RTC->BKP19R);
    _append_line(&f, buf);
    snprintf(buf, sizeof(buf),
             "[bkp] cfsr=%08lX hfsr=%08lX stack_low=%08lX\n",
             (unsigned long)RTC->BKP14R, (unsigned long)RTC->BKP15R,
             (unsigned long)RTC->BKP16R);
    _append_line(&f, buf);
  }

  snprintf(buf, sizeof(buf), "last checkpoint: %lu\n",
           (unsigned long)RTC->BKP17R);
  _append_line(&f, buf);

  if (RTC->BKP8R != 0 || RTC->BKP9R != 0) {
    snprintf(buf, sizeof(buf),
             "ILLEGAL FromISR: telemetry cnt=%lu irq=%lu / "
             "mixer cnt=%lu irq=%lu\n",
             (unsigned long)(RTC->BKP8R >> 8),
             (unsigned long)(RTC->BKP8R & 0xFF),
             (unsigned long)(RTC->BKP9R >> 8),
             (unsigned long)(RTC->BKP9R & 0xFF));
    _append_line(&f, buf);
  }

  if (usb_session_open) {
    snprintf(buf, sizeof(buf),
             "usb session was open (not cleanly stopped), isr_count=%lu\n",
             (unsigned long)(usb_marker & 0xFFFF));
    _append_line(&f, buf);
  }

  _append_line(&f, "======================\n");
  f_close(&f);

  // clear records
  _crash_data.magic = 0;
  PWR->CR |= PWR_CR_DBP;
  RTC->BKP7R = 0;  // boot reached the dump: reset the crash streak
  RTC->BKP8R = 0;
  RTC->BKP9R = 0;
  RTC->BKP10R = 0;
  RTC->BKP17R = 0;
  RTC->BKP18R = 0;

  // arm the stack watermark for this session
  _stack_paint();
}

#endif // STM32F4
