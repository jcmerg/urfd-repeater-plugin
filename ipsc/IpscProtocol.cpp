// The IPSC protocol of urfd: the IPSC master on its UDP socket, its repeaters as
// urfd clients and their DMRD frames as urfd streams
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iostream>

#include "Global.h"
#include "core/Version.h"

#include "ipsc/IpscAuth.h"
#include "core/RepeaterConfig.h"
#include "ipsc/IpscPeerMeta.h"
#include "ipsc/IpscProtocol.h"

RPT_NS_BEGIN

namespace
{
CIp ToIp(const SAddr &a)
{
	struct in_addr in;
	in.s_addr = htonl(a.ip);
	char text[INET_ADDRSTRLEN];
	inet_ntop(AF_INET, &in, text, sizeof(text));
	return CIp(AF_INET, a.port, text);
}

SAddr ToAddr(const CIp &ip)
{
	SAddr a;
	a.ip = ntohl(ip.GetAddr());
	a.port = ip.GetPort();
	return a;
}

// without the blanks that pad a fixed-size field
std::string TrimRight(const std::string &s)
{
	const auto e = s.find_last_not_of(' ');
	return e == std::string::npos ? std::string() : s.substr(0, e + 1);
}

std::string Hex(const std::string &raw)
{
	static const char digits[] = "0123456789abcdef";
	std::string out;
	for (unsigned char c : raw)
	{
		out += digits[c >> 4];
		out += digits[c & 15];
	}
	return out;
}

std::string ConfigString(const std::string &key)
{
	return g_Configure.Contains(key) ? g_Configure.GetString(key) : std::string();
}

bool ConfigBool(const std::string &key, bool def)
{
	return g_Configure.Contains(key) ? g_Configure.GetBoolean(key) : def;
}

unsigned ConfigUnsigned(const std::string &key, unsigned def)
{
	return g_Configure.Contains(key) ? g_Configure.GetUnsigned(key) : def;
}
}	// namespace

CIpscProtocol::CIpscProtocol() : CRepeaterDmrProtocol(IPSC_PREFIX, IPSC_NAME)
{
}

////////////////////////////////////////////////////////////////////////////////////////
// configuration

SIpscMasterConfig CIpscProtocol::MasterConfig(void)
{
	SIpscMasterConfig c;
	c.masterId = ConfigUnsigned(IpscKeys::masterid, 0);
	// an empty key is no key: authentication off (ParseKey would give the zero key)
	const std::string key = ConfigString(IpscKeys::authkey);
	std::array<uint8_t, 20> k;
	if (!key.empty() && CIpscAuth::ParseKey(key, k))
		c.authKey = k;
	std::string bad;
	ParseIdList(ConfigString(IpscKeys::allowedids), c.allowedIds, bad);	// checked by Configure
	ParseIpv4List(ConfigString(IpscKeys::allowedips), c.allowedIps, bad);
	c.keepaliveTimeout = ConfigUnsigned(IpscKeys::katimeout, 60);
	c.maxRepeaters = ConfigUnsigned(IpscKeys::maxrepeaters, 64);
	c.tsPreferCallInfo = ConfigBool(IpscKeys::tsprefer, false);
	c.talkerAlias = ConfigBool(IpscKeys::talkeralias, true);
	return c;
}

std::string CIpscProtocol::Statics(uint32_t id)
{
	return ConfigString(IpscKeys::repeater + std::to_string(id));
}

Clock CIpscProtocol::Now(void)
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool CIpscProtocol::Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6)
{
	m_Debug = ConfigBool(IpscKeys::debug, false);
	const SIpscMasterConfig cfg = MasterConfig();
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		m_Master.reset(new CIpscMaster(cfg, *this));
	}
	if (! CRepeaterDmrProtocol::Initialize(type, ptype, port, has_ipv4, has_ipv6))
		return false;
	std::cout << IPSC_NAME << " " << REPEATER_PLUGIN_VERSION << ": master ID " << cfg.masterId << " on UDP port " << port
		<< ", authentication " << (cfg.authKey ? "on" : "off") << std::endl;
	return true;
}

void CIpscProtocol::Reload(void)
{
	// TalkerAlias, DynamicTimeout, FallbackDmrId and the TG map at once
	ReloadDmrConfig();
	m_Debug = ConfigBool(IpscKeys::debug, false);
	// the master and the repeaters' statics in the task thread
	{
		std::lock_guard<std::mutex> lock(m_OrderMutex);
		m_ReloadOrder = true;
	}
	Wake();
}

bool CIpscProtocol::Drop(uint32_t id)
{
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		if (! m_Master)
			return false;
		bool found = false;
		for (const auto *s : m_Master->Sessions())
			found = found || (s->peerId == id);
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

void CIpscProtocol::TakeOrders(void)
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
		// sessions no longer allowed (or all, with a new master ID) end here
		m_Master->Reconfigure(MasterConfig());
		// the statics of the repeaters still there
		std::vector<std::pair<uint32_t, SAddr>> sessions;
		for (const auto *s : m_Master->Sessions())
			sessions.emplace_back(s->peerId, s->addr);
		for (const auto &s : sessions)
			AddClient(s.first, s.second);
	}
	for (uint32_t id : drops)
		m_Master->Drop(id, "dropped by the admin");
	EndSessions();
}

void CIpscProtocol::EndSessions(void)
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

void CIpscProtocol::Task(void)
{
	TakeOrders();

	// as long as urfd's streams allow, and no longer than the master's next deadline
	// (a keep-alive timeout, the next 60 ms voice burst to a repeater)
	// at least 1 ms, so a deadline that is due does not spin the loop; a floor of 5 ms sent a 60 ms burst
	// up to 5 ms late, a jitter of its own on the wire
	int wait = std::max(WaitTime(), 1);
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		const Clock next = m_Master->NextDeadline();
		if (std::isfinite(next))
		{
			const double ms = std::ceil((next - Now()) * 1000.0);
			if (ms < wait)
				wait = int(std::max(ms, 1.0));
		}
	}

	CBuffer Buffer;
	CIp Ip;
	const bool got = ReceiveDS(Buffer, Ip, wait) && Ip.GetFamily() == AF_INET;
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		if (got)
			m_Master->Datagram(Buffer.data(), Buffer.size(), ToAddr(Ip), Now());
		m_Master->Maintenance(Now());
		// the gatekeeper refused these, or another repeater took their address
		EndSessions();
	}

	// stream and pending call timeouts, link TGs, TG TTLs, dynamic modules
	TaskDmr();
	// urfd -> repeaters
	HandleQueue();
}

void CIpscProtocol::SendDmrd(const SDmrd &d, CRepeaterClient &client)
{
	std::lock_guard<std::mutex> lock(m_MasterMutex);
	m_Master->SendDmrd(client.GetRptrId(), d, Now());
}

////////////////////////////////////////////////////////////////////////////////////////
// the master's events, in the task thread with m_MasterMutex held

void CIpscProtocol::Send(const SAddr &to, const Bytes &signedPacket)
{
	m_Socket4.Send(signedPacket.data(), signedPacket.size(), ToIp(to));
}

void CIpscProtocol::AddClient(uint32_t id, const SAddr &addr)
{
	if (AddRepeater(id, ToIp(addr), Statics(id)))
		m_Clients[id] = addr;
	else
	{
		std::cout << IPSC_NAME << ": repeater " << id << " at " << ToIp(addr) << " refused" << std::endl;
		m_EndSessions.emplace_back(id, "refused");
	}
}

void CIpscProtocol::Registered(const SIpscSession &s, bool isNew)
{
	if (isNew)
	{
		const auto f = IpscPeerDisplayFields(s.status);
		std::cout << IPSC_NAME << ": repeater " << s.peerId << " registered from " << ToIp(s.addr)
			 << " (" << IpscPeerModeText(s.status.mode) << ", " << TrimRight(f.at("SOFTWARE_ID")) << ")" << std::endl;
	}
	// another repeater at this address: it registered again under a new ID, or
	// its address went to this one. Its client goes now, its session after the datagram
	for (auto it = m_Clients.begin(); it != m_Clients.end(); )
	{
		if (it->first != s.peerId && it->second == s.addr)
		{
			std::cout << IPSC_NAME << ": repeater " << it->first << " gives its address to " << s.peerId << std::endl;
			RemoveRepeater(it->first);
			m_EndSessions.emplace_back(it->first, "address taken");
			it = m_Clients.erase(it);
		}
		else
			++it;
	}
	// a new client, or the known one at its new address; the statics each time
	AddClient(s.peerId, s.addr);
}

void CIpscProtocol::Removed(uint32_t peerId, const char *why)
{
	std::cout << IPSC_NAME << ": repeater " << peerId << " removed (" << why << ")" << std::endl;
	RemoveRepeater(peerId);
	m_Clients.erase(peerId);
}

void CIpscProtocol::DmrdIn(const SIpscSession &s, const SDmrd &d)
{
	// the session follows the repeater's source port (NAT) without a registration
	auto it = m_Clients.find(s.peerId);
	if (it == m_Clients.end())
		return;	// refused
	if (!(it->second == s.addr))
		AddClient(s.peerId, s.addr);
	// the name hides the base's
	CRepeaterDmrProtocol::DmrdIn(d, ToIp(s.addr), s.peerId);
}

void CIpscProtocol::Debug(const std::string &text)
{
	if (m_Debug)
		std::cout << IPSC_NAME << ": " << text << std::endl;
}

////////////////////////////////////////////////////////////////////////////////////////
// admin

std::vector<SIpscRepeaterInfo> CIpscProtocol::GetRepeaters(void) const
{
	std::vector<SIpscRepeaterInfo> out;
	{
		std::lock_guard<std::mutex> lock(m_MasterMutex);
		if (! m_Master)
			return out;
		const Clock now = Now();
		const int64_t unixNow = int64_t(std::time(nullptr));
		for (const auto *s : m_Master->Sessions())
		{
			SIpscRepeaterInfo r;
			r.id = s->peerId;
			const CIp ip = ToIp(s->addr);
			r.ip = ip.GetAddress();
			r.port = s->addr.port;
			r.since = unixNow - int64_t(std::llround(now - s->since));
			r.lastKeepalive = unixNow - int64_t(std::llround(now - s->lastKa));
			const auto f = IpscPeerDisplayFields(s->status);
			r.mode = IpscPeerModeText(s->status.mode);	// DESCRIPTION is cut to 19 characters
			r.software = TrimRight(f.at("SOFTWARE_ID"));
			r.slots = TrimRight(f.at("SLOTS"));
			r.flags = Hex(f.at("IPSC_FLAGS"));
			r.protocol = Hex(f.at("IPSC_PROTOCOL"));
			out.push_back(r);
		}
	}
	// after the master's lock: the task thread takes the clients' lock inside it
	CClients *clients = g_Reflector.GetClients();
	for (auto &r : out)
	{
		if (auto client = FindRepeater(clients, r.id))
		{
			r.callsign = TrimRight(client->GetCallsign().GetCS());
			r.ts1 = client->GetSlotModules(1);
			r.ts2 = client->GetSlotModules(2);
		}
	}
	g_Reflector.ReleaseClients();
	return out;
}

RPT_NS_END
