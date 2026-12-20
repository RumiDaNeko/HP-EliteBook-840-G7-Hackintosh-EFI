//
//  kern_start.cpp
//  PointStykHID
//
//  Lilu plugin that exposes the Synaptics SYNA30B3 PointStyk (Report ID 0x18)
//  as a native macOS HID mouse, without modifying VoodooI2CHID.kext: the
//  precision-touchpad driver's handleInterruptReport is routed here, and
//  reports whose payload starts with 0x18 are turned into relative mouse
//  events on a small virtual IOHIDDevice.
//

#include <Headers/kern_api.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IOService.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <stdatomic.h>
#include "PointStykMouseDevice.hpp"

static mach_vm_address_t origHandleReport {};

// VoodooI2CHIDDevice::getInputReport() feeds every input report straight into
// IOHIDDevice::handleReport (com.apple.iokit.IOHIDFamily, in the boot KC): hooking
// that sees them regardless of how VoodooI2CHID.kext was loaded. 'that' is the
// VoodooI2CHIDDevice nub — the very provider PointStykMouseDevice sits on.
static IOReturn hookedHandleReport(void *that, IOMemoryDescriptor *report,
    IOHIDReportType reportType, IOOptionBits options)
{
    IOService *prov = atomic_load_explicit(&gPointStykProvider, memory_order_acquire);
    if (that != nullptr && that == prov && reportType == kIOHIDReportTypeInput &&
        report != nullptr && report->getLength() >= 4) {
        uint8_t buf[4] = {};
        report->readBytes(0, buf, sizeof(buf));
        if (buf[0] == 0x18) {
            PointStykMouseDevice *dev = atomic_load_explicit(&gPointStykMouseDev, memory_order_acquire);
            if (dev)
                dev->dispatchReport(buf[1] & 0x07, int8_t(buf[2]), int8_t(buf[3]));
            return kIOReturnSuccess;
        }
    }
    return FunctionCast(hookedHandleReport, origHandleReport)(
        that, report, reportType, options);
}

static const char *iohidFamilyPaths[] {
    "/System/Library/Extensions/IOHIDFamily.kext/Contents/MacOS/IOHIDFamily"
};
static KernelPatcher::KextInfo iohidFamilyInfo {
    "com.apple.iokit.IOHIDFamily", iohidFamilyPaths, 1, {true}, {},
    KernelPatcher::KextInfo::Unloaded
};

static const char *bootargOff[] = {"-pstkoff"};
static const char *bootargDebug[] = {"-pstkdbg"};
static const char *bootargBeta[] = {"-pstkbeta"};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff, arrsize(bootargOff),
    bootargDebug, arrsize(bootargDebug),
    bootargBeta, arrsize(bootargBeta),
    KernelVersion::Catalina,
    KernelVersion::Tahoe,
    []() {
        // The PointStykMouseDevice driver is started by IOKit matching on the
        // VoodooI2CHIDDevice nub (see the personality in Info.plist): creating
        // an IOHIDDevice here, inside Lilu's start path, runs before IOHIDFamily
        // is ready and panics early boot.
        lilu.onKextLoadForce(&iohidFamilyInfo, 1,
            [](void *user, KernelPatcher &patcher, size_t index,
               mach_vm_address_t address, size_t size) {
                KernelPatcher::RouteRequest request {
                    "__ZN11IOHIDDevice12handleReportEP18IOMemoryDescriptor15IOHIDReportTypej",
                    hookedHandleReport, origHandleReport
                };
                if (!patcher.routeMultipleLong(index, &request, 1, address, size)) {
                    SYSLOG("pstkhid", "failed to route IOHIDDevice::handleReport");
                } else {
                    atomic_store_explicit(&gPointStykHooked, true, memory_order_release);
                    if (PointStykMouseDevice *dev =
                        atomic_load_explicit(&gPointStykMouseDev, memory_order_acquire))
                        dev->setProperty("HookRouted", true);
                    SYSLOG("pstkhid", "IOHIDDevice::handleReport routed");
                }
            });
    }
};

// Match Xcode's kext lifecycle. The kernel runs C++ initializers; libkmod
// forwards the start/stop callbacks through _realmain and _antimain.
extern "C" {
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t PointStykHID_kern_start(kmod_info_t *, void *);
extern kern_return_t PointStykHID_kern_stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(as.rumi.PointStykHID, xStringify(MODULE_VERSION), _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = PointStykHID_kern_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = PointStykHID_kern_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
}
