#!/usr/bin/env python3
# Builds a disk-less UTM bundle that live-boots a cloned ISO (APFS clone, no extra space).
import os, plistlib, subprocess, sys, uuid

iso, bundle, name, port = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
if os.path.exists(bundle):
    sys.exit(f"exists, refusing: {bundle}")
data = os.path.join(bundle, "Data")
os.makedirs(data)
subprocess.check_call(["cp", "-c", iso, os.path.join(data, "live.iso")])
cfg = {
    "ConfigurationVersion": 4, "Backend": "QEMU", "Serial": [], "Sound": [],
    "Drive": [{"Interface": "VirtIO", "Identifier": str(uuid.uuid4()).upper(),
               "InterfaceVersion": 1, "ReadOnly": True, "ImageName": "live.iso",
               "ImageType": "Disk"}],
    "Display": [{"DownscalingFilter": "Linear", "UpscalingFilter": "Linear",
                 "Hardware": "virtio-gpu-pci", "DynamicResolution": False,
                 "NativeResolution": False}],
    "QEMU": {"BalloonDevice": False, "TPMDevice": False, "PS2Controller": False,
             "RNGDevice": True, "UEFIBoot": True, "TSO": False, "DebugLog": False,
             "Hypervisor": True, "RTCLocalTime": False,
             "AdditionalArguments": ["-qmp", f"tcp:127.0.0.1:{port},server=on,wait=off"]},
    "Information": {"Icon": "linux", "Name": name, "UUID": str(uuid.uuid4()).upper(),
                    "IconCustom": False},
    "Sharing": {"DirectoryShareReadOnly": False, "ClipboardSharing": False,
                "DirectoryShareMode": "None"},
    "Network": [{"PortForward": [], "MacAddress": "02:5A:AE:44:02:01",
                 "Hardware": "virtio-net-pci", "Mode": "Shared", "IsolateFromHost": False}],
    "Input": {"UsbSharing": False, "UsbBusSupport": "3.0", "MaximumUsbShare": 3},
    "System": {"ForceMulticore": False, "CPU": "default", "CPUCount": 4, "CPUFlagsAdd": [],
               "MemorySize": 4096, "Target": "virt", "CPUFlagsRemove": [],
               "JITCacheSize": 0, "Architecture": "aarch64"},
}
with open(os.path.join(bundle, "config.plist"), "wb") as f:
    plistlib.dump(cfg, f)
print("ok", bundle)
