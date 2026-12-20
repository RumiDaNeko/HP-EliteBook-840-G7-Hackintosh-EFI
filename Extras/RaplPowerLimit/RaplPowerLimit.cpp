//
//  RaplPowerLimit.cpp
//  RaplPowerLimit
//

#include "RaplPowerLimit.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <libkern/OSByteOrder.h>

OSDefineMetaClassAndStructors(RaplPowerLimit, IOService);

#define MSR_RAPL_POWER_UNIT   0x606
#define MSR_PKG_POWER_LIMIT   0x610
// MCHBAR MMIO mirror of MSR_PKG_POWER_LIMIT on Comet Lake.
#define RAPL_MMIO_OFFSET      0x59A0ULL

static inline uint64_t rdmsr64(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t(hi) << 32) | lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t val)
{
    __asm__ volatile("wrmsr" :: "a"(uint32_t(val)), "d"(uint32_t(val >> 32)), "c"(msr));
}

static uint32_t clampU32(uint32_t v, uint32_t lo, uint32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// 7-bit time window: (Z << 5) | Y means (1 + Z/4) * 2^Y time units.
// Pick (Y, Z) minimizing |2^Y * (4 + Z) - tau * 4 * 2^tu|.
static uint8_t encodeTau(uint32_t tauSec, uint32_t timeUnitShift)
{
    const uint64_t target = uint64_t(tauSec) * 4ULL << timeUnitShift;
    uint64_t bestDiff = ~0ULL;
    uint8_t best = 0;
    for (uint8_t y = 0; y < 32; ++y) {
        const uint64_t base = 1ULL << y;
        for (uint8_t z = 0; z < 4; ++z) {
            const uint64_t v = base * (4 + z);
            const uint64_t diff = v > target ? v - target : target - v;
            if (diff < bestDiff) {
                bestDiff = diff;
                best = uint8_t((z << 5) | y);
            }
        }
    }
    return best;
}

void RaplPowerLimit::encode()
{
    const uint64_t unit = rdmsr64(MSR_RAPL_POWER_UNIT);
    const uint32_t puShift = unit & 0xF;
    const uint32_t tuShift = (unit >> 16) & 0xF;
    const uint64_t pl1Raw = uint64_t(pl1Watts) << puShift;
    const uint64_t pl2Raw = uint64_t(pl2Watts) << puShift;
    const uint64_t tauBits = encodeTau(tauSeconds, tuShift);
    // Keep the original PL2 time window.
    const uint64_t curMsr = rdmsr64(MSR_PKG_POWER_LIMIT);
    const uint64_t pl2Tau = (curMsr >> 49) & 0x7F;
    newVal = (pl1Raw & 0x7FFF) | (1ULL << 15) | (1ULL << 16) | ((tauBits & 0x7F) << 17) |
             ((pl2Raw & 0x7FFF) << 32) | (1ULL << 47) | (1ULL << 48) | (pl2Tau << 49);
    // Bit 63 (lock) intentionally left clear — never lock the limits.
    IOLog("RaplPowerLimit: unit=0x%llx pl1=%uW pl2=%uW tau=%us tau_bits=0x%02x new=0x%016llx\n",
          unit, pl1Watts, pl2Watts, tauSeconds, unsigned(tauBits), newVal);
}

bool RaplPowerLimit::applyLimits()
{
    if (!newVal)
        return false;
    msrBefore = rdmsr64(MSR_PKG_POWER_LIMIT);
    if (!(msrBefore & (1ULL << 63))) {
        wrmsr64(MSR_PKG_POWER_LIMIT, newVal);
        msrAfter = rdmsr64(MSR_PKG_POWER_LIMIT);
        msrLocked = false;
    } else {
        msrLocked = true;
        msrAfter = msrBefore;
        IOLog("RaplPowerLimit: MSR 0x610 is locked (0x%llx), MSR write skipped\n", msrBefore);
    }

    uint64_t lo = pci->configRead32(0x48);
    uint64_t hi = pci->configRead32(0x4C);
    const uint64_t mchbar = (hi << 32) | lo;
    if (mchbar & 1) {
        const mach_vm_address_t phys = (mchbar & ~0x7FFFULL) + RAPL_MMIO_OFFSET;
        mmioDesc = IOMemoryDescriptor::withPhysicalAddress(phys, 8, kIODirectionInOut);
        if (mmioDesc)
            mmioMap = mmioDesc->map(kIOMapInhibitCache);
        if (mmioMap) {
            volatile uint32_t *reg = reinterpret_cast<volatile uint32_t *>(mmioMap->getVirtualAddress());
            mmioBefore = uint64_t(reg[0]) | (uint64_t(reg[1]) << 32);
            if (!(mmioBefore & (1ULL << 63))) {
                reg[0] = uint32_t(newVal);
                reg[1] = uint32_t(newVal >> 32);
                mmioLocked = false;
            } else {
                mmioLocked = true;
                IOLog("RaplPowerLimit: MMIO RAPL is locked (0x%llx), MMIO write skipped\n", mmioBefore);
            }
            mmioAfter = uint64_t(reg[0]) | (uint64_t(reg[1]) << 32);
        } else {
            IOLog("RaplPowerLimit: MCHBAR 0x%llx map failed\n", phys);
        }
    }
    return true;
}

void RaplPowerLimit::publishInfo()
{
    setProperty("PL1_Watts", pl1Watts, 32);
    setProperty("PL2_Watts", pl2Watts, 32);
    setProperty("Tau_Seconds", tauSeconds, 32);
    setProperty("MSR_Before", msrBefore, 64);
    setProperty("MSR_After", msrAfter, 64);
    setProperty("MMIO_Before", mmioBefore, 64);
    setProperty("MMIO_After", mmioAfter, 64);
    setProperty("MSR_Locked", msrLocked);
    setProperty("MMIO_Locked", mmioLocked);
}

static IOPMPowerState powerStates[2] = {
    {kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {kIOPMPowerStateVersion1, IOPMPowerOn, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
};

bool RaplPowerLimit::start(IOService *provider)
{
    int off = 0;
    if (PE_parse_boot_argn("-raploff", &off, sizeof(off)))
        return false;
    if (!IOService::start(provider))
        return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        IOLog("RaplPowerLimit: provider is not IOPCIDevice\n");
        return false;
    }
    uint32_t v = 0;
    if (PE_parse_boot_argn("rapl_pl1", &v, sizeof(v)))
        pl1Watts = clampU32(v, 5, 65);
    v = 0;
    if (PE_parse_boot_argn("rapl_pl2", &v, sizeof(v)))
        pl2Watts = clampU32(v, 10, 80);
    v = 0;
    if (PE_parse_boot_argn("rapl_tau", &v, sizeof(v)))
        tauSeconds = clampU32(v, 1, 128);

    encode();
    applyLimits();
    publishInfo();
    registerService();

    PMinit();
    provider->joinPMtree(this);
    if (registerPowerDriver(this, powerStates, 2) != kIOReturnSuccess)
        IOLog("RaplPowerLimit: registerPowerDriver failed\n");
    return true;
}

void RaplPowerLimit::stop(IOService *provider)
{
    PMstop();
    OSSafeReleaseNULL(mmioMap);
    OSSafeReleaseNULL(mmioDesc);
    pci = nullptr;
    IOService::stop(provider);
}

void RaplPowerLimit::free()
{
    OSSafeReleaseNULL(mmioMap);
    OSSafeReleaseNULL(mmioDesc);
    IOService::free();
}

IOReturn RaplPowerLimit::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    if (powerStateOrdinal == 1 && pci) {
        // The limits are per-package and firmware may have reset them over S3.
        msrBefore = rdmsr64(MSR_PKG_POWER_LIMIT);
        if (!(msrBefore & (1ULL << 63))) {
            wrmsr64(MSR_PKG_POWER_LIMIT, newVal);
            msrAfter = rdmsr64(MSR_PKG_POWER_LIMIT);
            msrLocked = false;
        } else {
            msrLocked = true;
            msrAfter = msrBefore;
        }
        if (mmioMap) {
            volatile uint32_t *reg = reinterpret_cast<volatile uint32_t *>(mmioMap->getVirtualAddress());
            mmioBefore = uint64_t(reg[0]) | (uint64_t(reg[1]) << 32);
            if (!(mmioBefore & (1ULL << 63))) {
                reg[0] = uint32_t(newVal);
                reg[1] = uint32_t(newVal >> 32);
                mmioLocked = false;
            } else {
                mmioLocked = true;
            }
            mmioAfter = uint64_t(reg[0]) | (uint64_t(reg[1]) << 32);
        }
        publishInfo();
    }
    return kIOPMAckImplied;
}

// Match Xcode's kext lifecycle. The kernel runs C++ initializers; libkmod
// forwards the start/stop callbacks through _realmain and _antimain.
extern "C" {
kern_return_t RaplPowerLimit_kern_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t RaplPowerLimit_kern_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(as.rumi.RaplPowerLimit, "1.0.0", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = RaplPowerLimit_kern_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = RaplPowerLimit_kern_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
}
