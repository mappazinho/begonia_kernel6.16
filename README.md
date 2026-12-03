| Feature | Status | Notes |
|---|:---:|---|
| Boot through Xiaomi's LK | ✅ | needs the DTB swap stub boot image |
| CPU (8 cores, SMP, PSCI) | ✅ | |
| RAM | ✅ | 5.5 GB usable |
| CPU idle | ✅ | PSCI cpuidle |
| Clocks (topckgen, infracfg, apmixedsys) | ✅ | |
| Pinctrl | ✅ | |
| Watchdog | ✅ | fed by the kernel, no resets |
| UFS storage | ✅ | all partitions detected; nothing mounted or written yet |
| USB device mode (serial shell) | ✅ | CDC-ACM gadget, shows up as a COM port |
| Screen output (kernel console) | ⚠️ | on LK's splash buffer (simple-framebuffer); position still slightly off |
| ramoops (pstore) | ⚠️ | registers; keeping logs across a reboot not confirmed |
| Display driver (DSI, panel) | ❌ | |
| Backlight control | ❌ | |
| Touchscreen | ❌ | |
| GPU | ❌ | |
| CPU frequency scaling | ❌ | CPUs stay at LK's clocks |
| Thermal management | ❌ | |
| PMIC / regulators | ❌ | |
| Battery / charging | ❌ | |
| Suspend | ❌ | |
| USB host / OTG | ❌ | |
| Hardware buttons | ❌ | |
| Audio | ❌ | |
| Wi-Fi / Bluetooth | ❌ | |
| Mobile network (modem) | ❌ | |
| Camera | ❌ | |
| Sensors | ❌ | |
| Fingerprint | ❌ | |
| NFC | ❌ | |
| IR blaster | ❌ | |
| Vibration | ❌ | |
| microSD | ❌ | |
| Android | ❌ | |
