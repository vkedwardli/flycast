/*
	Copyright 2022 flyinghead

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once
#include "types.h"
#include "net_platform.h"
#include "miniupnp.h"
#include "cfg/option.h"
#include "emulator.h"
#include "oslib/oslib.h"

#include "ui/measure.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <future>
#include <vector>

class NaomiNetwork
{
public:
	class Exception : public FlycastException
	{
	public:
		Exception(const std::string& reason) : FlycastException(reason) {}
	};

	~NaomiNetwork() { shutdown(); }

	std::future<bool> startNetworkAsync()
	{
		networkStopping = false;
		_startNow = false;
		return std::async(std::launch::async, [this] {
			ThreadName _("NaomiNetwork-start");
			bool res = startNetwork();
			emu.setNetworkState(res);
			return res;
		});
	}

	void shutdown()
	{
		enableNetworkBroadcast(false);
		emu.setNetworkState(false);
		if (sock != INVALID_SOCKET)
		{
			closesocket(sock);
			sock = INVALID_SOCKET;
		}
	}

	// A new link: forget the packets of the last one. first: the number of its first packet
	void restartLink(u16 first)
	{
		received.clear();
		sent.clear();
		nextNumber = first;
		cabinetsBefore = -1;
		helloData.clear();
		anyNumber = false;
	}

	// How many cabinets before the previous one are there, by its last Hello. -1: none came.
	// Its data is copied if there is some new
	int receiveHello(u8 *data, u32 size)
	{
		poll();
		memcpy(data, helloData.data(), std::min<size_t>(size, helloData.size()));
		helloData.clear();
		return cabinetsBefore;
	}

	void sendHello(const u8 *data, u32 size, u16 cabinets)
	{
		verify(size < sizeof(Packet::data.payload));
		Packet packet(Hello);
		packet.data.packetNumber = cabinets;
		memcpy(packet.data.payload, data, size);
		send(&nextPeer, &packet, packet.size(size));
	}

	// Gives the packets strictly in order
	bool receive(u8 *data, u32 size, u16 *packetNumber)
	{
		poll();
		auto it = std::find_if(received.begin(), received.end(), [this](const DataPacket& p) { return p.number == nextNumber; });
		if (it == received.end())
			return false;

		memcpy(data, it->data.data(), std::min(size, (u32)it->data.size()));
		*packetNumber = nextNumber++;
		received.erase(it);

		return true;
	}

	// The next packet isn't coming: go on with the oldest one that is here
	void skipMissing()
	{
		if (received.empty())
		{
			anyNumber = true;
			return;
		}
		auto it = std::min_element(received.begin(), received.end(), [this](const DataPacket& a, const DataPacket& b) {
			return (u16)(a.number - nextNumber) < (u16)(b.number - nextNumber);
		});
		nextNumber = it->number;
	}

	// The next cabinet may have missed some. It drops those that it has
	void resend()
	{
		for (size_t skip = 0; skip < sent.size(); )
			skip += sendLast(sent.size(), skip);
	}

	void send(u8 *data, u32 size, u16 packetNumber)
	{
		verify(size < sizeof(Packet::data.payload));
		sent.push_back({ packetNumber, std::vector<u8>(data, data + size) });
		// A cabinet can't get further ahead of the next one than this
		while (sent.size() > (size_t)slotCount)
			sent.pop_front();
		// The one before goes along, in case it got lost
		sendLast(2);
	}

	int getSlotCount() const { return slotCount; }
	int getSlotId() const { return slotId; }
	void startNow() {
		if (config::ActAsServer)
			_startNow = true;
	}
	void setMaxSlots(int maxSlots, bool satelliteSupported) {
		this->maxSlots = maxSlots;
		this->satelliteSupported = satelliteSupported;
	}

private:
	enum PacketType : u16 {
		SyncReq,
		SyncReply,
		Start,
		Data,
		Ack,
		NAck,
		Hello
	};

	#pragma pack(push, 1)
	struct Packet
	{
		Packet(PacketType type = SyncReq) : type(type) {}

		PacketType type;
		union {
			struct {
				u16 nodeId;
				u16 nextNodePort;
				u32 nextNodeIp;
			} sync;
			struct {
				u16 nodeCount;
			} start;
			struct {
				u16 packetNumber;
				u8 payload[0x4000];
			} data;
		};

		size_t size(size_t dataSize = 0) const
		{
			size_t sz = sizeof(type);
			switch (type) {
			case SyncReq:
			case SyncReply:
				sz += sizeof(sync);
				break;
			case Start:
				sz += sizeof(start);
				break;
			case Data:
			case Hello:
				sz += sizeof(data.packetNumber) + dataSize;
				break;
			default:
				break;
			}
			return sz;
		}
	};
	#pragma pack(pop)

	struct DataPacket
	{
		u16 number;
		std::vector<u8> data;
	};

	// Sends the last ones, newest first, as many as fit in one datagram, and returns how many.
	// Above 1200 bytes, VPNs such as Tailscale would have to split it.
	size_t sendLast(size_t count, size_t skip = 0)
	{
		Packet packet(Data);
		packet.data.packetNumber = 0;	// how many are inside
		size_t size = 0;
		for (auto it = sent.rbegin() + skip; it != sent.rend() && packet.data.packetNumber < count; ++it)
		{
			const u16 head[2] { it->number, (u16)it->data.size() };
			const size_t newSize = size + sizeof(head) + it->data.size();
			if (newSize > sizeof(packet.data.payload) || (size != 0 && newSize > 1200))
				break;
			memcpy(packet.data.payload + size, head, sizeof(head));
			memcpy(packet.data.payload + size + sizeof(head), it->data.data(), it->data.size());
			size = newSize;
			packet.data.packetNumber++;
		}
		// GDXSV_TEST_NETLOSS: this many of 10000 datagrams get lost, from 30 s after the first one
		static const int loss = std::getenv("GDXSV_TEST_NETLOSS") != nullptr ? atoi(std::getenv("GDXSV_TEST_NETLOSS")) : 0;
		static int count_;
		static u32 seed = 12345 + slotId * 777;
		seed = seed * 1103515245 + 12345;
		if (++count_ % 600 == 1)
			MEASURE_TRACE("netsize", packet.size(size) * 10 + packet.data.packetNumber);
		if (loss > 0 && count_ > 1800 && (int)((seed >> 16) % 10000) < loss)
		{
			MEASURE_TRACE("netlost", sent.back().number);
			return packet.data.packetNumber;
		}
		send(&nextPeer, &packet, packet.size(size));
		return packet.data.packetNumber;
	}

	void receiveData(u16 number, const u8 *data, size_t size);

	bool init();

	void createSocket();

	bool startNetwork();

	void poll()
	{
		Packet packet;
		sockaddr_in addr;
		while (true)
		{
			socklen_t len = sizeof(addr);
			int rc = recvfrom(sock, (char *)&packet, sizeof(packet), 0, (sockaddr *)&addr, &len);
			if (rc == -1)
			{
				int error = get_last_error();
				if (error == L_EWOULDBLOCK || error == L_EAGAIN)
					break;
#ifdef _WIN32
				if (error == WSAECONNRESET)
					// Happens if the previous send resulted in an ICMP Port Unreachable message
					break;
#endif
				throw Exception("Receive error: errno " + std::to_string(error));
			}
			if (rc < (int)packet.size(0))
				throw Exception("Receive error: truncated packet");
			receive(&addr, &packet, rc);
		}
	}

	bool receive(const sockaddr_in *addr, const Packet *packet, u32 size);

	void sendAck(const sockaddr_in *addr, bool ack = true)
	{
		Packet packet(ack ? Ack : NAck);
		send(addr, &packet, packet.size());
	}

	void send(const sockaddr_in *addr, const Packet *packet, u32 size)
	{
		int rc = sendto(sock, (const char *)packet, size, 0,
				(sockaddr *)addr, sizeof(*addr));
		if (rc != (int)size)
			throw Exception("Send failed: errno " + std::to_string(get_last_error()));
		DEBUG_LOG(NETWORK, "Sent port %d pckt %d size %x", ntohs(addr->sin_port), packet->type, size - (u32)packet->size(0));
	}

	sock_t sock = INVALID_SOCKET;
	int slotCount = 0;
	int slotId = 0;
	std::atomic<bool> networkStopping{ false };
	MiniUPnP miniupnp;

	sockaddr_in nextPeer;
	std::deque<DataPacket> received;
	std::deque<DataPacket> sent;	// the last few
	u16 nextNumber = 0;				// of the next packet to give
	bool anyNumber = false;			// the next one to arrive counts as the next packet
	int cabinetsBefore = -1;
	std::vector<u8> helloData;
	bool _startNow = false;
	int maxSlots = 0;
	bool satelliteSupported = false;

	// Server stuff
	struct Slave
	{
		int state;
		sockaddr_in addr;
	};
	std::vector<Slave> slaves;

	// Client stuff
	u32 serverIp;

public:
	static constexpr u16 SERVER_PORT = 37391;
};
extern NaomiNetwork naomiNetwork;

void setNaomiNetworkConfig(int node, int nodeCount, bool satellite = false);
std::pair<int, bool> naomiNetworkMaxNodes();
