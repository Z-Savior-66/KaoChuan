#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace l2_capture::detail
{

inline constexpr uint16_t kThornEtherType = 0x88B5;
inline constexpr uint16_t kVlanEtherType8021Q = 0x8100;
inline constexpr uint16_t kVlanEtherType8021AD = 0x88A8;
inline constexpr uint16_t kThornMaxFragments = 4096;
inline constexpr uint16_t kThornDefaultChunk = 1400;
inline constexpr size_t kL2HeaderBytes = 8;

struct ParsedL2Packet
{
    uint16_t frameId = 0;
    uint16_t fragIndex = 0;
    uint16_t totalFragments = 0;
    uint16_t payloadLength = 0;
    const uint8_t* payload = nullptr;
};

inline uint16_t ReadBe16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t ReadBe32(const uint8_t* p) noexcept
{
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         | static_cast<uint32_t>(p[3]);
}

inline bool ParseEthernetL2Packet(const uint8_t* frame, size_t caplen, ParsedL2Packet& out) noexcept
{
    if (!frame || caplen < 14)
        return false;

    uint16_t etherType = ReadBe16(frame + 12);
    size_t off = 14;
    for (int vlanTags = 0;
         vlanTags < 2 && (etherType == kVlanEtherType8021Q || etherType == kVlanEtherType8021AD);
         ++vlanTags)
    {
        if (off + 4 > caplen)
            return false;
        etherType = ReadBe16(frame + off + 2);
        off += 4;
    }

    if (etherType != kThornEtherType)
        return false;
    if (off + kL2HeaderBytes > caplen)
        return false;

    const uint8_t* hdr = frame + off;
    const uint32_t frameAndFrag = ReadBe32(hdr);
    const uint16_t totalFragments = ReadBe16(hdr + 4);
    const uint16_t payloadLength = ReadBe16(hdr + 6);

    const uint16_t frameId = static_cast<uint16_t>(frameAndFrag >> 16);
    const uint16_t fragIndex = static_cast<uint16_t>(frameAndFrag & 0xFFFFu);

    if (totalFragments == 0 || totalFragments > kThornMaxFragments)
        return false;
    if (fragIndex >= totalFragments)
        return false;
    if (payloadLength == 0 || off + kL2HeaderBytes + payloadLength > caplen)
        return false;

    out.frameId = frameId;
    out.fragIndex = fragIndex;
    out.totalFragments = totalFragments;
    out.payloadLength = payloadLength;
    out.payload = hdr + kL2HeaderBytes;
    return true;
}

struct ReassemblyStats
{
    uint64_t packets = 0;
    uint64_t bytes = 0;
    uint64_t completedFrames = 0;
    uint64_t partialLostFrames = 0;
    uint64_t wireLostFragments = 0;
    uint64_t duplicateFragments = 0;
    uint64_t invalidJpegFrames = 0;
};

class FrameReassembler
{
public:
    void reset()
    {
        for (auto& s : slots_)
            s.active = false;
        haveLatest_ = false;
        haveCompleted_ = false;
        lastPacketNs_ = 0;
        lastCompletedNs_ = 0;
    }

    void flushStale(int64_t nowNs)
    {
        if (lastPacketNs_ == 0 || nowNs - lastPacketNs_ <= 50000000LL)
            return;
        for (auto& s : slots_)
            retireIncomplete(s);
    }

    bool push(const uint8_t* frame, size_t caplen, int64_t nowNs, std::vector<uint8_t>& outJpeg)
    {
        ParsedL2Packet pkt;
        if (!ParseEthernetL2Packet(frame, caplen, pkt))
            return false;

        ++stats_.packets;
        stats_.bytes += pkt.payloadLength;

        if (lastPacketNs_ > 0 && nowNs > lastPacketNs_
            && (nowNs - lastPacketNs_) > 250000000LL)
        {
            for (auto& s : slots_)
                retireIncomplete(s);
            haveLatest_ = false;
            haveCompleted_ = false;
        }
        else if (haveLatest_)
        {
            const int16_t delta = static_cast<int16_t>(pkt.frameId - latestFrameId_);
            if (delta < -16)
            {
                // Sender restarted (e.g. frameId reset to 0).
                for (auto& s : slots_)
                    retireIncomplete(s);
                haveLatest_ = false;
                haveCompleted_ = false;
            }
        }
        lastPacketNs_ = nowNs;

        if (haveCompleted_ && pkt.frameId == lastCompletedFrameId_
            && (nowNs - lastCompletedNs_) <= 50000000LL)
        {
            ++stats_.duplicateFragments;
            return false;
        }

        if (haveLatest_ && static_cast<int16_t>(pkt.frameId - latestFrameId_) < -1)
            return false;

        if (!haveLatest_ || static_cast<int16_t>(pkt.frameId - latestFrameId_) > 0)
        {
            latestFrameId_ = pkt.frameId;
            haveLatest_ = true;
        }

        Slot* target = nullptr;
        for (auto& s : slots_)
        {
            if (s.active && s.frameId == pkt.frameId)
            {
                if (s.totalFragments != pkt.totalFragments)
                {
                    retireIncomplete(s);
                    target = &s;
                }
                else
                {
                    target = &s;
                }
                break;
            }
        }

        if (!target)
        {
            for (auto& s : slots_)
            {
                if (!s.active)
                {
                    target = &s;
                    break;
                }
            }
            if (!target)
            {
                const int16_t diff = static_cast<int16_t>(slots_[0].frameId - slots_[1].frameId);
                target = (diff <= 0) ? &slots_[0] : &slots_[1];
                retireIncomplete(*target);
            }
            initSlot(*target, pkt);
        }

        if (pkt.payloadLength > target->chunkStride)
            repackSlot(*target, pkt.payloadLength);

        if (target->seen[pkt.fragIndex])
        {
            ++stats_.duplicateFragments;
            return false;
        }

        target->seen[pkt.fragIndex] = 1;
        target->lengths[pkt.fragIndex] = pkt.payloadLength;
        ++target->receivedCount;
        std::memcpy(target->slab.data() + static_cast<size_t>(pkt.fragIndex) * target->chunkStride,
                    pkt.payload, pkt.payloadLength);

        if (target->receivedCount < target->totalFragments)
            return false;

        assembleSlot(*target, outJpeg);
        target->active = false;

        for (auto& s : slots_)
        {
            if (s.active && static_cast<int16_t>(s.frameId - pkt.frameId) < 0)
                retireIncomplete(s);
        }

        lastCompletedFrameId_ = pkt.frameId;
        lastCompletedNs_ = nowNs;
        haveCompleted_ = true;

        if (outJpeg.size() < 4 || outJpeg[0] != 0xFF || outJpeg[1] != 0xD8)
        {
            ++stats_.invalidJpegFrames;
            return false;
        }

        ++stats_.completedFrames;
        return true;
    }

    ReassemblyStats stats() const noexcept { return stats_; }

private:
    struct Slot
    {
        bool active = false;
        uint16_t frameId = 0;
        uint16_t totalFragments = 0;
        uint16_t receivedCount = 0;
        uint16_t chunkStride = kThornDefaultChunk;
        std::vector<uint8_t> seen;
        std::vector<uint16_t> lengths;
        std::vector<uint8_t> slab;
    };

    void retireIncomplete(Slot& s)
    {
        if (!s.active)
            return;
        ++stats_.partialLostFrames;
        if (s.totalFragments > s.receivedCount)
            stats_.wireLostFragments += static_cast<uint64_t>(s.totalFragments - s.receivedCount);
        s.active = false;
    }

    static void initSlot(Slot& s, const ParsedL2Packet& pkt)
    {
        s.active = true;
        s.frameId = pkt.frameId;
        s.totalFragments = pkt.totalFragments;
        s.receivedCount = 0;
        s.chunkStride = (pkt.fragIndex + 1 < pkt.totalFragments)
            ? pkt.payloadLength
            : std::max<uint16_t>(kThornDefaultChunk, pkt.payloadLength);
        if (s.chunkStride == 0)
            s.chunkStride = kThornDefaultChunk;
        s.seen.assign(pkt.totalFragments, 0);
        s.lengths.assign(pkt.totalFragments, 0);
        const size_t needed = static_cast<size_t>(pkt.totalFragments) * s.chunkStride;
        if (s.slab.size() < needed)
            s.slab.resize(needed);
    }

    static void repackSlot(Slot& s, uint16_t newStride)
    {
        std::vector<uint8_t> grown(static_cast<size_t>(s.totalFragments) * newStride);
        for (uint16_t i = 0; i < s.totalFragments; ++i)
        {
            if (s.seen[i] && s.lengths[i] > 0)
            {
                std::memcpy(grown.data() + static_cast<size_t>(i) * newStride,
                            s.slab.data() + static_cast<size_t>(i) * s.chunkStride,
                            s.lengths[i]);
            }
        }
        s.slab.swap(grown);
        s.chunkStride = newStride;
    }

    static void assembleSlot(const Slot& s, std::vector<uint8_t>& outJpeg)
    {
        size_t totalBytes = 0;
        bool contiguous = true;
        for (uint16_t i = 0; i < s.totalFragments; ++i)
        {
            totalBytes += s.lengths[i];
            if (i + 1 < s.totalFragments && s.lengths[i] != s.chunkStride)
                contiguous = false;
        }
        outJpeg.resize(totalBytes);
        if (totalBytes == 0)
            return;
        if (contiguous)
        {
            std::memcpy(outJpeg.data(), s.slab.data(), totalBytes);
            return;
        }
        size_t writeOff = 0;
        for (uint16_t i = 0; i < s.totalFragments; ++i)
        {
            const uint16_t len = s.lengths[i];
            if (len > 0)
            {
                std::memcpy(outJpeg.data() + writeOff,
                            s.slab.data() + static_cast<size_t>(i) * s.chunkStride,
                            len);
                writeOff += len;
            }
        }
    }

    Slot slots_[2]{};
    bool haveLatest_ = false;
    uint16_t latestFrameId_ = 0;
    bool haveCompleted_ = false;
    uint16_t lastCompletedFrameId_ = 0;
    int64_t lastPacketNs_ = 0;
    int64_t lastCompletedNs_ = 0;
    ReassemblyStats stats_{};
};

} // namespace l2_capture::detail
