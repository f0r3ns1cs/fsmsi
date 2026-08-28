# fsmsi

Win32 utility for reading/writing PCI/PCIe interrupt settings.

## What it does
- Enumerates PCI devices and shows line-based IRQ vs. MSI, IRQ value, whether MSI is on/off, interrupt priority, and message limit.
- Allows writing to MSI support, message limit, and interrupt affinity priority.

## Building & Usage
Open [fsmsi.slnx](fsmsi.slnx) in Visual Studio and build (x64, x86 *should* work) or just run `msbuild fsmsi.slnx`

fsmsi needs administrator privileges to write to `HKEY_LOCAL_MACHINE`. 

## Notes
Use this **at your own risk**: writing a bad value to the wrong device could make it non-functional.

## License
MIT
