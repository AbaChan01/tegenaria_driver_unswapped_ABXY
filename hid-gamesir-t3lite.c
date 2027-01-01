// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * HID driver for the GameSir T3 Lite ("Tegenaria Lite") in XInput mode.
 *
 * The pad exposes two USB interfaces:
 *   0 - Xbox 360 compatible, handled by xpad, knows nothing about the paddles
 *   1 - HID: keyboard + mouse + vendor collection
 *
 * The vendor collection continuously streams input report 0x10, which is a
 * complete Xbox 360 style packet followed by the extra buttons:
 *
 *   [0]      report id, 0x10
 *   [1]      0x14
 *   [2]      d-pad, start, back, stick clicks
 *   [3]      shoulders, guide, face buttons
 *   [4] [5]  left / right trigger, 0..255
 *   [6..13]  LX, LY, RX, RY, signed 16 bit little endian, Y grows upwards
 *   [14]     0x02 share, 0x04 left paddle, 0x08 right paddle
 *
 * This driver turns it into one gamepad that includes the paddles. Rumble is
 * only known to work through interface 0, so it is sent to its OUT endpoint.
 *
 * The firmware resets the pad about two seconds after connecting unless the
 * host reads interface 0. xpad only does that while its input device is open,
 * so an input handler keeps that device open for as long as we are loaded.
 */

#include <linux/bits.h>
#include <linux/hid.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#define USB_VENDOR_ID_GAMESIR		0x3537
#define USB_DEVICE_ID_T3_LITE_XINPUT	0x1093

#define T3_REPORT_ID			0x10
#define T3_REPORT_MIN_SIZE		15
#define T3_REPORT_MAGIC			0x14

#define T3_XINPUT_INTERFACE		0
#define T3_RUMBLE_TIMEOUT_MS		100

struct t3_button {
	u8 offset;
	u8 mask;
	u16 code;
};

static const struct t3_button t3_buttons[] = {
	{  2, BIT(4), BTN_START },
	{  2, BIT(5), BTN_SELECT },
	{  2, BIT(6), BTN_THUMBL },
	{  2, BIT(7), BTN_THUMBR },
	{  3, BIT(0), BTN_TL },
	{  3, BIT(1), BTN_TR },
	{  3, BIT(2), BTN_MODE },
	/* The pad reports A/B and X/Y NOT swapped relative to its button labels */
	{  3, BIT(4), BTN_A },
	{  3, BIT(5), BTN_B },
	{  3, BIT(6), BTN_X },
	{  3, BIT(7), BTN_Y },
	{ 14, BIT(1), KEY_RECORD },	/* same code xpad uses for Share */
	{ 14, BIT(2), BTN_GRIPL },
	{ 14, BIT(3), BTN_GRIPR },
};

struct t3_device {
	struct hid_device *hdev;
	struct input_dev *input;

	struct usb_device *udev;
	unsigned int rumble_pipe;	/* 0 if rumble is unavailable */
	struct work_struct rumble_work;
	spinlock_t rumble_lock;		/* protects strong and weak */
	u8 strong;
	u8 weak;
};

static int t3_raw_event(struct hid_device *hdev, struct hid_report *report,
			u8 *data, int size)
{
	struct t3_device *t3 = hid_get_drvdata(hdev);
	struct input_dev *input = t3->input;
	int i;

	if (report->id != T3_REPORT_ID || size < T3_REPORT_MIN_SIZE ||
	    data[1] != T3_REPORT_MAGIC)
		return 0;

	for (i = 0; i < ARRAY_SIZE(t3_buttons); i++)
		input_report_key(input, t3_buttons[i].code,
				 data[t3_buttons[i].offset] & t3_buttons[i].mask);

	input_report_abs(input, ABS_HAT0X,
			 !!(data[2] & BIT(3)) - !!(data[2] & BIT(2)));
	input_report_abs(input, ABS_HAT0Y,
			 !!(data[2] & BIT(1)) - !!(data[2] & BIT(0)));

	input_report_abs(input, ABS_Z, data[4]);
	input_report_abs(input, ABS_RZ, data[5]);

	/* ~ flips the Y axes without overflowing on -32768 */
	input_report_abs(input, ABS_X, (s16)get_unaligned_le16(&data[6]));
	input_report_abs(input, ABS_Y, ~(s16)get_unaligned_le16(&data[8]));
	input_report_abs(input, ABS_RX, (s16)get_unaligned_le16(&data[10]));
	input_report_abs(input, ABS_RY, ~(s16)get_unaligned_le16(&data[12]));

	input_sync(input);
	return 0;
}

/* The pad is only polled while the HID device is open. */
static int t3_input_open(struct input_dev *input)
{
	struct t3_device *t3 = input_get_drvdata(input);

	return hid_hw_open(t3->hdev);
}

static void t3_input_close(struct input_dev *input)
{
	struct t3_device *t3 = input_get_drvdata(input);

	hid_hw_close(t3->hdev);
}

static void t3_rumble_work(struct work_struct *work)
{
	struct t3_device *t3 = container_of(work, struct t3_device, rumble_work);
	u8 packet[8] = { 0x00, sizeof(packet) };
	unsigned long flags;
	u8 *buf;
	int ret;

	spin_lock_irqsave(&t3->rumble_lock, flags);
	packet[3] = t3->strong;
	packet[4] = t3->weak;
	spin_unlock_irqrestore(&t3->rumble_lock, flags);

	/* USB transfers need a DMA capable buffer */
	buf = kmemdup(packet, sizeof(packet), GFP_KERNEL);
	if (!buf)
		return;

	ret = usb_interrupt_msg(t3->udev, t3->rumble_pipe, buf, sizeof(packet),
				NULL, T3_RUMBLE_TIMEOUT_MS);
	if (ret)
		hid_dbg(t3->hdev, "rumble failed: %d\n", ret);

	kfree(buf);
}

/* Called in atomic context, hence the work item. */
static int t3_play_effect(struct input_dev *input, void *data,
			  struct ff_effect *effect)
{
	struct t3_device *t3 = input_get_drvdata(input);
	unsigned long flags;

	if (effect->type != FF_RUMBLE)
		return 0;

	spin_lock_irqsave(&t3->rumble_lock, flags);
	t3->strong = effect->u.rumble.strong_magnitude >> 8;
	t3->weak = effect->u.rumble.weak_magnitude >> 8;
	spin_unlock_irqrestore(&t3->rumble_lock, flags);

	schedule_work(&t3->rumble_work);
	return 0;
}

static void t3_find_rumble_pipe(struct t3_device *t3)
{
	struct usb_endpoint_descriptor *ep;
	struct usb_interface *intf;

	intf = usb_ifnum_to_if(t3->udev, T3_XINPUT_INTERFACE);
	if (!intf || usb_find_int_out_endpoint(intf->cur_altsetting, &ep)) {
		hid_warn(t3->hdev, "no XInput OUT endpoint, rumble disabled\n");
		return;
	}

	t3->rumble_pipe = usb_sndintpipe(t3->udev, usb_endpoint_num(ep));
}

static int t3_create_input(struct t3_device *t3)
{
	struct hid_device *hdev = t3->hdev;
	struct input_dev *input;
	int i, ret;

	input = input_allocate_device();
	if (!input)
		return -ENOMEM;

	input->name = "GameSir T3 Lite";
	input->phys = hdev->phys;
	input->uniq = hdev->uniq;
	input->id.bustype = hdev->bus;
	input->id.vendor = hdev->vendor;
	input->id.product = hdev->product;
	input->id.version = hdev->version;
	input->dev.parent = &hdev->dev;
	input->open = t3_input_open;
	input->close = t3_input_close;
	input_set_drvdata(input, t3);

	for (i = 0; i < ARRAY_SIZE(t3_buttons); i++)
		input_set_capability(input, EV_KEY, t3_buttons[i].code);

	/* Same ranges, fuzz and flat as xpad */
	input_set_abs_params(input, ABS_X, -32768, 32767, 16, 128);
	input_set_abs_params(input, ABS_Y, -32768, 32767, 16, 128);
	input_set_abs_params(input, ABS_RX, -32768, 32767, 16, 128);
	input_set_abs_params(input, ABS_RY, -32768, 32767, 16, 128);
	input_set_abs_params(input, ABS_Z, 0, 255, 0, 0);
	input_set_abs_params(input, ABS_RZ, 0, 255, 0, 0);
	input_set_abs_params(input, ABS_HAT0X, -1, 1, 0, 0);
	input_set_abs_params(input, ABS_HAT0Y, -1, 1, 0, 0);

	if (t3->rumble_pipe) {
		input_set_capability(input, EV_FF, FF_RUMBLE);
		ret = input_ff_create_memless(input, NULL, t3_play_effect);
		if (ret)
			goto err_free;
	}

	t3->input = input;
	ret = input_register_device(input);
	if (ret)
		goto err_free;

	return 0;

err_free:
	input_free_device(input);
	return ret;
}

static int t3_probe(struct hid_device *hdev, const struct hid_device_id *id)
{
	struct hid_report *report;
	struct t3_device *t3;
	int ret;

	if (!hid_is_usb(hdev))
		return -EINVAL;

	t3 = devm_kzalloc(&hdev->dev, sizeof(*t3), GFP_KERNEL);
	if (!t3)
		return -ENOMEM;

	t3->hdev = hdev;
	t3->udev = interface_to_usbdev(to_usb_interface(hdev->dev.parent));
	spin_lock_init(&t3->rumble_lock);
	INIT_WORK(&t3->rumble_work, t3_rumble_work);
	hid_set_drvdata(hdev, t3);

	ret = hid_parse(hdev);
	if (ret)
		return dev_err_probe(&hdev->dev, ret, "parse failed\n");

	report = hdev->report_enum[HID_INPUT_REPORT].report_id_hash[T3_REPORT_ID];
	if (!report || hid_report_len(report) < T3_REPORT_MIN_SIZE)
		return dev_err_probe(&hdev->dev, -ENODEV,
				     "gamepad report not found\n");

	/* Keeps the keyboard and mouse nodes hid-generic would create */
	ret = hid_hw_start(hdev, HID_CONNECT_DEFAULT);
	if (ret)
		return dev_err_probe(&hdev->dev, ret, "hw start failed\n");

	t3_find_rumble_pipe(t3);

	/* The HID core delivers no reports until probe() has returned */
	ret = t3_create_input(t3);
	if (ret) {
		hid_hw_stop(hdev);
		return dev_err_probe(&hdev->dev, ret,
				     "cannot register gamepad\n");
	}

	return 0;
}

static void t3_remove(struct hid_device *hdev)
{
	struct t3_device *t3 = hid_get_drvdata(hdev);

	/*
	 * The HID core has already stopped report delivery. Unregistering
	 * stops running effects, so let that last "motors off" go out.
	 */
	input_unregister_device(t3->input);
	flush_work(&t3->rumble_work);
	disable_work_sync(&t3->rumble_work);
	hid_hw_stop(hdev);
}

static const struct hid_device_id t3_devices[] = {
	{ HID_USB_DEVICE(USB_VENDOR_ID_GAMESIR, USB_DEVICE_ID_T3_LITE_XINPUT) },
	{ }
};
MODULE_DEVICE_TABLE(hid, t3_devices);

static struct hid_driver t3_driver = {
	.name = "gamesir-t3lite",
	.id_table = t3_devices,
	.probe = t3_probe,
	.remove = t3_remove,
	.raw_event = t3_raw_event,
};

/* Only xpad's device: ours and the keyboard/mouse node sit on the HID bus. */
static bool t3_keepalive_match(struct input_handler *handler,
			       struct input_dev *dev)
{
	struct device *parent = dev->dev.parent;

	return parent && parent->bus && !strcmp(parent->bus->name, "usb");
}

static int t3_keepalive_connect(struct input_handler *handler,
				struct input_dev *dev,
				const struct input_device_id *id)
{
	struct input_handle *handle;
	int ret;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "gamesir-t3lite-keepalive";

	ret = input_register_handle(handle);
	if (ret)
		goto err_free;

	ret = input_open_device(handle);
	if (ret)
		goto err_unregister;

	return 0;

err_unregister:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return ret;
}

static void t3_keepalive_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

/* The events themselves are of no interest, interface 1 has them all. */
static void t3_keepalive_event(struct input_handle *handle, unsigned int type,
			       unsigned int code, int value)
{
}

static const struct input_device_id t3_keepalive_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_BUS |
			 INPUT_DEVICE_ID_MATCH_VENDOR |
			 INPUT_DEVICE_ID_MATCH_PRODUCT,
		.bustype = BUS_USB,
		.vendor = USB_VENDOR_ID_GAMESIR,
		.product = USB_DEVICE_ID_T3_LITE_XINPUT,
	},
	{ }
};

static struct input_handler t3_keepalive_handler = {
	.name = "gamesir-t3lite-keepalive",
	.id_table = t3_keepalive_ids,
	.match = t3_keepalive_match,
	.connect = t3_keepalive_connect,
	.disconnect = t3_keepalive_disconnect,
	.event = t3_keepalive_event,
};

static int __init t3_init(void)
{
	int ret;

	ret = input_register_handler(&t3_keepalive_handler);
	if (ret)
		return ret;

	ret = hid_register_driver(&t3_driver);
	if (ret)
		input_unregister_handler(&t3_keepalive_handler);

	return ret;
}
module_init(t3_init);

static void __exit t3_exit(void)
{
	hid_unregister_driver(&t3_driver);
	input_unregister_handler(&t3_keepalive_handler);
}
module_exit(t3_exit);

MODULE_DESCRIPTION("GameSir T3 Lite gamepad with rear paddles");
MODULE_LICENSE("GPL");
