#include <kernel/hal.h>
#include <kernel/pci.h>
#include <kernel/usb.h>
#include <string.h>

/*
 * Minimal UHCI host driver for directly attached USB Mass Storage Bulk-Only
 * devices. DMA objects are static and kept below the kernel's 32 MiB identity
 * map; this first version deliberately does not implement hubs or hot-plug.
 */
#define UHCI_PCI_CLASS 0x0C
#define UHCI_PCI_SUBCLASS 0x03
#define UHCI_PCI_PROGIF 0x00
#define UHCI_PORT_COUNT 2
#define UHCI_FRAME_COUNT 1024
#define UHCI_FRAME_LIST_TERMINATE 0x00000001U
#define UHCI_QUEUE_HEAD 0x00000002U
#define UHCI_TD_ACTIVE (1U << 23)
#define UHCI_TD_ERROR_MASK (0x3FU << 17)
#define UHCI_TD_ERROR_COUNT (3U << 27)
#define UHCI_TD_SHORT_PACKET_DETECT (1U << 29)
#define UHCI_TD_LOW_SPEED (1U << 26)
#define UHCI_TD_ACTUAL_MASK 0x7FFU
#define UHCI_DMA_LIMIT 0x02000000U
#define UHCI_TD_TIMEOUT 8000000U
#define UHCI_FRAME_TIMEOUT 80000000U
#define USB_DESCRIPTOR_DEVICE 1
#define USB_DESCRIPTOR_CONFIGURATION 2
#define USB_REQUEST_GET_DESCRIPTOR 6
#define USB_REQUEST_SET_ADDRESS 5
#define USB_REQUEST_SET_CONFIGURATION 9
#define USB_CLASS_MASS_STORAGE 8
#define USB_SUBCLASS_SCSI 6
#define USB_PROTOCOL_BULK_ONLY 0x50
#define USB_ENDPOINT_BULK 2
#define USB_PID_OUT 0xE1
#define USB_PID_IN 0x69
#define USB_PID_SETUP 0x2D
#define USB_MSC_CBW_SIGNATURE 0x43425355U
#define USB_MSC_CSW_SIGNATURE 0x53425355U

typedef struct __attribute__((packed, aligned(16))) {
    /* UHCI transfer descriptor consumed by the controller from physical RAM. */
    volatile uint32_t link;
    volatile uint32_t status;
    volatile uint32_t token;
    volatile uint32_t buffer;
} uhci_td_t;

typedef struct __attribute__((packed, aligned(16))) {
    /* A queue head links the active transfer into every frame-list entry. */
    volatile uint32_t horizontal_link;
    volatile uint32_t element_link;
} uhci_qh_t;

typedef struct __attribute__((packed)) {
    /* USB control requests are always sent as this eight-byte setup stage. */
    uint8_t request_type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;
} usb_setup_packet_t;

typedef struct __attribute__((packed)) {
    /* Bulk-Only Transport command wrapper; multibyte fields are little-endian. */
    uint32_t signature;
    uint32_t tag;
    uint32_t transfer_length;
    uint8_t flags;
    uint8_t lun;
    uint8_t command_length;
    uint8_t command[16];
} usb_msc_cbw_t;

typedef struct __attribute__((packed)) {
    /* Device response terminating each mass-storage command. */
    uint32_t signature;
    uint32_t tag;
    uint32_t residue;
    uint8_t status;
} usb_msc_csw_t;

_Static_assert(sizeof(usb_setup_packet_t) == 8,
               "USB setup packet must be 8 bytes");
_Static_assert(sizeof(usb_msc_cbw_t) == 31,
               "USB mass-storage CBW must be 31 bytes");
_Static_assert(sizeof(usb_msc_csw_t) == 13,
               "USB mass-storage CSW must be 13 bytes");

static uint32_t frame_list[UHCI_FRAME_COUNT] __attribute__((aligned(4096)));
static uhci_qh_t queue_head __attribute__((aligned(16)));
static uhci_td_t transfer_descriptor __attribute__((aligned(16)));
static uint8_t setup_buffer[8] __attribute__((aligned(4096)));
static uint8_t control_buffer[512] __attribute__((aligned(4096)));
static uint8_t sector_buffer[512] __attribute__((aligned(4096)));
static uint8_t zero_buffer[16] __attribute__((aligned(4096)));
static uint8_t configuration_buffer[512] __attribute__((aligned(4096)));
static usb_msc_cbw_t command_wrapper __attribute__((aligned(4096)));
static usb_msc_csw_t status_wrapper __attribute__((aligned(4096)));

static uint16_t uhci_io_base;
static uint8_t device_address;
static uint8_t endpoint_zero_packet_size;
static uint8_t bulk_in_endpoint;
static uint8_t bulk_out_endpoint;
static uint16_t bulk_in_packet_size;
static uint16_t bulk_out_packet_size;
static uint8_t bulk_in_toggle;
static uint8_t bulk_out_toggle;
static uint32_t usb_sector_count;
static uint32_t command_tag;
static int device_low_speed;
static int storage_available;

/* UHCI descriptors contain physical addresses; the kernel currently identity maps RAM. */
static uint32_t dma_address(const void* pointer) {
    uint32_t address = (uint32_t)pointer;
    return address < UHCI_DMA_LIMIT ? address : 0;
}

static uint16_t uhci_read16(uint16_t offset) {
    return hal_port_read16((uint16_t)(uhci_io_base + offset));
}

static void uhci_write16(uint16_t offset, uint16_t value) {
    hal_port_write16((uint16_t)(uhci_io_base + offset), value);
}

static void uhci_write32(uint16_t offset, uint32_t value) {
    hal_port_write32((uint16_t)(uhci_io_base + offset), value);
}

static int uhci_find_controller(void) {
    /* Select the first PCI UHCI function and enable its I/O and bus mastering. */
    for (uint32_t i = 0; i < pci_device_count(); i++) {
        const pci_device_t* device = pci_device_at(i);
        if (!device || device->class_code != UHCI_PCI_CLASS ||
            device->subclass != UHCI_PCI_SUBCLASS ||
            device->prog_if != UHCI_PCI_PROGIF) {
            continue;
        }

        uint32_t bar = pci_read_config32(
            device->bus, device->device, device->function, 0x20);
        if (!(bar & 1)) {
            continue;
        }

        uint32_t command = pci_read_config32(
            device->bus, device->device, device->function, 0x04);
        pci_write_config16(
            device->bus, device->device, device->function, 0x04,
            (uint16_t)((command & 0xFFFFU) | 0x0005U));
        uhci_io_base = (uint16_t)(bar & 0xFFE0U);
        return uhci_io_base != 0;
    }
    return 0;
}

static int uhci_wait_frames(uint16_t frames) {
    /* Use the wrapping 10-bit frame counter rather than an assumed CPU delay. */
    uint16_t start = uhci_read16(0x06) & 0x03FF;
    for (uint32_t i = 0; i < UHCI_FRAME_TIMEOUT; i++) {
        uint16_t current = uhci_read16(0x06) & 0x03FF;
        if (((current - start) & 0x03FF) >= frames) {
            return 1;
        }
    }
    return 0;
}

static int uhci_start(void) {
    /* Reset the controller, install a one-QH frame schedule, then start it. */
    uhci_write16(0x00, 0x0002);
    int reset_complete = 0;
    for (uint32_t i = 0; i < UHCI_TD_TIMEOUT; i++) {
        if (!(uhci_read16(0x00) & 0x0002)) {
            reset_complete = 1;
            break;
        }
    }
    if (!reset_complete) {
        return 0;
    }
    uhci_write16(0x00, 0);
    uhci_write16(0x04, 0);
    uhci_write16(0x02, 0xFFFF);
    uhci_write16(0x06, 0);
    hal_port_write8((uint16_t)(uhci_io_base + 0x0C), 0x40);

    uint32_t frame_address = dma_address(frame_list);
    uint32_t qh_address = dma_address(&queue_head);
    if (!frame_address || !qh_address ||
        !dma_address(control_buffer) || !dma_address(sector_buffer) ||
        !dma_address(configuration_buffer) || !dma_address(&command_wrapper) ||
        !dma_address(&status_wrapper)) {
        return 0;
    }

    for (uint32_t i = 0; i < UHCI_FRAME_COUNT; i++) {
        frame_list[i] = qh_address | UHCI_QUEUE_HEAD;
    }
    queue_head.horizontal_link = UHCI_FRAME_LIST_TERMINATE;
    queue_head.element_link = UHCI_FRAME_LIST_TERMINATE;
    uhci_write32(0x08, frame_address);
    uhci_write16(0x00, 0x00C1);
    return 1;
}

static int uhci_transfer(uint8_t pid, uint8_t address, uint8_t endpoint,
                         uint8_t toggle, uint16_t max_packet, void* buffer,
                         uint16_t length, int low_speed, int short_ok,
                         uint16_t* transferred) {
    /*
     * Run one packet-sized transaction. The caller owns endpoint data toggles;
     * short IN packets are accepted only for control-descriptor transfers.
     */
    uint32_t buffer_address = length ? dma_address(buffer) :
        dma_address(zero_buffer);
    uint32_t td_address = dma_address(&transfer_descriptor);
    if (!buffer_address || !td_address || !max_packet ||
        length > max_packet ||
        (length && (buffer_address & 0xFFF) + length > 0x1000) ||
        (length && (buffer_address + length < buffer_address ||
                    buffer_address + length > UHCI_DMA_LIMIT))) {
        return 0;
    }

    transfer_descriptor.link = UHCI_FRAME_LIST_TERMINATE;
    transfer_descriptor.status = UHCI_TD_ACTIVE | UHCI_TD_ERROR_COUNT |
        UHCI_TD_ACTUAL_MASK | (low_speed ? UHCI_TD_LOW_SPEED : 0) |
        (short_ok && pid == USB_PID_IN
             ? UHCI_TD_SHORT_PACKET_DETECT : 0);
    transfer_descriptor.token =
        (uint32_t)pid |
        ((uint32_t)(address & 0x7F) << 8) |
        ((uint32_t)(endpoint & 0x0F) << 15) |
        ((uint32_t)(toggle & 1) << 19) |
        ((uint32_t)(length ? length - 1 : 0x7FF) << 21);
    transfer_descriptor.buffer = buffer_address;

    asm volatile("" : : : "memory");
    queue_head.element_link = td_address;
    for (uint32_t spin = 0; spin < UHCI_TD_TIMEOUT; spin++) {
        uint32_t status = transfer_descriptor.status;
        if (!(status & UHCI_TD_ACTIVE)) {
            asm volatile("" : : : "memory");
            if (status & UHCI_TD_ERROR_MASK) {
                queue_head.element_link = UHCI_FRAME_LIST_TERMINATE;
                return 0;
            }
            uint32_t encoded_length = status & UHCI_TD_ACTUAL_MASK;
            uint16_t actual = encoded_length == UHCI_TD_ACTUAL_MASK
                ? 0 : (uint16_t)(encoded_length + 1);
            if (transferred) {
                *transferred = actual;
            }
            queue_head.element_link = UHCI_FRAME_LIST_TERMINATE;
            return actual == length || (short_ok && pid == USB_PID_IN);
        }
    }

    queue_head.element_link = UHCI_FRAME_LIST_TERMINATE;
    return 0;
}

static int usb_control_request(uint8_t address, uint8_t endpoint_packet_size,
                               uint8_t request_type, uint8_t request,
                               uint16_t value, uint16_t index, void* data,
                               uint16_t length, uint16_t* received) {
    /* Perform the setup, optional data, and opposite-direction status stages. */
    usb_setup_packet_t setup = {
        .request_type = request_type,
        .request = request,
        .value = value,
        .index = index,
        .length = length
    };
    memcpy(setup_buffer, &setup, sizeof(setup));
    uint16_t actual = 0;
    if (!uhci_transfer(USB_PID_SETUP, address, 0, 0, 8, setup_buffer,
                       sizeof(setup), device_low_speed, 0, &actual) ||
        actual != sizeof(setup)) {
        return 0;
    }

    uint8_t data_pid = (request_type & 0x80) ? USB_PID_IN : USB_PID_OUT;
    uint8_t toggle = 1;
    uint16_t offset = 0;
    while (offset < length) {
        uint16_t packet_length = (uint16_t)(length - offset);
        if (packet_length > endpoint_packet_size) {
            packet_length = endpoint_packet_size;
        }
        actual = 0;
        if (!uhci_transfer(data_pid, address, 0, toggle,
                           endpoint_packet_size, (uint8_t*)data + offset,
                           packet_length, device_low_speed,
                           data_pid == USB_PID_IN, &actual)) {
            return 0;
        }
        offset = (uint16_t)(offset + actual);
        toggle ^= 1;
        if (actual < packet_length) {
            break;
        }
    }

    uint8_t status_pid = data_pid == USB_PID_IN ? USB_PID_OUT : USB_PID_IN;
    actual = 0;
    if (!uhci_transfer(status_pid, address, 0, 1, endpoint_packet_size, 0, 0,
                       device_low_speed, 0, &actual)) {
        return 0;
    }
    if (received) {
        *received = offset;
    }
    return 1;
}

static int usb_get_descriptor(uint8_t address, uint8_t packet_size,
                              uint8_t type, uint8_t index, void* data,
                              uint16_t length, uint16_t* received) {
    /* Descriptor requests are standard device-to-host control transfers. */
    return usb_control_request(
        address, packet_size, 0x80, USB_REQUEST_GET_DESCRIPTOR,
        (uint16_t)(((uint16_t)type << 8) | index), 0, data, length, received);
}

/* Applies the UHCI reset sequence and waits for the attached-device enable bit. */
static int uhci_reset_port(uint8_t port) {
    /* Reset a connected root port and enable it after the required frame delays. */
    uint16_t offset = (uint16_t)(0x10 + 2 * port);
    uint16_t state = uhci_read16(offset);
    if (!(state & 1)) {
        return 0;
    }
    state = (uint16_t)((state & 0x00F5) | 0x0200);
    uhci_write16(offset, state);
    if (!uhci_wait_frames(50)) {
        return 0;
    }

    state = (uint16_t)(uhci_read16(offset) & ~0x0200);
    uhci_write16(offset, state);
    if (!uhci_wait_frames(10)) {
        return 0;
    }

    state = uhci_read16(offset);
    if (state & 1) {
        uhci_write16(offset, (uint16_t)((state & 0x00F5) | 0x0004));
        for (uint32_t i = 0; i < UHCI_TD_TIMEOUT; i++) {
            if (uhci_read16(offset) & 0x0004) {
                return 1;
            }
        }
    }
    return 0;
}

static int usb_find_bulk_endpoints(const uint8_t* config, uint16_t length,
                                   uint8_t* configuration_value) {
    /* Accept only interface zero using SCSI-transparent Bulk-Only Transport. */
    uint8_t endpoint_in = 0;
    uint8_t endpoint_out = 0;
    uint16_t packet_in = 0;
    uint16_t packet_out = 0;
    int matching_interface = 0;

    if (length < 9 || config[0] != 9 ||
        config[1] != USB_DESCRIPTOR_CONFIGURATION) {
        return 0;
    }
    *configuration_value = config[5];
    if (!*configuration_value) {
        return 0;
    }
    for (uint16_t offset = 0; offset + 2 <= length;) {
        uint8_t descriptor_length = config[offset];
        uint8_t descriptor_type = config[offset + 1];
        if (descriptor_length < 2 || descriptor_length > length - offset) {
            return 0;
        }
        if (descriptor_type == 4 && descriptor_length >= 9) {
            matching_interface = config[offset + 3] == 0 &&
                config[offset + 5] == USB_CLASS_MASS_STORAGE &&
                config[offset + 6] == USB_SUBCLASS_SCSI &&
                config[offset + 7] == USB_PROTOCOL_BULK_ONLY;
            endpoint_in = endpoint_out = 0;
            packet_in = packet_out = 0;
        } else if (descriptor_type == 5 && descriptor_length >= 7 &&
                   matching_interface &&
                   (config[offset + 3] & 3) == USB_ENDPOINT_BULK) {
            uint8_t endpoint_address = config[offset + 2];
            uint16_t packet_size =
                (uint16_t)(config[offset + 4] |
                           ((uint16_t)(config[offset + 5] & 0x07) << 8));
            if (packet_size != 8 && packet_size != 16 &&
                packet_size != 32 && packet_size != 64) {
                return 0;
            }
            if (endpoint_address & 0x80) {
                endpoint_in = endpoint_address & 0x0F;
                packet_in = packet_size;
            } else {
                endpoint_out = endpoint_address & 0x0F;
                packet_out = packet_size;
            }
            if (endpoint_in && endpoint_out && packet_in && packet_out) {
                bulk_in_endpoint = endpoint_in;
                bulk_out_endpoint = endpoint_out;
                bulk_in_packet_size = packet_in;
                bulk_out_packet_size = packet_out;
                return 1;
            }
        }
        offset = (uint16_t)(offset + descriptor_length);
    }
    return 0;
}

/* Performs USB descriptor reads and assigns the device address/configuration. */
static int usb_enumerate_port(uint8_t port) {
    /* Assign address 1 and configure a directly connected mass-storage device. */
    if (!uhci_reset_port(port)) {
        return 0;
    }
    uint16_t port_state = uhci_read16((uint16_t)(0x10 + 2 * port));
    device_low_speed = (port_state & 0x0100) != 0;
    device_address = 0;
    endpoint_zero_packet_size = 8;

    uint16_t received = 0;
    memset(control_buffer, 0, sizeof(control_buffer));
    if (!usb_get_descriptor(0, 8, USB_DESCRIPTOR_DEVICE, 0, control_buffer,
                            8, &received) || received < 8 ||
        control_buffer[1] != USB_DESCRIPTOR_DEVICE ||
        (control_buffer[7] != 8 && control_buffer[7] != 16 &&
         control_buffer[7] != 32 && control_buffer[7] != 64)) {
        return 0;
    }

    endpoint_zero_packet_size = control_buffer[7];
    if (!usb_control_request(0, endpoint_zero_packet_size, 0,
                             USB_REQUEST_SET_ADDRESS, 1, 0, 0, 0, 0) ||
        !uhci_wait_frames(2)) {
        return 0;
    }
    device_address = 1;

    memset(control_buffer, 0, sizeof(control_buffer));
    if (!usb_get_descriptor(device_address, endpoint_zero_packet_size,
                            USB_DESCRIPTOR_DEVICE, 0, control_buffer, 18,
                            &received) || received < 18) {
        return 0;
    }

    memset(configuration_buffer, 0, sizeof(configuration_buffer));
    if (!usb_get_descriptor(device_address, endpoint_zero_packet_size,
                            USB_DESCRIPTOR_CONFIGURATION, 0,
                            configuration_buffer, 9, &received) ||
        received < 9) {
        return 0;
    }
    uint16_t configuration_length =
        (uint16_t)(configuration_buffer[2] |
                   ((uint16_t)configuration_buffer[3] << 8));
    if (configuration_length < 9 ||
        configuration_length > sizeof(configuration_buffer) ||
        !usb_get_descriptor(device_address, endpoint_zero_packet_size,
                            USB_DESCRIPTOR_CONFIGURATION, 0,
                            configuration_buffer, configuration_length,
                            &received) || received < configuration_length) {
        return 0;
    }

    uint8_t configuration_value = 0;
    if (!usb_find_bulk_endpoints(configuration_buffer, configuration_length,
                                 &configuration_value) ||
        !usb_control_request(device_address, endpoint_zero_packet_size, 0,
                             USB_REQUEST_SET_CONFIGURATION,
                             configuration_value, 0, 0, 0, 0)) {
        return 0;
    }
    bulk_in_toggle = 0;
    bulk_out_toggle = 0;
    return 1;
}

static int usb_bulk_transfer(uint8_t endpoint, uint16_t max_packet,
                             uint8_t pid, uint8_t* toggle, void* buffer,
                             uint32_t length) {
    /* Split a class transfer into endpoint-sized USB packets and update toggle. */
    uint32_t offset = 0;
    while (offset < length) {
        uint16_t packet_length = (uint16_t)(length - offset);
        if (packet_length > max_packet) {
            packet_length = max_packet;
        }
        uint16_t actual = 0;
        if (!uhci_transfer(pid, device_address, endpoint, *toggle, max_packet,
                           (uint8_t*)buffer + offset, packet_length,
                           device_low_speed, pid == USB_PID_IN, &actual)) {
            return 0;
        }
        if (!actual && packet_length) {
            return 0;
        }
        offset += actual;
        *toggle ^= 1;
        if (actual < packet_length) {
            return 0;
        }
    }
    return 1;
}

static int usb_bot_command(const uint8_t* cdb, uint8_t cdb_length,
                           uint32_t data_length, int data_in, void* data) {
    /* Execute one SCSI command using the Bulk-Only command/data/status phases. */
    memset(&command_wrapper, 0, sizeof(command_wrapper));
    command_wrapper.signature = USB_MSC_CBW_SIGNATURE;
    command_wrapper.tag = ++command_tag;
    command_wrapper.transfer_length = data_length;
    command_wrapper.flags = data_in ? 0x80 : 0;
    command_wrapper.lun = 0;
    command_wrapper.command_length = cdb_length;
    memcpy(command_wrapper.command, cdb, cdb_length);
    if (!usb_bulk_transfer(bulk_out_endpoint, bulk_out_packet_size,
                           USB_PID_OUT, &bulk_out_toggle, &command_wrapper,
                           sizeof(command_wrapper))) {
        return 0;
    }

    if (data_length &&
        !usb_bulk_transfer(data_in ? bulk_in_endpoint : bulk_out_endpoint,
                           data_in ? bulk_in_packet_size : bulk_out_packet_size,
                           data_in ? USB_PID_IN : USB_PID_OUT,
                           data_in ? &bulk_in_toggle : &bulk_out_toggle,
                           data, data_length)) {
        return 0;
    }

    memset(&status_wrapper, 0, sizeof(status_wrapper));
    if (!usb_bulk_transfer(bulk_in_endpoint, bulk_in_packet_size, USB_PID_IN,
                           &bulk_in_toggle, &status_wrapper,
                           sizeof(status_wrapper)) ||
        status_wrapper.signature != USB_MSC_CSW_SIGNATURE ||
        status_wrapper.tag != command_wrapper.tag ||
        status_wrapper.residue != 0 || status_wrapper.status != 0) {
        return 0;
    }
    return 1;
}

static uint32_t usb_read_be32(const uint8_t* data) {
    /* SCSI capacity responses use network byte order, unlike USB setup fields. */
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
        ((uint32_t)data[2] << 8) | data[3];
}

/* Enumerates a directly attached bulk-only USB mass-storage device. */
int uhci_msc_init(uint32_t* sector_count) {
    /* Find one usable disk and query its last logical block and block size. */
    storage_available = 0;
    usb_sector_count = 0;
    uhci_io_base = 0;
    if (!sector_count || !uhci_find_controller() || !uhci_start()) {
        return 0;
    }

    for (uint8_t port = 0; port < UHCI_PORT_COUNT; port++) {
        if (!(uhci_read16((uint16_t)(0x10 + 2 * port)) & 1)) {
            continue;
        }
        if (!usb_enumerate_port(port)) {
            if (!uhci_reset_port(port)) {
                return 0;
            }
            continue;
        }

        uint8_t read_capacity[10] = {0};
        read_capacity[0] = 0x25;
        memset(control_buffer, 0, sizeof(control_buffer));
        if (!usb_bot_command(read_capacity, sizeof(read_capacity), 8, 1,
                             control_buffer)) {
            if (!uhci_reset_port(port)) {
                return 0;
            }
            continue;
        }

        uint32_t last_lba = usb_read_be32(control_buffer);
        uint32_t block_size = usb_read_be32(control_buffer + 4);
        if (last_lba == UINT32_MAX || block_size != 512) {
            if (!uhci_reset_port(port)) {
                return 0;
            }
            continue;
        }
        usb_sector_count = last_lba + 1;
        *sector_count = usb_sector_count;
        storage_available = 1;
        return 1;
    }
    return 0;
}

/* Executes a USB MSC READ10 command for one 512-byte logical block. */
int uhci_msc_read_sector(uint32_t lba, void* buffer) {
    /* Read one 512-byte block through SCSI READ(10), then copy to the caller. */
    if (!storage_available || !buffer || lba >= usb_sector_count ||
        !dma_address(sector_buffer)) {
        return 0;
    }
    uint8_t read10[10] = {0};
    read10[0] = 0x28;
    read10[2] = (uint8_t)(lba >> 24);
    read10[3] = (uint8_t)(lba >> 16);
    read10[4] = (uint8_t)(lba >> 8);
    read10[5] = (uint8_t)lba;
    read10[8] = 1;
    if (!usb_bot_command(read10, sizeof(read10), sizeof(sector_buffer), 1,
                         sector_buffer)) {
        return 0;
    }
    memcpy(buffer, sector_buffer, sizeof(sector_buffer));
    return 1;
}

/* Executes a USB MSC WRITE10 command for one 512-byte logical block. */
int uhci_msc_write_sector(uint32_t lba, const void* buffer) {
    /* Write one 512-byte block through SCSI WRITE(10). */
    if (!storage_available || !buffer || lba >= usb_sector_count ||
        !dma_address(sector_buffer)) {
        return 0;
    }
    memcpy(sector_buffer, buffer, sizeof(sector_buffer));
    uint8_t write10[10] = {0};
    write10[0] = 0x2A;
    write10[2] = (uint8_t)(lba >> 24);
    write10[3] = (uint8_t)(lba >> 16);
    write10[4] = (uint8_t)(lba >> 8);
    write10[5] = (uint8_t)lba;
    write10[8] = 1;
    return usb_bot_command(write10, sizeof(write10), sizeof(sector_buffer), 0,
                           sector_buffer);
}
