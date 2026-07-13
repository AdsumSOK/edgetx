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
};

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

extern "C" void crashUsbIsrTick(void)
{
  ++_usb_isr_count;
  // keep the live marker + a truncated count in the backup domain
  if ((RTC->BKP18R & 0xFFFF0000) == USB_MARKER_BASE)
    RTC->BKP18R = USB_MARKER_BASE | (_usb_isr_count & 0xFFFF);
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
  RTC->BKP16R = cd->bfar;
  RTC->BKP19R = cd->xpsr;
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

  if (!ram_valid && !bkp_valid && !usb_session_open && !ckpt_pending) return;

  FIL f;
  if (f_open(&f, "/crash.log", FA_OPEN_ALWAYS | FA_WRITE | FA_OPEN_APPEND) !=
      FR_OK)
    return;  // keep the record, retry next boot

  char buf[120];

  _append_line(&f, "==== crash record ====\n");
  snprintf(buf, sizeof(buf), "fw: %s\n", vers_stamp);
  _append_line(&f, buf);
  snprintf(buf, sizeof(buf), "reset cause: %lu (1=WDG 2=SW)\n",
           (unsigned long)abnormalRebootGetCause());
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
    snprintf(buf, sizeof(buf), "[bkp] cfsr=%08lX hfsr=%08lX bfar=%08lX\n",
             (unsigned long)RTC->BKP14R, (unsigned long)RTC->BKP15R,
             (unsigned long)RTC->BKP16R);
    _append_line(&f, buf);
  }

  snprintf(buf, sizeof(buf), "last checkpoint: %lu\n",
           (unsigned long)RTC->BKP17R);
  _append_line(&f, buf);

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
  RTC->BKP10R = 0;
  RTC->BKP17R = 0;
  RTC->BKP18R = 0;
}

#endif // STM32F4
