/* A stand-in for another system's loader - Windows Boot Manager, GRUB - in
 * the test disk image of tools/installtest.py, which has no real one. It
 * says what it is on the screen and on the serial line, waits two seconds,
 * and returns, as a loader that gives up would; nyrf's menu then comes back.
 * Built by make check-install, never shipped. */

#include <uefi.h>
#include <kernel/serial.h>

void *memset(void *dest, int value, size_t count)
{
    unsigned char *d = dest;
    while (count-- > 0) {
        *d++ = (unsigned char)value;
    }
    return dest;
}

void *memcpy(void *dest, const void *src, size_t count)
{
    unsigned char       *d = dest;
    const unsigned char *s = src;
    while (count-- > 0) {
        *d++ = *s++;
    }
    return dest;
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (void)image;
    serial_init();
    serial_puts("[fake]  another system's loader (a stand-in) started; it returns in 2 s\n");
    if (st->ConOut != NULL) {
        st->ConOut->OutputString(st->ConOut,
                                 (CHAR16 *)u"\r\nThis stands in for another system's loader in nyrf's test image.\r\n");
    }
    st->BootServices->Stall(2000000);
    return EFI_SUCCESS;
}
