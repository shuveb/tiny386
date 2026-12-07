// Olimex ESP32-P4-PC (ESP32-P4NRW32, 32MB PSRAM, 16MB flash, HDMI via LT8912B)
// requires esp-idf v6.0.x
#define BUILD_ESP32

// 32MB PSRAM on board; leave room for the HDMI frame buffer (2.8MB) and the
// heap.  16MB guest RAM plus VGA and the frame buffer take about 18.5MB; the
// pre-decoding fast path (USE_FAST=pd) needs about 3MB more.
#ifdef FAST_PD
#define PSRAM_ALLOC_LEN (24 * 1024 * 1024)
#else
#define PSRAM_ALLOC_LEN (20 * 1024 * 1024)
#endif

// Guest instructions between two rounds of the devices (pc.c; 512 without
// this, upstream's figure for ESP32 boards; its Android build has 4096).
// Doom gains 4% with the plain fast path and 7 to 9% with pre-decoded
// blocks, which a round's end cuts short (PERFORMANCE.md).  The devices are
// looked at about every millisecond instead of eight times as often.
#define PC_STEP_COUNT 4096

// Log FreeRTOS task CPU time, stacks and heap every 10s (sysmon.c).
#define SYSMON_PERIOD_MS 10000

// XXX: ld reports "error: Total discarded sections size is X bytes"
//#define IRAM_ATTR_CPU_EXEC1 IRAM_ATTR
#define IRAM_ATTR_CPU_EXEC1

// HDMI output is 1280x720@60Hz RGB888 (the mode Olimex validated on this
// board).  The emulator renders an 800x600 RGB565 picture, landscape (no
// SWAPXY); lcd_hdmi_lt8912b.c converts it and centres it in the HDMI frame,
// or scales the video mode's part of it up as far as the frame goes without
// changing its shape (a setting).
#define BPP 16
// FULL_UPDATE is not set: text cells are redrawn only when they change.
// redraw() waits 0.9ms after every slice, which usleep() does busily: 29ms a
// frame.  The HDMI frame buffer needs no such pause.
#define REDRAW_NO_SLICE_DELAY
// redraw() pushes only the slices holding lines the VGA code says it drew
// on.  Reading the whole picture out of PSRAM every frame slows the emulated
// CPU by more than 10% at 30 frames a second (see PERFORMANCE.md).
#define REDRAW_PARTIAL
// redraw() hands the changed lines of the picture to the HDMI driver, which
// converts them where they are: no copy to a slice buffer, no hash.  This
// replaces the slice loop: REDRAW_NO_SLICE_DELAY and REDRAW_PARTIAL above
// only matter when it is not defined.
#define REDRAW_DIRECT
// Graphics modes: draw and push only the lines whose video memory changed
// (vga.c).  Without it every look draws and converts the whole picture,
// which costs Doom 23% (PERFORMANCE.md).
#define VGA_LINE_TRACK
// Print "vga: mode N" on the console when the screen goes blank (0), to text
// (1) or to graphics (2); dos/doombench.sh waits for it (bench.sh's UNTIL).
#define VGA_LOG_MODE
// Graphics modes are looked at at most this many times a second (vga.c).
// Each look compares all the video memory on show with the kept copy, both
// in PSRAM, which slows the emulated CPU down.
#define VGA_GRAPHIC_FPS_CAP 10
// The user can change it while the PC runs (settings.c): vga.c then reads
// this variable, which starts as the number above.
#define VGA_GRAPHIC_FPS_VAR settings_graphics_fps
// vga.c tells the HDMI driver which part of the 800x600 picture the video
// mode fills (640x400, 720x400, 640x480 ...), for the scaled views.
#define VGA_PICTURE_HOOK lcd_set_picture
// The vertical retrace a program sees at port 3DAh comes this many times a
// second, by the clock (vga.c).  Without this it follows the display task's
// drawing, and with little to draw (VGA_LINE_TRACK) it is far too slow.
#define VGA_RETRACE_HZ 70
#define USE_LCD_HDMI_LT8912B
#define LCD_WIDTH 800
#define LCD_HEIGHT 600

// LT8912B sits on the same I2C bus as the ES8311 codec.
#define HDMI_I2C_NUM 0
#define HDMI_I2C_SDA 7
#define HDMI_I2C_SCL 8

// microSD: native 4-bit SDMMC on slot 0 (IOMUX pins), IO powered by LDO_VO4,
// card VDD switched by a P-FET on GPIO45 (low = on).
#define SD_CLK 43
#define SD_CMD 44
#define SD_D0 39
#define SD_D1 40
#define SD_D2 41
#define SD_D3 42
#define SD_PWR_CTRL_LDO_IO_ID 4
#define SD_SLOT SDMMC_HOST_SLOT_0
#define SD_PWR_GPIO 45
#define SD_PWR_ON_LEVEL 0

// All USB-A ports are behind a high-speed FE1.1s hub.  Keyboards and mice are
// FS/LS devices, which the IDF hub driver cannot reach through a HS hub (no
// transaction translator support), so run the host port at full speed.
// Needs the esp_hal_usb changes from IDF release/v6.0 (see idf-patches/).
#define USB_HOST_FSLS_ONLY

// Stacks of tasks that are in no hurry come from the RTC RAM (31 KB, also
// internal).  Without this everything goes into the first heap, which is
// the only one drivers can use for DMA, and the Ethernet MAC finds no room.
#define SLOW_TASK_STACK_CAPS MALLOC_CAP_RTCRAM
// RTC RAM is slow, though: the audio task took 30% of a core instead of 1%
// with its stack there.  Its stack goes into the SPM/TCM region (7 KB, fast).
#define AUDIO_TASK_STACK_CAPS MALLOC_CAP_SPM

// Disk manager: floppy and hard disk images are changed while the PC runs,
// from an on-screen menu (Ctrl+Alt+F12, overlay.c) and a web page (web.c);
// see diskmgr.h.  The same three front ends change the settings (picture
// size, volume ...: settings.h).
#define USE_DISKMGR
// ide.c and misc.c say when a drive's image is read or written: the lights
// of the drive panel beside the picture (lcd_hdmi_lt8912b.c, drivepanel.c).
// The unit: 0, 1 the floppy drives, 2 to 5 the IDE drives in their order.
#define DISK_ACTIVITY_HOOK disk_activity
// "dm ..." commands on the serial console, for test scripts (dmconsole.c).
#define DISKMGR_CONSOLE

// Ethernet for the disk manager's web page: IP101 PHY at address 1, RMII
// with the 50 MHz clock coming in from the PHY on GPIO50.  The RMII data
// pins are the P4's defaults (TX_EN 49, TXD0 34, TXD1 35, CRS_DV 28,
// RXD0 29, RXD1 30).  From Olimex's p4_board_demo (components/lan_test).
#define USE_ETH
/* the PC's clock from network time and the web page: hostclock.c (needs USE_ETH) */
#define USE_HOSTCLOCK
#define ETH_PHY_ADDR 1
#define ETH_PHY_RST_GPIO 51
#define ETH_MDC_GPIO 31
#define ETH_MDIO_GPIO 52
#define ETH_RMII_CLK_GPIO 50

// The board has no WiFi coprocessor.
#define NO_WIFI

#define MIXER_BUF_LEN 512
// Audio measurements and recording (audiodbg.c): "dm audio", "dm audio rec",
// GET /api/debug/audio.  Off: switch it on to look into bad sound.
//#define AUDIO_DEBUG
// Where the emulator's time goes (perfdbg.c): samples of the emulator's
// program counter and the cache's hit and miss counters while the PC is in
// its first graphics mode, printed when it leaves it; "dm perf ...".  Off.
//#define PERF_DEBUG
// With it: the read-out of the HDMI frame buffer is stopped for that time
// (colour bars on the screen), to see what it costs the emulator.
//#define PERF_HDMI_OFF
#define I2S_MCLK 13
#define I2S_BCLK 12
#define I2S_WS   10
#define I2S_DOUT 9
#define I2S_NUM  0

// ES8311 codec drives the 3.5mm jack directly, there is no power amplifier.
#define USE_ES8311
#define ES8311_PA -1
#define ES8311_I2C_NUM 0
#define ES8311_I2C_SDA 7
#define ES8311_I2C_SCL 8
