//
//  PointStykMouseDevice.cpp
//  PointStykHID
//

#include "PointStykMouseDevice.hpp"

OSDefineMetaClassAndStructors(PointStykMouseDevice, IOHIDDevice);

_Atomic(PointStykMouseDevice *) gPointStykMouseDev = nullptr;
_Atomic(IOService *) gPointStykProvider = nullptr;
_Atomic(bool) gPointStykHooked = false;

// Standard 3-button relative mouse, no report ID: 4 bytes
// [buttons bits 0..2 + 5 padding bits, int8 X, int8 Y, int8 Wheel].
static const uint8_t kReportDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x02,        // Usage (Mouse)
    0xA1, 0x01,        // Collection (Application)
    0x09, 0x01,        //   Usage (Pointer)
    0xA1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (1)
    0x29, 0x03,        //     Usage Maximum (3)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x95, 0x03,        //     Report Count (3)
    0x75, 0x01,        //     Report Size (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0x95, 0x01,        //     Report Count (1)
    0x75, 0x05,        //     Report Size (5)
    0x81, 0x03,        //     Input (Constant, Variable, Absolute) — padding
    0x05, 0x01,        //     Usage Page (Generic Desktop)
    0x09, 0x30,        //     Usage (X)
    0x09, 0x31,        //     Usage (Y)
    0x09, 0x38,        //     Usage (Wheel)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7F,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x03,        //     Report Count (3)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0xC0,              //   End Collection
    0xC0,              // End Collection
};

bool PointStykMouseDevice::handleStart(IOService *provider)
{
    if (!IOHIDDevice::handleStart(provider))
        return false;
    inputReport = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionOutIn, 4, 4);
    if (!inputReport) {
        IOHIDDevice::handleStop(provider);
        return false;
    }
    prevButtons = 0;
    atomic_store_explicit(&gPointStykProvider, provider, memory_order_release);
    atomic_store_explicit(&ready, true, memory_order_release);
    atomic_store_explicit(&gPointStykMouseDev, this, memory_order_release);
    setProperty("HookRouted", atomic_load_explicit(&gPointStykHooked, memory_order_acquire));
    return true;
}

void PointStykMouseDevice::handleStop(IOService *provider)
{
    PointStykMouseDevice *expected = this;
    atomic_compare_exchange_strong(&gPointStykMouseDev, &expected, nullptr);
    IOService *expectedProv = provider;
    atomic_compare_exchange_strong(&gPointStykProvider, &expectedProv, nullptr);
    atomic_store_explicit(&ready, false, memory_order_release);
    OSSafeReleaseNULL(inputReport);
    IOHIDDevice::handleStop(provider);
}

IOReturn PointStykMouseDevice::newReportDescriptor(IOMemoryDescriptor **descriptor) const
{
    IOBufferMemoryDescriptor *report = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionOutIn, sizeof(kReportDescriptor));
    if (!report)
        return kIOReturnNoMemory;
    if (report->writeBytes(0, kReportDescriptor, sizeof(kReportDescriptor)) !=
        sizeof(kReportDescriptor)) {
        report->release();
        return kIOReturnError;
    }
    *descriptor = report;
    return kIOReturnSuccess;
}

OSString *PointStykMouseDevice::newTransportString() const
{
    return OSString::withCString("I2C");
}

OSString *PointStykMouseDevice::newManufacturerString() const
{
    return OSString::withCString("HP");
}

OSString *PointStykMouseDevice::newProductString() const
{
    return OSString::withCString("Synaptics PointStyk");
}

OSNumber *PointStykMouseDevice::newVendorIDNumber() const
{
    return OSNumber::withNumber(0x06cb, 16);
}

OSNumber *PointStykMouseDevice::newProductIDNumber() const
{
    return OSNumber::withNumber(0xce09, 16);
}

OSNumber *PointStykMouseDevice::newPrimaryUsagePageNumber() const
{
    return OSNumber::withNumber(kHIDPage_GenericDesktop, 32);
}

OSNumber *PointStykMouseDevice::newPrimaryUsageNumber() const
{
    return OSNumber::withNumber(kHIDUsage_GD_Mouse, 32);
}

void PointStykMouseDevice::dispatchReport(uint8_t buttons, int8_t dx, int8_t dy)
{
    if (!atomic_load_explicit(&ready, memory_order_acquire) || !inputReport)
        return;
    if (buttons == prevButtons && dx == 0 && dy == 0)
        return;
    // Report descriptor clamps to [-127, 127]; -128 is out of range.
    if (dx == -128)
        dx = -127;
    if (dy == -128)
        dy = -127;
    const uint8_t report[4] = {buttons, uint8_t(dx), uint8_t(dy), 0};
    inputReport->writeBytes(0, report, sizeof(report));
    prevButtons = buttons;
    handleReport(inputReport, kIOHIDReportTypeInput);
}
