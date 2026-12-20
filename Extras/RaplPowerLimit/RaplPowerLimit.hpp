//
//  RaplPowerLimit.hpp
//  RaplPowerLimit
//
//  Programs the Comet Lake package power limits (MSR_PKG_POWER_LIMIT 0x610
//  and its MCHBAR mirror at 0x59A0) on the MCHBAR PCI nub 8086:9b61.
//  AC-only by default: boosted limits on external power, stock firmware
//  limits on battery.
//

#ifndef RaplPowerLimit_hpp
#define RaplPowerLimit_hpp

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>

class RaplPowerLimit : public IOService {
    OSDeclareDefaultStructorsWithDispatch(RaplPowerLimit);

    IOPCIDevice *pci = nullptr;
    IOMemoryDescriptor *mmioDesc = nullptr;
    IOMemoryMap *mmioMap = nullptr;

    // Pure leaf lock: while held, ONLY MSR/MMIO access, plain member fields
    // and retain() are allowed.  No IOKit registry/notification/PM/logging.
    IOLock *stateLock = nullptr;

    uint32_t pl1Watts = 25;
    uint32_t pl2Watts = 70;
    uint32_t tauSeconds = 28;
    uint64_t acVal = 0;           // encoded MSR 0x610 value for the AC-boosted state
    bool alwaysApply = false;     // -raplalways: boost regardless of power source

    bool stopping = false;
    bool appliedAcBoost = false;  // true while our boosted value owns the registers

    uint64_t origMsr = 0, origMmio = 0;
    bool origCaptured = false, origMmioValid = false;
    uint64_t msrCurrent = 0, mmioCurrent = 0;
    bool msrLocked = false, mmioLocked = false;
    bool acConnected = false;

    IOService *powerSource = nullptr;      // retained IOPMPowerSource nub
    IONotifier *matchNotifier = nullptr;
    IONotifier *interestNotifier = nullptr;

    struct TelemetrySnapshot {
        uint64_t origMsr, origMmio, msrCurrent, mmioCurrent;
        bool origCaptured, origMmioValid, msrLocked, mmioLocked;
        bool appliedAcBoost, alwaysApply, acConnected, powerSourceBound;
    };

    void encode();
    void initMmioAndCaptureOrig();
    uint64_t readMmioLocked();            // stateLock held
    void writeMmioLocked(uint64_t val);   // stateLock held
    void applyStateLocked(bool wantAcBoost, bool forceWrite, bool *outChanged); // stateLock held
    TelemetrySnapshot snapshotLocked();   // stateLock held
    void publishSnapshot(const TelemetrySnapshot &snap);
    void handlePowerSourceEvent(IOService *ps, bool forceWrite);

    static bool powerSourceMatched(void *target, void *refCon,
                                   IOService *newService, IONotifier *notifier);
    static IOReturn powerSourceInterestHandler(void *target, void *refCon,
                                               UInt32 messageType, IOService *provider,
                                               void *messageArgument, vm_size_t argSize);

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal,
                                   IOService *whatDevice) override;
};

#endif /* RaplPowerLimit_hpp */
