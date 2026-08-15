#ifndef BUS_H
#define BUS_H

#include <cstdint>
#include <cstddef>
#include <vector>

// ---------------------------------------------------------------------------
// MemoryRegion — describes one contiguous block of the address space.
//
// Each region has a base address and a size.  There are two ways a region
// can service a read or write:
//
//   DIRECT (read_ptr / write_ptr non-null):
//     The pointer points straight into the backing byte array for that
//     device (e.g. the RAM buffer, the ROM blob, the VRAM buffer).
//     read8 / write8 just index into it with (addr - base).
//     This is the fast path — one subtraction, one array index, done.
//
//   MMIO (read_ptr / write_ptr null, handler non-null):
//     The handler function is called instead.  Used for hardware registers
//     that have side effects on read or write (audio, display controller,
//     IRQ registers, etc.).  ctx is a void* passed back to the handler so
//     it can reach the device object without a global.
//
// A region can be read-only (write_ptr null, no write_handler) — writes are
// silently ignored.  ROM is the main example.
//
// The sentinel region {0xFFFFFFFF, ...} marks the end of a map array so we
// never need to pass a length separately.
// ---------------------------------------------------------------------------
struct MemoryRegion
{
    uint32_t base;          // first address covered by this region
    uint32_t size;          // number of bytes covered

    uint8_t *read_ptr;      // non-null  → direct read  (backing buffer + offset)
                            // null      → call read_handler
    uint8_t *write_ptr;     // non-null  → direct write (backing buffer + offset)
                            // null      → call write_handler (or ignore if that
                            //             is also null, e.g. ROM)

    // MMIO callbacks — only used when the corresponding ptr is null.
    // addr is the raw bus address (not offset).  ctx is the device pointer.
    uint8_t (*read_handler) (uint32_t addr, void *ctx);
    void    (*write_handler)(uint32_t addr, uint8_t val, void *ctx);
    void   *ctx;

    // Convenience: true if addr falls inside this region.
    bool contains(uint32_t addr) const
    {
        return addr >= base && addr < (base + size);
    }
};

// Sentinel value — place at the end of every map vector so the dispatch
// loop can stop without needing a separate length variable.
static const MemoryRegion REGION_END =
    { 0xFFFFFFFFu, 0, 0, 0, 0, 0, 0 };


// ---------------------------------------------------------------------------
// MMIO device headers.
// Bus.h includes these directly so the builder function signatures below can
// name the real class types.  Add one include per new MMIO device class.
// ---------------------------------------------------------------------------
#include "Audio.h"
#include "Ppu.h"
// #include "TimerDevice.h"   // add when timer MMIO is mapped
// #include "IrqController.h" // add when IRQ ACK register is mapped

// Aliases used in the builder signatures below so the names stay descriptive
// even if the underlying class names ever change.
typedef Audio AudioDevice;
typedef Ppu   DisplayDevice;


// ---------------------------------------------------------------------------
// MachineConfig — hardware parameters that differ between Leapster revisions.
//
// Used by EmulatorCore to select the right map builder and size buffers.
// ---------------------------------------------------------------------------
struct MachineConfig
{
    const char *name;
    uint32_t    cpu_hz;     // CPU clock in Hz
    uint32_t    ram_size;   // RAM size in bytes
    uint32_t    vram_size;  // VRAM size in bytes
    bool        has_usb;    // Leapster 2 only
    bool        has_sd;     // Leapster 2 only
    bool        has_tv_out; // L-Max / Leapster TV only
};

// One config struct per known hardware revision.
// Clock speeds other than the 2003 model are placeholders until confirmed
// by FCC filings or hardware analysis.
static const MachineConfig CFG_LEAPSTER_2003 =
    { "Leapster (2003)", 96000000u,  2*1024*1024, 64*1024, false, false, false };

static const MachineConfig CFG_LEAPSTER_2005 =
    { "Leapster (2005)", 96000000u,  2*1024*1024, 64*1024, false, false, false };

static const MachineConfig CFG_LMAX =
    { "L-Max",           96000000u,  2*1024*1024, 64*1024, false, false, true  };

static const MachineConfig CFG_LEAPSTER_TV =
    { "Leapster TV",     96000000u,  2*1024*1024, 64*1024, false, false, true  };

static const MachineConfig CFG_LEAPSTER_2 =
    { "Leapster 2",      96000000u,  2*1024*1024, 64*1024, true,  true,  false };
//                       ^^^^^^^^^
//                       placeholder — verify against FCC filing or hardware dump


// ---------------------------------------------------------------------------
// DmaMmioCtx — forward-declared here so EmulatorCore can wire the Bus*
// back-pointer after calling setMap().
//
// The DMA engine needs to read/write arbitrary CPU-bus addresses (source
// buffers may be in RAM, ROM, or cart).  Because the Bus object is created
// after the Ppu but before setMap(), EmulatorCore does the following after
// map construction:
//
//   DmaMmioCtx *dmaCtx = leapster_get_dma_ctx();
//   if (dmaCtx) dmaCtx->bus = &myBus;
//
// leapster_get_dma_ctx() is defined in Bus.cpp and returns a pointer to the
// static DmaMmioCtx that build_leapster_2003_map (and its siblings) populate.
// ---------------------------------------------------------------------------
struct DmaMmioCtx
{
    Ppu     *ppu;
    Bus     *bus;
    uint32_t shadow[5];
};

// Returns a pointer to the static DmaMmioCtx used by the last map builder
// call, or null if no map has been built yet.
DmaMmioCtx *leapster_get_dma_ctx();

// ---------------------------------------------------------------------------
// AdcCtx — ADC controller context (0x0180_0090–00AB).
// Defined in Bus.cpp; accessed here for EmulatorCore Cpu* wiring.
// ---------------------------------------------------------------------------
#include "Cpu.h"

struct AdcCtx
{
    Cpu     *cpu;
    uint32_t ch_ctrl[4];
    uint32_t fifo[0x200];
    uint32_t fifo_base;
    uint32_t fifo_head;
    bool     fifo_empty;
    bool     ts_initted;
    bool     adc_enabled;   // ch0 bit15 set AND ts_initted — enable 60 Hz ticks
    uint32_t touch_x_adc;  // current X in ADC units (0x000–0x7F0)
    uint32_t touch_y_adc;  // current Y in ADC units (0x000–0x7F0)
    bool     touch_down;   // stylus pressed
    uint32_t shadow[7];
};

struct AudioVoiceCtx
{
    Cpu     *cpu;
    uint32_t active_voices;
    uint32_t shadow_cmd;
    uint32_t shadow_r;
};

AdcCtx        *leapster_get_adc_ctx();
void           leapster_adc_frame_tick(AdcCtx *c);
AudioVoiceCtx *leapster_get_audiovoice_ctx();

// ---------------------------------------------------------------------------
// LeapsterButton — one entry per physical input on the console.
//
// This enum is hardware-agnostic: it names the buttons themselves, not their
// bit positions in the GIODataIn register. leapsterButtonBit() below is the
// only place that knows the bit layout (from MAME's toadster172 leapster.cpp
// INPUT_PORTS_START, lines 372-399).
//
// The frontend's keyboard control-mapping table (MainWindow::controlMap(),
// see MainWindow.cpp) is keyed by this same enum, so a future control-mapping
// settings dialog can bind keys to buttons without knowing anything about
// GIO bits.
// ---------------------------------------------------------------------------
enum LeapsterButton
{
    ButtonUp = 0,
    ButtonDown,
    ButtonLeft,
    ButtonRight,
    ButtonB,
    ButtonA,
    ButtonHome,
    ButtonHint,
    ButtonPause,
    ButtonVolumeDown,
    ButtonVolumeUp,
    ButtonBrightnessDown,
    ButtonBrightnessUp,
    ButtonContrast,
    ButtonCount   // sentinel — number of real buttons, not a button itself
};

// Returns the GIODataIn bit for a given LeapsterButton (0 if none defined).
uint32_t leapsterButtonBit(LeapsterButton button);

// ---------------------------------------------------------------------------
// ButtonsCtx — GIODataIn button state.
//
// mask uses the SAME bit positions as the GIODataIn register itself (bit set
// = that button is currently held). This is what gio_read() consumes
// directly, and what EmulatorCore::setButtonState() writes once per emulated
// frame — the button-input equivalent of AdcCtx::touch_x_adc/touch_y_adc/
// touch_down. The GUI thread never touches this struct directly.
// ---------------------------------------------------------------------------
struct ButtonsCtx
{
    uint32_t mask;
};

ButtonsCtx *leapster_get_buttons_ctx();
struct TimerCtx
{
    Cpu     *cpu;       // set by EmulatorCore after map construction
    uint32_t ticks[3];
    uint32_t ctrl[3];
    uint32_t limit[3];
    uint32_t shadow[3][3]; // [timer][reg] write accumulators
    // UART TX shadow accumulator (byte-assemble before acting on full word)
    uint32_t uart_tx_shadow;
    uint32_t uart_st_shadow;
    // Free-running timer simulation.
    // EmulatorCore increments totalCpuCycles by cpu.step()'s return value
    // every instruction.  timer_read snapshots the delta since the last
    // ticks[] write and converts it to 16 MHz timer ticks on the fly.
    uint64_t totalCpuCycles;         // running total CPU cycles executed
    uint64_t cpuCyclesAtWrite[3];    // totalCpuCycles when ticks[i] was last set
    uint32_t cpuHz;                  // CPU clock rate; set by EmulatorCore
};
TimerCtx      *leapster_get_timer_ctx();

// ---------------------------------------------------------------------------
// leapster_timer_tick — checks all three hardware timers for overflow against
// the current TimerCtx::totalCpuCycles and fires the matching IRQ.
//
// Mirrors MAME's leapster_timer_overflow() emu_timer callback: when a
// timer's free-running tick count reaches its limit[], the tick count resets
// to 0 (timer rescheduled for a full period), and if ctrl[] bit 0 is set,
// the corresponding IRQ (timer0=0x19, timer1=0x1A, timer2=0x1E — decimal
// 25/26/30) is asserted into the CPU.
//
// Call this immediately after any update to TimerCtx::totalCpuCycles, i.e.
// once per cpu.step() in EmulatorCore, so overflow is detected at the same
// granularity MAME's scheduler would deliver it.
// ---------------------------------------------------------------------------
void leapster_timer_tick(TimerCtx *ctx);

// Reset all MMIO state for a new emulation session.
void leapster_reset_mmio(bool cart_present);

// Set a callback invoked on every UART TX byte (0x0180_D510 writes).
// fn(ctx, ch) is called from the emulation thread — use a thread-safe
// mechanism (e.g. QMetaObject::invokeMethod with Qt::QueuedConnection) in
// the callback body if the recipient is a Qt widget.
void leapster_set_uart_callback(void (*fn)(void*, char), void *ctx);


//
// Each function takes pointers to the already-allocated backing buffers and
// device objects, and returns a fully populated region vector ready to be
// handed to Bus.  EmulatorCore calls the right one based on the ROM ID.
//
// To add a new region to any map, push_back a MemoryRegion into the vector
// before the REGION_END push.  See build_leapster_2003_map() in Bus.cpp for
// detailed comments on each field.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Cartridge ROM address constants.
//
// All map builders accept an optional cartridge ROM pointer + size.
// Pass cart = null / cart_size = 0 when no cartridge is loaded; the builders
// simply skip the cart region in that case so the bus stays consistent.
// ---------------------------------------------------------------------------
static const uint32_t CART_BASE     = 0x80000000u;
static const uint32_t CART_MAX_SIZE = 0x01000000u; // 16 MB visible window

std::vector<MemoryRegion> build_leapster_2003_map(
    uint8_t       *ram,       uint32_t ram_size,
    const uint8_t *rom,       uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart = 0,  uint32_t cart_size = 0);

// Leapster 2005 is believed identical to 2003 at the hardware register level.
// Replace this with its own builder if differences are found.
std::vector<MemoryRegion> build_leapster_2005_map(
    uint8_t       *ram,       uint32_t ram_size,
    const uint8_t *rom,       uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart = 0,  uint32_t cart_size = 0);

// L-Max — stub until TV-out MMIO range is known.
std::vector<MemoryRegion> build_lmax_map(
    uint8_t       *ram,       uint32_t ram_size,
    const uint8_t *rom,       uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart = 0,  uint32_t cart_size = 0);

// Leapster 2 — stub until USB/SD MMIO ranges are known.
std::vector<MemoryRegion> build_leapster2_map(
    uint8_t       *ram,       uint32_t ram_size,
    const uint8_t *rom,       uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart = 0,  uint32_t cart_size = 0);

// Leapster TV - stub until 2P controller and TV out MMIO ranges are known.
std::vector<MemoryRegion> build_lstrtv_map(
    uint8_t       *ram,       uint32_t ram_size,
    const uint8_t *rom,       uint32_t rom_size,
    AudioDevice   *audio,
    DisplayDevice *display,
    const uint8_t *cart = 0,  uint32_t cart_size = 0);


// ---------------------------------------------------------------------------
// Bus — central address decoder.
//
// EmulatorCore constructs all subsystems, builds a region map with the
// appropriate builder function above, then calls Bus::setMap().
//
// The CPU only ever calls Bus::read*/write*; it never touches subsystems
// directly.  read8 is the primitive; all wider reads compose from it so
// there is one place to add mirroring / open-bus behaviour later.
// ---------------------------------------------------------------------------
class Bus
{
public:
    Bus();

    // Replace the active memory map.  Called once after ROM is identified
    // and subsystems are allocated.  Bus does NOT take ownership of any
    // pointer stored in the regions.
    void setMap(const std::vector<MemoryRegion> &regions);

    // -----------------------------------------------------------------------
    // Unmapped-access callback — fired when read8/write8 hits an address
    // that has no matching region in the current map.
    //
    // fn(ctx, addr, isWrite, val):
    //   addr    — the bus address that was accessed
    //   isWrite — true for writes, false for reads
    //   val     — the byte value (write: data written; read: always 0xFF)
    //
    // Install from EmulatorCore after setMap(); the callback runs on the
    // emulation thread, so use a thread-safe mechanism (e.g. queued signal)
    // if the handler touches Qt widgets.
    // -----------------------------------------------------------------------
    typedef void (*UnmappedAccessFn)(void *ctx, uint32_t addr,
                                     bool isWrite, uint8_t val);
    void setUnmappedCallback(UnmappedAccessFn fn, void *ctx)
    {
        m_unmappedFn  = fn;
        m_unmappedCtx = ctx;
    }

    // -----------------------------------------------------------------------
    // Read interface — read8 is the primitive; 16/32 compose from it (LE).
    // -----------------------------------------------------------------------
    uint8_t  read8 (uint32_t addr);
    uint16_t read16(uint32_t addr);
    uint32_t read32(uint32_t addr);

    // -----------------------------------------------------------------------
    // Write interface — write8 is the primitive; 16/32 decompose to it.
    // -----------------------------------------------------------------------
    void write8 (uint32_t addr, uint8_t  val);
    void write16(uint32_t addr, uint16_t val);
    void write32(uint32_t addr, uint32_t val);

    // Expose the region list for debug tools (e.g. BusDebugger address classifier).
    const std::vector<MemoryRegion> &regions() const { return m_regions; }

private:
    // The active memory map.  Populated by setMap().
    // Linear scan is fine for the Leapster's small region count (~6-8 max).
    // If profiling ever shows this is hot, replace with a sorted vector +
    // binary search, or build a flat 4KB-page pointer table on top of it.
    std::vector<MemoryRegion> m_regions;

    // Unmapped-access notification callback (may be null).
    UnmappedAccessFn m_unmappedFn;
    void            *m_unmappedCtx;

    // ---------------------------------------------------------------------------
    // Fast-path cached pointers — set by setMap(), checked before the region walk.
    //
    // Read order:  ROM (primary) → ROM mirror → main RAM → ext RAM → cart → walk
    // Write order: main RAM → ext RAM → walk  (ROM and cart are never writable)
    //
    // Any pointer that is null means that region is absent in the current map
    // (e.g. ext RAM is null on Leapster 1, cart is null when no cart is loaded).
    // ---------------------------------------------------------------------------

    // BIOS ROM at 0x40000000 (primary mapping)
    const uint8_t *m_romPtr;      // backing buffer start
    uint32_t       m_romBase;     // 0x40000000
    uint32_t       m_romSize;

    // ROM mirror at 0x00000000 (same buffer, different base)
    const uint8_t *m_romMirrorPtr;
    uint32_t       m_romMirrorBase; // 0x00000000
    uint32_t       m_romMirrorSize;

    // Main RAM at 0x3C000000
    uint8_t       *m_ramPtr;
    uint32_t       m_ramBase;     // 0x3C000000
    uint32_t       m_ramSize;

    // Extended RAM at 0x3C200000 (mapped on ALL variants; MAME always maps this range)
    uint8_t       *m_extRamPtr;
    uint32_t       m_extRamBase;  // 0x3C200000
    uint32_t       m_extRamSize;

    // Cartridge ROM at 0x80000000 (null when no cart loaded)
    const uint8_t *m_cartPtr;
    uint32_t       m_cartBase;    // 0x80000000
    uint32_t       m_cartSize;
};

// Minimal pre-BIOS map: VRAM + VRAM overflow sink + LCD MMIO only.
// Used by EmulatorCore before any ROM is loaded so loadTestFrame() has a
// live write target.  wireSubsystems() replaces this with the full map.
std::vector<MemoryRegion> build_vram_only_map(DisplayDevice *display);

#endif // BUS_H