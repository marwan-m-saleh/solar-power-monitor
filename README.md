# Solar Power Monitor

An STM32F401 "Black Pill" that measures a solar panel's voltage and current, works out the power, and shows it on a 16x2 LCD along with temperature and light level.

![Breadboard build showing voltage, current and power](docs/images/hardware-power-page.jpg)

## How it works

![Block diagram](docs/images/block-diagram.png)

Every second the firmware reads four analog inputs, averaging 16 samples of each, converts them to real units and refreshes the LCD. The display swaps between two pages every 10 seconds:

- **Page 1:** voltage, current and power
- **Page 2:** temperature and light

If an ADC conversion takes longer than 20 ms, the LCD shows `ADC ERROR` instead of a wrong reading. The firmware is bare metal, with no RTOS.

## Wiring

| Signal | Pin | Conditioning | Conversion |
| --- | --- | --- | --- |
| LM35 temperature | PA1 | direct | 10 mV per °C |
| LDR light level | PA3 | 10k to GND | % of 3.3 V |
| ACS712-05B current | PA4 | 10k / 20k divider | (1.5 × V − 2.5) / 0.185 A |
| Panel voltage | PA5 | 47k / 10k divider | V × 5.7, up to 18.8 V |
| LCD RS, E | PB0, PB1 | | |
| LCD D4 to D7 | PB4 to PB7 | 4-bit mode, RW to GND | |

![Proteus schematic](docs/images/proteus-schematic.png)

## Build and run

1. In STM32CubeIDE, choose **File > Import > Existing Projects into Workspace** and select `firmware/`.
2. Build it, then flash the board with an ST-Link.

The pins are set in [`main.c`](firmware/Core/Src/main.c). `Embedded.ioc` has an older pin layout, so don't regenerate the code from it.

To simulate, open `simulation/solar_power_monitor.pdsprj` in Proteus 8.13 or later and point the STM32F401's **Program File** at your own `Embedded.elf`. The file also refers to a customised STM32F401 model (`STM32F401CC_ANAPAD.MDF`) that isn't included here, and it uses the solar panel library from The Engineering Projects.

## Results

In Proteus, voltage was within 0.1 V of the reference and temperature within 0.2 °C. Current read about 7% above the V/R estimate.

![Breadboard build showing temperature and light](docs/images/hardware-environment-page.jpg)

More detail is in the [report](docs/report.pdf) and [slides](docs/slides.pdf).

## Layout

```
firmware/     STM32CubeIDE project (application code is in Core/Src/main.c)
simulation/   Proteus schematic
docs/         report, slides, photos and diagrams
```

## About

University project for CSE351 Real Time Embedded Systems Design, MSA University, Fall 2026. A team project: Marwan Saleh wrote the embedded C program and the ADC configuration.

`firmware/Drivers` contains STMicroelectronics and Arm code under its own licences, included in those folders.
