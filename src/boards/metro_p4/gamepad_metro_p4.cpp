// SPDX-FileCopyrightText: 2026 John Park for Adafruit Industries
//
// SPDX-License-Identifier: MIT

// hal_gamepad_* for ESP32-P4: HID gamepads (DualSense / Edge, DualShock 4,
// generic), wired Xbox 360 (XInput), keyboards and mice (boot protocol), on the
// high-speed OTG host port, directly or through hubs, using ESP-IDF's USB
// host library. Hub support is enabled in the project sdkconfig. The port runs
// at full speed at most: the library has no transaction translator, so behind a
// high-speed hub it refuses the slower devices, which most keyboards and
// controllers are. See full_speed_only().
//
// Two FreeRTOS tasks:
//   usb_lib     runs usb_host_lib_handle_events() -- enumeration, hubs
//   usb_client  our client: opens new devices, finds a HID interface with an
//               interrupt IN endpoint, fetches the HID report descriptor,
//               hands it to the decoder, then keeps one IN transfer queued.
// A Bluetooth controller (src/input/bt_gamepad) takes a player slot like a USB
// one; usb_client hands it out.
// Device setup and teardown happen in the client task's loop, never inside
// a callback, because they block on the same event pump the callbacks
// come from.

#include "hal/rm_hal_gamepad.h"
#include "boards/board_config.h"
#include "input/bt_gamepad.h"
#include "input/rm_keyboard.h"
#include "input/usb_gamepad_decode.h"

#include <stdarg.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_dwc_ll.h"
#include "soc/usb_utmi_struct.h"
#include "usb/usb_host.h"
#include "usb/usb_helpers.h"

static inline uint32_t gp_millis(void) {
	return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

#define HID_DESC_TYPE_HID 0x21
#define HID_DESC_TYPE_REPORT 0x22
#define MAX_REPORT_DESC 1024  // the DualShock 4's is ~500 bytes

typedef struct {
	bool used;
	bool closing;
	bool bt;  // the Bluetooth controller's: no USB device behind it
	uint32_t bt_reports;  // Bluetooth's report count when it got the slot
	usb_device_handle_t dev;
	uint8_t addr;
	uint8_t iface;
	uint8_t ep_in;
	uint8_t ep_out;  // XInput: the LED and rumble endpoint
	bool xinput;
	bool keyboard;
	uint16_t mps;
	uint16_t report_desc_len;
	usb_transfer_t* xfer_in;
	usb_transfer_t* xfer_ctrl;
	usb_transfer_t* xfer_out;
	volatile bool in_busy;
	volatile bool ctrl_busy;
	volatile bool out_busy;
	uint32_t close_start_ms;
	usb_pad_layout_t layout;
	hal_gamepad_state_t st;  // guarded by s_lock
} pad_t;

// A mouse. Its device may be a keyboard's too (pad_t with the same `dev`).
typedef struct {
	bool used;
	bool closing;
	usb_device_handle_t dev;
	uint8_t iface;
	uint8_t ep_in;
	uint16_t mps;
	usb_transfer_t* xfer_in;
	usb_transfer_t* xfer_ctrl;
	volatile bool in_busy;
	volatile bool ctrl_busy;
	uint32_t close_start_ms;
	uint8_t buttons;  // held; guarded by s_lock
} mouse_t;

static mouse_t s_mice[2];
static int s_mouse_dx, s_mouse_dy;  // of all mice since hal_mouse_take(); guarded by s_lock
static uint8_t s_mouse_pressed;     // the same

static pad_t s_pads[HAL_GAMEPAD_MAX];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static usb_host_client_handle_t s_client = NULL;
static hal_gamepad_log_fn s_log = NULL;
static char s_err[64] = "not initialised";

// New/gone events are queued by the callback and handled in the task loop.
// Both run in the usb_client task (callbacks fire inside
// usb_host_client_handle_events), so no locking is needed here.
#define PENDING_MAX 8
static uint8_t s_new_addrs[PENDING_MAX];
static int s_new_count = 0;
static usb_device_handle_t s_gone[PENDING_MAX];
static int s_gone_count = 0;

static void logf_(const char* fmt, ...) {
	if (!s_log) return;
	char line[160];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	s_log(line);
}

static void ascii_from_usb_str(const usb_str_desc_t* sd, char* out, size_t n) {
	out[0] = 0;
	if (!sd || sd->bLength < 2) return;
	size_t chars = (sd->bLength - 2) / 2, j = 0;
	for (size_t i = 0; i < chars && j + 1 < n; i++) {
		uint16_t c = sd->wData[i];
		out[j++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
	}
	out[j] = 0;
}

static const char* speed_name(usb_speed_t s) {
	switch (s) {
		case USB_SPEED_LOW: return "low";
		case USB_SPEED_FULL: return "full";
		case USB_SPEED_HIGH: return "high";
		default: return "?";
	}
}

// ---- callbacks (run inside usb_host_client_handle_events) --------------------

static void client_event_cb(const usb_host_client_event_msg_t* msg, void* arg) {
	(void)arg;
	if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
		if (s_new_count < PENDING_MAX) s_new_addrs[s_new_count++] = msg->new_dev.address;
	} else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
		if (s_gone_count < PENDING_MAX) s_gone[s_gone_count++] = msg->dev_gone.dev_hdl;
	}
}

static void in_done_cb(usb_transfer_t* x) {
	pad_t* p = (pad_t*)x->context;
	if (x != p->xfer_in) return;  // stale callback on a leaked/reused transfer
	p->in_busy = false;
	if (x->status == USB_TRANSFER_STATUS_COMPLETED) {
		uint32_t buttons = 0;
		bool ok =
			p->st.supported && usb_pad_decode(&p->layout, x->data_buffer, (uint16_t)x->actual_num_bytes, &buttons);
		uint16_t n = (uint16_t)x->actual_num_bytes;
		if (n > HAL_GAMEPAD_REPORT_MAX) n = HAL_GAMEPAD_REPORT_MAX;
		portENTER_CRITICAL(&s_lock);
		if (ok) p->st.buttons = buttons;
		if (p->keyboard) rm_keyboard_decode(x->data_buffer, n, &p->st.keys);
		memcpy(p->st.report, x->data_buffer, n);
		p->st.report_len = n;
		p->st.report_count++;
		portEXIT_CRITICAL(&s_lock);
	} else if (x->status == USB_TRANSFER_STATUS_NO_DEVICE || x->status == USB_TRANSFER_STATUS_CANCELED) {
		return;  // device going away; teardown happens in the task loop
	} else {
		logf_("[usb] slot %d: IN transfer status %d", (int)(p - s_pads), (int)x->status);
		if (x->status == USB_TRANSFER_STATUS_STALL) {
			// Do not immediately resubmit: clearing the host pipe does not clear
			// the controller's endpoint halt. Leave recovery to device teardown.
			return;
		}
	}
	if (!p->closing && p->dev && usb_host_transfer_submit(x) == ESP_OK) p->in_busy = true;
}

static void start_in(pad_t* p);

static void out_done_cb(usb_transfer_t* x) {
	pad_t* p = (pad_t*)x->context;
	if (x != p->xfer_out) return;
	p->out_busy = false;
}

// XInput: the ring's LED command, 01 03 <pattern>; 06-09 light quadrant 1-4
// steadily (the controller flashes all four until a host sends one).
static void xinput_set_led(pad_t* p, int slot) {
	if (!p->ep_out || !p->xfer_out || p->out_busy) return;
	uint8_t* b = p->xfer_out->data_buffer;
	b[0] = 0x01;
	b[1] = 0x03;
	b[2] = (uint8_t)(0x06 + (slot & 3));
	p->xfer_out->device_handle = p->dev;
	p->xfer_out->bEndpointAddress = p->ep_out;
	p->xfer_out->num_bytes = 3;
	p->xfer_out->callback = out_done_cb;
	p->xfer_out->context = p;
	if (usb_host_transfer_submit(p->xfer_out) == ESP_OK) p->out_busy = true;
	else logf_("[usb] slot %d: could not send the XInput LED command", slot);
}

// SET_PROTOCOL is through. A keyboard that refused it most likely sends the
// boot report anyway, so go on either way.
static void keyboard_ready_cb(usb_transfer_t* x) {
	pad_t* p = (pad_t*)x->context;
	if (x != p->xfer_ctrl) return;
	p->ctrl_busy = false;
	if (p->closing) return;
	if (x->status != USB_TRANSFER_STATUS_COMPLETED)
		logf_("[usb] slot %d: keyboard refused the boot protocol (status %d)", (int)(p - s_pads), (int)x->status);
	start_in(p);
}

static void mouse_in_done_cb(usb_transfer_t* x) {
	mouse_t* m = (mouse_t*)x->context;
	if (x != m->xfer_in) return;  // as in in_done_cb()
	m->in_busy = false;
	if (x->status == USB_TRANSFER_STATUS_COMPLETED) {
		if (x->actual_num_bytes >= 3) {  // buttons, x, y; then perhaps a wheel
			const uint8_t* r = x->data_buffer;
			portENTER_CRITICAL(&s_lock);
			m->buttons = r[0] & 7;
			s_mouse_pressed |= m->buttons;
			s_mouse_dx += (int8_t)r[1];
			s_mouse_dy += (int8_t)r[2];
			portEXIT_CRITICAL(&s_lock);
		}
	} else if (x->status == USB_TRANSFER_STATUS_NO_DEVICE || x->status == USB_TRANSFER_STATUS_CANCELED) {
		return;
	} else {
		logf_("[usb] mouse: IN transfer status %d", (int)x->status);
		if (x->status == USB_TRANSFER_STATUS_STALL) return;  // as in in_done_cb()
	}
	if (!m->closing && m->dev && usb_host_transfer_submit(x) == ESP_OK) m->in_busy = true;
}

static void mouse_start_in(mouse_t* m) {
	m->xfer_in->device_handle = m->dev;
	m->xfer_in->bEndpointAddress = m->ep_in;
	m->xfer_in->num_bytes = m->mps;
	m->xfer_in->callback = mouse_in_done_cb;
	m->xfer_in->context = m;
	if (usb_host_transfer_submit(m->xfer_in) == ESP_OK) m->in_busy = true;
	else logf_("[usb] mouse: could not start IN transfers");
}

static void mouse_ready_cb(usb_transfer_t* x) {
	mouse_t* m = (mouse_t*)x->context;
	if (x != m->xfer_ctrl) return;
	m->ctrl_busy = false;
	if (m->closing) return;
	if (x->status != USB_TRANSFER_STATUS_COMPLETED)
		logf_("[usb] mouse: refused the boot protocol (status %d)", (int)x->status);
	mouse_start_in(m);
}

static void ctrl_done_cb(usb_transfer_t* x) {
	pad_t* p = (pad_t*)x->context;
	if (x != p->xfer_ctrl) return;
	p->ctrl_busy = false;
	if (p->closing) return;
	const uint8_t* desc = NULL;
	uint16_t len = 0;
	if (x->status == USB_TRANSFER_STATUS_COMPLETED && x->actual_num_bytes > USB_SETUP_PACKET_SIZE) {
		desc = x->data_buffer + USB_SETUP_PACKET_SIZE;
		len = (uint16_t)(x->actual_num_bytes - USB_SETUP_PACKET_SIZE);
	} else {
		logf_("[usb] slot %d: report descriptor read failed (status %d)", (int)(p - s_pads), (int)x->status);
	}
	usb_pad_kind_t kind = usb_pad_layout_init(&p->layout, p->st.vid, p->st.pid, desc, len);
	portENTER_CRITICAL(&s_lock);
	p->st.supported = (kind != USB_PAD_UNSUPPORTED);
	p->st.kind = kind == USB_PAD_DUALSHOCK4  ? "DualShock 4"
	             : kind == USB_PAD_DUALSENSE ? "DualSense"
	             : kind == USB_PAD_GENERIC   ? "generic HID"
	                                         : "unsupported";
	portEXIT_CRITICAL(&s_lock);
	logf_("[usb] slot %d: report descriptor %u bytes -> %s (%s)", (int)(p - s_pads), len, p->st.kind,
	      p->layout.name ? p->layout.name : "-");

	start_in(p);
}

// Keeps one IN transfer queued from here on (in_done_cb resubmits it).
// Started for unsupported pads too, so the self-test can show raw reports.
static void start_in(pad_t* p) {
	if (!p || p->closing || !p->dev || !p->xfer_in) return;
	p->xfer_in->device_handle = p->dev;
	p->xfer_in->bEndpointAddress = p->ep_in;
	p->xfer_in->num_bytes = p->mps;
	p->xfer_in->callback = in_done_cb;
	p->xfer_in->context = p;
	if (usb_host_transfer_submit(p->xfer_in) == ESP_OK) p->in_busy = true;
	else logf_("[usb] slot %d: could not start IN transfers", (int)(p - s_pads));
}

// ---- setup / teardown (task loop) ---------------------------------------------

// Makes a SET_PROTOCOL request, for the reports that every keyboard and mouse has.
static void boot_protocol(usb_device_handle_t dev, usb_transfer_t* x, int iface, usb_transfer_cb_t done, void* arg) {
	usb_setup_packet_t* sp = (usb_setup_packet_t*)x->data_buffer;
	sp->bmRequestType = 0x21;  // host-to-device, class, interface
	sp->bRequest = 0x0B;       // SET_PROTOCOL
	sp->wValue = 0;            // boot
	sp->wIndex = (uint16_t)iface;
	sp->wLength = 0;
	x->device_handle = dev;
	x->bEndpointAddress = 0;
	x->num_bytes = USB_SETUP_PACKET_SIZE;
	x->callback = done;
	x->context = arg;
}

// The controller or keyboard in a device. False: there is none, or it can't be used.
static bool open_pad(usb_device_handle_t dev, uint8_t addr, const usb_device_desc_t* dd, const usb_config_desc_t* cd,
                     const char* product) {
	// First HID interface (alt 0) with an interrupt IN endpoint, or an
	// XInput one (Xbox 360 wired: vendor class 0xFF, subclass 0x5D, protocol
	// 0x01; its other interfaces, headset and security, are skipped). A boot
	// keyboard says so in its interface (subclass 1, protocol 1). A boot
	// mouse (protocol 2) is for open_mouse().
	int off = 0;
	const usb_standard_desc_t* d = (const usb_standard_desc_t*)cd;
	int iface = -1, ep_in = -1, ep_out = 0, mps = 0, rlen = 0, cur_iface = -1;
	bool cur_is_hid = false, cur_is_xinput = false, xinput = false;
	bool cur_is_keyboard = false, keyboard = false;
	while ((d = usb_parse_next_descriptor(d, cd->wTotalLength, &off)) != NULL) {
		const uint8_t* b = (const uint8_t*)d;
		if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
			if (iface >= 0) break;  // already found one
			cur_iface = b[2];
			cur_is_hid = (b[5] == USB_CLASS_HID) && (b[3] == 0) && !(b[6] == 1 && b[7] == 2);
			cur_is_keyboard = cur_is_hid && b[6] == 1 && b[7] == 1;
			cur_is_xinput = b[5] == 0xFF && b[6] == 0x5D && b[7] == 0x01 && b[3] == 0;
			rlen = 0;
		} else if (cur_is_hid && d->bDescriptorType == HID_DESC_TYPE_HID && d->bLength >= 9) {
			if (b[6] == HID_DESC_TYPE_REPORT) rlen = b[7] | (b[8] << 8);
		} else if ((cur_is_hid || cur_is_xinput) && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
			const usb_ep_desc_t* ep = (const usb_ep_desc_t*)d;
			if ((ep->bmAttributes & 0x03) != 0x03) continue;  // interrupt endpoints only
			if (ep->bEndpointAddress & 0x80) {
				if (ep_in < 0) {
					iface = cur_iface;
					ep_in = ep->bEndpointAddress;
					mps = ep->wMaxPacketSize & 0x7FF;
					xinput = cur_is_xinput;
					keyboard = cur_is_keyboard;
				}
			} else if (cur_is_xinput) {
				ep_out = ep->bEndpointAddress;
			}
		}
	}
	if (iface < 0 || mps <= 0) {
		logf_("[usb] addr %u: no controller or keyboard", addr);
		return false;
	}

	pad_t* p = NULL;
	for (int i = 0; i < HAL_GAMEPAD_MAX; i++) {
		if (!s_pads[i].used) {
			p = &s_pads[i];
			break;
		}
	}
	if (!p) {
		logf_("[usb] addr %u: all %d player slots in use; ignoring", addr, HAL_GAMEPAD_MAX);
		return false;
	}
	if (rlen <= 0 || rlen > MAX_REPORT_DESC) rlen = MAX_REPORT_DESC;

	usb_transfer_t* xfer_in = NULL;
	usb_transfer_t* xfer_ctrl = NULL;
	usb_transfer_t* xfer_out = NULL;
	if (usb_host_transfer_alloc(mps, 0, &xfer_in) != ESP_OK ||
	    (xinput && ep_out && usb_host_transfer_alloc(8, 0, &xfer_out) != ESP_OK) ||
	    (!xinput && usb_host_transfer_alloc(USB_SETUP_PACKET_SIZE + rlen, 0, &xfer_ctrl) != ESP_OK)) {
		logf_("[usb] addr %u: out of memory for transfers", addr);
		usb_host_transfer_free(xfer_in);
		usb_host_transfer_free(xfer_out);
		usb_host_transfer_free(xfer_ctrl);
		return false;
	}

	if (usb_host_interface_claim(s_client, dev, (uint8_t)iface, 0) != ESP_OK) {
		logf_("[usb] addr %u: could not claim interface %d", addr, iface);
		usb_host_transfer_free(xfer_in);
		usb_host_transfer_free(xfer_out);
		usb_host_transfer_free(xfer_ctrl);
		return false;
	}

	int slot = (int)(p - s_pads);
	p->closing = false;
	p->dev = dev;
	p->addr = addr;
	p->iface = (uint8_t)iface;
	p->ep_in = (uint8_t)ep_in;
	p->ep_out = (uint8_t)ep_out;
	p->xinput = xinput;
	p->keyboard = keyboard;
	p->mps = (uint16_t)mps;
	p->report_desc_len = (uint16_t)rlen;
	p->xfer_in = xfer_in;
	p->xfer_ctrl = xfer_ctrl;
	p->xfer_out = xfer_out;
	p->in_busy = false;
	p->ctrl_busy = false;
	p->out_busy = false;
	p->close_start_ms = 0;
	memset(&p->layout, 0, sizeof(p->layout));
	portENTER_CRITICAL(&s_lock);
	memset(&p->st, 0, sizeof(p->st));
	p->st.connected = true;
	p->st.vid = dd->idVendor;
	p->st.pid = dd->idProduct;
	p->st.kind = "reading descriptor";
	strncpy(p->st.name, product[0] ? product : "(no name)", sizeof(p->st.name) - 1);
	portEXIT_CRITICAL(&s_lock);
	p->used = true;
	logf_("[usb] addr %u -> player %d: %s interface %d, EP 0x%02X, %d-byte packets", addr, slot + 1,
	      xinput ? "XInput" : keyboard ? "keyboard" : "HID", iface, ep_in, mps);

	if (xinput) {  // a fixed report and no descriptor to read
		usb_pad_layout_xinput(&p->layout);
		portENTER_CRITICAL(&s_lock);
		p->st.supported = true;
		p->st.kind = "XInput";
		portEXIT_CRITICAL(&s_lock);
		xinput_set_led(p, slot);
		start_in(p);
		return true;
	}

	if (keyboard) {  // the boot protocol: 8 bytes, the same for every keyboard
		portENTER_CRITICAL(&s_lock);
		p->st.keyboard = true;
		p->st.kind = "keyboard";
		portEXIT_CRITICAL(&s_lock);
		boot_protocol(dev, p->xfer_ctrl, iface, keyboard_ready_cb, p);
		if (usb_host_transfer_submit_control(s_client, p->xfer_ctrl) == ESP_OK) p->ctrl_busy = true;
		else start_in(p);
		return true;
	}

	// GET_DESCRIPTOR(HID report), standard request to the interface.
	usb_setup_packet_t* sp = (usb_setup_packet_t*)p->xfer_ctrl->data_buffer;
	sp->bmRequestType = 0x81;  // device-to-host, standard, interface
	sp->bRequest = USB_B_REQUEST_GET_DESCRIPTOR;
	sp->wValue = (HID_DESC_TYPE_REPORT << 8);
	sp->wIndex = (uint16_t)iface;
	sp->wLength = (uint16_t)rlen;
	p->xfer_ctrl->device_handle = dev;
	p->xfer_ctrl->bEndpointAddress = 0;
	p->xfer_ctrl->num_bytes = USB_SETUP_PACKET_SIZE + rlen;
	p->xfer_ctrl->callback = ctrl_done_cb;
	p->xfer_ctrl->context = p;
	if (usb_host_transfer_submit_control(s_client, p->xfer_ctrl) == ESP_OK) p->ctrl_busy = true;
	else ctrl_done_cb(p->xfer_ctrl);  // treat as "no descriptor": VID/PID table only
	return true;
}

// The boot mouse in a device, which may be beside a keyboard, as in a wireless
// set's receiver. It takes no player slot. False: there is none, or it can't be used.
static bool open_mouse(usb_device_handle_t dev, uint8_t addr, const usb_config_desc_t* cd) {
	int off = 0, iface = -1, ep_in = 0, mps = 0, cur_iface = -1;
	const usb_standard_desc_t* d = (const usb_standard_desc_t*)cd;
	while (iface < 0 && (d = usb_parse_next_descriptor(d, cd->wTotalLength, &off)) != NULL) {
		const uint8_t* b = (const uint8_t*)d;
		if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
			cur_iface = b[5] == USB_CLASS_HID && b[3] == 0 && b[6] == 1 && b[7] == 2 ? b[2] : -1;
		} else if (cur_iface >= 0 && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
			const usb_ep_desc_t* ep = (const usb_ep_desc_t*)d;
			if ((ep->bmAttributes & 0x03) != 0x03 || !(ep->bEndpointAddress & 0x80)) continue;
			iface = cur_iface;
			ep_in = ep->bEndpointAddress;
			mps = ep->wMaxPacketSize & 0x7FF;
		}
	}
	if (iface < 0 || mps < 3) return false;
	mouse_t* m = NULL;
	for (mouse_t& each : s_mice)
		if (!each.used && !m) m = &each;
	if (!m) {
		logf_("[usb] addr %u: enough mice already; ignoring this one", addr);
		return false;
	}
	usb_transfer_t* xfer_in = NULL;
	usb_transfer_t* xfer_ctrl = NULL;
	if (usb_host_transfer_alloc(mps, 0, &xfer_in) != ESP_OK ||
	    usb_host_transfer_alloc(USB_SETUP_PACKET_SIZE, 0, &xfer_ctrl) != ESP_OK ||
	    usb_host_interface_claim(s_client, dev, (uint8_t)iface, 0) != ESP_OK) {
		logf_("[usb] addr %u: could not use the mouse, interface %d", addr, iface);
		usb_host_transfer_free(xfer_in);
		usb_host_transfer_free(xfer_ctrl);
		return false;
	}
	*m = {};
	m->used = true;
	m->dev = dev;
	m->iface = (uint8_t)iface;
	m->ep_in = (uint8_t)ep_in;
	m->mps = (uint16_t)mps;
	m->xfer_in = xfer_in;
	m->xfer_ctrl = xfer_ctrl;
	logf_("[usb] addr %u: mouse, interface %d, EP 0x%02X, %d-byte packets", addr, iface, ep_in, mps);
	boot_protocol(dev, xfer_ctrl, iface, mouse_ready_cb, m);
	if (usb_host_transfer_submit_control(s_client, xfer_ctrl) == ESP_OK) m->ctrl_busy = true;
	else mouse_start_in(m);
	return true;
}

static void open_device(uint8_t addr) {
	usb_device_handle_t dev;
	if (usb_host_device_open(s_client, addr, &dev) != ESP_OK) {
		logf_("[usb] addr %u: open failed", addr);
		return;
	}
	const usb_device_desc_t* dd = NULL;
	const usb_config_desc_t* cd = NULL;
	usb_device_info_t info = {};
	if (usb_host_get_device_descriptor(dev, &dd) != ESP_OK || !dd ||
	    usb_host_get_active_config_descriptor(dev, &cd) != ESP_OK || !cd) {
		logf_("[usb] addr %u: descriptor read failed", addr);
		usb_host_device_close(s_client, dev);
		return;
	}
	usb_host_device_info(dev, &info);
	char product[40], maker[40];
	ascii_from_usb_str(info.str_desc_product, product, sizeof(product));
	ascii_from_usb_str(info.str_desc_manufacturer, maker, sizeof(maker));
	logf_("[usb] addr %u: %04X:%04X class %02X, %s speed, \"%s\" \"%s\"", addr, dd->idVendor, dd->idProduct,
	      dd->bDeviceClass, speed_name(info.speed), maker, product);

	const bool pad = open_pad(dev, addr, dd, cd, product);
	const bool mouse = open_mouse(dev, addr, cd);
	if (!pad && !mouse) usb_host_device_close(s_client, dev);
}

// Teardown. ESP-IDF only frees a gone device -- and only then lets its port
// (root or hub) enumerate the next one -- once every client has closed it.
// So a teardown that stalls leaves the port dead (DEVNOTES #13). Every step
// is logged with its result, and if an in-flight transfer never comes back
// we stop waiting after CLOSE_TIMEOUT_MS and close anyway.
#define CLOSE_TIMEOUT_MS 500

// Whether a pad, a keyboard or a mouse of this device is still open.
static bool device_in_use(usb_device_handle_t dev) {
	for (const pad_t& p : s_pads)
		if (p.used && p.dev == dev) return true;
	for (const mouse_t& m : s_mice)
		if (m.used && m.dev == dev) return true;
	return false;
}

static void begin_close(usb_device_handle_t dev) {
	for (mouse_t& m : s_mice) {
		if (!m.used || m.dev != dev || m.closing) continue;
		m.closing = true;
		m.close_start_ms = gp_millis();
		portENTER_CRITICAL(&s_lock);
		m.buttons = 0;
		portEXIT_CRITICAL(&s_lock);
		esp_err_t h = usb_host_endpoint_halt(dev, m.ep_in);
		esp_err_t f = usb_host_endpoint_flush(dev, m.ep_in);
		logf_("[usb] mouse unplugged (halt %s, flush %s)", esp_err_to_name(h), esp_err_to_name(f));
	}
	for (int i = 0; i < HAL_GAMEPAD_MAX; i++) {
		pad_t* p = &s_pads[i];
		if (!p->used || p->dev != dev || p->closing) continue;
		p->closing = true;
		p->close_start_ms = gp_millis();
		portENTER_CRITICAL(&s_lock);
		p->st.connected = false;
		portEXIT_CRITICAL(&s_lock);
		// The device is already gone, so these may fail; flush is what returns
		// a still-queued IN transfer (as CANCELED) when they succeed.
		esp_err_t h = usb_host_endpoint_halt(dev, p->ep_in);
		esp_err_t f = usb_host_endpoint_flush(dev, p->ep_in);
		if (p->ep_out) {
			usb_host_endpoint_halt(dev, p->ep_out);
			usb_host_endpoint_flush(dev, p->ep_out);
		}
		logf_("[usb] player %d unplugged (halt %s, flush %s, IN busy %d, ctrl busy %d)", i + 1, esp_err_to_name(h),
		      esp_err_to_name(f), p->in_busy, p->ctrl_busy);
		return;
	}
	if (device_in_use(dev)) return;
	esp_err_t c = usb_host_device_close(s_client, dev);  // opened but not kept
	logf_("[usb] non-gamepad device gone, close %s", esp_err_to_name(c));
}

static void finish_closes(void) {
	for (mouse_t& m : s_mice) {
		if (!m.used || !m.closing) continue;
		if ((m.in_busy || m.ctrl_busy) && gp_millis() - m.close_start_ms < CLOSE_TIMEOUT_MS) continue;
		usb_device_handle_t dev = m.dev;
		esp_err_t r = usb_host_interface_release(s_client, dev, m.iface);
		m = {};  // the transfers aren't freed: see below
		esp_err_t c = device_in_use(dev) ? ESP_OK : usb_host_device_close(s_client, dev);
		logf_("[usb] mouse closed: release %s, close %s", esp_err_to_name(r), esp_err_to_name(c));
	}
	for (int i = 0; i < HAL_GAMEPAD_MAX; i++) {
		pad_t* p = &s_pads[i];
		if (!p->used || !p->closing) continue;
		bool busy = p->in_busy || p->ctrl_busy || p->out_busy;
		bool timed_out = gp_millis() - p->close_start_ms >= CLOSE_TIMEOUT_MS;
		if (busy && !timed_out) continue;
		if (busy) {
			logf_("[usb] slot %d: transfer never returned (IN %d, ctrl %d); closing anyway", i, p->in_busy,
			      p->ctrl_busy);
		}
		esp_err_t r = usb_host_interface_release(s_client, p->dev, p->iface);
		usb_device_handle_t dev = p->dev;
		p->dev = NULL;
		esp_err_t c = device_in_use(dev) ? ESP_OK : usb_host_device_close(s_client, dev);  // or its mouse does it
		logf_("[usb] slot %d closed: release %s, close %s", i, esp_err_to_name(r), esp_err_to_name(c));
		// Never free a transfer: the HCD can still hold it in its pending-EP
		// queue and fire the done callback after device_close/flush returned,
		// which UAF-crashed in usb_host_transfer_submit (poisoned transfer).
		// Transfers are small and slots are bounded, so leaking is cheaper
		// than the crash. Reconnects leak ~1-2 KB per slot.
		// Drop the pointers too: a transfer that completes AFTER this close
		// must fail the `x != p->xfer_in` guard in its done callback instead
		// of being resubmitted on a dead device handle (UAF in
		// usbh_ep_get_handle -> xQueueSemaphoreTake on a freed ep).
		p->xfer_in = NULL;
		p->xfer_ctrl = NULL;
		p->xfer_out = NULL;
		portENTER_CRITICAL(&s_lock);
		memset(&p->st, 0, sizeof(p->st));
		portEXIT_CRITICAL(&s_lock);
		p->used = false;
		p->closing = false;
	}
}

static pad_t* bt_slot(void) {
	for (int i = 0; i < HAL_GAMEPAD_MAX; i++) {
		if (s_pads[i].used && s_pads[i].bt) return &s_pads[i];
	}
	return NULL;
}

// Frees the Bluetooth controller's slot once it's disconnected.
static void bt_slot_release(void) {
	pad_t* p = bt_slot();
	if (!p || bt_gamepad_state() == BT_GAMEPAD_CONNECTED) return;
	portENTER_CRITICAL(&s_lock);
	memset(&p->st, 0, sizeof(p->st));
	p->bt = false;
	portEXIT_CRITICAL(&s_lock);
	p->used = false;
}

// Gives a connected Bluetooth controller the first free slot. If all are in use
// it gets one as soon as another controller leaves.
static void bt_slot_assign(void) {
	if (bt_gamepad_state() != BT_GAMEPAD_CONNECTED || bt_slot()) return;
	pad_t* p = NULL;
	for (int i = 0; i < HAL_GAMEPAD_MAX && !p; i++) {
		if (!s_pads[i].used) p = &s_pads[i];
	}
	if (!p) return;
	hal_gamepad_state_t st = {};
	st.connected = true;
	st.supported = true;
	st.vid = 0x054C;
	st.pid = 0x0CE6;
	strncpy(st.name, "DualSense (Bluetooth)", sizeof(st.name) - 1);
	st.kind = "DualSense";
	portENTER_CRITICAL(&s_lock);
	p->st = st;
	p->bt = true;
	p->bt_reports = bt_gamepad_report_count();
	portEXIT_CRITICAL(&s_lock);
	p->used = true;
}

static void log_device_count(void) {
	static int last = -1;
	static uint32_t last_ms = 0;
	if (gp_millis() - last_ms < 500) return;
	last_ms = gp_millis();
	usb_host_lib_info_t info;
	if (usb_host_lib_info(&info) != ESP_OK) return;
	if (info.num_devices != last) {
		logf_("[usb] host library now sees %d device(s), hubs included", info.num_devices);
		last = info.num_devices;
	}
}

// ---- tasks ------------------------------------------------------------------

static void usb_lib_task(void* arg) {
	(void)arg;
	for (;;) {
		uint32_t flags = 0;
		usb_host_lib_handle_events(portMAX_DELAY, &flags);
		if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
	}
}

static void usb_client_task(void* arg) {
	(void)arg;
	for (;;) {
		usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
		bt_slot_release();  // first: a new USB device may need the slot
		while (s_new_count > 0) {
			uint8_t a = s_new_addrs[0];
			for (int i = 1; i < s_new_count; i++) s_new_addrs[i - 1] = s_new_addrs[i];
			s_new_count--;
			open_device(a);
		}
		while (s_gone_count > 0) {
			usb_device_handle_t d = s_gone[0];
			for (int i = 1; i < s_gone_count; i++) s_gone[i - 1] = s_gone[i];
			s_gone_count--;
			begin_close(d);
		}
		finish_closes();
		bt_slot_assign();  // last: a USB device without a slot is lost until it's replugged
		log_device_count();
	}
}

// When the ESP-IDF build enables the enumeration-filter callback, provide an
// accept-all filter. A NULL filter can prevent otherwise valid devices from
// enumerating; the host stack still chooses the active configuration.
#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
static bool enum_filter_accept_all(const usb_device_desc_t* dev_desc, uint8_t* bConfigurationValue) {
	(void)dev_desc;
	(void)bConfigurationValue;
	return true;
}
#endif

// ---- Full speed only ----------------------------------------------------------

// Two settings of the high-speed port that ESP-IDF 6.1.1 doesn't make:
// - The controller doesn't offer high speed, so a USB 2.0 hub runs at full
//   speed and passes on slower devices by itself. (usb_host_config_t.fsls_only
//   does this, but needs a newer ESP-IDF.)
// - The PHY sends the preamble that a low-speed device behind a full-speed hub
//   needs (https://github.com/espressif/esp-usb/issues/689).
//
// The first is lost whenever the driver resets the controller, and must be there
// when the port is reset, which is a command to the port. RetroMetro/CMakeLists.txt
// has the linker send those through here.
static void full_speed_only(void) {
	usb_dwc_ll_hcfg_set_fsls_supp_only(&USB_DWC_HS);
	USB_UTMI.fc_06.pre_hphy_lsie = 1;
}

// hcd_port_command() of the USB host library (private_include/hcd.h)
extern "C" esp_err_t __real_hcd_port_command(void* port, int command);
extern "C" esp_err_t __wrap_hcd_port_command(void* port, int command) {
	full_speed_only();
	return __real_hcd_port_command(port, command);
}

// ---- HAL ----------------------------------------------------------------------

bool hal_gamepad_init(hal_gamepad_log_fn log) {
	if (s_client) return true;
	s_log = log;

#ifdef RM_USB_HOST_POWER_PIN
	// VBUS for the USB-A port. ASSUMPTION: GPIO14 is an active-HIGH enable
	// for the port's power switch / boost (DEVNOTES #11).
	gpio_config_t pwr_cfg = {};
	pwr_cfg.pin_bit_mask = 1ULL << RM_USB_HOST_POWER_PIN;
	pwr_cfg.mode = GPIO_MODE_OUTPUT;
	gpio_config(&pwr_cfg);
	gpio_set_level((gpio_num_t)RM_USB_HOST_POWER_PIN, 1);
#endif

	usb_host_config_t cfg = {};
	cfg.intr_flags = ESP_INTR_FLAG_LEVEL1;
	cfg.peripheral_map = 0;  // default = the high-speed OTG controller (USB-A)
#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
	cfg.enum_filter_cb = enum_filter_accept_all;
#endif
	esp_err_t err = usb_host_install(&cfg);
	if (err != ESP_OK) {
		snprintf(s_err, sizeof(s_err), "usb_host_install: %s", esp_err_to_name(err));
		return false;
	}
	xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, 5, NULL, 0);

	usb_host_client_config_t ccfg = {};
	ccfg.is_synchronous = false;
	ccfg.max_num_event_msg = 8;
	ccfg.async.client_event_callback = client_event_cb;
	ccfg.async.callback_arg = NULL;
	err = usb_host_client_register(&ccfg, &s_client);
	if (err != ESP_OK) {
		snprintf(s_err, sizeof(s_err), "usb_host_client_register: %s", esp_err_to_name(err));
		return false;
	}
	xTaskCreatePinnedToCore(usb_client_task, "usb_client", 6144, NULL, 5, NULL, 0);
	snprintf(s_err, sizeof(s_err), "ok");
	return true;
}

const char* hal_gamepad_last_error(void) {
	return s_err;
}

bool hal_gamepad_get(int slot, hal_gamepad_state_t* out) {
	if (slot < 0 || slot >= HAL_GAMEPAD_MAX) return false;
	portENTER_CRITICAL(&s_lock);
	*out = s_pads[slot].st;
	bool bt = s_pads[slot].bt;
	uint32_t bt_reports = s_pads[slot].bt_reports;
	portEXIT_CRITICAL(&s_lock);
	if (bt) {
		out->buttons = bt_gamepad_buttons();
		out->report_count = bt_gamepad_report_count() - bt_reports;
	}
	return out->connected;
}

bool hal_mouse_take(hal_mouse_t* out) {
	bool connected = false;
	*out = {};
	portENTER_CRITICAL(&s_lock);
	for (const mouse_t& m : s_mice) {
		if (!m.used || m.closing) continue;
		connected = true;
		out->buttons |= m.buttons;
	}
	if (connected) {  // not what one did just before it was unplugged
		out->buttons |= s_mouse_pressed;
		out->dx = s_mouse_dx;
		out->dy = s_mouse_dy;
	}
	s_mouse_dx = s_mouse_dy = 0;
	s_mouse_pressed = 0;
	portEXIT_CRITICAL(&s_lock);
	return connected;
}
