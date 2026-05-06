# LCD over I2C kernel driver

This is the code for an LCD 16x2 screen, interfacing over I2C 

## Compilation

To compile kernel module run:

`make KDIR=/path/to/kernel CROSS_COMPILE=cross-compilation-toolchain ARCH=arch`

## Installation

To install module, deploy to target device the compile `i2c-lcd.ko` file

Install the module using `insmod` or `modprobe`

## Usage

To use the LCD screen driver, it must be defined in the device tree or as a device tree overlay

You can use the driver after installation `echo`'ing commands to it over it's `/dev` node.

Your device name will be `/dev/my_lcd` by default, or if you have defined a `label` attribute in the device tree - it will be that `/dev/{label}`

Example: `echo 'print:hello' > /dev/my_lcd`

You can echo such commands to the LCD device:

- `'clear'`
- `'home'`
- `'set_cursor:{row},{col}'`
- `'print:{some_string}'`
- `'display_on'`
- `'display_off'`
- `'cursor_on'`
- `'cursor_off'`
- `'cursor_blink'`
- `'display_left'` or `'display_left:{cmd_count}'`
- `'display_right'` or `'display_right:{cmd_count}'`
- `'backlight_on'`
- `'backlight_off'`

Note 2 commands `set_cursor` and `print` have a colon separator and `set_cursor` has a comma separator for rows and columns. Both of these commands must follow the exact structure.
