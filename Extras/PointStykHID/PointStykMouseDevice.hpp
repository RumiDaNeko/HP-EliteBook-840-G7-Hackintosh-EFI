//
//  PointStykMouseDevice.hpp
//  PointStykHID
//
//  Virtual 3-button relative mouse fed by Synaptics SYNA30B3 Report ID 0x18.
//

#ifndef PointStykMouseDevice_hpp
#define PointStykMouseDevice_hpp

#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <stdatomic.h>

// Set/cleared by handleStart/handleStop: the interrupt hook dispatches only to a live device.
extern _Atomic(class PointStykMouseDevice *) gPointStykMouseDev;
// The VoodooI2CHIDDevice nub the mouse is attached to: the hooked IOHIDDevice::handleReport
// only treats input as PointStyk when 'that' is this provider.
extern _Atomic(IOService *) gPointStykProvider;
// Set once the kernel IOHIDDevice::handleReport route is in place.
extern _Atomic(bool) gPointStykHooked;

class PointStykMouseDevice : public IOHIDDevice {
    OSDeclareDefaultStructorsWithDispatch(PointStykMouseDevice);

    // Reusable 4-byte input report: [buttons (bits 0..2), int8 dx, int8 dy, wheel (0)].
    IOBufferMemoryDescriptor *inputReport = nullptr;
    // handleReport only after handleStart allocated inputReport, never after handleStop.
    atomic_bool ready = false;
    uint8_t prevButtons = 0;

public:
    virtual bool handleStart(IOService *provider) override;
    virtual void handleStop(IOService *provider) override;

    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;

    virtual OSString *newTransportString() const override;
    virtual OSString *newManufacturerString() const override;
    virtual OSString *newProductString() const override;
    virtual OSNumber *newVendorIDNumber() const override;
    virtual OSNumber *newProductIDNumber() const override;
    virtual OSNumber *newPrimaryUsagePageNumber() const override;
    virtual OSNumber *newPrimaryUsageNumber() const override;

    // Called from the hooked VoodooI2CHID interrupt path with report 0x18 bytes 1..3.
    void dispatchReport(uint8_t buttons, int8_t dx, int8_t dy);
};

#endif /* PointStykMouseDevice_hpp */
