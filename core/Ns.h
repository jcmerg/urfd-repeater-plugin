// Namespace of the repeater plugin code. ipsc.so uses rpt_ipsc, hytera.so rpt_hytera, the host tests rpt_test,
// so that two plugins loaded into one urfd never share a symbol.
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#ifndef RPT_NS
#define RPT_NS rpt
#endif

#define RPT_NS_BEGIN namespace RPT_NS {
#define RPT_NS_END }
