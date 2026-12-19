// What the vendor protocols of urfd share: addresses between urfd and the protocol code,
// the plugin's keys in g_Configure and the protocol clock
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/RepeaterHost.h"

#include <arpa/inet.h>
#include <chrono>

#include "Global.h"

RPT_NS_BEGIN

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

Clock SteadyNow(void)
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

RPT_NS_END
