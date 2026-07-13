#!/usr/bin/env python3
"""USB device reset (USBDEVFS_RESET) for the DFU device 0483:df11."""
import fcntl
import glob
import sys

USBDEVFS_RESET = 21780


def find_dfu():
    for dev in glob.glob("/sys/bus/usb/devices/*"):
        try:
            with open(dev + "/idVendor") as f:
                vid = f.read().strip()
            with open(dev + "/idProduct") as f:
                pid = f.read().strip()
        except (FileNotFoundError, NotADirectoryError):
            continue
        if (vid, pid) == ("0483", "df11"):
            with open(dev + "/busnum") as f:
                bus = int(f.read())
            with open(dev + "/devnum") as f:
                num = int(f.read())
            return f"/dev/bus/usb/{bus:03d}/{num:03d}"
    return None


path = find_dfu()
if not path:
    print("no DFU device", file=sys.stderr)
    sys.exit(1)

with open(path, "wb") as fd:
    fcntl.ioctl(fd, USBDEVFS_RESET, 0)
print(f"reset {path}")
