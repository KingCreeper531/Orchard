# Orchard performance

## 0.2.6 responsiveness

Development measurements of the tested frame/input path:

| Measurement | Previous tested path | 0.2.6 |
| --- | --- | --- |
| App streaming | About 30 fps | About 60 fps |
| Key to visible pixels | About 200 ms | 31 ms median |
| Click to visible pixels | — | About 29 ms |
| Full-screen content change | About 218 ms | About 57 ms |

Frame capture follows macOS presentation; keyboard polling is 1 ms rather than
8 ms. These are development measurements, not guarantees for every application
or host. Existing installations retain their current Reduce Motion setting;
new installations preserve animations by default.

## Xcode and iOS Simulator resources

- Xcode without Simulator: at least 8 GB host RAM, with about 4 GB allocated to macOS.
- iOS Simulator: at least 16 GB host RAM, with at least 8 GB allocated to macOS;
  6 or more vCPUs are recommended for the best experience.
- The lighter simulator device profile reached approximately 57% runtime idle CPU
  with a device open in development testing. Idle CPU use outside that workload
  was unchanged in the reported measurements.

Leave enough memory and CPU resources for Windows. Large projects and multiple
simulator devices may need more. SSD storage is recommended.

## Setup and platform differences

A complete initial setup on an SSD-equipped, hardware-accelerated x64 PC is
estimated at 40–60 minutes including the download, with substantial variation.
The earlier 0.2.5 comparison on a slower test PC was 82 minutes versus 139.

Windows on ARM64 uses Windows x64 emulation for Orchard and QEMU TCG software CPU
emulation for the x86-64 macOS guest. Setup and CPU-heavy workloads can be several
times slower. The x64 measurements above should not be treated as ARM64 timings.
Physical AMD/ARM64 validation coverage remains limited; diagnostic reports help
identify platform-specific failures.
