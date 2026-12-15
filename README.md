# Pico-CryptoTicker

Displays and periodically updates the 24-hour price history of a stock ticker of your choosing.

## Requirements

Hardware:
- Raspberry Pi Pico WH
- Waveshare Pico ePaper 2.9 V2

Software:
- Raspberry Pi Pico C/C++ SDK

## Setup

Copy or rename ```.env-template``` to ```.env``` and enter your
- Wi-Fi SSID
- Wi-Fi Password
- the name of the ticker you wish to track (as listed on Yahoo Finance)
- the ticker's display name
- number of decimal places to display in current price
- your local UTC timezone offset (will NOT automatically update during a daylight savings time change)

Compile and run using VScode with the Raspberry Pi Pico extension.

Alternatively, you can build from the command line:
```
cmake -S . -B build -DPICO_BOARD=pico_w
cmake --build build
```
Then flash to Pico by coping the ```.uf2``` file to the board:
```
cp build/CryptoTicker.uf2 /Volumes/RPI-RP2
```
or if you have Picotool installed then you can flash to Pico with:
```
picotool load -x build/CryptoTicker.uf2
```
