#include <stdio.h>
#include <kernel/gdt.h>
#include <kernel/idt.h>
#include <kernel/tty.h>
#include <kernel/shell.h>
#include <kernel/build_no.h> 
#include <kernel/conversions.h>
#include <kernel/timer.h>
#include <kernel/pmm.h>
#include <kernel/multiboot.h>
#include <kernel/paging.h>
#include <kernel/heap.h>
#include <kernel/task.h>
#include <kernel/fat16.h>
#include <kernel/ring3.h>
#include <kernel/serial.h>
#include <kernel/rtc.h>
#include <kernel/syscall.h>
#include <kernel/vfs.h>
#include <kernel/installer.h>
#include <kernel/pci.h>
#include <kernel/net.h>
#include <kernel/ps2_mouse.h>
#include <kernel/window.h>
#include <kernel/video.h>
#include <kernel/hal.h>
#include <string.h>

/*
 * Kernel entry and boot orchestration: reserve bootloader-provided memory,
 * initialize core subsystems and devices, then start the user and idle tasks.
 */
// Объявляем возможные альтернативные имена, которые генерируют разные версии linker.ld
extern char _kernel_start    __attribute__((weak));
extern char _kernel_end      __attribute__((weak));
extern char kernel_start     __attribute__((weak));
extern char kernel_end       __attribute__((weak));
extern char start            __attribute__((weak));
extern char end              __attribute__((weak));
extern char user_mode_demo_start[];
extern char user_mode_demo_end[];

volatile ring3_test_state_t* ring3_test_state;

typedef struct __attribute__((packed)) {
    /* Multiboot modules are passed as physical 32-bit address ranges. */
    uint32_t start;
    uint32_t end;
    uint32_t string;
    uint32_t reserved;
} multiboot_module_t;

typedef struct {
    const void* data;
    uint32_t size;
} installer_module_t;

static installer_module_t installer_kernel;
static installer_module_t installer_grub_boot;
static installer_module_t installer_grub_core;
static installer_module_t installer_desktop;
static installer_module_t installer_terminal;
static installer_module_t installer_client;
static int installer_boot;
static uint32_t installer_module_starts[8];
static uint32_t installer_module_ends[8];
static uint32_t installer_module_count;

/* Compare an untrusted Multiboot string without reading past the identity map. */
static int multiboot_string_is(uint32_t address, const char* expected) {
    if (!address || address >= 0x02000000U) {
        return 0;
    }
    for (uint32_t i = 0; i < 32; i++) {
        if (address + i >= 0x02000000U) {
            return 0;
        }
        char actual = *(const char*)(address + i);
        if (actual != expected[i]) {
            return 0;
        }
        if (!actual) {
            return 1;
        }
    }
    return 0;
}

static void capture_installer_modules(multiboot_info_t* info) {
    /* Cache installer assets before the memory manager can reuse their pages. */
    installer_boot = info && (info->flags & (1U << 2)) &&
        multiboot_string_is(info->cmdline, "installer");
    if (!info || !(info->flags & (1U << 3)) ||
        !info->mods_count || info->mods_count > 8 ||
        info->mods_addr >= 0x02000000U ||
        info->mods_count >
            (0x02000000U - info->mods_addr) / sizeof(multiboot_module_t)) {
        return;
    }

    multiboot_module_t* modules =
        (multiboot_module_t*)info->mods_addr;
    installer_module_count = info->mods_count;
    for (uint32_t i = 0; i < info->mods_count; i++) {
        multiboot_module_t* module = &modules[i];
        if (module->start >= module->end ||
            module->end > 0x02000000U) {
            installer_module_count = 0;
            return;
        }
        installer_module_starts[i] = module->start;
        installer_module_ends[i] = module->end;
        installer_module_t payload = {
            .data = (const void*)module->start,
            .size = module->end - module->start
        };
        if (multiboot_string_is(module->string, "naroch-kernel")) {
            installer_kernel = payload;
        } else if (multiboot_string_is(module->string, "naroch-grub-boot")) {
            installer_grub_boot = payload;
        } else if (multiboot_string_is(module->string, "naroch-grub-core")) {
            installer_grub_core = payload;
        } else if (multiboot_string_is(module->string, "naroch-desktop")) {
            installer_desktop = payload;
        } else if (multiboot_string_is(module->string, "naroch-terminal")) {
            installer_terminal = payload;
        } else if (multiboot_string_is(module->string, "naroch-client")) {
            installer_client = payload;
        }
    }
}

int kernel_installer_available(void) {
    /* Installation needs the kernel, GRUB boot code, and every bundled app. */
    return installer_kernel.data && installer_grub_boot.data &&
        installer_grub_core.data && installer_desktop.data &&
        installer_terminal.data && installer_client.data;
}

int kernel_installer_install(void) {
    /* Delegate disk formatting and file placement to the FAT installer. */
    if (!kernel_installer_available()) {
        return 0;
    }
    return vfs_install_fat32(
        installer_kernel.data, installer_kernel.size,
        installer_grub_boot.data, installer_grub_boot.size,
        installer_grub_core.data, installer_grub_core.size,
        installer_desktop.data, installer_desktop.size,
        installer_terminal.data, installer_terminal.size,
        installer_client.data, installer_client.size);
}

int kernel_builtin_app(const char* path, const void** data, uint32_t* size) {
    /* Resolve bundled applications when no installed disk file is available. */
    if (!path || !data || !size) {
        return 0;
    }

    installer_module_t* app = 0;
    if (!strcmp(path, "desktop.elf") ||
        !strcmp(path, "/Applications/desktop.elf")) {
        app = &installer_desktop;
    } else if (!strcmp(path, "terminal.elf") ||
               !strcmp(path, "/Applications/terminal.elf")) {
        app = &installer_terminal;
    } else if (!strcmp(path, "client.elf") ||
               !strcmp(path, "/Applications/client.elf")) {
        app = &installer_client;
    }
    if (!app || !app->data || !app->size) {
        return 0;
    }
    *data = app->data;
    *size = app->size;
    return 1;
}

int kernel_desktop_autostart(void) {
    /* An explicit startup.cfg setting overrides the installer default. */
    if (installer_boot) {
        return 0;
    }
    void* contents = 0;
    size_t size = 0;
    uint32_t config_size = 0;
    if (vfs_stat("/boot/startup.cfg", &config_size, 0, 0) &&
        config_size <= 16 &&
        vfs_read_file("/boot/startup.cfg", &contents, &size)) {
        const char* setting = (const char*)contents;
        int desktop = size >= 7 && !memcmp(setting, "desktop", 7) &&
            (size == 7 || setting[7] == '\n' || setting[7] == '\r' ||
             setting[7] == '\0');
        kfree(contents);
        return desktop;
    }
    return installer_desktop.data != 0;
}

static void idle_task(void) {
    /* Poll cooperative device queues and console input while other tasks run. */
    shell_prompt();
    for (;;) {
        shell_process_pending();
        net_poll();
        ps2_mouse_poll();
        window_manager_poll_mouse();
        uint8_t character;
        while (serial_read_char(&character)) {
            if (character == '\r') {
                character = '\n';
            } else if (character == 0x7F) {
                character = '\b';
            }
            if (!syscall_console_input((char)character)) {
                shell_input_char((char)character);
            }
        }
        hal_cpu_idle();
    }
}

static inline uint32_t get_kernel_start(void) {
    if (&_kernel_start != NULL) return (uint32_t)&_kernel_start;
    if (&kernel_start != NULL)  return (uint32_t)&kernel_start;
    if (&start != NULL)         return (uint32_t)&start;
    return 0x100000; // Дефолтный физический адрес загрузки ядра (1 МБ)
}

static inline uint32_t get_kernel_end(void) {
    if (&_kernel_end != NULL) return (uint32_t)&_kernel_end;
    if (&kernel_end != NULL)  return (uint32_t)&kernel_end;
    if (&end != NULL)         return (uint32_t)&end;
    return 0x400000; // Фоллбэк: если метка не найдена, берем безопасный лимит в 4 МБ
}

extern uint32_t pmm_max_blocks;
void kernel_main(uint32_t magic, multiboot_info_t* mboot_ptr) {
    gdt_install();
    idt_install();
    if (magic != 0x2BADB002) hal_cpu_halt();
    capture_installer_modules(mboot_ptr);

    uint32_t total_memory = 0;
    if (mboot_ptr->flags & (1 << 0)) {
        total_memory = (mboot_ptr->mem_upper * 1024) + 0x100000;
    } else {
        total_memory = 64 * 1024 * 1024; 
    }
    
    /* Place the physical-memory bitmap immediately after the loaded kernel. */
    uint32_t pmm_bitmap_start = (get_kernel_end() + 4095) & ~4095; 
    pmm_init(total_memory, pmm_bitmap_start);

    if (mboot_ptr->flags & (1 << 6)) {
        multiboot_memory_map_t* mmap = (multiboot_memory_map_t*)mboot_ptr->mmap_addr;
        uint32_t mmap_end = mboot_ptr->mmap_addr + mboot_ptr->mmap_length;

        while ((uint32_t)mmap < mmap_end) {
            if (mmap->type == 1) {
                uint32_t base_addr = (uint32_t)mmap->addr;
                uint32_t region_size = (uint32_t)mmap->len;
                
                if (base_addr < 0x100000) {
                    if (base_addr + region_size > 0x100000) {
                        region_size = (base_addr + region_size) - 0x100000;
                        base_addr = 0x100000;
                    } else {
                        goto next_region;
                    }
                }
                pmm_deinit_region(base_addr, region_size);
            }
        next_region:
            mmap = (multiboot_memory_map_t*)((uint32_t)mmap + mmap->size + sizeof(mmap->size));
        }
    } else {
        pmm_deinit_region(0x800000, total_memory - 0x800000);
    }

    pmm_init_region(0, 0x100000);
    for (uint32_t i = 0; i < installer_module_count; i++) {
        uint32_t start = installer_module_starts[i] & ~4095U;
        uint32_t end = (installer_module_ends[i] + 4095U) & ~4095U;
        pmm_init_region(start, end - start);
    }
    uint32_t kernel_size = pmm_bitmap_start - get_kernel_start();
    uint32_t bitmap_size = pmm_max_blocks / 8;
    pmm_init_region(get_kernel_start(), kernel_size + bitmap_size);

    // 1. ВКЛЮЧАЕМ АППАРАТНЫЙ ПЕЙДЖИНГ СНАЧАЛА
    /* Enable paging before allocating the kernel heap and task structures. */
    paging_install();

    // 2. ИНИЦИАЛИЗИРУЕМ КУЧУ ЯДРА ВНУТРИ ЗАМАПЛЕННОЙ ЗОНЫ
    /* This initial heap range is identity-mapped by the boot page tables. */
    kheap_install(0xC00000, 0x1000000); 
    tasking_install();
    //task_create(dummy_task_A);
    //task_create(dummy_task_B);
    // 3. ИНИЦИАЛИЗИРУЕМ ТЕРМИНАЛ VGA (он безопасно заберет выровненную память)
    video_init(mboot_ptr);
    terminal_initialize();
    if (video_is_framebuffer() && !video_is_buffered()) {
        terminal_writestring(
            "Framebuffer shadow buffer unavailable; using direct rendering.\n");
    }
    serial_init();
    /* Discover PCI devices before network and storage drivers probe hardware. */
    pci_init();
    net_init();
    ps2_mouse_init();
    window_manager_init();
    /* Mount the disk before VFS selects its filesystem backend. */
    fat16_init();
    vfs_init();
    // Вывод логов
    terminal_writestring("Hardware Paging enabled successfully.\n");
    terminal_writestring("NarochOS Build ");
    char buf[16];
    inttostr(KERNEL_BUILD_NUMBER, buf);
    terminal_writestring(buf);

    timer_install(100); 
    char mem_print_buf[32];
    inttostr(total_memory / (1024 ^ 2), mem_print_buf);
    printf("\nDetected Real Physical RAM: "); printf(mem_print_buf); printf(" MB.\n");
    terminal_writestring("Type help for help.\n");
    
    
    terminal_writestring("Jumping to Ring 3...\n");
    
    uint32_t user_code_size =
        (uint32_t)user_mode_demo_end - (uint32_t)user_mode_demo_start;

    task_t* first_user_task =
        task_create_user(user_mode_demo_start, user_code_size, 1);
    if (!first_user_task ||
        !task_create_user(user_mode_demo_start, user_code_size, 2) ||
        !task_create_kernel(idle_task)) {
        printf("Unable to initialize user processes.\n");
        hal_cpu_halt();
    }

    ring3_test_state = first_user_task->user_test_state;
    if (video_is_framebuffer() && kernel_desktop_autostart()) {
        const void* image = installer_desktop.data;
        size_t image_size = installer_desktop.size;
        void* disk_image = 0;
        if (!image && vfs_read_file("/Applications/desktop.elf",
                                    &disk_image, &image_size)) {
            image = disk_image;
        }
        if (image && image_size) {
            const char* arguments[] = {"desktop.elf"};
            int process_id = -1;
            if (!task_create_elf(image, image_size, 1, arguments, 0,
                                 &process_id)) {
                printf("Desktop startup failed; starting text shell.\n");
            }
        } else {
            printf("Desktop app unavailable; starting text shell.\n");
        }
        if (disk_image) {
            kfree(disk_image);
        }
    }
    task_start();
}
