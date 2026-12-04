/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's interface
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2014-2022 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <cstddef>
#include <cstdint>

// What the GuC firmware and the driver say to each other: its firmware header, the parameters it
// reads as it starts, the Additional Data Structures (ADS) it reads at start, and the messages of
// the Host-GuC protocol, carried by registers or by the command transport buffers. Names and
// layouts follow Linux's xe abi/ headers and xe_guc_fwif.h (MIT).
namespace desktop::intel_gpu::guc {
// The firmware's CSS header: 128 bytes, then the code, then the RSA signature.
struct CssHeader {
  uint32_t moduleType;
  uint32_t headerSizeDwords;
  uint32_t headerVersion;
  uint32_t reserved0;
  uint32_t moduleVendor;
  uint32_t date;
  uint32_t sizeDwords;
  uint32_t keySizeDwords;
  uint32_t modulusSizeDwords;
  uint32_t exponentSizeDwords;
  uint32_t time;
  uint32_t reserved1[5];
  uint32_t softwareVersion;
  uint32_t submissionVersion;
  uint32_t reserved2[11];
  uint32_t headerInfo;
  uint32_t privateDataSize;
  uint32_t ukernelInfo;
};
static_assert(sizeof(CssHeader) == 128);
constexpr unsigned versionMajor(uint32_t version) { return (version >> 16) & 0xff; }
constexpr unsigned versionMinor(uint32_t version) { return (version >> 8) & 0xff; }
constexpr unsigned versionPatch(uint32_t version) { return version & 0xff; }

// The parameters in SOFT_SCRATCH(1) onward as the GuC starts.
inline constexpr unsigned kParameterCount = 14;
inline constexpr unsigned kParameterLog = 0;
inline constexpr unsigned kParameterWorkarounds = 1;
inline constexpr unsigned kParameterFeatures = 2;
inline constexpr unsigned kParameterDebug = 3;
inline constexpr unsigned kParameterAds = 4;
inline constexpr unsigned kParameterDevice = 5;

inline constexpr uint32_t kLogValid = 1u << 0;
inline constexpr uint32_t kLogNotifyOnHalfFull = 1u << 1;
inline constexpr uint32_t kLogCaptureInMegabytes = 1u << 2;
inline constexpr uint32_t kLogLogInMegabytes = 1u << 3;
constexpr uint32_t logCrashDump(uint32_t units) { return (units & 0x3) << 4; }
constexpr uint32_t logEventData(uint32_t units) { return (units & 0xf) << 6; }
constexpr uint32_t logStateCapture(uint32_t units) { return (units & 0x3) << 10; }

inline constexpr uint32_t kWorkaroundDualQueue = 1u << 11;
inline constexpr uint32_t kWorkaroundContextIsolation = 1u << 15;
inline constexpr uint32_t kWorkaroundHoldCcsSwitchout = 1u << 17;
inline constexpr uint32_t kWorkaroundPollCs = 1u << 18;
inline constexpr uint32_t kWorkaroundRcsRegistersInCcsList = 1u << 21;
inline constexpr uint32_t kWorkaroundTscCheckOnRc6 = 1u << 22;
inline constexpr uint32_t kWorkaroundSaveRestoreMcfgAtMc6 = 1u << 25;
inline constexpr uint32_t kFeatureSlpc = 1u << 2;
inline constexpr uint32_t kFeatureLiteRestore = 1u << 4;
// GUC_CTL_DEBUG: the verbose log's level (0 to 3), or with GUC_LOG_DISABLED only the GuC's
// default entries.
constexpr uint32_t debugLogVerbosity(uint32_t level) { return level & 0x3; }
inline constexpr uint32_t kDebugLogDisabled = 1u << 6;
constexpr uint32_t adsParameter(uint32_t ggtt) { return ((ggtt >> 12) & 0x1fffff) << 1; }

// The GuC's log: its event data, crash dump and state capture buffers after a page of state.
inline constexpr size_t kLogEventData = 64 * 1024;
inline constexpr size_t kLogCrashDump = 16 * 1024;
inline constexpr size_t kLogStateCapture = 1024 * 1024;
inline constexpr size_t kLogSize = 4096 + kLogEventData + kLogCrashDump + kLogStateCapture;
inline constexpr size_t kLogEventDataOffset = 4096;
inline constexpr size_t kLogCrashDumpOffset = kLogEventDataOffset + kLogEventData;
inline constexpr size_t kLogStateCaptureOffset = kLogCrashDumpOffset + kLogCrashDump;

// The log's first page: a guc_log_buffer_state for each buffer, in the order the buffers follow it.
// The GuC moves the write pointer as it writes, and, as a buffer fills or a capture is ready,
// copies it to the sampled one and sets the flush flag; the driver moves the read pointer after
// reading and clears the flag. The full count goes up each time the buffer overflowed.
inline constexpr unsigned kLogTypeEventData = 0;
inline constexpr unsigned kLogTypeCrashDump = 1;
inline constexpr unsigned kLogTypeStateCapture = 2;
struct LogBufferState {
  uint32_t marker[2];
  uint32_t readPointer;
  uint32_t writePointer;
  uint32_t size;
  uint32_t sampledWritePointer;
  uint32_t wrapOffset;
  uint32_t flags;
  uint32_t version;
};
static_assert(sizeof(LogBufferState) == 36);
inline constexpr uint32_t kLogFlushToFile = 1u << 0;
constexpr uint32_t logFullCount(uint32_t flags) { return (flags >> 1) & 0xf; }

// LOG_BUFFER_FILE_FLUSH_COMPLETE: a buffer read, given by its type. The GuC's notices about its
// log: a capture is ready (its status in the first dword), the event buffer is half full, it
// posted a crash dump, and it took an exception.
inline constexpr uint32_t kActionLogBufferFlushComplete = 0x30;
inline constexpr uint32_t kNoticeStateCapture = 0x8002;
inline constexpr uint32_t kNoticeFlushLogToFile = 0x8003;
inline constexpr uint32_t kNoticeCrashDumpPosted = 0x8004;
inline constexpr uint32_t kNoticeException = 0x8005;

// GUC_STATUS's microkernel and boot ROM states, as xe_guc's load reads them.
inline constexpr unsigned kLoadReady = 0xf0;
inline constexpr unsigned kLoadException = 0x70;
inline constexpr unsigned kLoadHwconfigStart = 0x05;
inline constexpr unsigned kBootromJumpPassed = 0x76;

// Host-GuC (HXG) messages: the first dword's origin, type and the rest.
inline constexpr uint32_t kOriginHost = 0;
inline constexpr uint32_t kOriginGuc = 1;
inline constexpr uint32_t kTypeRequest = 0;
inline constexpr uint32_t kTypeEvent = 1;
inline constexpr uint32_t kTypeFastRequest = 2;
inline constexpr uint32_t kTypeBusy = 3;
inline constexpr uint32_t kTypeRetry = 5;
inline constexpr uint32_t kTypeFailure = 6;
inline constexpr uint32_t kTypeSuccess = 7;
constexpr uint32_t hxgOrigin(uint32_t header) { return header >> 31; }
constexpr uint32_t hxgType(uint32_t header) { return (header >> 28) & 0x7; }
constexpr uint32_t hxgData0(uint32_t header) { return header & 0x0fffffff; }
constexpr uint32_t hxgAction(uint32_t header) { return header & 0xffff; }
constexpr uint32_t failureHint(uint32_t header) { return (header >> 16) & 0xfff; }
constexpr uint32_t failureError(uint32_t header) { return header & 0xffff; }
constexpr uint32_t request(uint32_t action, uint32_t data0 = 0) {
  return (kOriginHost << 31) | (kTypeRequest << 28) | ((data0 & 0xfff) << 16) | (action & 0xffff);
}

// Actions.
inline constexpr uint32_t kActionSelfConfig = 0x0508;
inline constexpr uint32_t kActionUpdateSchedulingPolicies = 0x0509;
inline constexpr uint32_t kActionSlpcRequest = 0x3003;
inline constexpr uint32_t kActionSetupGucRc = 0x3004;
inline constexpr uint32_t kActionAuthenticateHuc = 0x4000;
inline constexpr uint32_t kActionGetHwconfig = 0x4100;
inline constexpr uint32_t kActionControlCtb = 0x4509;
inline constexpr uint32_t kActionOptInFeatures = 0x550e;
inline constexpr uint32_t kCtbEnable = 1;
inline constexpr uint32_t kGucRcFirmwareControl = 1;

// KLVs, each a dword of key and length in dwords, then the value.
inline constexpr uint16_t kKlvOptInExtendedCatErrors = 0x4001;
inline constexpr uint16_t kKlvOptInDynamicInhibitContextSwitch = 0x4003;
inline constexpr uint16_t kKlvRenderComputeYield = 0x1001;
inline constexpr uint32_t kRenderComputeYieldMilliseconds = 80;
inline constexpr uint32_t kRenderComputeYieldPercent = 20;

// SLPC: its events, parameters and states, and its shared data's layout (two pages: a header with
// the global state, platform information, then the task state with the frequency limits).
constexpr uint32_t slpcEvent(uint32_t id, uint32_t arguments) { return (id << 8) | arguments; }
inline constexpr uint32_t kSlpcEventReset = 0;
inline constexpr uint32_t kSlpcEventQueryTaskState = 5;
inline constexpr uint32_t kSlpcEventParameterSet = 6;
inline constexpr uint32_t kSlpcParameterTaskEnableDcc = 4;
inline constexpr uint32_t kSlpcParameterTaskDisableDcc = 5;
inline constexpr uint32_t kSlpcParameterMinUnsliceMhz = 6;
inline constexpr uint32_t kSlpcParameterMaxUnsliceMhz = 7;
inline constexpr uint32_t kSlpcParameterStrategies = 26;
inline constexpr uint32_t kSlpcParameterPowerProfile = 27;
inline constexpr uint32_t kSlpcParameterIbcVersion = 29;
inline constexpr uint32_t kSlpcStrategyCompute = 1u << 0;
inline constexpr uint32_t kSlpcPowerProfileBase = 0;
inline constexpr uint32_t kSlpcStateRunning = 3;
inline constexpr size_t kSlpcSharedDataSize = 8192;
inline constexpr size_t kSlpcHeaderSize = 0;
inline constexpr size_t kSlpcGlobalState = 4;
inline constexpr size_t kSlpcTaskStatus = 128;
inline constexpr size_t kSlpcTaskFrequencies = 132;
constexpr uint32_t slpcMaxUnslice(uint32_t frequencies) { return frequencies & 0xff; }
constexpr uint32_t slpcMinUnslice(uint32_t frequencies) { return (frequencies >> 8) & 0xff; }

// Self-configuration keys, each sent as a key-length-value.
inline constexpr uint16_t kKeyH2gCtbAddress = 0x0902;
inline constexpr uint16_t kKeyH2gCtbDescriptor = 0x0903;
inline constexpr uint16_t kKeyH2gCtbSize = 0x0904;
inline constexpr uint16_t kKeyG2hCtbAddress = 0x0905;
inline constexpr uint16_t kKeyG2hCtbDescriptor = 0x0906;
inline constexpr uint16_t kKeyG2hCtbSize = 0x0907;
constexpr uint32_t klv(uint16_t key, uint16_t length) { return (uint32_t{key} << 16) | length; }

// The command transport buffers: a descriptor each, then the ring of messages each begins with a
// header naming its fence, format and length in dwords.
struct CtbDescriptor {
  uint32_t head;
  uint32_t tail;
  uint32_t status;
  uint32_t reserved[13];
};
static_assert(sizeof(CtbDescriptor) == 64);
inline constexpr uint32_t kCtbStatusOverflow = 1u << 0;
inline constexpr uint32_t kCtbStatusUnderflow = 1u << 1;
inline constexpr uint32_t kCtbStatusMismatch = 1u << 2;
inline constexpr uint32_t kCtbStatusDisabled = 1u << 3;
constexpr uint32_t ctbHeader(uint16_t fence, uint32_t dwords) {
  return (uint32_t{fence} << 16) | (dwords & 0xff);
}
constexpr uint32_t ctbFence(uint32_t header) { return header >> 16; }
constexpr uint32_t ctbFormat(uint32_t header) { return (header >> 12) & 0xf; }
constexpr uint32_t ctbDwords(uint32_t header) { return header & 0xff; }

// The ADS, packed as the GuC reads it.
inline constexpr unsigned kEngineClasses = 16; // GUC_MAX_ENGINE_CLASSES
inline constexpr unsigned kInstancesPerClass = 32;
inline constexpr unsigned kCaptureListIndexes = 2;
inline constexpr unsigned kClassRender = 0;
inline constexpr unsigned kClassVideo = 1;
inline constexpr unsigned kClassVideoEnhance = 2;
inline constexpr unsigned kClassBlitter = 3;
inline constexpr unsigned kClassCompute = 4;
inline constexpr unsigned kClassGscOther = 5;
inline constexpr unsigned kLastClass = 6; // GUC_PAGING_CLASS

#pragma pack(push, 1)
struct MmioRegisterSet {
  uint32_t address;
  uint16_t count;
  uint16_t reserved;
};

struct AdsHeader {
  MmioRegisterSet registerStateList[kEngineClasses][kInstancesPerClass];
  uint32_t reserved0;
  uint32_t schedulerPolicies;
  uint32_t gtSystemInfo;
  uint32_t reserved1;
  uint32_t controlData;
  uint32_t goldenContextLrca[kEngineClasses];
  uint32_t engineStateSize[kEngineClasses];
  uint32_t privateData;
  uint32_t umInitData;
  uint32_t captureInstance[kCaptureListIndexes][kEngineClasses];
  uint32_t captureClass[kCaptureListIndexes][kEngineClasses];
  uint32_t captureGlobal[kCaptureListIndexes];
  uint32_t workaroundKlvLow;
  uint32_t workaroundKlvHigh;
  uint32_t workaroundKlvSize;
  uint32_t reserved[11];
};

inline constexpr uint32_t kPolicyMaxWorkItems = 15;
inline constexpr uint32_t kPolicyDpcPromoteMicroseconds = 500000;
struct Policies {
  uint32_t submissionQueueDepth[kEngineClasses];
  uint32_t dpcPromoteTime;
  uint32_t isValid;
  uint32_t maxWorkItems;
  uint32_t globalFlags;
  uint32_t reserved[4];
};

inline constexpr unsigned kSysinfoDoorbellsPerSqidi = 2;
struct GtSystemInfo {
  uint8_t mappingTable[kEngineClasses][kInstancesPerClass];
  uint32_t engineEnabledMasks[kEngineClasses];
  uint32_t genericGtSysinfo[16];
};

struct EngineUsage {
  uint32_t records[kEngineClasses][kInstancesPerClass][8];
};

struct UmInitParams {
  uint64_t pageResponseTimeout;
  uint32_t reserved[6];
  struct {
    uint64_t baseDpa;
    uint32_t baseGgtt;
    uint32_t size;
    uint32_t reserved[4];
  } queues[3];
};

// The ADS blob's fixed part, as __guc_ads_blob lays it out, with the register lists after it.
struct AdsBlob {
  AdsHeader ads;
  Policies policies;
  GtSystemInfo systemInfo;
  EngineUsage engineUsage;
  UmInitParams umInitParams;
};
#pragma pack(pop)
static_assert(sizeof(AdsHeader) == 4572);
static_assert(sizeof(Policies) == 96);
static_assert(sizeof(GtSystemInfo) == 640);
static_assert(sizeof(UmInitParams) == 128);
static_assert(sizeof(AdsBlob) == 21820);

// One register the GuC saves and restores around an engine reset, in the ADS's lists.
struct MmioRegister {
  uint32_t offset;
  uint32_t value;
  uint32_t flags;
  uint32_t mask;
};
static_assert(sizeof(MmioRegister) == 16);
inline constexpr uint32_t kRegisterMasked = 1u << 0;
inline constexpr uint32_t kRegisterSteeringNeeded = 1u << 1;
constexpr uint32_t registerSteeringGroup(uint32_t group) { return (group & 0x1f) << 12; }
constexpr uint32_t registerSteeringInstance(uint32_t instance) { return (instance & 0xf) << 20; }

// The page fault queues the UM init parameters describe: page faults, fault responses and access
// counters, 64 KiB each.
inline constexpr unsigned kUmQueues = 3;
inline constexpr size_t kUmQueueSize = 64 * 1024;
} // namespace desktop::intel_gpu::guc
