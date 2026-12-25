#pragma once
#include <ntddk.h>

#define CALLIOPE_SRAM_SIZE 28544u
#define CALLIOPE_DRAM_SIZE 2018400u
extern const ULONG g_CalliopeSram[7136];
extern const ULONG g_CalliopeDram[504600];
