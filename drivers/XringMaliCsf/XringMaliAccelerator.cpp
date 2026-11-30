// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringMaliAccelerator.cpp — Registry-visible AGXAccelerator : public IOAcceleratorES
 * for iPadOS 27 Metal discovery on Xiaomi Pad 7S Pro (violin / XRING O1 Immortalis-G925 MC16).
 *
 * Built as a "late" object whose static initializer (__GLOBAL__sub_I_XringMaliAccelerator.cpp)
 * is stripped from __DATA,__mod_init_func and called only after com.apple.iokit.IOGPUFamily
 * has loaded, matching upstream ioaccelerator-base-abi-24A446.json (136 bytes, 168 vtable slots,
 * 0 operational overrides on IOAcceleratorES).
 */

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

class IOAcceleratorES : public IOService {
    OSDeclareAbstractStructors(IOAcceleratorES)
};
static_assert(sizeof(IOService) == 136 && sizeof(IOAcceleratorES) == 136,
              "Qualified original IOAcceleratorES base extent (24A446)");

extern "C" IOReturn xring_mali_accel_new_user_client(
    IOService *provider, task_t owningTask, void *securityID,
    UInt32 type, OSDictionary *properties, IOUserClient **handler);
extern "C" void xring_mali_note_property_read(const char *key);

class AGXAccelerator : public IOAcceleratorES {
    OSDeclareDefaultStructors(AGXAccelerator)
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const OSSymbol *key) const APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const OSString *key) const APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const char *key) const APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AGXAccelerator, IOAcceleratorES)

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties, IOUserClient **handler)
{
    return xring_mali_accel_new_user_client(this, owningTask, securityID, type, properties, handler);
}

OSObject *AGXAccelerator::copyProperty(const OSSymbol *key) const
{
    xring_mali_note_property_read(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const OSString *key) const
{
    xring_mali_note_property_read(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const char *key) const
{
    xring_mali_note_property_read(key);
    return IORegistryEntry::copyProperty(key);
}

extern "C" IOService *xring_mali_accelerator_allocate(void)
{
    return new AGXAccelerator;
}

extern "C" unsigned xring_mali_accelerator_instance_size(void)
{
    return sizeof(AGXAccelerator);
}
