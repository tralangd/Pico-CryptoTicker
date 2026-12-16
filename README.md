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

## Function

The code performs the following functions:
- Retrieves the stock price every 326 seconds
- Displays the last 24 hours of price queries
- Synchronizes the Pico's hardware RTC via NTP every 24 hours
- Displays the current date and time
