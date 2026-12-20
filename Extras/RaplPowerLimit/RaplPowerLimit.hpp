//
//  RaplPowerLimit.hpp
//  RaplPowerLimit
//
//  Programs the Comet Lake package power limits (MSR_PKG_POWER_LIMIT 0x610
//  and its MCHBAR mirror at 0x59A0) on the MCHBAR PCI nub 8086:9b61.
//

#ifndef RaplPowerLimit_hpp
#define RaplPowerLimit_hpp

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>

class RaplPowerLimit : public IOService {
    OSDeclareDefaultStructorsWithDispatch(RaplPowerLimit);

    IOPCIDevice *pci = nullptr;
    IOMemoryDescriptor *mmioDesc = nullptr;
    IOMemoryMap *mmioMap = nullptr;

    uint32_t pl1Watts = 28;
    uint32_t pl2Watts = 40;
    uint32_t tauSeconds = 28;
    uint64_t newVal = 0;          // encoded MSR 0x610 value to apply

    uint64_t msrBefore = 0, msrAfter = 0;
    uint64_t mmioBefore = 0, mmioAfter = 0;
    bool msrLocked = false, mmioLocked = false;

    void encode();
    bool applyLimits();           // MSR + MMIO write path; reusable on wake
    void publishInfo();

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal,
                                   IOService *whatDevice) override;
};

#endif /* RaplPowerLimit_hpp */
