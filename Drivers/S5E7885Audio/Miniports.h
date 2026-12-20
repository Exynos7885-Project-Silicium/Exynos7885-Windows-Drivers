#pragma once

#include <portcls.h>
#include <stdunk.h>
#include <ksmedia.h>
#include "AudioHw.h"

#define S5E7885_POOL_TAG 'duA7'

NTSTATUS CreateWaveRTMiniport(
    _Out_ PUNKNOWN *Unknown,
    _In_ AUDIO_HW_CTX *HwCtx);

NTSTATUS CreateTopologyMiniport(
    _Out_ PUNKNOWN *Unknown,
    _In_ AUDIO_HW_CTX *HwCtx);
