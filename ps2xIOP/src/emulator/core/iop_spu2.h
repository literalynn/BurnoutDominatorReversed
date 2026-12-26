#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace ps2x
{
    class StateArchive;
}

namespace ps2x::iop::detail
{
    // SPU2 sound processor: 2 MiB of sound RAM, two cores of 24 ADPCM voices, the register
    // file at 0x1F900000 and the transfer paths (TSA + PIO data port, DMA). Time is driven by the
    // IOP cycle count: one output sample every CyclesPerSample cycles (48 kHz). Samples are made in
    // batches, before anything can tell: an access to a register or to sound RAM they change, and
    // the first one that may raise the IRQ (dueCycle).
    //
    // Modelled: ADPCM decode with Gaussian interpolation across blocks, ADSR envelopes, volume
    // sweeps, pitch, key on/off, loop addresses (a written loop address holds until the next
    // key on, as in PCSX2), ENDX, the IRQ raised when a voice fetches (or a transfer or the
    // mixer touches) the address in IRQA, STATX/ATTR/SPDIF IRQ status, the dry mix of each core
    // (MMIX gates), core 0 feeding core 1's external input, the memory output buffers and a
    // stereo output ring, the reverb (wet mix through VMIXEL/VMIXER and MMIX, the work area from
    // ESA to EEA, EVOL). Not modelled yet: noise, pitch modulation and ADMA streaming.
    class Spu2
    {
    public:
        static constexpr uint32_t RegBase = 0x1F900000u;
        static constexpr uint32_t RegEnd = 0x1F900800u;
        static constexpr uint32_t RamWords = 0x100000u; // 16-bit words
        static constexpr uint32_t RamMask = RamWords - 1u;
        static constexpr uint64_t CyclesPerSample = 768u; // 36.864 MHz IOP clock / 48 kHz
        static constexpr int CoreCount = 2;
        static constexpr int VoiceCount = 24;
        static constexpr uint32_t SampleRate = 48000u;

        // Register offsets inside a core block (core 1 is at +0x400).
        static constexpr uint32_t RegPmon = 0x180u;
        static constexpr uint32_t RegNon = 0x184u;
        static constexpr uint32_t RegVmixl = 0x188u;
        static constexpr uint32_t RegVmixel = 0x18Cu;
        static constexpr uint32_t RegVmixr = 0x190u;
        static constexpr uint32_t RegVmixer = 0x194u;
        static constexpr uint32_t RegMmix = 0x198u;
        static constexpr uint32_t RegAttr = 0x19Au;
        static constexpr uint32_t RegIrqa = 0x19Cu; // high word, low word at +2
        static constexpr uint32_t RegKon = 0x1A0u;
        static constexpr uint32_t RegKoff = 0x1A4u;
        static constexpr uint32_t RegTsa = 0x1A8u;
        static constexpr uint32_t RegData = 0x1ACu;
        static constexpr uint32_t RegAdmas = 0x1B0u;
        static constexpr uint32_t RegVoiceAddress = 0x1C0u; // 12 bytes per voice
        // Reverb work area: ESA (high word, low word at +2) to EEA (high bits only, the low word is
        // 0xFFFF). The reverb's own addresses follow ESA, in pairs, relative to the buffer position.
        static constexpr uint32_t RegEsa = 0x2E0u;
        static constexpr uint32_t RegEea = 0x33Cu;
        static constexpr uint32_t RegEndx = 0x340u;
        static constexpr uint32_t RegStatx = 0x344u;
        // Absolute offsets of the per-core volume block (core 1 is at +0x28).
        static constexpr uint32_t RegMvol = 0x760u;  // MVOLL, MVOLR (volume/sweep format)
        static constexpr uint32_t RegEvol = 0x764u;  // EVOLL, EVOLR: reverb output volume (plain)
        static constexpr uint32_t RegBvol = 0x76Cu;  // BVOLL, BVOLR: external input (core 0 into core 1)
        static constexpr uint32_t RegReverbVolumes = 0x774u; // IIR, COMB1-4, WALL, APF1, APF2, IN_L, IN_R
        static constexpr uint32_t RegMvolx = 0x770u; // MVOLXL, MVOLXR: current master volume
        static constexpr uint32_t RegSpdifIrqInfo = 0x7C2u;

        static constexpr uint16_t AttrEnable = 0x8000u;
        static constexpr uint16_t AttrEffectEnable = 0x0080u; // the reverb writes its work area
        static constexpr uint16_t AttrIrqEnable = 0x0040u;
        static constexpr uint16_t AttrTransferMask = 0x0030u; // 1 = PIO write, 2 = DMA write, 3 = DMA read
        // STATX: 0 when idle, StatxBusy while a transfer runs, StatxDone once it finished and
        // until the transfer mode is cleared in ATTR (this is the protocol libsd polls).
        static constexpr uint16_t StatxDone = 0x0080u;
        static constexpr uint16_t StatxBusy = 0x0400u;

        Spu2();

        void reset();
        void serialize(ps2x::StateArchive &archive);

        [[nodiscard]] static constexpr bool owns(uint32_t physical) noexcept
        {
            return physical >= RegBase && physical < RegEnd;
        }

        [[nodiscard]] uint16_t read16(uint32_t physical);
        void write16(uint32_t physical, uint16_t value);

        // IOP RAM <-> SPU RAM at the core's TSA (which advances past the transfer).
        void dmaWrite(int core, const uint8_t *source, uint32_t bytes);
        void dmaRead(int core, uint8_t *destination, uint32_t bytes);
        void dmaStarted(int core);
        void dmaCompleted(int core);

        // Run emulated time up to the given IOP cycle.
        void advanceTo(uint64_t cycle);
        // The latest cycle at which advanceTo() must be called: at most a batch of samples waits, and
        // none that may raise the IRQ (UINT64_MAX when no voice plays).
        [[nodiscard]] uint64_t dueCycle() const noexcept { return m_dueCycle; }
        // The owner's cycle count: register and transfer accesses first make the samples due by it.
        // Without it, the owner calls advanceTo() before every access.
        void setClock(const uint64_t *cycle) noexcept { m_clock = cycle; }

        // Called when a core asserts its IRQ line (once per assertion); the owner raises IOP IRQ 9.
        std::function<void()> raiseIrq;

        // Interleaved stereo int16 at SampleRate; returns the number of frames written. The
        // ring drops its oldest frames when the consumer is slower than the emulation.
        size_t readAudio(int16_t *destination, size_t frames);
        [[nodiscard]] uint64_t producedFrames() const noexcept { return m_producedFrames; }
        // Output frames in a row that were exactly silent, up to the last one mixed.
        [[nodiscard]] uint64_t silentFrames() const noexcept { return m_silentFrames; }

        // Introspection for tests and diagnostics.
        [[nodiscard]] uint16_t soundRam(uint32_t wordAddress) const noexcept { return m_ram[wordAddress & RamMask]; }
        void setSoundRam(uint32_t wordAddress, uint16_t value) noexcept { m_ram[wordAddress & RamMask] = value; }
        [[nodiscard]] uint32_t activeVoices() const noexcept { return m_activeVoices; }
        [[nodiscard]] uint32_t voiceNextAddress(int core, int voice) const noexcept;

        // Decode one 16-byte ADPCM block (8 words) into 28 samples; history is updated.
        static void decodeAdpcm(const uint16_t *block, int32_t &history1, int32_t &history2, int16_t *samples) noexcept;

        // A volume register in the SPU volume format: bit 15 clear, a fixed volume in bits 0-14
        // (half the level); bit 15 set, a sweep (bit 14 exponential, 13 decrease, 12 negative
        // phase, bits 2-6 shift, 0-1 step) that moves the current level once per sample.
        struct Volume
        {
            uint16_t reg = 0u;
            int32_t level = 0; // current level, -0x8000..0x7FFF
            uint32_t counter = 0u;

            void set(uint16_t value) noexcept;
            // Called for every voice at every sample; only a sweeping volume changes.
            void step() noexcept
            {
                if ((reg & 0x8000u) != 0u)
                    sweep();
            }
            void sweep() noexcept;
        };

        static constexpr uint64_t kNever = ~uint64_t{0};

    private:
        enum class Phase : uint8_t
        {
            Off,
            Attack,
            Decay,
            Sustain,
            Release,
        };

        struct Voice
        {
            std::array<Volume, 2> volume{};
            uint16_t pitch = 0;
            uint16_t adsr1 = 0;
            uint16_t adsr2 = 0;
            uint32_t startAddress = 0;
            uint32_t loopAddress = 0;
            uint32_t nextAddress = 0;

            bool active = false;
            bool needBlock = false;
            bool customLoop = false; // the loop address was written since key on
            Phase phase = Phase::Off;
            int32_t level = 0;
            uint32_t counter = 0;
            uint32_t position = 0; // 12 fractional bits, into the current block
            uint8_t blockFlags = 0;
            int32_t history1 = 0;
            int32_t history2 = 0;
            // The last three samples of the previous block, then this block's 28: the
            // interpolation reads the four samples ending at the current one.
            std::array<int16_t, 31> samples{};
        };

        struct Core
        {
            uint16_t attr = 0;
            uint32_t irqAddress = 0;
            uint32_t transferAddress = 0;
            uint32_t endx = 0;
            bool dmaBusy = false;
            bool dmaDone = false; // transfer finished while the ATTR transfer mode is still set
            uint32_t outPosition = 0; // write position inside the memory output buffers (0..0x1FF)
            std::array<Volume, 2> master{};
            std::array<Voice, VoiceCount> voices;
        };

        // Reverb of one core, after psx-spx's "SPU Reverb Formula" and PCSX2's SPU2 reverb: the wet
        // mix goes down to 24 kHz through a 39-tap FIR, left and right on alternate output samples
        // at the same buffer position, and the result comes back up through the same filter.
        struct Reverb
        {
            // Wet input and reverb output per side, each sample at i and i + 64 so that the last
            // 39 are always contiguous; the output holds zeros on the other side's samples.
            std::array<std::array<int16_t, 128>, 2> input{};
            std::array<std::array<int16_t, 128>, 2> output{};
            uint32_t slot = 0;     // next slot of the histories, 0..63
            uint32_t position = 0; // buffer position after ESA, one word every two samples
            bool right = false;    // this output sample computes the right side
        };

        static constexpr uint32_t kBatch = 128u; // samples made at once, at most (2.7 ms)

        // One core's voices over a batch.
        struct VoiceMix
        {
            std::array<std::array<int32_t, kBatch>, 2> dry, wet; // left, right
            std::array<std::array<int32_t, kBatch>, 2> memory;   // voices 1 and 3, for the memory output
        };

        void writeRegister(uint32_t offset, uint16_t value);
        void runSamples(uint32_t count, bool quiet);
        void runVoice(int core, int index, uint32_t count, VoiceMix &mix);
        [[nodiscard]] uint32_t quietSamples() noexcept;
        [[nodiscard]] bool changesQuiet(uint32_t offset, uint16_t value) const noexcept;
        void sync();
        void changed() noexcept;
        void reverbSample(int core, const int32_t (&input)[2], int32_t (&output)[2], bool quiet);
        void keyOn(int core, int voice);
        void keyOff(int core, int voice);
        void stopVoice(int core, int voice);
        void fetchBlock(int core, int voice);
        static uint32_t runEnvelope(Voice &voice, uint32_t count, int32_t *levels) noexcept;
        void testIrqRange(int core, uint32_t firstWord, uint32_t words);
        void testIrqAllCores(uint32_t wordAddress);
        void assertIrq(int core);
        void refreshActiveCount() noexcept;
        [[nodiscard]] uint32_t maskOf(int core, uint32_t offset) const noexcept;
        [[nodiscard]] uint32_t addressPair(int core, uint32_t offset) const noexcept;
        [[nodiscard]] uint32_t reverbEnd(int core) const noexcept;
        [[nodiscard]] bool reverbRuns(int core) const noexcept;
        void loadVersion2(ps2x::StateArchive &archive);

        std::vector<uint16_t> m_ram;
        std::array<uint16_t, 0x400> m_raw{}; // register backing store, indexed by byte offset / 2
        std::array<Core, CoreCount> m_cores;
        std::array<Reverb, CoreCount> m_reverb{};
        uint16_t m_spdifIrqInfo = 0;
        uint32_t m_activeVoices = 0;
        uint32_t m_enabledCores = 0; // bit per core whose ATTR enable bit is set
        uint64_t m_nextSampleCycle = 0;
        uint64_t m_dueCycle = kNever;
        uint32_t m_quiet = 0; // coming samples known to raise no IRQ and to be the same made in a batch
        bool m_pitchMatters = false; // a voice's pitch decides when the next IRQ comes
        const uint64_t *m_clock = nullptr;

        mutable std::mutex m_audioMutex;
        std::vector<int16_t> m_audio; // interleaved ring
        size_t m_audioHead = 0;       // next frame to read
        size_t m_audioCount = 0;      // frames stored
        uint64_t m_producedFrames = 0;
        uint64_t m_silentFrames = 0; // host-side observation, not saved
    };
}
