//
//  RaplPowerLimit.cpp
//  RaplPowerLimit
//

#include "RaplPowerLimit.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>

OSDefineMetaClassAndStructors(RaplPowerLimit, IOService);

#define MSR_RAPL_POWER_UNIT   0x606
#define MSR_PKG_POWER_LIMIT   0x610
// MCHBAR MMIO mirror of MSR_PKG_POWER_LIMIT on Comet Lake.
#define RAPL_MMIO_OFFSET      0x59A0ULL
#define RAPL_LOCK_BIT         (1ULL << 63)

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
    // Keep the original PL2 time window from the captured stock MSR value.
    const uint64_t pl2Tau = (origMsr >> 49) & 0x7F;
    acVal = (pl1Raw & 0x7FFF) | (1ULL << 15) | (1ULL << 16) | ((tauBits & 0x7F) << 17) |
            ((pl2Raw & 0x7FFF) << 32) | (1ULL << 47) | (1ULL << 48) | (pl2Tau << 49);
    // Bit 63 (lock) intentionally left clear — never lock the limits.
    IOLog("RaplPowerLimit: unit=0x%llx pl1=%uW pl2=%uW tau=%us tau_bits=0x%02x ac=0x%016llx\n",
          unit, pl1Watts, pl2Watts, tauSeconds, unsigned(tauBits), acVal);
}

uint64_t RaplPowerLimit::readMmioLocked()
{
    if (!mmioMap)
        return 0;
    volatile uint32_t *reg = reinterpret_cast<volatile uint32_t *>(mmioMap->getVirtualAddress());
    return uint64_t(reg[0]) | (uint64_t(reg[1]) << 32);
}

void RaplPowerLimit::writeMmioLocked(uint64_t val)
{
    volatile uint32_t *reg = reinterpret_cast<volatile uint32_t *>(mmioMap->getVirtualAddress());
    reg[0] = uint32_t(val);
    reg[1] = uint32_t(val >> 32);
}

void RaplPowerLimit::initMmioAndCaptureOrig()
{
    // Capture the stock firmware limits BEFORE any write so battery mode can
    // restore them exactly.
    origMsr = rdmsr64(MSR_PKG_POWER_LIMIT);
    origCaptured = true;
    msrLocked = (origMsr & RAPL_LOCK_BIT) != 0;
    msrCurrent = origMsr;

    uint64_t lo = pci->configRead32(0x48);
    uint64_t hi = pci->configRead32(0x4C);
    const uint64_t mchbar = (hi << 32) | lo;
    if (mchbar & 1) {
        const mach_vm_address_t phys = (mchbar & ~0x7FFFULL) + RAPL_MMIO_OFFSET;
        mmioDesc = IOMemoryDescriptor::withPhysicalAddress(phys, 8, kIODirectionInOut);
        if (mmioDesc)
            mmioMap = mmioDesc->map(kIOMapInhibitCache);
        if (mmioMap) {
            origMmio = readMmioLocked();
            origMmioValid = true;
            mmioLocked = (origMmio & RAPL_LOCK_BIT) != 0;
            mmioCurrent = origMmio;
        } else {
            IOLog("RaplPowerLimit: MCHBAR 0x%llx map failed\n", phys);
        }
    }
}

void RaplPowerLimit::applyStateLocked(bool wantAcBoost, bool forceWrite, bool *outChanged)
{
    const uint64_t curMsr = rdmsr64(MSR_PKG_POWER_LIMIT);
    const uint64_t curMmio = readMmioLocked();
    msrLocked = (curMsr & RAPL_LOCK_BIT) != 0;
    mmioLocked = mmioMap && (curMmio & RAPL_LOCK_BIT) != 0;

    if (wantAcBoost) {
        const uint64_t target = acVal & ~RAPL_LOCK_BIT;
        const bool needWrite = !appliedAcBoost || forceWrite ||
            (!msrLocked && curMsr != target) ||
            (mmioMap && !mmioLocked && curMmio != target);
        if (needWrite) {
            if (!msrLocked)
                wrmsr64(MSR_PKG_POWER_LIMIT, target);
            if (mmioMap && !mmioLocked)
                writeMmioLocked(target);
            msrCurrent = rdmsr64(MSR_PKG_POWER_LIMIT);
            mmioCurrent = readMmioLocked();
        } else {
            msrCurrent = curMsr;
            mmioCurrent = curMmio;
        }
        if (outChanged)
            *outChanged = (!appliedAcBoost || needWrite);
        appliedAcBoost = true;
    } else {
        if (appliedAcBoost) {
            // Restore the exact stock firmware limits; never set the lock bit.
            if (origCaptured && !msrLocked)
                wrmsr64(MSR_PKG_POWER_LIMIT, origMsr & ~RAPL_LOCK_BIT);
            if (origMmioValid && mmioMap && !mmioLocked)
                writeMmioLocked(origMmio & ~RAPL_LOCK_BIT);
            msrCurrent = rdmsr64(MSR_PKG_POWER_LIMIT);
            mmioCurrent = readMmioLocked();
            appliedAcBoost = false;
            if (outChanged)
                *outChanged = true;
        } else {
            // Never boosted: stock BIOS/EC values stay untouched.
            msrCurrent = curMsr;
            mmioCurrent = curMmio;
            if (outChanged)
                *outChanged = false;
        }
    }
}

RaplPowerLimit::TelemetrySnapshot RaplPowerLimit::snapshotLocked()
{
    TelemetrySnapshot snap = {};
    snap.origMsr = origMsr;
    snap.origMmio = origMmio;
    snap.msrCurrent = msrCurrent;
    snap.mmioCurrent = mmioCurrent;
    snap.origCaptured = origCaptured;
    snap.origMmioValid = origMmioValid;
    snap.msrLocked = msrLocked;
    snap.mmioLocked = mmioLocked;
    snap.appliedAcBoost = appliedAcBoost;
    snap.alwaysApply = alwaysApply;
    snap.acConnected = acConnected;
    snap.powerSourceBound = (powerSource != nullptr);
    return snap;
}

void RaplPowerLimit::publishSnapshot(const TelemetrySnapshot &snap)
{
    setProperty("PL1_Watts", pl1Watts, 32);
    setProperty("PL2_Watts", pl2Watts, 32);
    setProperty("Tau_Seconds", tauSeconds, 32);
    setProperty("AC_Only", !snap.alwaysApply);
    setProperty("PowerSource_Bound", snap.powerSourceBound);
    setProperty("AC_Connected", snap.acConnected);
    const char *mode = snap.alwaysApply ? "Always"
        : snap.appliedAcBoost ? "AC"
        : (snap.powerSourceBound && !snap.acConnected) ? "Battery"
        : "Stock";
    setProperty("Active_Mode", mode);
    setProperty("Orig_MSR", snap.origMsr, 64);
    setProperty("Orig_MMIO", snap.origMmio, 64);
    setProperty("MSR_Current", snap.msrCurrent, 64);
    setProperty("MMIO_Current", snap.mmioCurrent, 64);
    setProperty("MSR_Locked", snap.msrLocked);
    setProperty("MMIO_Locked", snap.mmioLocked);
}

void RaplPowerLimit::handlePowerSourceEvent(IOService *ps, bool forceWrite)
{
    // Read ExternalConnected through plain OSObject copyProperty only (KPI-safe).
    bool ac = false;
    OSObject *obj = ps->copyProperty(kIOPMPSExternalConnectedKey);
    if (obj) {
        OSBoolean *b = OSDynamicCast(OSBoolean, obj);
        if (b)
            ac = b->isTrue();
        obj->release();
    }

    bool changed = false;
    IOLockLock(stateLock);
    acConnected = ac;
    if (!stopping)
        applyStateLocked(ac, forceWrite, &changed);
    TelemetrySnapshot snap = snapshotLocked();
    IOLockUnlock(stateLock);

    publishSnapshot(snap);
    if (changed)
        IOLog("RaplPowerLimit: %s power -> %s mode (msr=0x%llx mmio=0x%llx)\n",
              ac ? "AC" : "battery",
              snap.appliedAcBoost ? "AC-boost" : "stock",
              snap.msrCurrent, snap.mmioCurrent);
}

bool RaplPowerLimit::powerSourceMatched(void *target, void *refCon,
                                        IOService *newService, IONotifier *notifier)
{
    (void)refCon;
    (void)notifier;
    RaplPowerLimit *self = OSDynamicCast(RaplPowerLimit, reinterpret_cast<IOService *>(target));
    if (!self)
        return true;

    IOLockLock(self->stateLock);
    if (self->stopping || self->powerSource != nullptr || !newService) {
        IOLockUnlock(self->stateLock);
        return true;
    }
    newService->retain();
    self->powerSource = newService;
    IOLockUnlock(self->stateLock);

    IONotifier *in = newService->registerInterest(gIOGeneralInterest,
        &RaplPowerLimit::powerSourceInterestHandler, self, nullptr);

    IOLockLock(self->stateLock);
    if (self->stopping || self->powerSource != newService) {
        IOLockUnlock(self->stateLock);
        if (in)
            in->remove();
        return true;
    }
    IONotifier *oldIn = self->interestNotifier;
    self->interestNotifier = in;
    IOLockUnlock(self->stateLock);
    if (oldIn)
        oldIn->remove();

    self->handlePowerSourceEvent(newService, false);
    return true;
}

IOReturn RaplPowerLimit::powerSourceInterestHandler(void *target, void *refCon,
                                                    UInt32 messageType, IOService *provider,
                                                    void *messageArgument, vm_size_t argSize)
{
    (void)refCon;
    (void)messageArgument;
    (void)argSize;
    RaplPowerLimit *self = OSDynamicCast(RaplPowerLimit, reinterpret_cast<IOService *>(target));
    if (!self)
        return kIOReturnSuccess;

    if (messageType == kIOMessageServiceIsTerminated) {
        IOLockLock(self->stateLock);
        IOService *ps = nullptr;
        if (self->powerSource == provider) {
            ps = self->powerSource;
            self->powerSource = nullptr;
            // Do NOT call interestNotifier->remove() from inside its own
            // callback: the XNU notifier lock would self-deadlock.  stop()
            // handles removal.
        }
        IOLockUnlock(self->stateLock);
        OSSafeReleaseNULL(ps);
        return kIOReturnSuccess;
    }
    if (messageType == kIOPMMessageBatteryStatusHasChanged ||
        messageType == kIOMessageServicePropertyChange) {
        self->handlePowerSourceEvent(provider, false);
    }
    return kIOReturnSuccess;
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

    stateLock = IOLockAlloc();
    if (!stateLock) {
        IOLog("RaplPowerLimit: IOLockAlloc failed\n");
        return false;
    }

    int always = 0;
    if (PE_parse_boot_argn("-raplalways", &always, sizeof(always)))
        alwaysApply = true;
    uint32_t v = 0;
    if (PE_parse_boot_argn("rapl_pl1", &v, sizeof(v)))
        pl1Watts = clampU32(v, 5, 65);
    v = 0;
    if (PE_parse_boot_argn("rapl_pl2", &v, sizeof(v)))
        pl2Watts = clampU32(v, 10, 80);
    v = 0;
    if (PE_parse_boot_argn("rapl_tau", &v, sizeof(v)))
        tauSeconds = clampU32(v, 1, 128);

    initMmioAndCaptureOrig();
    encode();

    TelemetrySnapshot snap = {};
    if (alwaysApply) {
        IOLockLock(stateLock);
        applyStateLocked(true, true, nullptr);
        snap = snapshotLocked();
        IOLockUnlock(stateLock);
    } else {
        IOLockLock(stateLock);
        snap = snapshotLocked();
        IOLockUnlock(stateLock);
    }
    publishSnapshot(snap);
    registerService();

    PMinit();
    provider->joinPMtree(this);
    if (registerPowerDriver(this, powerStates, 2) != kIOReturnSuccess)
        IOLog("RaplPowerLimit: registerPowerDriver failed\n");

    if (!alwaysApply) {
        OSDictionary *matching = serviceMatching("IOPMPowerSource");
        if (matching) {
            IONotifier *mn = addMatchingNotification(gIOFirstPublishNotification, matching,
                &RaplPowerLimit::powerSourceMatched, this, nullptr, 0);
            matching->release();  // addMatchingNotification does not consume a ref
            IOLockLock(stateLock);
            if (stopping) {
                IOLockUnlock(stateLock);
                if (mn)
                    mn->remove();
            } else {
                matchNotifier = mn;
                IOLockUnlock(stateLock);
            }
        } else {
            IOLog("RaplPowerLimit: serviceMatching(IOPMPowerSource) failed; staying stock\n");
        }
    }
    IOLog("RaplPowerLimit: started (mode=%s pl1=%uW pl2=%uW tau=%us)\n",
          alwaysApply ? "always" : "AC-only", pl1Watts, pl2Watts, tauSeconds);
    return true;
}

void RaplPowerLimit::stop(IOService *provider)
{
    IONotifier *mn = nullptr, *in = nullptr;
    IOService *ps = nullptr;

    IOLockLock(stateLock);
    stopping = true;
    mn = matchNotifier;      matchNotifier = nullptr;
    in = interestNotifier;   interestNotifier = nullptr;
    ps = powerSource;        powerSource = nullptr;
    IOLockUnlock(stateLock);

    if (mn)
        mn->remove();
    if (in)
        in->remove();
    OSSafeReleaseNULL(ps);

    // Drain anything the notifier racing ahead of remove() installed.
    IONotifier *in2 = nullptr;
    IOService *ps2 = nullptr;
    IOLockLock(stateLock);
    in2 = interestNotifier;  interestNotifier = nullptr;
    ps2 = powerSource;       powerSource = nullptr;
    IOLockUnlock(stateLock);
    if (in2)
        in2->remove();
    OSSafeReleaseNULL(ps2);

    PMstop();

    // Restore stock firmware limits if we still own the registers.
    IOLockLock(stateLock);
    if (appliedAcBoost)
        applyStateLocked(false, true, nullptr);
    IOLockUnlock(stateLock);

    OSSafeReleaseNULL(mmioMap);
    OSSafeReleaseNULL(mmioDesc);
    pci = nullptr;
    IOService::stop(provider);
}

void RaplPowerLimit::free()
{
    OSSafeReleaseNULL(mmioMap);
    OSSafeReleaseNULL(mmioDesc);
    if (stateLock) {
        IOLockFree(stateLock);
        stateLock = nullptr;
    }
    IOService::free();
}

IOReturn RaplPowerLimit::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    if (powerStateOrdinal == 1 && pci) {
        // The limits are per-package and firmware may have reset them over S3.
        if (alwaysApply) {
            bool changed = false;
            IOLockLock(stateLock);
            if (!stopping)
                applyStateLocked(true, true, &changed);
            TelemetrySnapshot snap = snapshotLocked();
            IOLockUnlock(stateLock);
            publishSnapshot(snap);
            if (changed)
                IOLog("RaplPowerLimit: wake re-apply (msr=0x%llx)\n", snap.msrCurrent);
        } else {
            IOLockLock(stateLock);
            IOService *ps = powerSource;
            if (ps)
                ps->retain();
            IOLockUnlock(stateLock);
            if (ps) {
                handlePowerSourceEvent(ps, true);
                ps->release();
            }
        }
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
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(as.rumi.RaplPowerLimit, "1.1.0", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = RaplPowerLimit_kern_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = RaplPowerLimit_kern_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
}
