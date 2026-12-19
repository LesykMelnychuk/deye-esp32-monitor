# Deye ESP32 Monitor

A standalone monitoring system for Deye solar inverters, built with two ESP32 boards. It reads inverter data over RS485 (Modbus RTU) and displays real-time solar, grid, load, and battery information on a 2.8-inch TFT screen.

## Dashboard Preview

<p align="center">
  <img src="docs/images/dashboard.jpg" width="700" alt="Deye ESP32 Monitor Dashboard">
</p>

## Features

- **Real-time monitoring** – PV generation, individual MPPT values, grid power, load consumption, and battery status.
- **Direct RS485 communication** – reads data from the Deye inverter using Modbus RTU.
- **Standalone Wi-Fi network** – the bridge creates its own Wi-Fi access point, so the dashboard works without a home router.
- **Optional home Wi-Fi** – remote access from your local network when available.
- **Offline clock synchronization** – uses the inverter's internal clock when internet time is unavailable.
- **Automatic reconnection** – the display reconnects to the bridge automatically.
- **Local API** – inverter data can be accessed from a phone or another device.

## System Architecture

The project uses two ESP32 boards with separate responsibilities:

| Device | Responsibility |
|---|---|
| ESP32 #1 – Bridge | Reads inverter data via RS485, manages Wi-Fi and provides the local API. |
| ESP32 #2 – Dashboard | Receives data from the bridge and displays it on the 2.8-inch TFT. |

### Communication

```text
       Deye Inverter
             |
          RS485
             |
      ESP32 #1 Bridge
       /           \
 Wi-Fi AP        Home Wi-Fi
       |
      ESP32 #2
     Dashboard
    2.8" TFT
```

## Wi-Fi Architecture

The bridge creates its own Wi-Fi network and the dashboard connects directly to it. A home router is optional.

### Standalone mode

The bridge always provides its own access point:

| Setting | Value |
|---|---|
| Network name (SSID) | `Deye-Monitor` |
| Default password | `Local_wifi_pass` |
| Bridge address | `192.168.4.1` |

Connect your phone directly to `Deye-Monitor` and open:

`http://192.168.4.1/api`

The dashboard communicates with the bridge through this network, independently of your home router.

### Optional home network connection

When available, the bridge also connects to your home Wi-Fi.

This provides:
- Local network access from your phone or computer.
- Internet time synchronization when available.
- Access to the API using mDNS:

`http://deye-monitor.local/api`

### Clock synchronization

The bridge uses the following time sources:

1. Internet time when a home Wi-Fi connection and internet access are available.
2. The inverter's internal clock when internet time is unavailable.

The dashboard synchronizes its clock with the bridge. Therefore, when operating offline, the displayed date