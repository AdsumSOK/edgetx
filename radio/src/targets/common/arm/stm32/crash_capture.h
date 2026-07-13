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

#pragma once

#include <stdint.h>

// Autonomous USB test-bench mode: power on without the power button,
// auto-select USB mass storage, auto power-off after the test window
// (drops back to DFU when USB is plugged, so the bench can reflash).
#define DIAG_AUTOTEST 1
#define DIAG_AUTOTEST_OFF_MS (25 * 60 * 1000)

// The bench writes a fresh 4-byte nonce here (via DFU) after each
// firmware download; the app only latches power for a nonce it has
// not consumed yet, so ending a session reliably drops back to DFU.
#define BENCH_NONCE_ADDR 0x081E0000

#ifdef __cplusplus
extern "C" {
#endif
// 1 = latch power and run a bench session, 0 = release power -> DFU
int benchShouldPowerOn(void);
// consume the current nonce: next boot will not power on
void benchSessionDone(void);
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Checkpoint ids: coarse trail of the USB code path, used to locate
// lock-ups that end in a watchdog reset without any CPU fault.
enum CrashCheckpoint {
  CKPT_NONE             = 0,
  CKPT_USB_START_ENTER  = 1,
  CKPT_USB_START_DONE   = 2,
  CKPT_USB_STOP         = 3,
  CKPT_HID_UPDATE_ENTER = 4,
  CKPT_HID_UPDATE_DONE  = 5,
  CKPT_MSC_READ_ENTER   = 6,
  CKPT_MSC_READ_DONE    = 7,
  CKPT_MSC_WRITE_ENTER  = 8,
  CKPT_MSC_WRITE_DONE   = 9,
  CKPT_USB_MENU_OPEN    = 10,
  CKPT_ETX_CLOSE_ENTER  = 11,
  CKPT_ETX_CLOSE_DONE   = 12,
  CKPT_VCP_INIT         = 13,
  // inside edgeTxClose()
  CKPT_CLOSE_LOGS       = 20,
  CKPT_CLOSE_FLUSH      = 21,
  CKPT_CLOSE_STORAGE    = 22,
  CKPT_CLOSE_AUDIO_WAIT = 23,
  CKPT_CLOSE_WINDOW     = 24,
  CKPT_CLOSE_LUA        = 25,
  CKPT_CLOSE_SDDONE     = 26,
};

void crashCheckpoint(uint32_t id);
void crashUsbIsrTick(void);

// Records (in backup registers) any call made from an ISR whose NVIC
// priority is numerically below configMAX_SYSCALL_INTERRUPT_PRIORITY (5),
// i.e. a context where FreeRTOS *FromISR APIs are illegal.
// site: 0 = async_call_isr (telemetry), 1 = mixer scheduler trigger.
void crashIsrPrioCheck(uint32_t site);

// fault_type: exception vector number (3 = HardFault, ...)
// stacked_frame: r0,r1,r2,r3,r12,lr,pc,xpsr as pushed by the core (or NULL)
void crashCaptureFault(uint32_t fault_type, const uint32_t* stacked_frame);

// Called once at startup when the SD card is mounted:
// appends any pending crash record to /crash.log and clears it.
void crashDumpIfAny(void);

#ifdef __cplusplus
}
#endif
