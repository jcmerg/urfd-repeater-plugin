// The Hytera protocol of urfd: the Hytera IP Multi-Site master on its P2P socket and one DMR/RDAC socket pair per
// repeater, its repeaters as urfd clients and their media as urfd streams
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <poll.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iostream>

#include "Global.h"

#include "core/RepeaterConfig.h"
#include "core/RepeaterHost.h"
#include "core/Version.h"
#include "hytera/HyteraConfig.h"
#include "hytera/HyteraProtocol.h"
#include "hytera/HyteraWire.h"

RPT_NS_BEGIN

namespace
{
// "438.500" of a frequency in Hz, empty when unknown
std::string Mhz(uint32_t hz)
{
	if (!hz)
		return std::string();
	char text[16];
	std::snprintf(text, sizeof(text), "%.3f", hz / 1e6);
	return text;
}

// "-71 dBm" of an RSSI byte (-dBm), empty when none
std::string Dbm(uint8_t rssi)
{
	return rssi ? "-" + std::to_string(rssi) + " dBm" : std::string();
}

const char *SocketName(EHyteraSocket s)
{
	return s == EHyteraSocket::P2P ? "P2P" : (s == EHyteraSocket::DMR ? "DMR" : "RDAC");
}
}	// namespace

CHyteraProtocol::CHyteraProtocol() : CRepeaterDmrProtocol(HYTERA_PREFIX, HYTERA_NAME)
{
}

////////////////////////////////////////////////////////////////////////////////////////
// configuration

SHyteraMasterConfig CHyteraProtocol::MasterConfig(void)
{
	SHyteraMasterConfig c;
	c.p2pPort = uint16_t(ConfigUnsigned(HyteraKeys::port, DEFAULT_P2P_PORT));
	c.maxRepeaters = ConfigUnsigned(HyteraKeys::maxrepeaters, 16);
	std::string bad;
	ParseIdList(ConfigString(HyteraKeys::allowedids), c.allowedIds, bad);	// checked by Configure
	ParseIpv4List(ConfigString(HyteraKeys::allowedips), c.allowedIps, bad);
	ParseIdentitiesText(ConfigString(HyteraKeys::identities), c.identities);
	c.keepaliveTimeout = ConfigUnsigned(HyteraKeys::katimeout, 60);
	c.colourCode = uint8_t(std::min(ConfigUnsigned(HyteraKeys::colourcode, 1), 15u));	// checked by Configure
	return c;
}

std::string CHyteraProtocol::Statics(uint32_t id)
{
	return ConfigString(HyteraKeys::repeater + std::to_string(id));
}

bool CHyteraProtocol::Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6)
{
	m_Port = port;
	m_Debug = ConfigBool(HyteraKeys::debug, false);
	const SHyteraMasterConfig cfg = MasterConfig();
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		m_Master.reset(new CHyteraMaster(cfg, *this));
	}
	// the P2P socket, m_Socket4; the task thread waits for Go, so it does not read m_Service before it is complete
	if (! CRepeaterDmrProtocol::Initialize(type, ptype, port, has_ipv4, has_ipv6))
		return false;
	// the service sockets on the address CProtocol::Initialize binds the P2P socket to
	const std::string ipv4binding(g_Configure.GetString(g_Keys.ip.ipv4bind));
	if (! CIp(AF_INET, port, ipv4binding.c_str()).IsSet())
	{
		std::cerr << "ERROR: " << HYTERA_NAME << ": needs an IPv4 address: set IPv4Binding in [IP Addresses]" << std::endl;
		return false;
	}
	m_Service.clear();
	m_Service.resize(cfg.maxRepeaters);
	for (unsigned pair = 0; pair < cfg.maxRepeaters; pair++)
	{
		for (EHyteraSocket s : {EHyteraSocket::DMR, EHyteraSocket::RDAC})
		{
			const uint16_t p = HyteraServicePort(port, pair, s);
			CIp ip4(AF_INET, p, ipv4binding.c_str());
			std::unique_ptr<CUdpSocket> sock(new CUdpSocket);
			if (! ip4.IsSet() || ! sock->Open(ip4))
			{
				std::cerr << "ERROR: " << HYTERA_NAME << ": cannot open the " << SocketName(s) << " port " << p
					<< " of repeater pair " << pair << std::endl;
				m_Service.clear();
				return false;
			}
			m_Service[pair][s == EHyteraSocket::DMR ? 0 : 1] = std::move(sock);
		}
	}
	std::cout << HYTERA_NAME << " " << REPEATER_PLUGIN_VERSION << ": P2P on UDP port " << port << ", DMR and RDAC on "
		<< HyteraServicePort(port, 0, EHyteraSocket::DMR) << "-" << HyteraServicePort(port, cfg.maxRepeaters - 1, EHyteraSocket::RDAC)
		<< " (" << cfg.maxRepeaters << " repeaters), " << cfg.identities.size() << " identities" << std::endl;
	return true;
}

void CHyteraProtocol::Close(void)
{
	// stops and joins the task thread first
	CRepeaterDmrProtocol::Close();
	m_Service.clear();
}

void CHyteraProtocol::Reload(void)
{
	// TalkerAlias, DynamicTimeout, FallbackDmrId and the TG map at once
	ReloadDmrConfig();
	m_Debug = ConfigBool(HyteraKeys::debug, false);
	// the master and the repeaters' statics in the task thread
	{
		std::lock_guard<std::mutex> lock(m_OrderMutex);
		m_ReloadOrder = true;
	}
	Wake();
}

bool CHyteraProtocol::Drop(uint32_t id)
{
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		if (! m_Master)
			return false;
		bool found = false;
		for (const auto *s : m_Master->Sessions())
			found = found || (s->announced && s->peerId == id);
		if (! found)
			return false;
	}
	{
		std::lock_guard<std::mutex> lock(m_OrderMutex);
		m_DropOrders.push_back(id);
	}
	Wake();
	return true;
}

void CHyteraProtocol::TakeOrders(void)
{
	bool reload;
	std::vector<uint32_t> drops;
	{
		std::lock_guard<std::mutex> lock(m_OrderMutex);
		reload = m_ReloadOrder;
		m_ReloadOrder = false;
		drops.swap(m_DropOrders);
	}
	if (! reload && drops.empty())
		return;

	std::lock_guard<std::mutex> lock(m_MasterMutex);
	if (reload)
	{
		// sessions no longer allowed, or whose Identity changed, end here
		m_Master->Reconfigure(MasterConfig());
		// the statics of the repeaters still there
		std::vector<uint32_t> ids;
		for (const auto &c : m_Clients)
			ids.push_back(c.first);
		for (uint32_t id : ids)
			AddClient(id);
	}
	for (uint32_t id : drops)
		m_Master->Drop(id, "dropped by the admin");
	EndSessions();
}

void CHyteraProtocol::EndSessions(void)
{
	// Drop's events may add more
	while (! m_EndSessions.empty())
	{
		const auto e = m_EndSessions.back();
		m_EndSessions.pop_back();
		m_Master->Drop(e.first, e.second);
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// task

void CHyteraProtocol::Task(void)
{
	TakeOrders();

	// as long as urfd's streams allow, and no longer than the master's next deadline
	// (a keep-alive timeout, the identity wait, the next 60 ms voice burst to a repeater),
	// at least 1 ms, so a deadline that is due does not spin the loop
	int wait = std::max(WaitTime(), 1);
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		const Clock next = m_Master->NextDeadline();
		if (std::isfinite(next))
		{
			const double ms = std::ceil((next - SteadyNow()) * 1000.0);
			if (ms < wait)
				wait = int(std::max(ms, 1.0));
		}
	}

	// the P2P socket, then DMR and RDAC of every pair
	std::vector<struct pollfd> fds;
	fds.reserve(1 + 2 * m_Service.size());
	fds.push_back({ m_Socket4.GetSocket(), POLLIN, 0 });
	for (const auto &pair : m_Service)
		for (const auto &sock : pair)
			fds.push_back({ sock->GetSocket(), POLLIN, 0 });
	WaitFor(fds, wait);

	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		CBuffer buffer;
		CIp ip;
		for (size_t i = 0; i < fds.size(); i++)
		{
			// an error (ICMP unreachable) is read too, or the wait would not block again
			if (fds[i].revents == 0)
				continue;
			EHyteraSocket kind = EHyteraSocket::P2P;
			unsigned pair = 0;
			CUdpSocket *sock = &m_Socket4;
			if (i > 0)
			{
				pair = unsigned((i - 1) / 2);
				kind = (i - 1) % 2 == 0 ? EHyteraSocket::DMR : EHyteraSocket::RDAC;
				sock = m_Service[pair][(i - 1) % 2].get();
			}
			if (sock->ReceiveFrom(buffer, ip) && ip.GetFamily() == AF_INET)
				m_Master->Datagram(kind, pair, buffer.data(), buffer.size(), ToAddr(ip), SteadyNow());
		}
		m_Master->Maintenance(SteadyNow());
		// the gatekeeper refused these
		EndSessions();
	}

	// stream and pending call timeouts, link TGs, TG TTLs, dynamic modules
	TaskDmr();
	// urfd -> repeaters
	HandleQueue();
}

void CHyteraProtocol::SendDmrd(const SDmrd &d)
{
	std::lock_guard<std::mutex> lock(m_MasterMutex);
	m_Master->SendDmrd(d.rptr, d, SteadyNow());
}

bool CHyteraProtocol::IsDataWaiting(uint32_t streamId) const
{
	std::lock_guard<std::mutex> lock(m_MasterMutex);
	return m_Master->IsWaiting(streamId);
}

////////////////////////////////////////////////////////////////////////////////////////
// the master's events, in the task thread with m_MasterMutex held

const CUdpSocket *CHyteraProtocol::Socket(EHyteraSocket s, unsigned pair) const
{
	if (s == EHyteraSocket::P2P)
		return &m_Socket4;
	if (pair >= m_Service.size())
		return nullptr;
	return m_Service[pair][s == EHyteraSocket::DMR ? 0 : 1].get();
}

void CHyteraProtocol::Send(EHyteraSocket s, unsigned pair, const SAddr &to, const Bytes &packet)
{
	if (const CUdpSocket *sock = Socket(s, pair))
		sock->Send(packet.data(), packet.size(), ToIp(to));
}

void CHyteraProtocol::AddClient(uint32_t id)
{
	const auto it = m_Clients.find(id);
	if (it == m_Clients.end())
		return;
	const auto cs = m_Callsigns.find(id);
	// the last known RDAC callsign every time: an empty one would replace the client
	if (! AddRepeater(id, ToIp(it->second), Statics(id), cs == m_Callsigns.end() ? std::string() : cs->second))
	{
		std::cout << HYTERA_NAME << ": repeater " << id << " at " << ToIp(it->second) << " refused" << std::endl;
		m_Clients.erase(it);
		// not from inside the master's event: after the master's call returns
		m_EndSessions.emplace_back(id, "refused");
	}
}

void CHyteraProtocol::Registered(const SHyteraSession &s, bool isNew)
{
	const std::string callsign = s.rdacState ? s.rdacState->Meta().callsign : std::string();
	if (isNew)
		std::cout << HYTERA_NAME << ": repeater " << s.peerId << " registered from " << ToIp(s.clientAddr)
			<< " (" << (s.hmtpMode ? "HMTP" : "P2P") << (s.rdacState ? "" : ", no RDAC") << ")" << std::endl;
	else if (m_Debug)
		std::cout << HYTERA_NAME << ": repeater " << s.peerId << " identity: " << (callsign.empty() ? "no callsign" : callsign)
			<< (s.rdacState ? ", " + s.rdacState->Meta().hardware + " " + s.rdacState->Meta().firmware : std::string()) << std::endl;
	// a metadata update (isNew false) takes the callsign that came with it
	if (! callsign.empty())
		m_Callsigns[s.peerId] = callsign;
	m_Clients[s.peerId] = s.clientAddr;
	AddClient(s.peerId);
}

void CHyteraProtocol::Removed(uint32_t peerId, const char *why)
{
	std::cout << HYTERA_NAME << ": repeater " << peerId << " removed (" << why << ")" << std::endl;
	RemoveRepeater(peerId);
	m_Clients.erase(peerId);
	m_Callsigns.erase(peerId);
}

bool CHyteraProtocol::DmrdIn(const SHyteraSession &s, const SDmrd &d)
{
	// a frame counts at the client's address, whichever port it came from (DMR socket or HMTP on P2P)
	const auto it = m_Clients.find(s.peerId);
	if (it == m_Clients.end())
		return false;	// refused
	// the name hides the base's
	return CRepeaterDmrProtocol::DmrdIn(d, ToIp(it->second), s.peerId);
}

void CHyteraProtocol::Debug(const std::string &text)
{
	if (m_Debug)
		std::cout << HYTERA_NAME << ": " << text << std::endl;
}

void CHyteraProtocol::Info(const std::string &text)
{
	std::cout << HYTERA_NAME << ": " << text << std::endl;
}

////////////////////////////////////////////////////////////////////////////////////////
// admin

std::vector<SHyteraRepeaterInfo> CHyteraProtocol::GetRepeaters(void) const
{
	std::vector<SHyteraRepeaterInfo> out;
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		if (! m_Master)
			return out;
		const Clock now = SteadyNow();
		const int64_t unixNow = int64_t(std::time(nullptr));
		for (const auto *s : m_Master->Sessions())
		{
			if (! s->announced)
				continue;
			SHyteraRepeaterInfo r;
			r.id = s->peerId;
			r.ip = Ipv4Text(s->ip);
			r.p2pPort = s->p2p.port;
			r.dmrPort = HyteraServicePort(m_Port, s->pair, EHyteraSocket::DMR);
			r.rdacPort = HyteraServicePort(m_Port, s->pair, EHyteraSocket::RDAC);
			r.since = unixNow - int64_t(std::llround(now - s->since));
			r.lastKeepalive = unixNow - int64_t(std::llround(now - s->lastSeen));
			r.mode = s->hmtpMode ? "HMTP" : "P2P";
			r.colourCode = s->colourCode;
			r.colourCodeSource = ColourSourceText(s->colourSource);
			if (s->rdacState)
			{
				const SRdacMeta &m = s->rdacState->Meta();
				r.hardware = m.hardware;
				r.model = m.hardware.substr(0, m.hardware.find('-'));
				r.firmware = m.firmware;
				r.serial = m.serial;
				r.rdacCallsign = m.callsign;
				if (m.channel)
				{
					r.txMhz = Mhz(m.channel->txHz);
					r.rxMhz = Mhz(m.channel->rxHz);
				}
				r.rssiTs1 = Dbm(s->rdacState->Rssi(1));
				r.rssiTs2 = Dbm(s->rdacState->Rssi(2));
			}
			out.push_back(r);
		}
	}
	// after the master's lock: the task thread takes the clients' lock inside it
	CClients *clients = g_Reflector.GetClients();
	for (auto &r : out)
	{
		if (auto client = FindRepeater(clients, r.id))
		{
			const std::string cs = client->GetCallsign().GetCS();
			r.callsign = cs.substr(0, cs.find_last_not_of(' ') + 1);
			r.ts1 = client->GetSlotModules(1);
			r.ts2 = client->GetSlotModules(2);
		}
	}
	g_Reflector.ReleaseClients();
	return out;
}

RPT_NS_END
