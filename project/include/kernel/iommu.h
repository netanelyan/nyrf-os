/* Intel VT-d (kernel/dev/iommu.c): this kernel does not use the IOMMU, so
 * if the firmware left its translation or its protected memory regions on,
 * they are turned off before any device is given an address to read or
 * write. Called once at boot, after acpi_init() and before the boot
 * services memory - where the firmware's IOMMU tables may be - is reused. */
#ifndef NYRF_IOMMU_H
#define NYRF_IOMMU_H

void iommu_init(void);
int  iommu_units(void); /* the VT-d units the DMAR table named */

#endif /* NYRF_IOMMU_H */
