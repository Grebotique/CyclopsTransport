#include <Transport/EnetTransport.hpp>

#include <iostream>
#include <filesystem>
#include <sstream>
#include <arpa/inet.h>
#include <string.h>
#include <Transport/ConnectionToken.hpp>
#include <Transport/thread-rename.hpp>

using namespace std;

bool EnetTransport::enet_init = false;

EnetTransport::EnetTransport(int inPort)
	:GenericTransport(),
	Port(inPort)
{
	if (!enet_init)
	{
		enet_initialize();
		enet_init = true;
	}
	ENetAddress address;
	address.host = ENET_HOST_ANY;
	address.port = Port;
	host = enet_host_create(&address, MaxPeers, ChannelCount, 0, 0);
	if (host == nullptr)
	{
		cerr << "Failed to create Enet host!" << endl;
		return;
	}
	Connected = true;
	Start();
}

EnetTransport::~EnetTransport()
{
	if (host != nullptr)
	{
		enet_host_destroy(host);
		host = nullptr;
	}
}

std::shared_ptr<ConnectionToken> EnetTransport::Connect(std::string address)
{
	ENetAddress connectionaddress;
	connectionaddress.port = Port;
	if (address == BroadcastClient)
	{
		address = "0.0.0.0";
	}
	inet_pton(AF_INET, address.c_str(), &connectionaddress.host);
	return Connect(connectionaddress);
}

std::shared_ptr<ConnectionToken> EnetTransport::Connect(ENetAddress &address)
{
	shared_lock lock(client_mutex);
	std::shared_ptr<ConnectionToken> token;
	for (auto &&i : connections)
	{
		if (i.second.peer->address.host == address.host)
		{
			return i.first;
		}
	}
	ENetPeer *peer = enet_host_connect(host, &address, ChannelCount, 0);
	char addrbuff[16];
	inet_ntop(AF_INET, &address.host, addrbuff, sizeof(addrbuff)-1);
	if (peer == nullptr)
	{
		cerr << "Failed to connect to " << addrbuff << " using Enet!" << endl;
		return nullptr;
	}

	token = make_shared<ConnectionToken>(addrbuff, this);
	connections.emplace(token, peer);
	return token;
}

std::vector<std::shared_ptr<ConnectionToken>> EnetTransport::GetClients() const
{
	vector<shared_ptr<ConnectionToken>> clients;
	shared_lock lock(client_mutex);
	clients.reserve(connections.size());
	for (auto &connection : connections)
	{
		clients.push_back(connection.first);
	}
	return clients;
}

EnetTransport::EnetUniquePacket EnetTransport::Receive(std::shared_ptr<ConnectionToken> token, int &channel)
{
	auto client = connections.find(token);
	if (client == connections.end())
	{
		cerr << "Could not find Enet client for token " << token->GetConnectionName() << endl;
		return EnetUniquePacket(nullptr, &enet_packet_destroy);
	}
	shared_lock lock(client_mutex);
	unique_lock lock2(client->second.incoming_mutex);
	if (client->second.incoming_packets.size() == 0)
	{
		return EnetUniquePacket(nullptr, &enet_packet_destroy);
	}
	
	auto received = client->second.incoming_packets.front();
	client->second.incoming_packets.pop();
	channel = received.second;
	return EnetUniquePacket(received.first, &enet_packet_destroy);
}

void EnetTransport::RegisterCallback(std::shared_ptr<ConnectionToken> token, int channel, ReceiveCallback callback)
{
	shared_lock lock(client_mutex);
	auto &callbacks = connections.at(token).reception_callbacks;
	if (channel >= callbacks.size())
	{
		callbacks.resize(channel+1);
	}
	callbacks[channel] = callback;
}

std::optional<int> EnetTransport::Receive(void *buffer, int maxlength, std::shared_ptr<ConnectionToken> token)
{
	int channel;
	EnetUniquePacket packet = Receive(token, channel);
	if (!packet)
	{
		return nullopt;
	}
	int nbbytes = std::min<int>(packet->dataLength, maxlength);
	memcpy(buffer, packet->data, nbbytes);
	return nbbytes;
}

bool EnetTransport::Send(std::shared_ptr<ConnectionToken> token, ENetPacket* packet, int channel)
{
	if (!Connected)
	{
		return false;
	}
	//cout << "Sending " << length << " bytes..." << endl;
	//printBuffer(buffer, length);
	auto key = connections.find(token);
	if (key == connections.end())
	{
		return false;
	}

	shared_lock lock(client_mutex);
	std::unique_lock lock2(key->second.outgoing_mutex);
	key->second.outgoing_packets.push_back({packet, channel});
	return true;
}

bool EnetTransport::Send(const void *buffer, int length, std::shared_ptr<ConnectionToken> token)
{
	ENetPacket *packet = enet_packet_create(buffer, length, ENET_PACKET_FLAG_RELIABLE | ENET_PACKET_FLAG_NO_ALLOCATE);

	return Send(token, packet);
}
	
void EnetTransport::ThreadEntryPoint()
{
	cout << "Enet Webserver thread started" << endl;
	SetThreadName("ENet transport");
	bool last_service_no_event = false;
	while (!killed)
	{

		//send everything queued
		{
			shared_lock lock(client_mutex);
			for (auto &&i : connections)
			{
				std::unique_lock lock2(i.second.outgoing_mutex);
				for (auto &&emit : i.second.outgoing_packets)
				{
					int ret = enet_peer_send(i.second.peer, emit.second, emit.first);
					if (ret)
					{
						enet_packet_destroy(emit.first);
					}
				}
				i.second.outgoing_packets.clear();
			}
		}

		//receive and handle disconnections
		ENetEvent event;
		int ret = enet_host_service(host, &event, last_service_no_event ? 1 : 1);
		last_service_no_event = false;
		
		if (ret <= 0) //error or no event
		{
			continue;
		}

		switch (event.type)
		{
		case ENET_EVENT_TYPE_CONNECT:
			{
				shared_lock lock(client_mutex);
				char buffer[16];
				inet_ntop(AF_INET, &event.peer->address.host, buffer, sizeof(buffer));
				auto token = make_shared<ConnectionToken>(buffer, this);
				cout << "Enet client connecting from " << buffer << endl;
				connections.emplace(token, event.peer);
				if (OnConnection)
				{
					OnConnection(token);
				}
				
			}
			break;
		case ENET_EVENT_TYPE_DISCONNECT:
			{
				unique_lock lock(client_mutex);
				for (auto i = connections.begin(); i != connections.end() && connections.size(); )
				{
					if (i->second.peer == event.peer)
					{
						if (OnDisconnection)
						{
							OnDisconnection(i->first);
						}
						cout << "Enet client " << i->first->GetConnectionName() << " just disconnected" << endl;
						connections.erase(i);
					}
					else
					{
						i++;
					}
				}
			}
			break;
		case ENET_EVENT_TYPE_RECEIVE:
			{
				shared_lock lock(client_mutex);
				for (auto &&i : connections)
				{
					if (i.second.peer == event.peer)
					{
						if (i.second.reception_callbacks.size() > event.channelID && i.second.reception_callbacks[event.channelID]) 
						{
							std::thread t(i.second.reception_callbacks[event.channelID], EnetUniquePacket(event.packet, &enet_packet_destroy));
							t.detach();
						}
						else
						{
							std::unique_lock lock2(i.second.incoming_mutex);
							i.second.incoming_packets.push({event.packet, event.channelID});
						}
						
					}
					
				}
				
			}
			break;
		case ENET_EVENT_TYPE_NONE:
			last_service_no_event = true;
			break;
		
		default:
			break;
		}
	}
}