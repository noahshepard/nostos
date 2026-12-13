The Raspberry Pi's boot files, for `make sdcard` (CS 1690/2670, Quest 8).

`make sdcard` builds sdcard.img, an image of a whole microSD card: partition
1 (FAT) gets the files in this directory, the files in disk/fat/, and your
kernel8.img; partition 2 gets your file system. The Pi's firmware boots from
partition 1, so it needs the same files that the boot partition of the
course's boot image (cs1670-rpi.img, from the hardware setup guide) has:

  bootcode.bin, start.elf, fixup.dat   the Pi 3's firmware
  config.txt                           the firmware's settings: load
                                       kernel8.img at 0x80000, turn on the
                                       UART, and use armstub.bin
  armstub.bin                          the code that the firmware runs
                                       before your kernel
  bcm2710-rpi-3-b.dtb,                 device trees for the Pi 3 B and B+
  bcm2710-rpi-3-b-plus.dtb             (the firmware loads one; your kernel
                                       does not use it)

(The boot image also has firmware for the Pi 4, and alternative firmware
files that the Pi 3 only uses with other settings; they are not needed.)

Do not change these files: a Pi with broken boot files shows nothing at all.
