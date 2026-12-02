// SPDX-License-Identifier: GPL-2.0-or-later
#include "incoming_spice_messages.h"

#include <cassert>
#include <vector>

using Status = IncomingSpiceMessages::Status;

static std::vector<uint8_t> make_message(uint32_t type, std::size_t payload_size, uint8_t tag)
{
    std::vector<uint8_t> bytes(sizeof(VDAgentMessage) + payload_size, tag);
    const VDAgentMessage header{VD_AGENT_PROTOCOL, type, 0, static_cast<uint32_t>(payload_size)};
    std::memcpy(bytes.data(), &header, sizeof(header));
    return bytes;
}

int main()
{
    IncomingSpiceMessages reader;
    const auto client = make_message(VD_AGENT_CLIPBOARD, 4096, 17);
    const auto server = make_message(VD_AGENT_CLIPBOARD, 88512, 29);
    const auto notice = make_message(VD_AGENT_ANNOUNCE_CAPABILITIES, 8, 33);

    const auto result = reader.append(VDP_CLIENT_PORT, notice.data(), notice.size());
    assert(result.status == Status::Complete && !result.fragmented && result.bytes == notice);
    assert(reader.append(VDP_SERVER_PORT, server.data(), 9).status == Status::Pending);
    assert(reader.append(VDP_CLIENT_PORT, client.data(), 2048).status == Status::Pending);
    auto second = reader.append(VDP_SERVER_PORT, server.data() + 9, 2048);
    assert(second.status == Status::Pending && second.type == VD_AGENT_CLIPBOARD);
    assert(reader.append(VDP_CLIENT_PORT, client.data() + 2048, 2048).status == Status::Pending);
    auto finished_client = reader.append(VDP_CLIENT_PORT, client.data() + 4096, client.size() - 4096);
    assert(finished_client.status == Status::Complete && finished_client.fragmented &&
            finished_client.bytes == client);

    std::size_t offset = 2057;
    while (server.size() - offset > 2048) {
        assert(reader.append(VDP_SERVER_PORT, server.data() + offset, 2048).status == Status::Pending);
        offset += 2048;
    }
    auto finished_server = reader.append(VDP_SERVER_PORT, server.data() + offset, server.size() - offset);
    assert(finished_server.status == Status::Complete && finished_server.fragmented &&
            finished_server.bytes == server);
    assert(reader.append(VDP_SERVER_PORT, notice.data(), 9).status == Status::Pending);
    reader.clear();
    const auto after_reset = reader.append(VDP_SERVER_PORT, notice.data(), notice.size());
    assert(after_reset.status == Status::Complete && !after_reset.fragmented && after_reset.bytes == notice);
}
