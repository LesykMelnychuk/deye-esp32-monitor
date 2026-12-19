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
      ESP32 #1 Bridge + TTL485
       /           \
 Wi-Fi AP        Home Wi-Fi
       |           /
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


## Hardware Requirements (BOM)

The project consists of two ESP32 devices: an RS485 communication bridge and a TFT dashboard.

### 1. ESP32 #1 — Deye communication bridge

| Component | Quantity | Description |
|---|---:|---|
| ESP32 development board with external antenna | 1 | Main controller for Modbus communication |
| TTL485 V2.0 RS485-to-TTL module | 1 | Connects ESP32 to the inverter's RS485 interface |
| External Wi-Fi antenna | 1 | Used with the ESP32 board |
| USB power supply and USB cable | 1 | Powers and programs the ESP32 |
| Twisted-pair cable | 1 | RS485 A/B communication wiring |
| RJ45 connector or suitable cable | 1 | Connection to the inverter's RS485 port |

**Hardware links:**
- [ESP32 board with external antenna – AliExpress](https://www.aliexpress.com/item/1005007900661803.html)
- [TTL485 V2.0 RS485-to-TTL module – AliExpress](https://www.aliexpress.com/item/1005005606295549.html)

### 2. ESP32 #2 — TFT dashboard

| Component | Quantity | Description |
|---|---:|---|
| NiceMCU-32S-DEV (XH-32S) | 1 | ESP32-D0WD-V3 development board |
| Integrated 2.8-inch IPS TFT | 1 | 320 × 240 display with touchscreen |
| USB power supply and USB cable | 1 | Powers and programs the dashboard |

The display is integrated into the NiceMCU board, so no separate TFT module is required.

### 3. Additional materials

| Component | Purpose |
|---|---|
| 3D-printed enclosure for ESP32 #1 | Protects the RS485 bridge electronics |
| 3D-printed enclosure for ESP32 #2 | Houses the TFT dashboard |
| Mounting hardware | Secures the boards inside the enclosures |
| Jumper wires / connectors | Internal electrical connections |

**3D enclosure model:** Based on a design published on [Thingiverse – Thing 6310957](https://www.thingiverse.com/thing:6310957).

### 4. Required infrastructure

- Deye hybrid inverter with an available RS485 / Modbus RTU interface.
- Local 2.4 GHz Wi-Fi network for the final home-network configuration.
- Computer running Visual Studio Code and PlatformIO for firmware development and flashing.

### Hardware architecture

```text
DEYE INVERTER
     |
   RS485
     |
 TTL485 V2.0
     |
 ESP32 #1
 (Bridge)
     |
 Local Wi-Fi
     |
 ESP32 #2
 (NiceMCU)
     |
 2.8" TFT
 Dashboard
```

**Important:** The RJ45 connector on the inverter is used for RS485 communication, not Ethernet. Connect to the dedicated RS485 / Modbus port, not the BMS/CAN or DRM interface.