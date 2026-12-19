<p align="center">
  <img src="docs/images/dashboard.jpg" width="600" alt="Deye ESP32 Dashboard">
</p>


The bridge ESP32 now creates its own Wi-Fi network and the display connects to it directly, so the screen keeps working even when your router is off. Both firmwares compile, but I haven't run this on the boards yet.

How it works now
- Own network: the bridge always runs a network called Deye-Monitor (password: Local_wifi_pass, address 192.168.4.1). The display joins this network and doesn't need your router.
- Home Wi-Fi is optional: the bridge also joins HOME WiFi when it's available. That gives it internet time, and you can check the data from your phone at http://deye-monitor.local/api.
- Clock without internet: if there's no internet, the bridge copies the time from the inverter's own clock. The display always takes its time from the bridge, so the date shown is whatever the inverter is set to.
- From your phone without the router: join Deye-Monitor and open http://192.168.4.1/api.

Settings you can change
- Bridge network password: please change the default password. Set AP_PASS in both deye_bridge/src/main.cpp and dashboard/src/main.cpp, with the same value and at least 8 characters.
- No home Wi-Fi at all: set USE_HOME_WIFI = false in the bridge.
- Display on the home network instead: set USE_BRIDGE_AP = false in the dashboard to go back to the old setup, where the display joins your home Wi-Fi.

One side effect: when the bridge joins your router, its own network moves to the router's Wi-Fi channel. The display drops off for a few seconds and reconnects by itself, usually only right after power-on. If the router is off, the bridge tries it again once a minute.

Flashing is the same as before: pio run -t upload in deye_bridge/ with only that board plugged in, then the same command in dashboard/ with only the NiceMCU plugged in. The README is updated with all of this.




Best run project is Visual Studio Code with the PlatformIO IDE extension.

Setup (10 min)

1. Install VS Code: brew install --cask visual-studio-code, or download it from code.visualstudio.com.
2. Open VS Code, go to Extensions (⇧⌘X), search PlatformIO IDE and click Install. Restart VS Code when it asks.
3. File → Open Folder… and choose Deye + ESP32/deye_bridge. Later, open dashboard the same way.
   - To have both in one window, use File → Add Folder to Workspace… and add the other folder.



VSCode usage:
- ✓ icon in the bottom status bar (or ⌥⌘B)
- → icon (Upload)
- 🔌 icon (Serial Monitor, shows the Modbus=OK… lines)
- Environment selector in the status bar (env:deye_bridge / env:dashboard) │
- Works out of the box (⌘-click a function)
- Problems panel (⇧⌘M)
