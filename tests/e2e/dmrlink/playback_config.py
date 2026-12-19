#!/usr/bin/env python
#
# playback.py's settings in group ipsc, after DMRlink's playback_config_SAMPLE.py
# (n0mjs710/DMRlink 1f50db2, GPLv3 or later):
# Copyright (c) 2014 Cortney T. Buffington, N0MJS and the K0USY Group
#
# It records a group call on TG 9002, TS2, and sends it back to the master 2 s after
# its end, with its own peer ID and the caller's source ID.

GROUP_REPEAT = True
TGID = 9002
GROUP_TS = (2,)
GROUP_SRC_SUB = 0

PRIVATE_REPEAT = False
SUB = 1234567
PRIVATE_TS = (1, 2)
