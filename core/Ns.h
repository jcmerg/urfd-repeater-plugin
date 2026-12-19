// Namespace of the repeater plugin code. The plugin build uses rpt_ipsc, the host tests rpt_test,
// so that two plugins loaded into one urfd never share a symbol.
#pragma once

#ifndef RPT_NS
#define RPT_NS rpt
#endif

#define RPT_NS_BEGIN namespace RPT_NS {
#define RPT_NS_END }
