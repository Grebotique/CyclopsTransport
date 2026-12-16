#pragma once

#include <Transport/GenericTransport.hpp>

#include <shared_mutex>
#include <vector>
#include <map>
#include <queue>
#include <enet/enet.h>
#include <optional>
#include <Transport/Task.hpp>

//Enet over UDP transport layer



class EnetTransport : public GenericTransport, public Task
{
private:
	static bool enet_init;
	std::optional<NetworkInterface> Interface;
	int Port;
	ENetHost *host = nullptr;
	int ChannelCount = 4;
	int MaxPeers = 4;
	bool Connected;
	//Read and write take a shared copy
	//Connect takes a shared copy
	//Disconnect takes a unique copy
	mutable std::shared_mutex client_mutex;
	struct ENetConnection
	{
		ENetPeer* peer;
		std::mutex incoming_mutex, outgoing_mutex;
		std::queue<std::pair<ENetPacket*, int>> incoming_packets;
		std::vector<std::pair<ENetPacket*, int>> outgoing_packets;

		ENetConnection(ENetPeer *in_peer)
			:peer(in_peer)
		{}
	};
	std::map<std::shared_ptr<ConnectionToken>, struct ENetConnection> connections;

public:
	using EnetUniquePacket = std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)>;

	EnetTransport(int inPort, std::optional<NetworkInterface> inInterface);

	virtual ~EnetTransport();

	std::shared_ptr<ConnectionToken> Connect(std::string address);
	std::shared_ptr<ConnectionToken> Connect(ENetAddress &address);

	virtual std::vector<std::shared_ptr<ConnectionToken>> GetClients() const override;

	EnetUniquePacket Receive(std::shared_ptr<ConnectionToken> token, int &channel);

	//Send a packet over enet. Takes ownership of the packet
	bool Send(std::shared_ptr<ConnectionToken> token, ENetPacket* packet, int channel = 0);

protected:
	virtual std::optional<int> Receive(void *buffer, int maxlength, std::shared_ptr<ConnectionToken> token) override;
	
	virtual bool Send(const void* buffer, int length, std::shared_ptr<ConnectionToken> token) override;

	virtual void ThreadEntryPoint() override;
};
