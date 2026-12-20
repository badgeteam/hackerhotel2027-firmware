// The badge's hardware, for the firmware built as a PC program (hh27-emu).
//
// The firmware's own files run unchanged (see the Makefile); this file
// stands in for the parts that touch the chip: the LED matrix, the IR
// driver, standby, the boot ROM jump, flash, the USB endpoint, the clock.
// power.c runs as it is, on the pins that set_pins() below drives.
//
// hh27-emu talks to the frontend (emu.py) over stdin and stdout, one line
// per message:
//
//   to the frontend                      from the frontend
//   F <brightness> <384 values, hex>     b <buttons held, hex: bit 0 A, 1 C, 2 B, 3 D>
//   U <reply, hex>                       u <USB packet, hex>
//   I <address> <command>  (IR sent)     i <address> <command>  (IR received)
//   P <packet, hex>  (IR packet sent)    p <packet, hex>  (IR packet received)
//                    a packet: type, length, data (no CRC)
//   R <carrier Hz> <us> <us> ...  (a raw IR frame sent: marks and spaces)
//                                        s <team> <trigger> <command> <parameter>
//                                          (a banana shot received, ir_codec.h)
//                                        v 1 / v 0  (USB power in / out)
//                                        c 0 / c 1 / c 2  (the battery: not
//                                          charging / charging / not there)
//   X <bytes, hex>  (the UART on J3 sent)  x <bytes, hex>  (the UART received)
//                                        x break / error / lost  (or that)
//   Q <PC3> <PB22>  (the power pins now,  q
//     1 high, 0 low: for the tests)
//   S 1 / S 0  (standby on / off)
//   L <text>   (the firmware's log)
//   B          (jumped to the boot ROM; the program then exits)
//
//   hh27-emu [flash file [buttons held at power-on, hex]]
//
// The flash file holds the top 34 KB of the flash: 2 KB of the firmware's
// part (not used), then the item store and the persistent record. A whole
// image, as `make factory-image` writes (62 KB less the last page), works
// too: then its top 34 KB are used (a freshly flashed badge, with the
// factory test app). The emulator changes the file it is given: emu.py
// runs a whole image on a copy, so factory.bin keeps its test.
//
// "Interrupts": the firmware holds s_lock while it runs and lets go only
// in Delay_Ms(); the reader thread takes it to hand over a USB packet,
// IR or the buttons. So, like on the chip, an interrupt never runs in the
// middle of the firmware's own work, only between two of its steps.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "apps/hhapp.h"
#include "ch32fun.h"
#include "ch643_ledpwm.h"
#include "emu.h"
#include "flash_pages.h"
#include "emu_usb.h"
#include "infrared.h"
#include "pattern_player.h"
#include "standby.h"
#include "uart.h"
#include "vsense.h"
#include "webusb_protocol.h"

GPIO_TypeDef emu_gpio[3];
AFIO_TypeDef emu_afio;
RCC_TypeDef emu_rcc;
USART_TypeDef emu_usart3 = {.STATR = USART_STATR_TC | USART_STATR_TXE};
USBFS_TypeDef emu_usbfs;
ESG_TypeDef emu_esig;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;   // see above
static pthread_mutex_t s_out = PTHREAD_MUTEX_INITIALIZER;    // stdout

// --- Output ----------------------------------------------------------------

static void out_line(const char* fmt, ...) __attribute__((format(__printf__, 1, 2)));
static void out_line(const char* fmt, ...) {
    pthread_mutex_lock(&s_out);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
    pthread_mutex_unlock(&s_out);
}

static void out_hex(char tag, const uint8_t* data, int len) {
    static const char HEX[] = "0123456789abcdef";
    char line[2 + 2 * 512 + 1];
    int n = 0;
    line[n++] = tag;
    line[n++] = ' ';
    for (int i = 0; i < len && n < (int)sizeof line - 3; i++) {
        line[n++] = HEX[data[i] >> 4];
        line[n++] = HEX[data[i] & 15];
    }
    line[n] = 0;
    out_line("%s", line);
}

// The log: the firmware's printf and debug output, a line at a time
static char s_log[256];
static int s_log_len;

static void log_bytes(const char* buf, int size) {
    for (int i = 0; i < size; i++) {
        if (buf[i] == '\n' || s_log_len == (int)sizeof s_log - 1) {
            s_log[s_log_len] = 0;
            out_line("L %s", s_log);
            s_log_len = 0;
        }
        if (buf[i] != '\n') s_log[s_log_len++] = buf[i];
    }
}

int emu_printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_bytes(buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
    return n;
}

void debug_output_write(const char* buf, int size) { log_bytes(buf, size); }
void debug_log(const char* first, ...) {  // as debug_output.c
    va_list ap;
    va_start(ap, first);
    for (const char* t = first; t; t = va_arg(ap, const char*)) log_bytes(t, (int)strlen(t));
    va_end(ap);
    log_bytes("\n", 1);
}

void emu_log(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    out_line("L [emu] %s", buf);
}

// --- Time ------------------------------------------------------------------

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

uint32_t funSysTick32(void) { return (uint32_t)now_us(); }

// --- LED matrix (ch643_ledpwm.h) ---------------------------------------------

static uint8_t s_cells[LED_MATRIX_ROWS][LED_MATRIX_COLS];
static uint8_t s_brightness = 255;
static bool s_leds_on;
static uint8_t s_sent[1 + HH_SLOTS];
static uint64_t s_sent_at;

void LEDMatrix_Init(void) { s_leds_on = true; }
void LEDMatrix_Deinit(void) { s_leds_on = false; }
void LEDMatrix_SetPixel(uint8_t row, uint8_t col, uint8_t v) {
    if (row < LED_MATRIX_ROWS && col < LED_MATRIX_COLS) s_cells[row][col] = v;
}
void LEDMatrix_SetSlot(unsigned slot, uint8_t v) {
    if (slot < LED_MATRIX_SLOTS) ((uint8_t*)s_cells)[slot] = v;
}
uint8_t LEDMatrix_GetSlot(unsigned slot) { return slot < LED_MATRIX_SLOTS ? ((uint8_t*)s_cells)[slot] : 0; }
void LEDMatrix_SetFrame(const uint8_t* frame) { memcpy(s_cells, frame, LED_MATRIX_SLOTS); }
void LEDMatrix_GetFrame(uint8_t* frame) { memcpy(frame, s_cells, LED_MATRIX_SLOTS); }
void LEDMatrix_Clear(void) { memset(s_cells, 0, sizeof s_cells); }
void LEDMatrix_Show(void) {}  // the emulator sends a frame from Delay_Ms(), after the drawing
void LEDMatrix_SetBrightness(uint8_t b) { s_brightness = b; }
uint8_t LEDMatrix_GetBrightness(void) { return s_brightness; }

// At most 50 frames a second, and only when something changed
static void send_frame(void) {
    uint64_t t = now_us();
    if (t - s_sent_at < 20000) return;
    uint8_t f[1 + HH_SLOTS];
    f[0] = s_leds_on ? s_brightness : 0;
    memcpy(f + 1, s_cells, HH_SLOTS);
    if (!memcmp(f, s_sent, sizeof f)) return;
    memcpy(s_sent, f, sizeof f);
    s_sent_at = t;
    out_hex('F', f, sizeof f);  // the frontend splits off the brightness
}

// --- Buttons, USB power and the charger -----------------------------------------

// buttons.c reads the pins: PB20 (A), PC4 (C), PC5 (B), PB18 (D), low when pressed.
// power.c reads PC3 (VBUS), high while USB powers the badge, and PB22 (the
// XT4054 charger's CHRG, open drain with a pull-up), low while the battery
// charges. Without USB power the charger is off, so CHRG is high. Without a
// battery the charger starts and stops all the time, and CHRG toggles.
#define CHRG_TOGGLE_MS 100  // without a battery: CHRG changes this often

typedef enum { BATTERY_IDLE, BATTERY_CHARGING, BATTERY_NONE } battery_t;  // "c 0" / "c 1" / "c 2"

static uint8_t s_held;
static bool s_vbus = true;  // the emulated badge starts on USB, with a battery that does not charge
static battery_t s_battery = BATTERY_IDLE;

static void set_pins(void) {
    uint32_t b = 0xFFFFFFFFu, c = 0xFFFFFFFFu;
    if (s_held & HH_BTN_A) b &= ~(1u << 20);
    if (s_held & HH_BTN_D) b &= ~(1u << 18);
    if (s_held & HH_BTN_C) c &= ~(1u << 4);
    if (s_held & HH_BTN_B) c &= ~(1u << 5);
    if (!s_vbus) c &= ~(1u << 3);
    bool toggle = now_us() / (CHRG_TOGGLE_MS * 1000u) % 2;
    if (s_vbus && (s_battery == BATTERY_CHARGING || (s_battery == BATTERY_NONE && toggle))) b &= ~(1u << 22);
    GPIOB->INDR = b;
    GPIOC->INDR = c;
}

static void set_buttons(uint8_t held) {
    s_held = held;
    set_pins();
}

static bool any_button(void) { return (~GPIOB->INDR & (1u << 20 | 1u << 18)) || (~GPIOC->INDR & (1u << 4 | 1u << 5)); }

// --- Supply voltage (vsense.h) --------------------------------------------------

// vsense.c reads the chip's own VDD through the internal ADC: not modelled
// here (the stub ch32fun.h has no ADC), so a plausible fixed value stands
// in instead. VDD follows VBUS, near 5 V, whenever USB is plugged in
// (charging or not); unplugged, it is close to the battery's own voltage,
// here a fixed mid-charge guess.
#define VSENSE_USB_MV 5000
#define VSENSE_BATTERY_MV 3800

void Vsense_Init(void) {}
void Vsense_Tick(uint32_t elapsed_ms) { (void)elapsed_ms; }
unsigned int Vsense_MilliVolts(void) { return s_vbus ? VSENSE_USB_MV : VSENSE_BATTERY_MV; }

// --- USB endpoint (fsusb.h) ----------------------------------------------------

static uint8_t s_ep[64];
void FSUSBSetup(void) {}
uint8_t* USBFS_GetEPBufferIfAvailable(int ep) {
    (void)ep;
    return s_ep;
}
int USBFS_SendEndpoint(int ep, int len) {
    (void)ep;
    out_hex('U', s_ep, len);
    return 0;
}

// --- Infrared (infrared.h) -----------------------------------------------------

static infrared_nec_message_t s_ir_queue[16];
static unsigned s_ir_head, s_ir_tail;
static uint64_t s_ir_busy_until;
static bool s_ir_raw;  // what goes out (or went out last) is a raw frame
static bool s_ir_on;

void infrared_init(void) { s_ir_on = true; }
bool infrared_deinit(void) {
    bool was = s_ir_on;
    s_ir_on = false;
    return was;
}
bool infrared_tx_busy(void) { return now_us() < s_ir_busy_until; }
bool infrared_send_nec(uint16_t address, uint8_t command) {
    if (!s_ir_on || infrared_tx_busy()) return false;
    s_ir_busy_until = now_us() + 68000;  // a NEC frame takes about 68 ms
    s_ir_raw = false;
    out_line("I %u %u", address, command);
    return true;
}
bool infrared_send_nec_raw(uint32_t data) { return infrared_send_nec((uint16_t)(data & 0xFFFF), (uint8_t)(data >> 16)); }
bool infrared_send_nec_repeat(void) { return !infrared_tx_busy(); }
bool infrared_receive(infrared_nec_message_t* m) {
    if (s_ir_tail == s_ir_head) return false;
    *m = s_ir_queue[s_ir_tail++ % 16];
    return true;
}
static void ir_received(uint16_t address, uint8_t command) {
    if (!s_ir_on || s_ir_head - s_ir_tail >= 16) return;
    s_ir_queue[s_ir_head++ % 16] = (infrared_nec_message_t){address, command, false};
}

// Packets: as long on air as on the badge (ir_codec.h), and the receiver
// keeps 3, as infrared.c does
static infrared_packet_t s_ir_packets[3];
static unsigned s_ir_packet_head, s_ir_packet_tail;

static bool s_ir_loopback;  // infrared_set_loopback: our own packets come back
static void ir_packet_received(const uint8_t* p, int n);
void infrared_set_loopback(bool on) { s_ir_loopback = on; }
bool infrared_send_packet(uint8_t type, const uint8_t* data, uint8_t length) {
    if (!s_ir_on || infrared_tx_busy() || length > IR_PACKET_DATA_MAX) return false;
    uint8_t p[2 + IR_PACKET_DATA_MAX] = {type, length};
    memcpy(p + 2, data, length);
    unsigned ones = 0;
    for (unsigned i = 0; i < 2u + length; i++) ones += (unsigned)__builtin_popcount(p[i]);
    ones += 4;  // about half the CRC's bits
    unsigned bits = 8 * (length + 3u);
    s_ir_busy_until = now_us() + 6750 + bits * 1124 + ones * 1125 + 562;
    s_ir_raw = false;
    out_hex('P', p, 2u + length);
    if (s_ir_loopback) ir_packet_received(p, 2 + length);
    return true;
}
bool infrared_send_shot(uint16_t bits) {  // the emulator has no shots yet: nobody hears it
    (void)bits;
    return true;
}
// Raw frames: nobody hears them, but they go out as long as on the badge
bool infrared_send_raw(const uint16_t* us, uint16_t count, uint32_t carrier_hz) {
    ir_frame_t f;
    if (!s_ir_on || infrared_tx_busy() || !IrFrame_Raw(&f, us, count, carrier_hz)) return false;
    uint64_t total = 0;
    pthread_mutex_lock(&s_out);
    fprintf(stdout, "R %u", (unsigned)carrier_hz);  // not printf: that is the firmware's log
    for (uint16_t i = 0; i < count; i++) {
        fprintf(stdout, " %u", us[i]);
        total += us[i];
    }
    fputc('\n', stdout);
    fflush(stdout);
    pthread_mutex_unlock(&s_out);
    s_ir_busy_until = now_us() + total;
    s_ir_raw = true;
    return true;
}
void infrared_abort_raw(void) {
    if (s_ir_raw) s_ir_busy_until = 0;
}
// Shots: the receiver keeps 7, as infrared.c does
static ir_shot_t s_ir_shots[7];
static unsigned s_ir_shot_head, s_ir_shot_tail;
bool infrared_receive_shot(ir_shot_t* shot) {
    if (!s_ir_on || s_ir_shot_tail == s_ir_shot_head) return false;
    *shot = s_ir_shots[s_ir_shot_tail++ % 7];
    return true;
}
static void ir_shot_received(unsigned team, unsigned trigger, unsigned command, unsigned parameter) {
    if (!s_ir_on || s_ir_shot_head - s_ir_shot_tail >= 7) return;
    s_ir_shots[s_ir_shot_head++ % 7] = (ir_shot_t){team & 7, trigger & 1, command & 15, parameter & 15};
}
unsigned infrared_raw_read(uint16_t* out, unsigned max) {  // the emulator's IR has no marks and spaces
    (void)out, (void)max;
    return 0;
}
bool infrared_receive_packet(infrared_packet_t* packet) {
    if (s_ir_packet_tail == s_ir_packet_head) return false;
    *packet = s_ir_packets[s_ir_packet_tail++ % 3];
    return true;
}
static void ir_packet_received(const uint8_t* p, int n) {
    if (!s_ir_on || n < 2 || p[1] > IR_PACKET_DATA_MAX || n != 2 + p[1] || s_ir_packet_head - s_ir_packet_tail >= 3) return;
    infrared_packet_t* q = &s_ir_packets[s_ir_packet_head++ % 3];
    q->type = p[0];
    q->length = p[1];
    memcpy(q->data, p + 2, p[1]);
}

// --- The UART on J3 (uart.h) -------------------------------------------------------

// uart.c runs as it is, its interrupt handler too: these fill in the
// registers and call it, as the chip does. Bytes take no time here.
static bool uart_on(void) { return RCC->APB1PCENR & RCC_USART3EN && emu_usart3.CTLR1 & USART_CTLR1_UE; }

static void uart_received(uint8_t data, uint32_t errors) {
    if (!uart_on() || !s_leds_on) return;  // closed, or in standby
    emu_usart3.DATAR = data;
    emu_usart3.STATR = USART_STATR_TC | USART_STATR_RXNE | errors;
    USART3_IRQHandler();
    emu_usart3.STATR = USART_STATR_TC | USART_STATR_TXE;
}

static void uart_send(void) {
    uint8_t sent[256];
    int n = 0;
    while (n < (int)sizeof sent && uart_on() && emu_usart3.CTLR1 & USART_CTLR1_TXEIE) {
        emu_usart3.DATAR = 0x100;  // no byte
        USART3_IRQHandler();
        if (emu_usart3.DATAR != 0x100) sent[n++] = (uint8_t)emu_usart3.DATAR;
    }
    if (n) out_hex('X', sent, n);
}

// --- Standby and the boot ROM ----------------------------------------------------

void standby(void) {
    bool playing = PatternPlayer_Pause();
    WebUSB_Deinit();
    LEDMatrix_Deinit();
    bool ir = infrared_deinit();
    Uart_Pause();
    out_line("S 1");
    send_frame();
    while (!any_button()) Delay_Ms(10);  // any button wakes the badge
    out_line("S 0");
    LEDMatrix_Init();
    WebUSB_Init();
    if (ir) infrared_init();
    Uart_Resume();
    if (playing) PatternPlayer_Resume();
}

void jump_to_bootloader(void) {
    out_line("B");
    exit(0);
}

// --- Flash (flash_pages.h) --------------------------------------------------------

static bool in_store(uint32_t addr) { return addr >= STORE_FLASH_BASE && addr + FLASH_PAGE_SIZE <= STORE_FLASH_BASE + STORE_FLASH_SIZE; }

void FlashPages_Erase(uint32_t addr) {
    if (in_store(addr)) memset((void*)(uintptr_t)addr, 0xFF, FLASH_PAGE_SIZE);
}

void FlashPages_Program(uint32_t addr, const uint8_t* data) {
    if (in_store(addr)) memcpy((void*)(uintptr_t)addr, data, FLASH_PAGE_SIZE);
}

// The store lives in a file, mapped at the address it has on the chip, so
// the firmware's pointers into flash work as they are. A new file starts
// erased (all 0xFF).
#define FULL_FLASH (62 * 1024)
#define IMAGE_MIN (FULL_FLASH - 256)  // a whole image (tools/factory_image.py IMAGE_SIZE)

static void map_flash(const char* path) {
    uintptr_t page = STORE_FLASH_BASE & ~0xFFFu;
    size_t size = (STORE_FLASH_BASE + STORE_FLASH_SIZE) - page;
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        exit(1);
    }
    off_t old = lseek(fd, 0, SEEK_END);
    off_t at = old >= IMAGE_MIN ? (off_t)(page - 0x08000000u) : 0;
    if (old < at + (off_t)size) {
        uint8_t ff[4096];
        memset(ff, 0xFF, sizeof ff);
        for (off_t n = old, end = at + (off_t)size; n < end; n += sizeof ff)
            if (write(fd, ff, end - n < (off_t)sizeof ff ? (size_t)(end - n) : sizeof ff) < 0) exit(1);
    }
    void* p = mmap((void*)page, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, at);
    if (p != (void*)page) {
        fprintf(stderr, "cannot map the flash at 0x%lx\n", (unsigned long)page);
        exit(1);
    }
}

static void map_ram(uintptr_t start, size_t size) {
    void* p = mmap((void*)start, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void*)start) {
        fprintf(stderr, "cannot map RAM at 0x%lx\n", (unsigned long)start);
        exit(1);
    }
    memset(p, 0, size);
}

// --- The loop: Delay_Ms() and the reader thread ------------------------------------

void Delay_Ms(uint32_t ms) {
    send_frame();
    if (s_leds_on) uart_send();  // not in standby
    pthread_mutex_unlock(&s_lock);
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
    pthread_mutex_lock(&s_lock);
    set_pins();  // CHRG toggles without a battery
}

static int hex_bytes(const char* s, uint8_t* out, int max) {
    int n = 0;
    while (n < max && s[0] && s[1] && s[0] != '\n') {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

static void* reader(void* arg) {
    (void)arg;
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        pthread_mutex_lock(&s_lock);
        if (line[0] == 'b') {
            set_buttons((uint8_t)strtoul(line + 2, NULL, 16));
        } else if (line[0] == 'u') {
            uint8_t p[64];
            int n = hex_bytes(line + 2, p, sizeof p);
            if (n > 0 && !s_vbus) emu_log("USB is unplugged: packet dropped");
            else if (n > 0) WebUSBBulkDataOut(p, n);
        } else if (line[0] == 'p') {
            uint8_t p[2 + IR_PACKET_DATA_MAX];
            ir_packet_received(p, hex_bytes(line + 2, p, sizeof p));
        } else if (line[0] == 'i') {
            unsigned a, c;
            if (sscanf(line + 2, "%u %u", &a, &c) == 2) ir_received((uint16_t)a, (uint8_t)c);
        } else if (line[0] == 's') {
            unsigned t, g, c, v;
            if (sscanf(line + 2, "%u %u %u %u", &t, &g, &c, &v) == 4) ir_shot_received(t, g, c, v);
        } else if (line[0] == 'x') {
            if (!strncmp(line + 2, "break", 5)) uart_received(0, USART_STATR_FE);
            else if (!strncmp(line + 2, "error", 5)) uart_received(0x55, USART_STATR_PE);
            else if (!strncmp(line + 2, "lost", 4)) uart_received(0x55, USART_STATR_ORE);
            else {
                uint8_t p[512];
                int n = hex_bytes(line + 2, p, sizeof p);
                for (int i = 0; i < n; i++) uart_received(p[i], 0);
            }
        } else if (line[0] == 'v') {
            s_vbus = line[2] == '1';
            set_pins();
        } else if (line[0] == 'c') {
            s_battery = line[2] == '1' ? BATTERY_CHARGING : line[2] == '2' ? BATTERY_NONE : BATTERY_IDLE;
            set_pins();
        } else if (line[0] == 'q') {  // the pins as power.c reads them, firmware debounce or not
            set_pins();
            out_line("Q %d %d", !!(GPIOC->INDR & 1u << 3), !!(GPIOB->INDR & 1u << 22));
        }
        pthread_mutex_unlock(&s_lock);
    }
    exit(0);  // the frontend went away
}

int firmware_main(void);  // ledmatrix.c's main()

int main(int argc, char** argv) {
    const char* flash = argc > 1 ? argv[1] : "hh27-emu-flash.bin";
    map_flash(flash);
    map_ram(EMU_RAM_BASE, EMU_RAM_SIZE);
    map_ram(EMU_ROM_BASE, EMU_ROM_SIZE);  // the API table for apps (app.c)
    emu_esig.UID0 = (uint32_t)now_us() ^ (uint32_t)getpid() * 2654435761u;
    set_buttons(argc > 2 ? (uint8_t)strtoul(argv[2], NULL, 16) : 0);  // held at power-on

    pthread_mutex_lock(&s_lock);
    pthread_t t;
    pthread_create(&t, NULL, reader, NULL);
    return firmware_main();
}
