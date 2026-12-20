// The Identity lines and the port range of the [Hytera] section, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "core/Ns.h"
#include "hytera/HyteraMaster.h"

RPT_NS_BEGIN

// deviation from RYSEN's [HYTERA] stanzas: HYTERA_REPEATER_ID, HMTP_MODE and RDAC_DISCOVERY of a direct stanza
// become one Identity<id> line per repeater IP on the shared master
//
// "<ipv4>[,HMTP][,NORDAC][,CC<n>]": the address in host order and the flags, case-insensitive, blanks allowed.
// HMTP implies no RDAC. CC<n> is the repeater's colour code, 0 to 15, at most once. False on a bad address or an
// unknown or bad flag, which goes to bad
bool ParseIdentity(const std::string &value, SHyteraIdentity &out, uint32_t &ip, std::string &bad);

// one line Identity<idText> = value into byIp (by IP). False, with the error text, on an ID that is not 1 to
// 16777215 (the 24 bits RDAC and the media carry), a bad value, an ID already there (Identity123456 and
// Identity0123456 are the same) or an IP already there
bool AddIdentity(std::map<uint32_t, SHyteraIdentity> &byIp, const std::string &idText, const std::string &value,
                 std::string &error);

// the identities as one configuration value ("<id>=<ipv4>[,HMTP][,NORDAC][,CC<n>];..."), and back
std::string IdentitiesText(const std::map<uint32_t, SHyteraIdentity> &byIp);
bool ParseIdentitiesText(const std::string &text, std::map<uint32_t, SHyteraIdentity> &byIp);

// [Hytera] ColourCode: 0 to 15 in one or two digits, blanks around allowed; false for anything else
bool ParseColourCode(const std::string &value, uint8_t &cc);

// the P2P port and the service ports Port+1 ... Port+2*maxRepeaters all below 65536
bool HyteraPortsFit(unsigned port, unsigned maxRepeaters);

RPT_NS_END
