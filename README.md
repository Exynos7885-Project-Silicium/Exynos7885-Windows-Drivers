## Open-Source Windows drivers for Samsung Exynos 7885

This repository contains source code of Windows on Arm drivers for the Samsung Exynos 7885 platform. Those should be considered experimental and are likely not going to receive any updates unless there are critical bugs.

# Overview

| Driver | Description |
| --- | --- |
| [dwcmshc](Drivers/dwcmshc) | DesignWare Mobile Storage Host Controller driver for internal eMMC (untested on SD, might not work) |
| [S5E7885GPIO](Drivers/S5E7885GPIO/Generic) | Exynos 7885 GPIO controller driver for controllers with GPIO interrupts (non-wakeup) |
| [S5E7885GPIOWakeup](Drivers/S5E7885GPIO/Wakeup) | Exynos 7885 GPIO controller driver for controllers with wakeup interrupts |
| [S5E7885I2c](Drivers/S5E7885I2c) | Exynos 7885 S3C-I2C controller driver |
| [S5E7885HsI2c](Drivers/S5E7885HsI2c) | Exynos 7885 I2C Touchscreen Driver |
| [S5E7885Audio](Drivers/S5E7885Audio) | Exynos 7885 Audio Driver (W.I.P)|

## Currently making

Audio driver for Exynos 7885
