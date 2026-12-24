#pragma once
#include "janus_proto.h"
#include <bitset>
namespace janus {
struct KmCommand {uint8_t command;std::vector<uint8_t> payload;};
struct KmTranslation {
    bool valid=false;uint32_t command=0,sequence=0,random=0;
    std::vector<KmCommand> commands;
};
/* This decoder follows the repository's kmbox_net client wire format.
 * Unsupported configuration/LCD/path-automation commands are rejected. */
KmTranslation decodeKmNet(std::span<const uint8_t> bytes,uint32_t uuid);
}
