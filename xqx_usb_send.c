/*
 * xqx_usb_send.c
 *
 * Sends a pre-encoded XQX print stream (produced by foo2xqx) directly to
 * an HP LaserJet M1120 MFP over USB, bypassing CUPS entirely.
 *
 * Usage:
 *   xqx_usb_send < job.xqx
 *   foo2xqx ... | xqx_usb_send
 *
 * This claims the printer's USB interface with libusb, so it will fail
 * if macOS's IOUSBPrintingClass (or CUPS's usb backend) has already
 * claimed it. See the accompanying README for how to detach that first.
 *
 * Build (macOS, after `brew install libusb`):
 *   clang -O2 -Wall -o xqx_usb_send xqx_usb_send.c \
 *       -I$(brew --prefix libusb)/include/libusb-1.0 \
 *       -L$(brew --prefix libusb)/lib -lusb-1.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libusb-1.0/libusb.h>

/* HP, Inc. vendor ID; M1120 MFP (base, non-networked) product ID. */
#define HP_VENDOR_ID   0x03F0
#define M1120_PRODUCT_ID 0x5617

/* If -V/-P below don't find your device, run `list_devices()` (invoked
 * with argv[1] == "-l") to print every candidate interface/endpoint pair
 * and hand-pick the right one. */

static void list_devices(libusb_context *ctx) {
    libusb_device **devs;
    ssize_t cnt = libusb_get_device_list(ctx, &devs);
    if (cnt < 0) {
        fprintf(stderr, "libusb_get_device_list failed: %s\n",
                libusb_error_name((int)cnt));
        return;
    }
    for (ssize_t i = 0; i < cnt; i++) {
        struct libusb_device_descriptor desc;
        libusb_device *dev = devs[i];
        if (libusb_get_device_descriptor(dev, &desc) != 0) continue;
        printf("Bus %03d Device %03d: VID:PID %04x:%04x\n",
               libusb_get_bus_number(dev), libusb_get_device_address(dev),
               desc.idVendor, desc.idProduct);

        struct libusb_config_descriptor *cfg;
        if (libusb_get_active_config_descriptor(dev, &cfg) != 0) continue;
        for (int ifc = 0; ifc < cfg->bNumInterfaces; ifc++) {
            const struct libusb_interface *interface = &cfg->interface[ifc];
            for (int alt = 0; alt < interface->num_altsetting; alt++) {
                const struct libusb_interface_descriptor *id =
                    &interface->altsetting[alt];
                printf("  Interface %d alt %d: class=0x%02x sub=0x%02x proto=0x%02x, %d endpoint(s)\n",
                       id->bInterfaceNumber, id->bAlternateSetting,
                       id->bInterfaceClass, id->bInterfaceSubClass,
                       id->bInterfaceProtocol, id->bNumEndpoints);
                for (int e = 0; e < id->bNumEndpoints; e++) {
                    const struct libusb_endpoint_descriptor *ep = &id->endpoint[e];
                    printf("    endpoint 0x%02x %s %s\n", ep->bEndpointAddress,
                           (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) ? "IN" : "OUT",
                           (ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) ==
                                   LIBUSB_TRANSFER_TYPE_BULK ? "BULK" : "other");
                }
            }
        }
        libusb_free_config_descriptor(cfg);
    }
    libusb_free_device_list(devs, 1);
}

int main(int argc, char **argv) {
    /* Confirmed working on real M1120 MFP hardware: interface 1 (the
     * standard USB Printer Class interface) with OUT endpoint 0x02.
     * Interface 0 (vendor-specific class 0xff, endpoint 0x01) accepts
     * bulk writes without error but the printer never acts on them --
     * likely used for status/diagnostics rather than print jobs. */
    int interface_num = 1;
    unsigned int out_endpoint = 0x02;
    unsigned int in_endpoint = 0x82;

    /* Parse simple flags: -l (list devices), -i <interface>, -e <out-endpoint-hex> */
    int list_mode = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0) {
            list_mode = 1;
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            interface_num = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            out_endpoint = (unsigned int)strtoul(argv[++i], NULL, 16);
            /* Matching IN status endpoint is out_endpoint with the IN bit set. */
            in_endpoint = out_endpoint | 0x80;
        } else if (strcmp(argv[i], "-h") == 0) {
            fprintf(stderr,
                "Usage:\n"
                "  %s -l                 List USB devices/interfaces/endpoints\n"
                "  %s [-i N] [-e 0xXX]   Send stdin to interface N, OUT endpoint 0xXX\n"
                "                        Defaults: -i 1 -e 0x02 (confirmed working)\n",
                argv[0], argv[0]);
            return 0;
        }
    }

    libusb_context *ctx = NULL;
    int rc = libusb_init(&ctx);
    if (rc != 0) {
        fprintf(stderr, "libusb_init failed: %s\n", libusb_error_name(rc));
        return 1;
    }

    if (list_mode) {
        list_devices(ctx);
        libusb_exit(ctx);
        return 0;
    }

    libusb_device_handle *handle =
        libusb_open_device_with_vid_pid(ctx, HP_VENDOR_ID, M1120_PRODUCT_ID);
    if (!handle) {
        fprintf(stderr,
            "Could not open VID:PID %04x:%04x. Run `xqx_usb_send -l` to list\n"
            "connected USB devices and confirm the printer's actual IDs and\n"
            "endpoint address, then edit the #defines / OUT_ENDPOINT at the\n"
            "top of this file if they differ.\n",
            HP_VENDOR_ID, M1120_PRODUCT_ID);
        libusb_exit(ctx);
        return 1;
    }

    fprintf(stderr, "[diag] using interface %d, OUT endpoint 0x%02x, IN endpoint 0x%02x\n",
            interface_num, out_endpoint, in_endpoint);

    int kd = libusb_kernel_driver_active(handle, interface_num);
    fprintf(stderr, "[diag] kernel_driver_active(interface %d) = %d\n", interface_num, kd);
    if (kd == 1) {
        rc = libusb_detach_kernel_driver(handle, interface_num);
        fprintf(stderr, "[diag] detach_kernel_driver rc = %d (%s)\n",
                rc, rc == 0 ? "ok" : libusb_error_name(rc));
    }

    rc = libusb_set_configuration(handle, 1);
    fprintf(stderr, "[diag] set_configuration(1) rc = %d (%s)\n",
            rc, rc == 0 ? "ok" : libusb_error_name(rc));

    rc = libusb_claim_interface(handle, interface_num);
    fprintf(stderr, "[diag] claim_interface(%d) rc = %d (%s)\n",
            interface_num, rc, rc == 0 ? "ok" : libusb_error_name(rc));
    if (rc != 0) {
        fprintf(stderr,
                "(Is macOS's print system already holding the device? Try\n"
                "removing the printer from Printers & Scanners first.)\n");
        libusb_close(handle);
        libusb_exit(ctx);
        return 1;
    }

    /* Clear any stale halt condition on the OUT endpoint before writing --
     * if a previous failed attempt left the endpoint stalled, every
     * subsequent transfer will silently vanish into the printer's buffer
     * without effect. */
    rc = libusb_clear_halt(handle, out_endpoint);
    fprintf(stderr, "[diag] clear_halt(0x%02x) rc = %d (%s)\n",
            out_endpoint, rc, rc == 0 ? "ok" : libusb_error_name(rc));

    unsigned char buf[65536];
    size_t total_sent = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        size_t offset = 0;
        while (offset < n) {
            int transferred = 0;
            rc = libusb_bulk_transfer(handle, out_endpoint,
                                       buf + offset, (int)(n - offset),
                                       &transferred, 10000 /* ms timeout */);
            if (rc != 0) {
                fprintf(stderr, "\nbulk_transfer failed after %zu bytes: %s\n",
                        total_sent, libusb_error_name(rc));
                libusb_release_interface(handle, interface_num);
                libusb_close(handle);
                libusb_exit(ctx);
                return 1;
            }
            offset += (size_t)transferred;
            total_sent += (size_t)transferred;
        }
    }

    fprintf(stderr, "Sent %zu bytes to printer.\n", total_sent);

    /* Try reading back from the IN bulk endpoint in case the printer
     * reports a status/error message after receiving the job. Many HP
     * host-based printers use this channel for PJL status responses.
     * Short timeout since there may simply be nothing to read. */
    {
        unsigned char status_buf[4096];
        int got = 0;
        int rc2 = libusb_bulk_transfer(handle, in_endpoint, status_buf,
                                        sizeof(status_buf), &got, 2000);
        if (rc2 == 0 && got > 0) {
            fprintf(stderr, "[diag] printer responded with %d bytes:\n", got);
            fwrite(status_buf, 1, (size_t)got, stderr);
            fprintf(stderr, "\n");
        } else {
            fprintf(stderr, "[diag] no status response from printer (rc=%d %s)\n",
                    rc2, libusb_error_name(rc2));
        }
    }

    libusb_release_interface(handle, interface_num);
    libusb_close(handle);
    libusb_exit(ctx);
    return 0;
}
