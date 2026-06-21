// sunmoon_usb.cpp — SD card as USB mass storage (see sunmoon_usb.h)
// Raw-sector access via the FatFS diskio layer (PDRV 0), composite with the
// CDC serial. Mirrors the smartwatch usb-stick path.

#include "sunmoon_usb.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include "HWCDC.h"

extern USBCDC USBSerial;

// USB MSC is only available in TinyUSB mode (USBMode=default + CDCOnBoot=cdc).
#if !ARDUINO_USB_MODE && SOC_USB_OTG_SUPPORTED
  #define TU_HAS_MSC 1
  #include <USB.h>
  #include <USBMSC.h>
  extern "C" {
  #include "diskio.h"
  }
#else
  #define TU_HAS_MSC 0
#endif

static volatile bool     s_mounted   = false;
static volatile uint64_t s_bytesIn   = 0;
static volatile uint64_t s_bytesOut  = 0;
static volatile uint32_t s_lastAct   = 0;
static uint64_t          s_capacity  = 0;

#if TU_HAS_MSC
static USBMSC s_msc;
static constexpr uint8_t TU_PDRV = 0;

static int32_t mscOnWrite(uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
    (void)offset;
    uint32_t secSize = SD_MMC.sectorSize();
    if (!secSize) return -1;
    uint32_t count = bufsize / secSize;
    if (disk_write(TU_PDRV, buffer, lba, count) != RES_OK) return -1;
    s_bytesIn += bufsize;
    s_lastAct = millis();
    return bufsize;
}

static int32_t mscOnRead(uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
    (void)offset;
    uint32_t secSize = SD_MMC.sectorSize();
    if (!secSize) return -1;
    uint32_t count = bufsize / secSize;
    if (disk_read(TU_PDRV, (uint8_t *)buffer, lba, count) != RES_OK) return -1;
    s_bytesOut += bufsize;
    s_lastAct = millis();
    return bufsize;
}

static bool mscOnStartStop(uint8_t, bool start, bool) {
    s_mounted = start;            // host issued START/STOP UNIT
    return true;
}

void usbmsc_init() {
    uint32_t nsec = SD_MMC.numSectors();
    uint32_t ssz  = SD_MMC.sectorSize();
    if (!nsec || !ssz) { USBSerial.println("[sunmoon-usb] SD not ready, MSC skipped"); return; }
    s_capacity = (uint64_t)nsec * ssz;
    s_msc.vendorID("Pixels");
    s_msc.productID("SunMoon SD");
    s_msc.productRevision("1.0");
    s_msc.onRead(mscOnRead);
    s_msc.onWrite(mscOnWrite);
    s_msc.onStartStop(mscOnStartStop);
    s_msc.mediaPresent(true);
    s_msc.begin(nsec, ssz);
    USB.begin();                  // CDC already up; this adds the MSC interface
    USBSerial.printf("[sunmoon-usb] MSC up: %lu sectors x %lu B\n",
                     (unsigned long)nsec, (unsigned long)ssz);
}

bool usbmsc_present() { return true; }
#else
void usbmsc_init()    { USBSerial.println("[sunmoon-usb] MSC unavailable (not TinyUSB)"); }
bool usbmsc_present() { return false; }
#endif

bool     usbmsc_mounted()        { return s_mounted; }
uint64_t usbmsc_bytes_in()       { return s_bytesIn; }
uint64_t usbmsc_bytes_out()      { return s_bytesOut; }
uint32_t usbmsc_last_activity()  { return s_lastAct; }
uint64_t usbmsc_capacity_bytes() { return s_capacity; }
