// sunmoon_usb — expose the SD card as a USB mass-storage device (USB stick)
// when the device is plugged into a PC, so trivia*.txt decks can be edited
// directly. Composite with the CDC serial, so flashing/serial keep working.
// SD_MMC must be mounted before usbmsc_init().
#pragma once
#include <stdint.h>

void     usbmsc_init();           // set up USB-MSC over the mounted SD card
bool     usbmsc_present();        // true if MSC is available on this build
bool     usbmsc_mounted();        // host has the drive mounted (START UNIT seen)
uint64_t usbmsc_bytes_in();       // bytes written by the PC
uint64_t usbmsc_bytes_out();      // bytes read by the PC
uint32_t usbmsc_last_activity();  // millis() of last read/write
uint64_t usbmsc_capacity_bytes(); // SD total size in bytes (0 if unknown)
