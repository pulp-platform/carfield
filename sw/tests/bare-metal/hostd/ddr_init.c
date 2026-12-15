// Copyright 2026 ETH Zurich and University of Bologna.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// Zero the whole DRAM with the system DMA to initialize its ECC bits.
//
// With an ECC DIMM, reading a location that was never written returns an AXI
// error. Writes must cover full 64-byte DRAM bursts, as smaller ones make the
// memory controller read first. The DMA copies a zeroed 4 KiB buffer over and
// over (2D transfer with a source stride of 0).
//
// Link in L2 (ddr_init.car.l2.elf): this program must not live in DRAM.
//
// Returns 0 on success, or 1 if the readback does not match.

#include "regs/axi_llc.h"
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/dma.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "car_util.h"
#include "printf.h"

#define DRAM_BASE 0x80000000UL
#define DRAM_SIZE 0x80000000UL // 2 GiB, as mapped in the block design

#define PAGE_SIZE 0x1000UL    // 4 KiB
#define BLOCK_SIZE 0x4000000UL // 64 MiB per DMA transfer, one progress dot each
#define CHECK_STEP 0x100000UL // Read back one word every 1 MiB

static uint64_t zeros[PAGE_SIZE / sizeof(uint64_t)] __attribute__((aligned(PAGE_SIZE)));

static void print(const char *str) {
    uint64_t len = 0;
    while (str[len]) len++;
    uart_write_str(&__uart_base_addr__, (void *)str, len);
    uart_write_flush(&__uart_base_addr__);
}

int main(void) {
    car_init_start();

    uint32_t rtc_freq = *reg32(&__regs_rtc_freq_base_addr__, 0);
    uint64_t reset_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, reset_freq, 115200);

    // Use the whole LLC as SPM so that DRAM accesses bypass it: a cached write
    // would first refill the line, reading uninitialized DRAM. The boot ROM
    // already does this, but do not rely on it.
    *reg32(&__llc_base_addr__, AXI_LLC_CFG_SPM_LOW_REG_OFFSET) = 0xffffffff;
    *reg32(&__llc_base_addr__, AXI_LLC_CFG_SPM_HIGH_REG_OFFSET) = 0xffffffff;
    *reg32(&__llc_base_addr__, AXI_LLC_COMMIT_CFG_REG_OFFSET) = 1;
    fence();

    for (uint64_t i = 0; i < PAGE_SIZE / sizeof(uint64_t); i++) zeros[i] = 0;
    fence();

    printf("Zeroing DRAM\n\r");
    for (uint64_t offset = 0; offset < DRAM_SIZE; offset += BLOCK_SIZE) {
        sys_dma_2d_blk_memcpy(DRAM_BASE + offset, (uint64_t)(uintptr_t)zeros, PAGE_SIZE,
                              PAGE_SIZE, 0, BLOCK_SIZE / PAGE_SIZE, DMA_CONF_DECOUPLE_NONE);
        print(".");
    }
    fence();

    print("\r\nChecking ");
    for (uint64_t offset = 0; offset < DRAM_SIZE; offset += CHECK_STEP) {
        // First and last word of each step; the last one covers the end of DRAM
        volatile uint64_t *first = (volatile uint64_t *)(DRAM_BASE + offset);
        volatile uint64_t *last =
            (volatile uint64_t *)(DRAM_BASE + offset + CHECK_STEP - sizeof(uint64_t));
        if (*first != 0 || *last != 0) {
            print("FAILED\r\n");
            return 1;
        }
    }

    print("OK\r\n");
    return 0;
}
