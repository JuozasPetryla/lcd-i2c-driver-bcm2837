// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * i2c-lcd.c - control lcd screen over i2c
 */

#include <linux/cdev.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/ctype.h>
#include <linux/of.h>
#include <linux/mod_devicetable.h>

#define LCD_ID		0

#define LCD_RS		0x01
#define LCD_RW   	0x02
#define LCD_EN   	0x04
#define LCD_BL   	0x08

#define LCD_CMD		0
#define LCD_DATA 	1

#define DEVICE_NAME	"my_lcd"
#define LCD_MAX_INPUT	127


enum commands string_to_command(const char *str);

static int lcd_create_char(struct i2c_client *client, u8 slot, const u8 glyph[8]);
static const char *lt_upper_utf8(const char *s);
static bool lcd_match_lt_char(const char *s, size_t len, u8 *lcd_code, size_t *used);

static ssize_t lcd_write_user(struct file *file, const char __user *buf, size_t count, loff_t *ppos);
static int lcd_open_user(struct inode *inode, struct file *file);
static int lcd_command_orchestrate(struct i2c_client *client, char *cmd_str, char *data, size_t data_len);

static int lcd_write_nibble(struct i2c_client *client, u8 nibble, u8 mode);
static int lcd_send_byte(struct i2c_client *client, u8 byte, u8 flags);
static int lcd_write_raw(struct i2c_client *client, u8 data);

static int lcd_set_cursor(struct i2c_client *client, const char *data, size_t data_len);
static int lcd_print(struct i2c_client *client, const char *data, size_t data_len);
static int lcd_command(struct i2c_client *client, u8 cmd);
static int lcd_repeat_command(struct i2c_client *client, const char *string_count, u8 cmd);
static int lcd_data(struct i2c_client *client, u8 data);

enum commands {
	CLEAR,
	HOME,
	SET_CURSOR,
	PRINT,
	DISPLAY_ON,
	DISPLAY_OFF,
	CURSOR_ON,
	CURSOR_OFF,
	CURSOR_BLINK,
	DISPLAY_LEFT,
	DISPLAY_RIGHT,
	BACKLIGHT_ON,
	BACKLIGHT_OFF,
	INVALID_COMMAND
};

struct lcd_dev {
	struct i2c_client *client;
	struct miscdevice miscdev;
	struct mutex lock;
	struct delayed_work scroll_work;
};

static const struct file_operations lcd_fops = {
	.owner = THIS_MODULE,
	.write = lcd_write_user,
	.open = lcd_open_user,
};

enum commands string_to_command(const char *str)
{
    if (strcmp(str, "clear") == 0) return CLEAR;
    if (strcmp(str, "home") == 0) return HOME;
    if (strcmp(str, "set_cursor") == 0) return SET_CURSOR;
    if (strcmp(str, "print") == 0) return PRINT;
    if (strcmp(str, "display_on") == 0) return DISPLAY_ON;
    if (strcmp(str, "display_off") == 0) return DISPLAY_OFF;
    if (strcmp(str, "cursor_on") == 0) return CURSOR_ON;
    if (strcmp(str, "cursor_off") == 0) return CURSOR_OFF;
    if (strcmp(str, "cursor_blink") == 0) return CURSOR_BLINK;
    if (strcmp(str, "display_left") == 0) return DISPLAY_LEFT;
    if (strcmp(str, "display_right") == 0) return DISPLAY_RIGHT;
    if (strcmp(str, "backlight_on") == 0) return BACKLIGHT_ON;
    if (strcmp(str, "backlight_off") == 0) return BACKLIGHT_OFF;

    return INVALID_COMMAND;
}

// LITHUANIAN CHAR MATCHIN

struct lcd_glyph {
	const char *utf8;
	u8 slot;
	u8 pattern[8];
};

static const struct lcd_glyph lt_glyphs[] = {
	{
		.utf8 = "Ą",
		.slot = 0,
		.pattern = { 0x04, 0x0A, 0x11, 0x1F, 0x11, 0x11, 0x02, 0x01 },
	},
	{
		.utf8 = "Č",
		.slot = 1,
		.pattern = { 0x0A, 0x04, 0x0E, 0x10, 0x10, 0x10, 0x0E, 0x00 },
	},
	{
		.utf8 = "Ę",
		.slot = 2,
		.pattern = { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F, 0x01 },
	},
	{
		.utf8 = "Ė",
		.slot = 3,
		.pattern = { 0x04, 0x00, 0x1F, 0x10, 0x1F, 0x10, 0x1F, 0x00 },
	},
	{
		.utf8 = "Į",
		.slot = 4,
		.pattern = { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E, 0x02 },
	},
	{
		.utf8 = "Š",
		.slot = 5,
		.pattern = { 0x0A, 0x04, 0x0F, 0x10, 0x0E, 0x01, 0x1E, 0x00 },
	},
	{
		.utf8 = "Ų",
		.slot = 6,
		.pattern = { 0x00, 0x11, 0x11, 0x11, 0x11, 0x13, 0x0D, 0x01 },
	},
	{
		.utf8 = "Ž",
		.slot = 7,
		.pattern = { 0x0A, 0x04, 0x1F, 0x02, 0x04, 0x08, 0x1F, 0x00 },
	},
};

static int lcd_create_char(struct i2c_client *client, u8 slot, const u8 glyph[8])
{
	int ret;

	if (slot > 7)
		return -EINVAL;

	ret = lcd_command(client, 0x40 | (slot << 3));
	if (ret < 0)
		return ret;

	for (int i = 0; i < 8; i++) {
		ret = lcd_data(client, glyph[i]);
		if (ret < 0)
			return ret;
	}

	return lcd_command(client, 0x80);
}

static const char *lt_upper_utf8(const char *s)
{
	if (memcmp(s, "ą", 2) == 0) return "Ą";
	if (memcmp(s, "č", 2) == 0) return "Č";
	if (memcmp(s, "ę", 2) == 0) return "Ę";
	if (memcmp(s, "ė", 2) == 0) return "Ė";
	if (memcmp(s, "į", 2) == 0) return "Į";
	if (memcmp(s, "š", 2) == 0) return "Š";
	if (memcmp(s, "ų", 2) == 0) return "Ų";
	if (memcmp(s, "ž", 2) == 0) return "Ž";

	return s;
}

static bool lcd_match_lt_char(const char *s, size_t len, u8 *lcd_code, size_t *used)
{
	size_t i;

	if (len >= 2 &&
	    (memcmp(s, "ū", 2) == 0 || memcmp(s, "Ū", 2) == 0)) {
		*lcd_code = 'U';
		*used = 2;
		return true;
	}

	s = lt_upper_utf8(s);

	for (i = 0; i < ARRAY_SIZE(lt_glyphs); i++) {
		size_t utf8_len = strlen(lt_glyphs[i].utf8);

		if (len >= utf8_len &&
		    memcmp(s, lt_glyphs[i].utf8, utf8_len) == 0) {
			*lcd_code = lt_glyphs[i].slot;
			*used = utf8_len;
			return true;
		}
	}

	return false;
}

// USER INPUT HANDLING

static int lcd_command_orchestrate(struct i2c_client *client, char *cmd_str, char *data, size_t data_len)
{
	enum commands cmd = string_to_command(cmd_str);

	switch (cmd) {
		case CLEAR:
			return lcd_command(client, 0x01);
		case HOME:
			return lcd_command(client, 0x02);
		case PRINT:
			return lcd_print(client, data, data_len);
		case SET_CURSOR:
			return lcd_set_cursor(client, data, data_len);
		case DISPLAY_ON:
			return lcd_command(client, 0x0C);
		case DISPLAY_OFF:
			return lcd_command(client, 0x08);
		case CURSOR_ON:
			return lcd_command(client, 0x0E);
		case CURSOR_OFF:
			return lcd_command(client, 0x0C);
		case CURSOR_BLINK:
			return lcd_command(client, 0x0F);
		case DISPLAY_LEFT: {
			if (data)
				return lcd_repeat_command(client, data, 0x18);
			return lcd_command(client, 0x18);
		}
		case DISPLAY_RIGHT: {
			if (data)
				return lcd_repeat_command(client, data, 0x1C);
			return lcd_command(client, 0x1C);
		}
		case BACKLIGHT_ON:
			return i2c_smbus_write_byte(client, LCD_BL);
		case BACKLIGHT_OFF:
			return i2c_smbus_write_byte(client, 0x00);
		default:
			pr_alert("Invalid command: (%s)\n", cmd_str);
			return -INVALID_COMMAND;
	}
}

static int lcd_open_user(struct inode *inode, struct file *file)
{
	struct miscdevice *mdev = file->private_data;
	struct lcd_dev *lcd = container_of(mdev, struct lcd_dev, miscdev);

	file->private_data = lcd;

	return 0;
}

static ssize_t lcd_write_user(struct file *file, const char __user *buf, size_t count, loff_t *ppos)
{
	struct lcd_dev *lcd = file->private_data;
	char *kbuf;
	size_t len;
	int ret = 0;
	char *colon;

	if (!lcd || !lcd->client)
		return -ENODEV;

	len = min_t(size_t, count, LCD_MAX_INPUT);

	kbuf = memdup_user_nul(buf, len);
	if (IS_ERR(kbuf))
		return PTR_ERR(kbuf);

	if (len > 0 && kbuf[len - 1] == '\n')
		kbuf[--len] = '\0';

	mutex_lock(&lcd->lock);

	colon = strchr(kbuf, ':');
	if (colon) {
		*colon = '\0';
		ret = lcd_command_orchestrate(lcd->client, kbuf, colon + 1, strlen(colon + 1));
	} else {
		ret = lcd_command_orchestrate(lcd->client, kbuf, NULL, 0);
	}

	mutex_unlock(&lcd->lock);
	kfree(kbuf);

	return ret < 0 ? ret : count;
}

// DISPLAY SCROLL WORKER

static void scroll_worker(struct work_struct *work)
{
	struct delayed_work *dwork = to_delayed_work(work);
	struct lcd_dev *data = container_of(dwork, struct lcd_dev, scroll_work);

	mutex_lock(&data->lock);

	lcd_command(data->client, 0x18);

	schedule_delayed_work(&data->scroll_work, secs_to_jiffies(1));

	mutex_unlock(&data->lock);
}

// MODE WRAPPERS

static int lcd_set_cursor(struct i2c_client *client, const char *data, size_t data_len)
{
	if (!data || data_len < 2)
		return -EINVAL;

	int row, col;
	if (sscanf(data, "%d,%d", &row, &col) != 2)
		return -EINVAL;

	if (row < 0 || row > 1)
		return -EINVAL;

	if (col < 0 || col > 40)
		return -EINVAL;

	static const u8 row_offsets[] = { 0x00, 0x40 };
	return lcd_command(client, 0x80 | (row_offsets[row] + col));
}

static int lcd_print(struct i2c_client *client, const char *data, size_t data_len) 
{
	struct lcd_dev *lcd = i2c_get_clientdata(client);

	int ret = 0;

	size_t i = 0;

	while (i < data_len) {
		u8 data_byte;
		size_t used;

		if (i == 16) {
			ret = lcd_set_cursor(client, "1,0", 3);
			if (ret < 0) {
				pr_err("Failed to set cursor to newline\n");
				return ret;
			}
		}

		if (i == 32) {
			ret = lcd_set_cursor(client, "0,16", 3);
			if (ret < 0) {
				pr_err("Failed to set cursor to newline\n");
				return ret;
			}
		}

		if (i == 48) {
			ret = lcd_set_cursor(client, "1,16", 3);
			if (ret < 0) {
				pr_err("Failed to set cursor to newline\n");
				return ret;
			}
		}

		if (i == 64) {
			ret = lcd_set_cursor(client, "0,32", 3);
			if (ret < 0) {
				pr_err("Failed to set cursor to newline\n");
				return ret;
			}
		}

		if (i == 72) {
			ret = lcd_set_cursor(client, "1,32", 3);
			if (ret < 0) {
				pr_err("Failed to set cursor to newline\n");
				return ret;
			}
		}
	
		if (lcd_match_lt_char(&data[i], data_len - i, &data_byte, &used)) {
			i += used;
		} else {
			data_byte = (u8)data[i];
			i++;
		}

		ret = lcd_data(client, data_byte);
		if (ret < 0) {
			pr_err("Failed to send data to LCD\n");
			return ret;
		}
	}

	schedule_delayed_work(&lcd->scroll_work, 2);

	return 0;
}

static int lcd_repeat_command(struct i2c_client *client, const char *string_count, u8 cmd)
{
	int ret = 0;

	int count;
	if (sscanf(string_count, "%d", &count) != 1)
		return -EINVAL;

	for (int i = 0; i < count; i++) {
		ret = lcd_command(client, cmd);
		if (ret < 0) {
			pr_err("Failed to perform repeat LCD cmd %u\n", cmd);
			return ret;
		}
	}
	
	return ret;
}

static int lcd_command(struct i2c_client *client, u8 cmd)
{
	int ret = lcd_send_byte(client, cmd, LCD_CMD); 

	if (cmd == 0x01 || cmd == 0x02)
		msleep(2);

	return ret;
}

static int lcd_data(struct i2c_client *client, u8 data)
{
	int ret = lcd_send_byte(client, data, LCD_DATA); 
	return ret;
}

// LCD I2C write implementation

static int lcd_write_nibble(struct i2c_client *client, u8 nibble, u8 mode)
{
	u8 data = ((nibble & 0x0F) << 4) | LCD_BL;

	if (mode == LCD_DATA)
		data |= LCD_RS;

	data &= ~LCD_RW;

	return lcd_write_raw(client, data);
}

static int lcd_write_raw(struct i2c_client *client, u8 data)
{
	int ret;

	ret = i2c_smbus_write_byte(client, data | LCD_EN);
	if (ret < 0)
		return ret;

	udelay(1);

	ret = i2c_smbus_write_byte(client, data & ~LCD_EN);
	if (ret < 0)
		return ret;

	udelay(50);

	return 0;
}

static int lcd_send_byte(struct i2c_client *client, u8 byte, u8 flags)
{
	int ret;

	ret = lcd_write_nibble(client, byte >> 4, flags);
	if (ret < 0)
		return ret;

	ret = lcd_write_nibble(client, byte & 0x0F, flags);
	if (ret < 0)
		return ret;

	return 0;
}

// INITIALIZATION

static int lcd_load_lt_glyphs(struct i2c_client *client)
{
	int ret;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(lt_glyphs); i++) {
		ret = lcd_create_char(client, lt_glyphs[i].slot, lt_glyphs[i].pattern);
		if (ret < 0)
			return ret;
	}

	return 0;
}

static int lcd_hw_init(struct i2c_client *client)
{
	int ret;

	msleep(50);

	// HD44780 4 bit init sequence
	ret = lcd_write_nibble(client, 0x03, LCD_CMD);
	if (ret < 0) 
		return ret;
	msleep(5);

	ret = lcd_write_nibble(client, 0x03, LCD_CMD);
	if (ret < 0) 
		return ret;
	msleep(5);

	ret = lcd_write_nibble(client, 0x03, LCD_CMD);
	if (ret < 0) 
		return ret;
	udelay(150);

	ret = lcd_write_nibble(client, 0x02, LCD_CMD);
	if (ret < 0) 
		return ret;
	udelay(150);

	ret = lcd_command(client, 0x28);
	if (ret < 0) 
		return ret;
	ret = lcd_command(client, 0x0C);
	if (ret < 0) 
		return ret;
	ret = lcd_command(client, 0x06);
	if (ret < 0) 
		return ret;
	ret = lcd_command(client, 0x01);
	if (ret < 0) 
		return ret;

	ret = lcd_load_lt_glyphs(client);
	if (ret < 0)
		return ret;

	return 0;
}

static int lcd_probe(struct i2c_client *client)
{
	int ret;
	struct lcd_dev *lcd;

	lcd = devm_kzalloc(&client->dev, sizeof(*lcd), GFP_KERNEL);
	if (!lcd) {
		pr_err("Failed to allocate data for dev\n");
		return -ENOMEM;
	}

	lcd->client = client;
	mutex_init(&lcd->lock);
	i2c_set_clientdata(client, lcd);
	INIT_DELAYED_WORK(&lcd->scroll_work, scroll_worker);

	const char *label;
	if (!of_property_read_string(client->dev.of_node, "label", &label)) {
		lcd->miscdev.name = label;
		pr_info("LCD label set from dt (%s)\n", label);
	} else {
		lcd->miscdev.name = DEVICE_NAME;
		pr_info("LCD label set default (%s)\n", DEVICE_NAME);
	}

	lcd->miscdev.minor = MISC_DYNAMIC_MINOR;
	lcd->miscdev.fops = &lcd_fops;
	lcd->miscdev.parent = &client->dev;

	ret = lcd_hw_init(client);
	if (ret) {
		dev_err(&client->dev, "Failed to initialized LCD display device (%s): error %d\n", lcd->miscdev.name, ret);
		return ret;
	}

	ret = misc_register(&lcd->miscdev);
	if (ret) {
		dev_err(&client->dev, "Failed to register /dev/%s: error %d\n", lcd->miscdev.name, ret);
		return ret;
	}

	return 0;
}

static void lcd_remove(struct i2c_client *client)
{
	struct lcd_dev *lcd = i2c_get_clientdata(client);
	misc_deregister(&lcd->miscdev);
}

static const struct of_device_id lcd_matchtable[] = {
	{ .compatible = "myvendor,my-lcd" },
	{ }
};
MODULE_DEVICE_TABLE(of, lcd_matchtable);

static struct i2c_driver lcd_driver = {
	.driver = {
		.name	= DEVICE_NAME,
		.of_match_table	= lcd_matchtable,
	},
	.probe		= lcd_probe,
	.remove		= lcd_remove
};

module_i2c_driver(lcd_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Driver to control LCD screen over i2c");

