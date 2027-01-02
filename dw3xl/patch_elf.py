"""Build the patched DW3 XL executable the recomp translates.

  python -I patch_elf.py <pnach> <SLUS_206.17> <out elf> <out runtime patch list> --section NAME [--section NAME ...]

Applies the named sections of a PCSX2 pnach (plain and CodeBreaker "extended" 8/16/32-bit
writes; conditional E-codes are reported and skipped) to the executable before translation,
so patched code is recompiled like the rest. Differences from ps2-web-recomp's pnach.py:

- Patches that land in the main segment's zero-filled (bss) tail are kept: the segment's file
  image is extended to cover them, so code caves placed there are translated too.
- Settings hooks: the onscreen-limit option sets its cap with three `li reg, N` instructions.
  Those are rewritten to `lw reg, 0x7F00($zero)`, so the runtime's settings page controls the
  cap by writing that word (see kSettingUnitLimit in runtime/src/system.cpp).

Every patch is also written to the runtime list (same place codes as PCSX2: 0 boot,
1 every frame, 2 both), so data the game clears at start-up is restored.
"""
import os
import struct
import sys

UNIT_LIMIT_WORD = 0x7F00
VIEW_DISTANCE_WORD = 0x7F04  # float: scenery/fog distance multiplier, 1.0 = native
# address -> register of the onscreen-limit `li` (a1, v1, a2)
UNIT_LIMIT_SITES = {0x001158C0: 5, 0x00116490: 3, 0x001164D8: 6}
# "Double scenery distance" doubles with `add.s f0,f0,f0`; replace with a multiply by the
# runtime's factor. f1 is free at both sites (a leaf getter; dead after the fog divide).
VIEW_DISTANCE_CODE = {
    # scenery cutoff getter (0x1FC680 jumps here): lwc1 f0,0(v0); lwc1 f1,F(zero); mul.s f0,f0,f1; jr ra; nop
    0x06067000: [0xC4400000, 0xC4010000 | VIEW_DISTANCE_WORD, 0x46010002, 0x03E00008, 0x00000000],
    # fog distance (inline at 0x1FC790): div.s f0,f1,f0; lwc1 f1,F(zero); mul.s f0,f0,f1; swc1 f0,0(a1); j 0x1FC798; nop
    0x06067040: [0x46000803, 0xC4010000 | VIEW_DISTANCE_WORD, 0x46010002, 0xE4A00000, 0x0807F1E6, 0x00000000],
    # Character/horse culling getter: the scenery option sends the five culling calls in the
    # character renderer (0x114348, 0x114548, 0x1146FC, 0x1148E8, 0x114A78) to this copy of the
    # native 0x1FC680 so soldiers keep native range. Scale it by the soldier-distance word instead.
    # f1 is reloaded after every one of those calls. sll v0,a0,3; subu v1,v0,a0; lui v0,0x54;
    # sll v1,v1,2; addiu v0,v0,-0x5984; addu v0,v0,v1; lwc1 f0,0(v0); lwc1 f1,S(zero); jr ra; mul.s f0,f0,f1
    0x06067080: [0x000410C0, 0x00441823, 0x3C020054, 0x00031880, 0x2442A67C, 0x00431021,
                 0xC4400000, 0xC4010000 | 0x7F08, 0x03E00008, 0x46010002],
}
SOLDIER_RANGE_WORD = 0x7F08  # float: character/horse culling multiplier, 1.0 = native
DEMO_LIMIT_WORD = 0x7F0C     # int: battle-clock ticks before the AI-played demo ends (native 0xE10 = 60 s)
# Always applied (native behaviour while the word holds 0xE10). In demo mode (mode bit 0x10, which
# the runtime's AI-player test switch sets) the battle loop ends the battle once the clock at
# 0x334900 reaches 0xE10: `lui at,0x33; lw v0,0x4900(at); slti at,v0,0xE10; beqz at,0x1465C4` at
# 0x146598. That compare moves to a cave that reads the limit from DEMO_LIMIT_WORD.
DEMO_CODE = {
    0x00146598: [0x09819C40, 0x00000000],                      # j 0x06067100; nop
    0x06067100: [0x3C010033,                                   # lui at,0x33
                 0x8C224900,                                   # lw v0,0x4900(at)   battle clock
                 0x8C010000 | DEMO_LIMIT_WORD,                 # lw at,0x7F0C(zero) limit
                 0x0041082A,                                   # slt at,v0,at
                 0x14200003, 0x00000000,                       # bnez at,+3 (still running)
                 0x08051971, 0x00000000,                       # j 0x1465C4 (end the demo)
                 0x0805196B, 0x00000000],                      # j 0x1465AC (go on: Start check)
}
# Buffers the ground outgrows with a long view distance on a wide-open map (Chang Ban in the
# original game's Musou mode; view 2.5 and up hung the stage start).
#  - The visible strips of ground are listed every frame from the bottom of the scratchpad
#    (0x70000000) up (0x17F140: two row buffers, then 32 bytes a strip; 600+ strips at view 3), and
#    the game keeps globals at the top of the same 16 KB (0x70003FFC picks the frame's packet
#    buffer). The list moves into the room the runtime maps behind the scratchpad (memory.hpp
#    kScratchpadRoom).
#  - Each frame's draw packets are built in one of two 480 KB buffers (0x377800 and 0x3ECB00, set
#    up at 0x1B81A0), and the ground's vertices go into them inline. Past the second buffer's end
#    sit the two buffers' own descriptors (0x461E00): an overfull frame overwrote its write
#    pointer, VIF1 was sent vertex data as commands, and the game waited for it forever. The
#    buffers move to expanded RAM, 4 MB each.
#  - What stands on the ground (trees, bushes, houses) is listed from 0x70000000 up too, 16 bytes each,
#    and when the list comes to 0x70003FB1, after 1,019 of them, the game draws those and starts it
#    again. After that everything it draws is broken: on a PS2 there were never so many. The opening of
#    Chang Ban, which flies over the whole valley, had them from view 4.5 on: a brown wall for four
#    seconds. The list moves up as well (0x70040000) and has room for 13,000.
#  - A line checked against the ground (the camera's walls, arrows: 0x17C460) first lists every square of the
#    box round it from 0x70000000 up, 0x90 bytes each (0x17CE10, read again in 0x17CC30). The 114th writes
#    1.0 on 0x70003FFC: from then on the drawing went to a wrong address and the picture stayed white (He Fei
#    after Sun Quan's jump). The list moves to expanded RAM, 0x0A800000-0x0AF20000: room for the largest map.
# address: (original word, new word)
# What a movement sounds like (0x144150) is played where the man is, not at one volume for everybody on
# the map: by 0x16B870(group, sound, note, place) as a few lines above it does for sound 0x15, in
# place of 0x16D350(group, sound, volume, side, note). dw3_sound.cpp has more.
BODY_SOUND = {
    0x001445E8: (0x24060050, 0x2406003C),  # addiu a2,zero,0x50 -> 0x3C
    0x001445EC: (0x24070040, 0x26A70150),  # addiu a3,zero,0x40 -> addiu a3,s5,0x150
    0x001445F0: (0x0C05B4D4, 0x0C05AE1C),  # jal 0x16D350 -> 0x16B870
    0x001445F4: (0x2408003C, 0x00000000),  # addiu t0,zero,0x3C -> nop
}
PACKET_BUFFERS = (0x06400000, 0x06800000)
# Field of view and widescreen, as settings (the user's pnach has them as fixed codes: "Field of
# View/FOV (Camera Zoom)" and "Widescreen Patch Fix").
#  - The battle camera's field of view is 41.54 degrees plus a zoom offset the game adds in places;
#    two routines build it from the constant (lui/ori 0x422627F0) and store it in the camera
#    (+0x98). They now load the base from FOV_WORD, so the game's own zoom still works on top (the
#    pnach code stops the store instead and fixes the value).
#  - The ground is drawn in strips out to half the view's width (0.5 at 0x17F9B0); a wider picture
#    needs 0.875 or the floor is missing at the sides. That constant now comes from FLOOR_WORD.
#  - The picture's width itself is the pair of floats at 0x282F58 / 0x282F64 (1.0; 1.3333 for
#    16:9), which the runtime writes directly.
MODEL_WORD = 0x7F28   # int: 0x400 = load the lighter soldier models (the game's 2-player ones)
FOV_WORD = 0x7F20     # float: base field of view (41.539 in the game)
FLOOR_WORD = 0x7F24   # float bits: how far to the sides the ground is drawn (0.5 in the game)
VIEW_OPTIONS = {
    0x0018F3C4: (0x3C024226, 0x8C020000 | FOV_WORD),    # the usual path: the lui in the branch's delay slot (no zoom offset)
    0x001905C0: (0x3C024226, 0x8C020000 | FOV_WORD),
    0x0018F3E0: (0x3C024226, 0x8C020000 | FOV_WORD),    # lui v0,0x4226 -> lw v0,FOV_WORD(zero)
    0x0018F3E8: (0x344227F0, 0x34420000),               # ori v0,v0,0x27F0 -> ori v0,v0,0
    0x001905DC: (0x3C024226, 0x8C020000 | FOV_WORD),
    0x001905E4: (0x344227F0, 0x34420000),
    0x0017F9B0: (0x3C023F00, 0x8C020000 | FLOOR_WORD),  # lui v0,0x3F00 -> lw v0,FLOOR_WORD(zero)
}
TERRAIN_LISTS = {
    0x0017CE18: (0x3C0B7000, 0x3C0B0A80),                           # lui t3,0x7000 -> 0x0A80: the squares under a line
    0x0017CC3C: (0x3C0C7000, 0x3C0C0A80),                           # lui t4,0x7000 -> 0x0A80
    0x0017F174: (0x3C127000, 0x3C127008),                           # lui s2,0x7000 -> 0x7008: strips from 0x70080000
    **{at: (word, word | 4) for at, word in {                       # lui v0/v1,0x7000 -> 0x7004: where the list of things starts
        0x0017D36C: 0x3C027000, 0x0017D3D8: 0x3C037000, 0x0017D41C: 0x3C037000, 0x0017D4A8: 0x3C037000, 0x0017D80C: 0x3C027000,
        0x0017D894: 0x3C027000, 0x0017D8B8: 0x3C027000, 0x0017D9F4: 0x3C037000, 0x0017DA8C: 0x3C037000, 0x0017E244: 0x3C037000,
        0x0017E4E0: 0x3C037000, 0x0017E760: 0x3C037000, 0x0017EC64: 0x3C037000}.items()},
    **{at: (0x3C017000, 0x3C017007) for at in (0x0017D9C4, 0x0017E214, 0x0017E4B4, 0x0017E734, 0x0017EC34)},  # lui at,0x7000 (ori 0x3FB1): where it is full
    0x001B81A0: (0x3C030037, 0x3C030000 | (PACKET_BUFFERS[0] >> 16)),  # lui v1,0x37
    0x001B81AC: (0x24637800, 0x24630000),                           # addiu v1,v1,0x7800
    0x001B81C4: (0x3C03003F, 0x3C030000 | (PACKET_BUFFERS[1] >> 16)),  # lui v1,0x3F
    0x001B81CC: (0x2463CB00, 0x24630000),                           # addiu v1,v1,-0x3500
}
# Soldiers appear in formation. When a squad near the player becomes real during a battle, the
# spawn code (0x1BD124) puts every soldier on the squad's own point and lets them walk out to their
# places in the formation (record +0x210/+0x214, worked out just before at 0x1BCFB4): a knot of
# people that bursts apart, plain to see with 20-member squads and a long view distance. At the
# start of a battle the same code already places them on their formation spots (0x1BD110); the two
# loads below make the mid-battle path do the same.
# address: (original word, new word)
SPAWN_IN_FORMATION = {
    0x001BD140: (0xC6800004, 0xC6600210),   # lwc1 f0,4(s4)  -> lwc1 f0,0x210(s3)
    0x001BD148: (0xC6800008, 0xC6600214),   # lwc1 f0,8(s4)  -> lwc1 f0,0x214(s3)
}
# 20-member formations (table at 0x060B0000 from the Squad Size section: formation x 20 slots x
# 16 bytes, x at +0 and z at +8). The first nine slots are the game's own; the other eleven stood
# 150 apart, tighter than the game's own wedge (about 225), so big squads looked squeezed. These
# keep every soldier at least 224 apart in the wedge and 210 from each other behind the line.
FORMATION_EXTRA = {
    0: [(0, 225), (225, 300), (-225, 300), (375, -300), (-375, -300), (500, -75), (-500, -75), (125, 525), (-125, 525), (125, -525), (-125, -525)],
    1: [(0, -225), (125, -400), (-125, -400), (450, -225), (-450, -225), (350, -425), (-350, -425), (200, -600), (-200, -600), (575, -400), (-575, -400)],
}
# Cell limits with bigger squads. Before a squad walks into a map cell (5,000 units square) the game
# (0x111390) refuses it when the cell would hold too many people of its side, too many people in
# all, or too many squads; a refused squad turns away and tries again, which looks like squads
# running back and forth near a fight instead of joining it. The Squad Size section scaled the
# headcounts for 20-member squads (72 own, 96 or 119 in all; native 28, 37, 46). The people
# counters are bytes, hence the ceiling near 250.
# One program runs every squad size: the caps are four bytes the runtime sets for the battle (settings.cpp),
# read at the top of the routine (CELL_FREE_CAVE) into t4-t7, which it does not use: own side, all with
# somebody on the way, all, and squads + 1.
CELL_CAPS = 0x7F44
CELL_CAP_REGISTERS = {28: 12, 37: 13, 46: 14}   # the game's own figures -> t4, t5, t6
CELL_HEADCOUNT_SITES = (0x1114D4, 0x1114F0, 0x111534, 0x11154C, 0x1115B0, 0x1115CC, 0x1115F0, 0x111608, 0x111664, 0x111684, 0x1116B8, 0x1116D8)
CELL_SQUADS = {   # address: (original word, new word)
    0x00111434: (0x29610009, 0x016F082A),   # slti at,t3,9   -> slt at,t3,t7
    0x00111440: (0x240B0008, 0x25EBFFFF),   # addiu t3,zero,8 -> addiu t3,t7,-1
    0x00111458: (0x29610009, 0x016F082A),
    0x00111468: (0x240B0008, 0x25EBFFFF),
}
# Who goes for the player. A soldier's enemy is a squad id and a place in it (record +0x236 and
# +0x235, matched against the other side's +0x238 and +0x233). When one character hits another
# (0x18BC10, called from the hit code at 0x1033F8) two things happen: the one hit takes the hitter
# as its enemy, and, if its squad was idle, marching or following (order 0, 2 or 3 at squad +0x36),
# the whole squad is ordered onto the hitter's squad (order 5, squad +0x38). With 20-member squads
# one sweep of the player's weapon across three squads turned sixty men on the player, most of
# them leaving whoever they were fighting. The cave skips the squad-wide order when the hitter is a
# player character (kind 0 at +0x232): the man who was hit still turns on the player, and so does
# anyone the player hits next, but his squad mates carry on.
PLAYER_HIT_CODE = {
    0x0018BCCC: [0x09819C50, 0x00000000],      # j 0x06067140; nop   (was beqz v1,0x18BD10; nop)
    0x06067140: [0x10600006, 0x00000000,       # beqz v1,+6 -> no squad order (the original test)
                 0x90860232,                   # lbu a2,0x232(a0)   the hitter's kind
                 0x10C00003, 0x00000000,       # beqz a2,+3 -> a player: no squad order
                 0x08062F35, 0x00000000,       # j 0x18BCD4: the squad order, as before
                 0x08062F44, 0x00000000],      # j 0x18BD10: the one who was hit still takes the hitter
}
# Which enemy a squad member goes for. A squad ordered onto an enemy squad has each member walk the
# enemy squad's list of twenty from the top (0x184664) and take the first one it can reach
# (0x1893B0). Everyone starts at the top, so everyone takes the same man: the enemy's leader, which
# against the player's own squad is the player. With 20 to a squad that is twenty men in a knot
# around one target. Each member now starts the walk at its own place in its squad (+0x233) and
# wraps round, so two squads pair off man for man and only take the same enemy when no other is in
# reach. The walk still ends after twenty tries; s2 counts them in its upper bits (its low bit is
# the "found one" flag the code after the loop tests).
MEMBER_SPREAD_CODE = {
    0x0018466C: [0x92B30233],                  # lbu s3,0x233(s5)      (was move s3,zero)
    0x00184678: [0x0013A080],                  # sll s4,s3,2           (was move s4,zero)
    0x001846B4: [0x09819C60, 0x00000000],      # j 0x06067180; nop     (was addiu s3,s3,1; slti v1,s3,20)
    0x06067180: [0x26730001,                   # addiu s3,s3,1
                 0x2A630014,                   # slti v1,s3,20
                 0x14600002, 0x00000000,       # bnez v1,+2
                 0x00009821,                   # move s3,zero          wrap to the top of the list
                 0x0013A080,                   # sll s4,s3,2
                 0x26520100,                   # addiu s2,s2,0x100     one more try
                 0x2A431400,                   # slti v1,s2,0x1400     twenty tries
                 0x10600003, 0x00000000,       # beqz v1,+3 -> done
                 0x080611A0, 0x00000000,       # j 0x184680: next member
                 0x080611B1,                   # j 0x1846C4: after the loop
                 0x00009021],                  # move s2,zero          nobody in reach
}
# Who a chasing soldier picks (the runtime, dw3_target.cpp). The walk above takes the first enemy in
# list order it can reach, in the one squad it was ordered onto, however far away, and never looks
# at other squads: with big squads soldiers walked past enemies standing next to them to reach their
# own, and most picked the same front men. Before the walk this cave stops at a break the runtime
# answers: when the improved fighting is on (the engage word, soldier_fighters other than 5) it picks
# the nearest enemy that is not already surrounded, from the ordered squad or from any squad of that
# side within 500, runs the game's own reach test (0x1893B0) on its best few, and returns v0 = 1 with
# s3 = the place and s6 = the squad; the cave then goes on where the walk stores its find (0x1846A4).
# v0 = 0 (off, or nobody suits): the walk as before. Players only from the ordered squad and within
# about 724, as in the walk. DW3_NO_TARGET=1 leaves it out.
TARGET_CAVE = 0x06069B40
TARGET_HOOK = {0x0018467C: (0x00648821, 0x08000000 | (TARGET_CAVE >> 2))}   # addu s1,v1,a0 -> j the cave (the delay slot is the walk's nop)
TARGET_CODE = {
    TARGET_CAVE: [0x00648821,    # addu s1,v1,a0      the ordered squad's list row, as the walk had it
                  0x0000102D,    # daddu v0,zero,zero
                  0x0000000D,    # break: the runtime's cue (s5 = the soldier, s6 = its squad, s3 = its own place)
                  0x14400003,    # bnez v0,picked
                  0x00000000,    # nop
                  # j 0x184684: the game's walk, past its first word (a nop, already run as the hook's
                  # delay slot). Not 0x184680: the translator has that only as the hook's delay slot and
                  # would not walk on from it, leaving the walk itself untranslated.
                  0x080611A1,
                  0x00000000,    # nop
                  0x080611A9,    # picked: j 0x1846A4 (sb s3,0x235(s5); s2 = 1; sb s6,0x236(s5))
                  0x00000000],   # nop
}

# Formation spots on open ground. Each member's place in the formation (+0x210 x, +0x214 z) is the
# squad's centre plus the formation table's offset turned to the squad's facing: worked out at spawn
# (0x1BCE40, where the member then appears: SPAWN_IN_FORMATION) and whenever the squad re-forms
# (0x18A400, members 1 up). The game never asks whether that spot can be reached; its own
# formations stood within about 225 of the centre, but 20 and 40 to a squad reach 600 and more, so
# by hills and walls men appeared out of bounds or lined up against the edge trying to get there.
# After each spot a break lets the runtime (dw3_target.cpp) run the game's own map test (0x109210)
# from the centre to it and pull it in (to 60%, 30%, then the centre) while that is blocked.
# DW3_NO_FORM_CHECK=1 leaves them out; PS2_DW3_FORM=0 turns the check off at run time.
FORM_CAVE1 = 0x06069B80   # after each spot in 0x18A400 (s0 = the member, s5 = the centre x,z, s6 = the list row)
FORM_CAVE2 = 0x06069BA0   # after the spot at spawn (s3 = the member, s4 = the squad's map entry: x +4, z +8)
FORM_HOOK = {0x0018A4E0: (0x26310001, 0x08000000 | (FORM_CAVE1 >> 2)),   # addiu s1,s1,1 -> j cave 1 (delay slot: slti v1,s1,N, redone there)
             0x001BCFD4: (0x9282003A, 0x08000000 | (FORM_CAVE2 >> 2))}   # lbu v0,0x3a(s4) -> j cave 2 (delay slot: andi v0,v0,1, redone there)
FORM_CODE = {
    FORM_CAVE1: [0x0000000D,    # break: the runtime checks the spot just stored
                 0x26310001,    # addiu s1,s1,1
                 None,          # slti v1,s1,N: the build's own word from 0x18A4E4
                 0x0806293A,    # j 0x18A4E8
                 0x00000000],   # nop
    FORM_CAVE2: [0x0000000D,    # break
                 0x9282003A,    # lbu v0,0x3a(s4)
                 0x30420001,    # andi v0,v0,1
                 0x0806F3F7,    # j 0x1BCFDC
                 0x00000000],   # nop
}

# Map-cell caps. Before a squad may walk into a map cell (5,000 units square) or be ordered onto an
# enemy in one, 0x111390 refuses it when the cell would hold more squads than its limit (at most 8,
# or 16, CELL_SQUADS), or more people of its side or in all than the caps (native 28 / 37 / 46; the
# Squad Size section and the widenings raise them, at most 144 / 192 / 238 with 40 to a squad, the
# counters being bytes). With 40 to a squad that is three or four squads a side, and the rest of an
# army stands at the cell's edge beside a fight, or turns away and back again. When the runtime sets
# CELL_FREE_WORD the routine lets everyone in (v0 = 0) and the caps are never reached.
CELL_FREE_WORD = 0x7F38
CELL_FREE_CAVE = 0x06069BC0
CELL_FREE_HOOK = {0x00111390: (0x90880036, 0x08000000 | (CELL_FREE_CAVE >> 2))}   # lbu t0,0x36(a0) -> j the cave (delay slot: addiu v1,zero,3)
CELL_FREE_CODE = {
    CELL_FREE_CAVE: [0x8C010000 | CELL_FREE_WORD,   # lw at,CELL_FREE_WORD(zero)
                     0x10200003,    # beqz at,game
                     0x00000000,    # nop
                     0x03E00008,    # jr ra
                     0x00001021,    # move v0,zero: never refused
                     0x90880036,    # game: lbu t0,0x36(a0)
                     0x900C0000 | CELL_CAPS,       # lbu t4..t7: the caps
                     0x900D0000 | CELL_CAPS + 1,
                     0x900E0000 | CELL_CAPS + 2,
                     0x900F0000 | CELL_CAPS + 3,
                     0x24030003,    # addiu v1,zero,3
                     0x080444E6,    # j 0x111398
                     0x00000000],   # nop
}


# What a soldier does on his turn to think, and how he steps aside (the runtime, dw3_target.cpp).
# A squad's order (map entry +0x36) decides what its men do: only with order 5 do they look for
# enemies, with any other they keep formation, whoever stands beside them. And a man in a fight keeps
# his enemy, and paces left and right in front of him by lot (0x18A520). The first cave stands at the
# top of a member's think (0x1832B0: a0 = the squad's entry, a1 = the man, a2 = the list row) and
# stops at a break for the runtime, which may give him another enemy, or one close by whatever his
# squad's order says (the order itself is left alone), and answers in v0: 0 = the game's routine, 1 =
# straight on to the chase or fight his mode asks for (0x183350), 2 = nothing more this time (he
# waits). The second one stands at the top of the stepping aside: v0 = 1 when the runtime has done it
# (the way he went before and only where there is room, or he stands). Both only act with the improved
# fighting on (the engage word). DW3_NO_THINK=1 leaves them out.
THINK_CAVE = 0x06069C00
CIRCLE_CAVE = 0x06069C40
THINK_HOOK = {0x001832B8: (0xFFBF0000, 0x08000000 | (THINK_CAVE >> 2)),    # sd ra,(sp) -> j the cave (delay slot: lbu v1,0x36(a0), the order)
              0x0018A520: (0x27BDFFB0, 0x08000000 | (CIRCLE_CAVE >> 2))}   # addiu sp,sp,-0x50 -> j the cave (delay slot: lui v1,0x800)
THINK_CODE = {
    THINK_CAVE: [0xFFBF0000,    # sd ra,(sp)
                 0x00001021,    # move v0,zero
                 0x0000000D,    # break: the runtime's cue
                 0x14400003,    # bnez v0,answered
                 0x00000000,    # nop
                 0x08060CB0,    # j 0x1832C0: the game's routine (v1 = the order)
                 0x00000000,    # nop
                 0x28410002,    # answered: slti at,v0,2
                 0x10200003,    # beqz at,done
                 0x00000000,    # nop
                 0x08060CD4,    # j 0x183350: his chase or fight
                 0x00000000,    # nop
                 0x08060CEB,    # done: j 0x1833AC (ld ra,(sp); jr ra)
                 0x00000000],   # nop
    CIRCLE_CAVE: [0x00001021,   # move v0,zero
                  0x0000000D,   # break: the runtime's cue (a0 = the man, ra = who asks)
                  0x14400004,   # bnez v0,done
                  0x00000000,   # nop
                  0x27BDFFB0,   # addiu sp,sp,-0x50
                  0x0806294A,   # j 0x18A528: the game's routine
                  0x3C030800,   # lui v1,0x800
                  0x03E00008,   # done: jr ra
                  0x00000000],  # nop
}

# Which squads have their people on the field, and how many of them (runtime/src/dw3_squads.cpp). The
# game asks 0x1BFA40 for each squad: with its people there, whether they stay; as a marker, whether
# they are made. The break lets the runtime answer (v0 = 1 or 0; -1 = the game's own rule: within six
# cells of 1,000 units of the player). The second cave is where a squad has just become a marker
# (0x1BBF50, also for the copies in an interim save; a0 = the entry): the runtime adds those of its
# people who were held back. The third is a condition of the stages' scripts (type 13, at 0x224D10):
# this officer is on the field, which in the game means near the player. With squads there as far as
# one can see, the runtime answers for the distance as well, or scenes would play far too early.
# The fourth is the sum behind the TROOPS bar of the pause menu's UNIT INFO: those held back count.
# DW3_NO_SQUADS=1 leaves all four out.
SQUADS_CAVE = 0x06069D00
SQUADS_BACK_CAVE = 0x06069D40
SQUADS_MET_CAVE = 0x06069D80
SQUADS_TROOPS_CAVE = 0x06069DA0
SQUADS_HOOK = {0x001BFA40: (0x27BDFFB0, 0x08000000 | (SQUADS_CAVE >> 2)),        # addiu sp,sp,-0x50 -> j the cave (delay slot: lui at,0x33)
               0x001BC1A0: (0xA0830039, 0x08000000 | (SQUADS_BACK_CAVE >> 2)),   # sb v1,0x39(a0) -> j the cave (delay slot: lw v1,(s3))
               0x00224D4C: (0x90820039, 0x08000000 | (SQUADS_MET_CAVE >> 2)),    # lbu v0,0x39(a0) -> j the cave (delay slot: slti at,v0,0x4A)
               0x001F2870: (0x01034021, 0x08000000 | (SQUADS_TROOPS_CAVE >> 2))} # addu t0,t0,v1 -> j the cave (delay slot: nop)
SQUADS_CODE = {
    SQUADS_CAVE: [0x2402FFFF,        # addiu v0,zero,-1
                  0x0000000D,        # break: the runtime's cue (a0 = the squad's entry, ra = who asks)
                  0x04400003,        # bltz v0,game
                  0x00000000,        # nop
                  0x03E00008,        # jr ra
                  0x00000000,        # nop
                  0x27BDFFB0,        # game: addiu sp,sp,-0x50
                  0x0806FE92,        # j 0x1BFA48
                  0x3C010033],       # lui at,0x33
    SQUADS_BACK_CAVE: [0x2403004A,   # addiu v1,zero,0x4A
                       0xA0830039,   # sb v1,0x39(a0): a marker from here on
                       0x0000000D,   # break: the runtime's cue
                       0x8E630000,   # lw v1,(s3)
                       0x0806F06A,   # j 0x1BC1A8
                       0x00000000],  # nop
    SQUADS_MET_CAVE: [0x90820039,    # lbu v0,0x39(a0)
                      0x0000000D,    # break: the runtime's cue (v0 = 0x4A when he is far away)
                      0x2841004A,    # slti at,v0,0x4A
                      0x08089355,    # j 0x224D54
                      0x00000000],   # nop
    SQUADS_TROOPS_CAVE: [0x01034021, # addu t0,t0,v1
                         0x0000000D, # break: the runtime's cue (t2 = the squad's entry, t0 = the sum)
                         0x0807CA1E, # j 0x1F2878
                         0x00000000],# nop
}
SQUADS_RESERVE = 0x060B2800   # a word for each of the 510 entries, the runtime's

# Who is on screen (0x116500). Every frame the game lists those who hold a draw slot and those who want
# one, sorts them by distance and takes the slot from the farthest when there are more than the people
# cap allows. It lists the holders of the first <cap> slots only: right while the cap never changes,
# but when the runtime lowers it to hold 60 frames a second, whoever sits in a slot above it was never
# looked at again and stayed (759 drawn with a cap of 400). It now looks at as many slots as the
# runtime says (SLOT_LOOK_WORD). The sort goes over the list once for each of its members; the runtime
# does it at the break (dw3_squads.cpp, v0 = 1). DW3_NO_SLOTS=1 leaves both out.
SLOT_LOOK_WORD = 0x7F40
SLOTS_CAVE = 0x06069DC0
SLOTS_HOOK = {0x00116638: (0x8F8380D8, 0x8C030000 | SLOT_LOOK_WORD),           # lw v1,-0x7F28(gp) -> lw v1,SLOT_LOOK(zero)
              0x00116648: (0x10000019, 0x08000000 | (SLOTS_CAVE >> 2))}        # b 0x1166B0 -> j the cave (delay slot: move t0,s1)
SLOTS_CODE = {
    SLOTS_CAVE: [0x00001021,   # move v0,zero
                 0x0000000D,   # break: the runtime's cue (s1 = the list: 8 bytes each, the count at +0x3E80)
                 0x14400003,   # bnez v0,sorted
                 0x00000000,   # nop
                 0x080459AC,   # j 0x1166B0: the game's sort
                 0x00000000,   # nop
                 0x080459B1,   # sorted: j 0x1166C4
                 0x8E243E80],  # lw a0,0x3E80(s1)
}

# The same picture again. Two picture buffers take turns on the screen, by the field the TV is at. When
# the game has no new frame at a vertical blank, its handler (0x180610) sends the last frame's whole
# display list once more, for the other buffer. That doubled the drawing work just when a crowd was
# too much for one blank already: past about 700 people the frame rate fell to half at once. At the
# break the runtime writes a short list instead that copies the buffer on screen into the other one
# (dw3_squads.cpp, v0 = 1 and a1 = the list). DW3_NO_AGAIN=1 leaves it out.
AGAIN_CAVE = 0x06069E00
AGAIN_HOOK = {0x0018082C: (0x0C06E09C, 0x0C000000 | (AGAIN_CAVE >> 2))}   # jal 0x1B8270 -> jal the cave (delay slot: xori a0,v0,1)
AGAIN_CODE = {
    AGAIN_CAVE: [0x00001021,   # move v0,zero
                 0x0000000D,   # break: the runtime's cue
                 0x14400003,   # bnez v0,copy
                 0x00000000,   # nop
                 0x0806E09C,   # j 0x1B8270: the whole list again
                 0x00000000,   # nop
                 0x8F8487A4,   # copy: lw a0,-0x785C(gp)   the VIF1 channel
                 0x08066A6C,   # j 0x19A9B0: send the list at a1
                 0xAF8088DC],  # sw zero,-0x7724(gp)
}
AGAIN_LIST = 0x060B3000   # its 8 quadwords, the runtime's

# Reading the animation keys on several cores. Every frame 0x116EB0 walks the table of animated
# models (0x70 bytes each) and lets 0x1682A0 work out each one's joints from its keyframes: about 9%
# of the game's work per frame with 700 people, and nothing but maths on that model's own joints. At
# the break the runtime does the walk with the posing threads (dw3_parallel.cpp) and clears s0, which
# is how the game's loop ends; with s0 left alone the game's own loop runs. DW3_NO_KEYS=1 leaves it out.
KEYS_CAVE = 0x06069E80
KEYS_HOOK = {0x00116EC0: (0x0000882D, 0x08000000 | (KEYS_CAVE >> 2))}   # move s1,zero -> j the cave (delay slot: lui s0,0x30)
KEYS_CODE = {
    KEYS_CAVE: [0x8E102620,   # lw s0,0x2620(s0)    the table (the instruction at 0x116EC8)
                0x0000000D,   # break: the runtime's cue
                0x08000000 | (0x00116ECC >> 2),   # j 0x116ECC: the loop
                0x0000882D],  # move s1,zero
}

# How many kinds of people a battle can have. The game lists the movements (0x2F2470) and the figures (0x2F2490) a
# battle needs, a byte each and an end mark, with a table beside each: 16 bytes a movement (0x303AC0), 0xC8 a figure
# (0x303C00). There was room for 20 movements and 26 figures, and nothing looks whether they fit: 9 and 8 are
# the soldiers', each of the 41 famous officers has his own of both, so with 18 of them in one battle the end mark was
# gone and the game ran into what follows. Both lists and both tables are elsewhere now, with room for 56, which is
# everybody there is. The shadow of the figures' table (MODEL_LOD_CODE) follows it. The runtime knows the places too
# (dw3_parallel.cpp, settings.cpp).
KINDS = 56
KINDS_FIGURES, KINDS_SHADOW, KINDS_MOVEMENTS, KINDS_LISTS = 0x060D8000, 0x060DC000, 0x060DB000, 0x060DB400   # the lists: movements, then (+0x40) figures
KINDS_PLACES = {   # what was there: the lui and the instruction with the low half, wherever the game makes the address
    0x2F2470: ((0x110E98, 0x110EA4), (0x110FC0, 0x110FD0), (0x11591C, 0x115924), (0x115F68, 0x115F70), (0x11634C, 0x116350), (0x116448, 0x116450), (0x145D3C, 0x145D44), (0x1461F4, 0x146200),
               (0x21C1C4, 0x21C1DC), (0x21C204, 0x21C208), (0x21C3D8, 0x21C3E0), (0x21C7E4, 0x21C7EC)),
    0x2F2471: ((0x21C20C, 0x21C214), (0x21C3E4, 0x21C3F0)),
    0x2F2490: ((0x110EE8, 0x110EF0), (0x110FC4, 0x110FD4), (0x113414, 0x11341C), (0x11344C, 0x113458), (0x113504, 0x113514), (0x115424, 0x115434), (0x115928, 0x115930), (0x115E3C, 0x115E44),
               (0x145D48, 0x145D50), (0x146204, 0x14620C), (0x195874, 0x19587C), (0x195B08, 0x195B10), (0x21C1CC, 0x21C1F4), (0x21C218, 0x21C220), (0x21C3BC, 0x21C3C0), (0x21C804, 0x21C80C)),
    0x2F2491: ((0x21C1F8, 0x21C1FC), (0x21C3C8, 0x21C3D0)),
    0x2F2498: ((0x110F48, 0x110F4C), (0x110F90, 0x110F9C), (0x110FAC, 0x110FB4)),
    0x2F2499: ((0x110F54, 0x110F5C),),
    0x2F249A: ((0x110F64, 0x110F6C),),
    0x303AC0: ((0x1128CC, 0x1128D4), (0x112A88, 0x112A8C), (0x112B5C, 0x112B64), (0x1130BC, 0x1130C4), (0x115FA8, 0x115FB0), (0x116388, 0x116390)),
    0x303C00: ((0x112874, 0x112878), (0x112FF4, 0x112FFC), (0x113510, 0x113520), (0x113770, 0x113778), (0x113D6C, 0x113D74), (0x115934, 0x11593C), (0x21C820, 0x21C828)),
}
KINDS_COUNTS = {0x110ED4: (0x15, KINDS + 1), 0x110F24: (0x1B, KINDS + 1), 0x113434: (0x1B, KINDS + 1),   # with the end mark
                0x112924: (0x14, KINDS), 0x112AFC: (0x14, KINDS), 0x112B14: (0x14, KINDS), 0x115F9C: (0x14, KINDS), 0x116378: (0x14, KINDS), 0x11647C: (0x14, KINDS),
                0x11288C: (0x1A, KINDS), 0x11313C: (0x1A, KINDS), 0x113154: (0x1A, KINDS), 0x115488: (0x1A, KINDS), 0x115E70: (0x1A, KINDS)}


def kinds_patches(original_word, patches):
    """The patches for that, and the model caves among `patches` turned to the new places."""
    taken = {q[1] for q in patches}
    new = []

    def change(address, word):
        assert address not in taken, 'a section already patches %08X' % address
        taken.add(address)
        new.append((2, address, 4, word))

    for was, places in KINDS_PLACES.items():
        if was < 0x2F2490:
            now = KINDS_LISTS + was - 0x2F2470
        elif was < 0x300000:
            now = KINDS_LISTS + 0x40 + was - 0x2F2490
        else:
            now = KINDS_MOVEMENTS if was == 0x303AC0 else KINDS_FIGURES
        for high, low in places:
            a, b = original_word(high), original_word(low)
            assert a >> 26 == 15 and ((a & 0xFFFF) << 16) + ((b & 0xFFFF) ^ 0x8000) - 0x8000 == was, 'unexpected code at %08X' % high
            change(high, (a & 0xFFFF0000) | ((now + 0x8000) >> 16))
            change(low, (b & 0xFFFF0000) | (now & 0xFFFF))
    for high, low in FILE_QUEUE_PLACES:
        a, b = original_word(high), original_word(low)
        assert a & 0xFFE0FFFF == 0x3C00002D and b & 0xFFFF == 0x5150, 'unexpected code at %08X' % high
        change(high, (a & 0xFFFF0000) | ((FILE_QUEUE + 0x8000) >> 16))
        change(low, (b & 0xFFFF0000) | (FILE_QUEUE & 0xFFFF))
    for address in FILE_QUEUE_COUNTS:
        assert original_word(address) == 0x28410100, 'unexpected code at %08X' % address
        change(address, 0x28410000 | FILE_QUEUE_LENGTH)
    for address, (was, now) in KINDS_COUNTS.items():
        word = original_word(address)
        assert word >> 26 == 10 and word & 0xFFFF == was, 'unexpected code at %08X' % address
        change(address, (word & 0xFFFF0000) | now)
    delta = KINDS_SHADOW - KINDS_FIGURES
    swaps = {0x05DA: delta >> 16, 0x7400: delta & 0xFFFF, 0x0030: KINDS_FIGURES >> 16, 0x3C00: KINDS_FIGURES & 0xFFFF, 0x1450: KINDS * 0xC8}
    done = 0
    for i, (place, address, size, word) in enumerate(patches):
        if 0x06067600 <= address < 0x06067860 and word >> 26 in (0x0B, 0x0D, 0x0F) and word & 0xFFFF in swaps:
            patches[i] = (place, address, size, (word & 0xFFFF0000) | swaps[word & 0xFFFF])
            done += 1
    assert done in (0, 18), 'the model caves are not as expected (%d places)' % done
    return new


# The files a stage waits for: a queue of 16 bytes each (0x2D5150) with room for 256. Whoever comes later is not
# loaded, and nobody is told (0x1056DC, 0x1057A0): the user of the file finds what was there before. Three files for each
# movement and up to six for each figure: twenty famous officers and a large stage are more. Room for 1,024.
FILE_QUEUE, FILE_QUEUE_LENGTH = 0x060AB000, 0x400   # (where the shadow of the figures' table was; to 0x060AF000)
FILE_QUEUE_PLACES = ((0x105240, 0x10524C), (0x1052B4, 0x1052BC), (0x105438, 0x10543C), (0x105504, 0x105508), (0x1056F8, 0x105708), (0x1057C4, 0x1057CC))
FILE_QUEUE_COUNTS = (0x1056E0, 0x1057A4)   # slti at,v0,0x100

# The draw slots (1,019 of 0x2150 bytes, 8.7 MB) out of the game's heap (0x02000000-0x06000000). With twenty famous
# officers in a battle, each with a model and movements of his own, the largest stages ran out of it: the last
# file was not loaded, and its place read as rubbish. The one place that asks for them (0x302684) gets this address,
# and freeing it (0x1C00E0) does nothing. A second player's slots still come from the heap.
SLOTS_PLACE = 0x07480000      # to 0x07CC9970; between the second packet buffer and what the menus use
SLOTS_ASKED, SLOTS_FREE_CAVE = 0x00302684, 0x0606BD40
SLOTS_FREE_HOOK = {0x001C00E0: (0x10800043, 0x08000000 | (SLOTS_FREE_CAVE >> 2)), 0x001C00E4: (0x3C010046, 0x00000000)}   # beqz a0,0x1C01F0; lui at,0x46
SLOTS_FREE_CODE = {SLOTS_FREE_CAVE: [0x3C010700,   # lui at,0x0700
                                     0x0081082B,   # sltu at,a0,at
                                     0x10200005,   # beqz at,+5: not of the heap
                                     0x00000000,   # nop
                                     0x10800003,   # beqz a0,+3: nothing
                                     0x3C010046,   # lui at,0x46
                                     0x08000000 | (0x001C00E8 >> 2),   # j 0x1C00E8
                                     0x00000000,   # nop
                                     0x03E00008,   # jr ra
                                     0x00000000]}  # nop

# Loops that ask something of everybody: the runtime moves their counters past those who are certainly too far
# away (dw3_skips.cpp). DW3_NO_SKIPS=1 leaves it out.
#   0x1E8A84, the top of a round of 0x1E8A20 (what an arrow or a wave reaches): nop; lw v1,0xC(s1)
#   0x18A1D0, the top of a round of 0x18A140 (a squadmate in the way): lbu v0,0x233(s5); beq v0,s0,0x18A3B4 with
#   addu v0,s4,s3 in its delay slot
SKIP_REACH_CAVE, SKIP_WAY_CAVE = 0x0606BFA0, 0x0606BFC0
SKIP_HOOK = {0x001E8A84: (0x00000000, 0x08000000 | (SKIP_REACH_CAVE >> 2)),
             0x0018A1D0: (0x92A20233, 0x08000000 | (SKIP_WAY_CAVE >> 2)),
             0x0018A1D4: (0x10500077, 0x00000000)}
SKIP_CODE = {
    SKIP_REACH_CAVE: [0x0000000D,   # break: the runtime's cue
                      0x8E23000C,   # lw v1,0xC(s1)
                      0x08000000 | (0x001E8A8C >> 2),   # j 0x1E8A8C
                      0x00000000],  # nop
    SKIP_WAY_CAVE: [0x0000000D,   # break
                    0x92A20233,   # lbu v0,0x233(s5)
                    0x10500003,   # beq v0,s0,+3: himself
                    0x02931021,   # addu v0,s4,s3
                    0x08000000 | (0x0018A1DC >> 2),   # j 0x18A1DC
                    0x00000000,   # nop
                    0x08000000 | (0x0018A3B4 >> 2),   # j 0x18A3B4: the next one
                    0x00000000],  # nop
}

# The land: which squares of the grid are in view (0x17F140) is worked out by the runtime (dw3_land.cpp).
# DW3_NO_LAND=1 leaves it out. The runtime sets v0 to 1 when it has done it; else the game's own code goes on.
LAND_CAVE = 0x0606C000
LAND_HOOK = {0x0017F140: (0x27BDFF60, 0x08000000 | (LAND_CAVE >> 2)),   # addiu sp,sp,-0xA0 -> j the cave
             0x0017F144: (0x3C080037, 0x00000000)}                      # lui t0,0x37 -> nop
LAND_CODE = {LAND_CAVE: [0x0000000D,   # break: the runtime's cue
                         0x10400003,   # beqz v0,+3: not done
                         0x00000000,   # nop
                         0x03E00008,   # jr ra
                         0x00000000,   # nop
                         0x27BDFF60,   # addiu sp,sp,-0xA0
                         0x08000000 | (0x0017F148 >> 2),   # j 0x17F148
                         0x3C080037]}  # lui t0,0x37

# ... its packets (0x179100), the same way; and whether one of the land's things is in view: three loops ask with four
# calls each (0x17F100, 0x17EE20, 0x17ED40, 0x17EF00), which the runtime answers at once, at set to 1 (else they are made).
LAND_PACK_CAVE, LAND_BOX_CAVE = 0x0606C020, 0x0606C040
LAND_HOOK |= {0x00179100: (0x27BDFEA0, 0x08000000 | (LAND_PACK_CAVE >> 2)),   # addiu sp,sp,-0x160 -> j the cave
              0x00179104: (0x3C010036, 0x00000000)}                           # lui at,0x36 -> nop
LAND_CODE[LAND_PACK_CAVE] = [0x0000000D, 0x10400003, 0x00000000, 0x03E00008, 0x00000000,
                             0x27BDFEA0, 0x08000000 | (0x00179108 >> 2), 0x3C010036]
for _i, (_site, _after) in enumerate(((0x0017DF68, 0x0017DF90), (0x0017E3E0, 0x0017E408), (0x0017E65C, 0x0017E684))):
    _cave = LAND_BOX_CAVE + 0x24 * _i
    LAND_HOOK[_site] = (0x0C05FC40, 0x08000000 | (_cave >> 2))   # jal 0x17F100 -> j the cave (its delay slot sets a1)
    LAND_CODE[_cave] = [0x0000000D,   # break
                        0x10200003,   # beqz at,+3
                        0x00000000,   # nop
                        0x08000000 | (_after >> 2),   # j behind the four calls, v0 = the answer
                        0x00000000,   # nop
                        0x0C05FC40,   # jal 0x17F100
                        0x00000000,   # nop
                        0x08000000 | ((_site + 8) >> 2),   # j back
                        0x00000000]   # nop

# EARN CHARACTERS: who is there (0x240700, asked with an officer's number) is answered by the runtime (dw3_unlock.cpp), and the
# selection of officers (0x1E4960) asks it whether there is anybody to show. DW3_NO_EARN=1 leaves it out.
EARN_ASK_CAVE, EARN_PAGE_CAVE = 0x0606C0C0, 0x0606C0E0
EARN_HOOK = {0x00240700: (0x3C03002B, 0x08000000 | (EARN_ASK_CAVE >> 2)),    # lui v1,0x2b -> j the cave
             0x00240704: (0x24631855, 0x00000000),                           # addiu v1,v1,0x1855 -> nop
             0x001E4960: (0x27BDFF50, 0x08000000 | (EARN_PAGE_CAVE >> 2)),   # addiu sp,sp,-0xB0 -> j the cave
             0x001E4964: (0xFFBF0090, 0x00000000)}                           # sd ra,0x90(sp) -> nop
EARN_CODE = {EARN_ASK_CAVE: [0x0000000D,   # break: v0 = the answer
                             0x03E00008,   # jr ra
                             0x00000000],  # nop
             EARN_PAGE_CAVE: [0x0000000D,   # break: at = 1, v0 = 0: nobody
                              0x10200003,   # beqz at,+3
                              0x00000000,   # nop
                              0x03E00008,   # jr ra
                              0x00000000,   # nop
                              0x27BDFF50,   # addiu sp,sp,-0xB0
                              0x08000000 | (0x001E4968 >> 2),   # j 0x1E4968
                              0xFFBF0090]}  # sd ra,0x90(sp)

# The drawing list on several cores. 0x15C7E0 builds what is sent to draw the people: it sorts the
# draw slots by model (comparing every slot with every other: 250,000 comparisons with 700 people),
# writes each one's lights, matrices and calls of its model (0x15DF20, 0x15DB70), the trails of
# weapons (0x1561E0) and, in 0x15CC50, the shadows on the ground (0x173B60). Each of those appends a
# piece of its own to the packet that is going to VIF1, and otherwise writes only its own slot. The
# runtime (dw3_drawlist.cpp) has the helper threads write the pieces and puts them together in the
# game's order. What the pieces share is where the packet is (the structure at 0x461E00) and the
# light being worked out (0x32B9A0..0x32BA0F): the copies of the routines here find both through k1,
# which the game never uses, so each helper has its own. DW3_NO_DRAWLIST=1 leaves all of it out.
DRAW_BASE = 0x0606A000        # the hooks, then the copies
DRAW_PEOPLE_HOOK, DRAW_SHADOWS_HOOK = 0x0015C910, 0x0015CCB4
DRAW_PEOPLE_CAVE, DRAW_SHADOWS_CAVE = DRAW_BASE, DRAW_BASE + 0x40
DRAW_COPIES = (               # routine, its last word, where the copy goes
    (0x00154C30, 0x00154FE0, 0x0606A100),
    (0x00154FF0, 0x001551D0, 0x0606A500),
    (0x00155350, 0x0015536C, 0x0606A700),
    (0x00155370, 0x001553A0, 0x0606A740),
    (0x0015DF20, 0x0015E654, 0x0606A800),
    (0x0015DB70, 0x0015DF14, 0x0606B000),
    (0x001561E0, 0x00156398, 0x0606B400),
    (0x00173B60, 0x00173DA0, 0x0606B600),
)
DRAW_BODY_PERSON, DRAW_BODY_SHADOW = 0x0606B900, 0x0606BB00
DRAW_END = 0x0606BC00
DRAW_OWN = (0x0015E4B0, 0x0015E4FC)   # lui 0x33 that is neither: the after-images' buffers


def draw_code(original_word):
    moved = {first: to for first, last, to in DRAW_COPIES}

    def word(a):  # the game's word, with calls to the copies and k1 for the two addresses
        w = original_word(a)
        if (w >> 26) == 3 and ((w & 0x3FFFFFF) << 2) in moved:
            return 0x0C000000 | (moved[(w & 0x3FFFFFF) << 2] >> 2)
        if (w & 0xFFE0FFFF) in (0x3C000033, 0x3C000046) and a not in DRAW_OWN:
            return 0x03600021 | (((w >> 16) & 31) << 11)   # addu reg,k1,zero
        return w
    code = {}
    for first, last, to in DRAW_COPIES:
        assert original_word(last - 4) == 0x03E00008, 'the routine at %08X does not end at %08X' % (first, last)
        words = [word(a) for a in range(first, last + 4, 4)]
        for i, w in enumerate(words):
            op, rs, rt = w >> 26, (w >> 21) & 31, (w >> 16) & 31
            if op in (1, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or (op in (0x11, 0x12) and rs == 8):
                target = i + 1 + ((w & 0xFFFF) - (0x10000 if w & 0x8000 else 0))
                assert 0 <= target < len(words), 'a branch leaves the routine at %08X' % first
            assert op != 2 and not (op == 0 and (w & 63) == 9), 'a jump in the routine at %08X' % first
        code[to] = words
    # One person: s2 = the slot (the game takes it from its list on the stack). One shadow: s0 = the
    # slot, s2 = the player whose view it is; its "next slot" is the end here.
    code[DRAW_BODY_PERSON] = parallel_pose_body(0x0015CA40, 0x0015CBB4, word, {0x0015CA40: 0, 0x0015CA48: 0, 0x0015CA50: 0})
    code[DRAW_BODY_SHADOW] = parallel_pose_body(0x0015CCB8, 0x0015CD60, word, {0x0015CD60: 0})

    def jump(a):
        return 0x08000000 | (a >> 2)

    def call(a):
        return 0x0C000000 | (a >> 2)
    code[DRAW_PEOPLE_CAVE] = [
        0x00001021,                        # move v0,zero
        0x0000000D,                        # break: the runtime's cue (s0 = the slots, s3 = how many on the list at sp+0x70, s5 = the player)
        0x14400007, 0x00000000,            # bnez v0,done
        0x16730007, 0x00000000,            # bne s3,s3,calls: never; only so the copies count as called
        0x2663FFFF,                        # addiu v1,s3,-1   (what the jump here replaced)
        jump(0x0015C918), 0x0003082A,      # j back / slt at,zero,v1
        0x00000000,
        jump(0x0015CC10), 0x00000000,      # done: j 0x15CC10
        call(DRAW_BODY_PERSON), 0x00000000,   # calls:
        call(0x0606B400), 0x00000000]
    code[DRAW_SHADOWS_CAVE] = [
        0x00001021,                        # move v0,zero
        0x0000000D,                        # break: the runtime's cue (s0 = the slots, s2 = the player)
        0x14400005, 0x00000000,            # bnez v0,done
        0x16730005, 0x00000000,            # bne s3,s3,calls: never
        jump(0x0015CCB8), 0x0000882D,      # j back / move s1,zero
        jump(0x0015CD70), 0x00000000,      # done: j 0x15CD70 (s0, s1 set by the runtime)
        call(DRAW_BODY_SHADOW), 0x00000000]
    spans = sorted((base, base + 4 * len(words)) for base, words in code.items())
    assert all(a[1] <= b[0] for a, b in zip(spans, spans[1:])) and spans[-1][1] <= DRAW_END, 'the copies overlap'
    return code


# The end of the battle's picture. In 0x1473B0, which puts a view together, the map, the people and
# the sparks are behind this point (0x163940) and the HUD ahead of it (0x1D3680 on). At the break the
# runtime adds a marker to the packet for the GS (dw3_effects.cpp): there the drawing thread puts the
# effects of the second GRAPHICS page on the picture. DW3_NO_EFFECTS=1 leaves it out.
EFFECTS_CAVE = 0x0606BC00
EFFECTS_HOOK = {0x001475B8: (0x8F838590, 0x08000000 | (EFFECTS_CAVE >> 2))}   # lw v1,-0x7A70(gp) -> j the cave (delay slot: andi v0,v1,4)
# The game's own rain (0x1FC0F0) and snow (0x171E80, which draws other things too) leave a view out that is not theirs.
# There the runtime can have them left out altogether, when WEATHER draws better ones: both were lw v1,-0x79C0(gp).
# And firelight (kinds 19 to 23): 0x1F8FFC throws dice every frame for how high it stands, was swc1 f0,0x24(s0).
EFFECTS_HOOK.update({0x001F907C: (0xE6000024, 0x0000000D)})
EFFECTS_HOOK.update({0x001FC120: (0x8F838640, 0x0000000D), 0x00171EBC: (0x8F838640, 0x0000000D)})
EFFECTS_CODE = {
    EFFECTS_CAVE: [0x0000000D,   # break: the runtime's cue (s0 = the view)
                   0x8F838590,   # lw v1,-0x7A70(gp)
                   0x08000000 | (0x001475C0 >> 2),   # j 0x1475C0
                   0x30620004],  # andi v0,v1,4
}

# And where a view begins (0x1473B0's loop, its scissor just set): from here to the mark above everything is the
# battle's picture, which the upscaler has drawn smaller and a part of a pixel aside (gs/gpu/fsr.wgsl).
VIEW_CAVE = 0x0606BF00
VIEW_HOOK = {0x001474C8: (0x3C027000, 0x08000000 | (VIEW_CAVE >> 2))}   # lui v0,0x7000 -> j the cave (delay slot: ori v0,v0,0x3FFC, done again there)
VIEW_CODE = {
    VIEW_CAVE: [0x0000000D,   # break: the runtime's cue (s0 = the view, s1 = how many)
                0x3C027000,   # lui v0,0x7000
                0x08000000 | (0x001474D0 >> 2),   # j 0x1474D0
                0x34423FFC],  # ori v0,v0,0x3FFC
}

# The camera that follows a player, before and after it moves (dw3_camera.cpp): turned with the right stick, and
# raised by the camera_angle setting. 0x18D0A0 is the usual one, on foot and riding, 0x18F6B0 the one that keeps
# somebody else in view too (a0 = the camera).
CAMERA_CAVE = 0x0606BF20
def camera_words(move):
    return [0x0000000D,   # break: the runtime's cue, before
            0x27BDFFF0,   # addiu sp,sp,-0x10
            0xFFBF0000,   # sd ra,0(sp)
            0x0C000000 | (move >> 2),   # jal the mover
            0xFFA40008,   # sd a0,8(sp)
            0xDFA40008,   # ld a0,8(sp)
            0x0000000D,   # break: and after
            0xDFBF0000,   # ld ra,0(sp)
            0x03E00008,   # jr ra (v0: the mover's answer)
            0x27BD0010]   # addiu sp,sp,0x10
CAMERA_CODE = {CAMERA_CAVE: camera_words(0x0018D0A0), CAMERA_CAVE + 0x30: camera_words(0x0018F6B0)}
CAMERA_HOOK = {**{a: (0x0C063428, 0x0C000000 | (CAMERA_CAVE >> 2)) for a in (0x0018C374, 0x0018CEBC, 0x0018CF48, 0x0018CFE4, 0x0018D084)},
               **{a: (0x0C063DAC, 0x0C000000 | (CAMERA_CAVE + 0x30 >> 2)) for a in (0x0018CD04, 0x0018CD8C, 0x0018CE1C)}}

# How a player is controlled (dw3_controls.cpp). In 0x13F070, once somebody (s0) is attacking and before the game
# decides which way they turn: the runtime may have settled it (v1 = 1, the turn_lock setting). And before the
# horses move (0x14EDB0), once a frame: a player's horse is called with L3 (horse_call).
TURN_CAVE, HORSE_CAVE = 0x0606BD80, 0x0606BDC0
# The bars and names over people (dw3_bars.cpp): who gets a bar (0x1D2560), the bar (0x1D2810) and the name (0x1D2A50),
# which the runtime may draw itself (v1, v0 = 1). And how far a sound carries: the distance (f21) before it is compared.
BAR_CAVE, NAME_CAVE = 0x0606BE00, 0x0606BE20
CONTROLS_HOOK = {0x0013F68C: (0x8E05002C, 0x08000000 | (TURN_CAVE >> 2)),   # lw a1,0x2C(s0) -> j the cave
                 0x0013F690: (0x90A3000D, 0x00000000),   # lbu v1,0xD(a1) -> nop (done there)
                 0x0014EDB0: (0x27BDFFB0, 0x08000000 | (HORSE_CAVE >> 2)),   # addiu sp,sp,-0x50 -> j the cave (delay slot: lui at,0x33)
                 0x001D2560: (0x28A300E0, 0x0000000D),   # slti v1,a1,0xE0 -> break: the runtime sets v1
                 0x001D2810: (0x27BDFFF0, 0x08000000 | (BAR_CAVE >> 2)),   # addiu sp,sp,-0x10 -> j the cave (delay slot: lui v0,0x7000)
                 0x001D2A50: (0x27BDFF20, 0x08000000 | (NAME_CAVE >> 2)),   # addiu sp,sp,-0xE0 -> j the cave (delay slot: lui v1,0x7000)
                 0x0016B308: (0x4614A836, 0x0000000D), 0x0016B30C: (0x00000000, 0x4614A836),   # c.ole.s f21,f20 and a nop -> break, c.ole.s
                 0x0016B500: (0x4614A836, 0x0000000D), 0x0016B504: (0x00000000, 0x4614A836)}   # (with two players)
# ko_morale: when somebody has beaten another 50 (0x1CA8C0, s0 = how many, s1 = who commands the side or 0xFF, s2 = who), in
# between a division and its answer.
MORALE_HOOK = {0x001CA9B4: (0x00000000, 0x0000000D)}   # nop -> break
CONTROLS_CODE = {
    TURN_CAVE: [0x0000000D,   # break: v1 = 1: settled
                0x8E05002C,   # lw a1,0x2C(s0)
                0x10600003,   # beqz v1,+3
                0x00000000,   # nop
                0x08000000 | (0x0013F880 >> 2),   # j 0x13F880
                0x00000000,   # nop
                0x08000000 | (0x0013F694 >> 2),   # j 0x13F694
                0x90A3000D],  # lbu v1,0xD(a1)
    HORSE_CAVE: [0x0000000D,   # break: the runtime's cue
                 0x27BDFFB0,   # addiu sp,sp,-0x50
                 0x08000000 | (0x0014EDB8 >> 2),   # j 0x14EDB8
                 0x3C010033],  # lui at,0x33
    BAR_CAVE: [0x0000000D,   # break: v1 = 1: drawn
               0x14600003,   # bnez v1,+3
               0x00000000,   # nop
               0x08000000 | (0x001D2818 >> 2),   # j 0x1D2818
               0x27BDFFF0,   # addiu sp,sp,-0x10
               0x03E00008,   # jr ra
               0x00000000],  # nop
    NAME_CAVE: [0x0000000D,   # break: v0 = 1: drawn
                0x14400003,   # bnez v0,+3
                0x00000000,   # nop
                0x08000000 | (0x001D2A58 >> 2),   # j 0x1D2A58
                0x27BDFF20,   # addiu sp,sp,-0xE0
                0x03E00008,   # jr ra
                0x00000000],  # nop
}

# The local map: who gets one of its 340 dots (dw3_localmap.cpp). Between the loop that marks who is in
# reach (0x15F878) and the one that draws, the runtime sorts the list (s3 = the HUD).
LOCAL_PICK_CAVE = 0x0606BC20
LOCAL_PICK_HOOK = {0x0015F960: (0x3C050001, 0x08000000 | (LOCAL_PICK_CAVE >> 2))}   # lui a1,1 -> j the cave (delay slot: lui at,1)
LOCAL_PICK_CODE = {
    LOCAL_PICK_CAVE: [0x0000000D,   # break: the runtime's cue
                      0x3C050001,   # lui a1,1
                      0x08000000 | (0x0015F968 >> 2),   # j 0x15F968
                      0x3C010001],  # lui at,1
}
# How ready somebody is to fight, soldier by soldier (settings.cpp apply_activity()): at the start of
# everybody's think routine (0x1824F0, a0 = him) the runtime puts the row of the behaviour table he is
# about to use to what suits him: lively among soldiers, the game's own against a player.
MOOD_CAVE = 0x0606BC50
MOOD_CODE = {MOOD_CAVE: [0x0000000D,   # break: the runtime's cue
                         0x08000000 | (0x06067240 >> 2),   # j the cave the hook went to before (BODY_ROOM)
                         0x00000000]}  # nop
# Whether a blow lands (dw3_target.cpp lands()): 0x1024E0 has the one who strikes (a0) and the one in the
# way of it (a1), and answers 0 when nothing comes of it. The runtime may say so at its start: soldiers
# who swing at somebody else in a dense crowd would hit a player standing there all the time.
LANDS_CAVE = 0x0606BC60
LANDS_HOOK = {0x001024E0: (0x27BDFF30, 0x08000000 | (LANDS_CAVE >> 2))}   # addiu sp,sp,-0xD0 -> j the cave (delay slot: addiu v0,zero,6)
LANDS_CODE = {
    LANDS_CAVE: [0x0000000D,   # break: the runtime makes v0 0 for no
                 0x10400004,   # beqz v0,+4 -> no
                 0x00000000,   # nop
                 0x27BDFF30,   # addiu sp,sp,-0xD0
                 0x08000000 | (0x001024E8 >> 2),   # j 0x1024E8
                 0x00000000,   # nop
                 0x03E00008,   # jr ra
                 0x00000000],  # nop
}
# Every sound with a place in the battle asks 0x16B190 how loud and from which side it is heard; the
# answer 0 is "not at all". At its end (s0 = the sound, s1 = its group, s2 = the place, s4 = where the
# volume is, s3 = the side) the runtime has a say (dw3_sound.cpp).
SOUND_CAVE = 0x0606BC40
SOUND_HOOK = {0x0016B5F8: (0x24020001, 0x08000000 | (SOUND_CAVE >> 2))}   # addiu v0,zero,1 -> j the cave (delay slot: ld ra,0x60(sp))
SOUND_CODE = {
    SOUND_CAVE: [0x24020001,   # addiu v0,zero,1
                 0x0000000D,   # break: the runtime may make it 0
                 0x08000000 | (0x0016B600 >> 2),   # j 0x16B600
                 0x00000000],  # nop
}

# The GRAPHICS page in the game's own Options menu (runtime/src/dw3_menu.cpp). The runtime puts this
# routine's address in the menu's table of input routines, for the ring of balls and for the new
# page. The break lets the runtime read the buttons: v0 = the answer (1 = leave this page), and
# v1 = 0, or the game's own routine for the runtime to have it run instead. DW3_NO_MENU=1 leaves it out.
MENU_CAVE = 0x06069CC0
MENU_CODE = {
    MENU_CAVE: [0x27BDFFF0,   # addiu sp,sp,-0x10
                0xFFBF0000,   # sd ra,(sp)
                0x00001821,   # move v1,zero
                0x0000000D,   # break: the runtime's cue
                0x10600003,   # beqz v1,done
                0x00000000,   # nop
                0x0060F809,   # jalr v1
                0x00000000,   # nop
                0xDFBF0000,   # done: ld ra,(sp)
                0x03E00008,   # jr ra
                0x27BD0010],  # addiu sp,sp,0x10
}

# The main menu's pictures are in memory: the runtime makes its words and balls cleaner (dw3_menu_art.cpp).
# The ring's last ball is LOAD ORIGINAL, there only while Dynasty Warriors 3 is not loaded (0x1D81D0). It always is before the menu
# here, so the ball is free: it is always put there, and is EXIT GAME.
MENU_ART_CODE = {0x1D7CE0: (0x0040902D, 0x0000000D),   # move s2,v0 -> break
                 0x1D81C8: (0x1440000B, 0x00000000),   # bnez v0,0x1D81F8 -> nop
                 0x1D869C: (0xDF8287C8, 0x0000000D)}   # ld v0,-0x7838(gp) (the menu looks at the buttons) -> break

# How far from his leader a man may fight. In 0x184210 one who is more than 1300 units away (the
# squared distance 0x49CE4C80 at 0x18430C) leaves his enemy and walks to him. Nine men stand within
# 225 of their leader, but 40 reach 1250 and 100 over 2000, so the outer men of a big squad never
# got to fight. The distance grows with the formation: 1300, 1668, 2131 and 3050 for 9, 20, 40 and
# 100. The runtime reads it from here for its own rules. DW3_NO_LEASH=1 leaves it out.
LEASH_CODE = {0x0018430C: 0x3C0249CE, 0x00184310: 0x34424C80}   # lui v0 / ori v0,v0
LEADER_PLACE = 0x001842BC   # lbu a0,N(s3): the place of the leader's number in a list row, N = 9 + 4 * members

def leash_words(members):
    units = 1300.0 + 250.0 * (members ** 0.5 - 3.0)
    bits = struct.unpack('<I', struct.pack('<f', units * units))[0]
    return {0x0018430C: 0x3C020000 | (bits >> 16), 0x00184310: 0x34420000 | (bits & 0xFFFF)}

# The player from close by only. In the same walk, an enemy that is a player character (kind 0)
# is passed over unless it stands within about 724 units of the soldier (the square of the
# distance under 2^19): a squad ordered onto the player's squad then goes for the bodyguards and
# whoever else is in reach, and for the player once the player has come to it. A soldier the
# player hits still turns on the player (0x18BC10 does that).
PLAYER_REACH_CODE = {
    0x00184694: [0x09819C70, 0x00000000],      # j 0x060671C0; nop     (was jal 0x1893B0; nop)
    0x060671C0: [0x90A30232,                   # lbu v1,0x232(a1)      the candidate's kind
                 0x14600012, 0x00000000,       # bnez v1 -> the reach test as before
                 0xC6A00150, 0xC4A10150, 0x46010001, 0x46000002,   # dx: lwc1 f0,0x150(s5); lwc1 f1,0x150(a1); sub.s; mul.s
                 0xC6A20158, 0xC4A30158, 0x46031081, 0x46021082,   # dz the same in f2
                 0x46020000,                   # add.s f0,f0,f2
                 0x3C034900, 0x44830800,       # lui v1,0x4900; mtc1 v1,f1   (2^19)
                 0x46010034, 0x00000000,       # c.olt.s f0,f1; nop
                 0x45010003, 0x00000000,       # bc1t -> close enough: the reach test
                 0x080611AD, 0x00000000,       # j 0x1846B4: too far, next in the list
                 0x0C0624EC, 0x00000000,       # jal 0x1893B0
                 0x080611A7, 0x00000000],      # j 0x18469C
}
# Room between bodies (the soldier_spacing setting, off by default). The game's own body push
# (0x14DC20, see BODY_PUSH_HOOK) only nudges overlapping bodies out of each other, so in a fight a
# whole squad that walks to the same enemy still ends up as one knot. The runtime (settings.cpp, body_room) looks at everyone
# once a frame and writes, for each soldier who is too close to somebody, a small step away from
# them into a table at 0x060A0000 (two floats per pool record: x and z). This cave runs at the top
# of the think routine (0x1824F0, once per character per frame): a soldier with a step waiting
# takes it, unless the game's own map test (0x109210, the one it uses before a step) finds a wall
# within sixteen such steps. Counts of steps taken and stopped go to 0x060A3F00 / 0x060A3F04 (past 1000 records).
BODY_ROOM_CODE = {
    0x001824F0: [0x09819C90, 0x00000000],      # j 0x06067240; nop     (was addiu sp,sp,-0x50; sd ra,0x30(sp))
    0x06067240: [0x90820232,   # lbu v0,0x232(a0)      kind
                 0x24030007,   # addiu v1,zero,7
                 0x14430042,   # bne v0,v1,out         soldiers only
                 0x3C03002D,   # lui v1,0x2D
                 0x8C630640,   # lw v1,0x640(v1)       the pool
                 0x00831023,   # subu v0,a0,v1
                 0x24030290,   # addiu v1,zero,0x290
                 0x0043001B,   # divu v0,v1
                 0x00001012,   # mflo v0               its number in the pool
                 0x000210C0,   # sll v0,v0,3
                 0x3C03060A,   # lui v1,0x060A
                 0x00621821,   # addu v1,v1,v0         its step in the table
                 0x8C680000,   # lw t0,0(v1)           x step
                 0x8C690004,   # lw t1,4(v1)           z step
                 0x01095025,   # or t2,t0,t1
                 0x11400035,   # beqz t2,out           no step asked for
                 0x00000000,   # nop
                 0xAC600000,   # sw zero,0(v1)         taken
                 0xAC600004,   # sw zero,4(v1)
                 0x27BDFFC0,   # addiu sp,sp,-0x40
                 0xFFBF0000,   # sd ra,0(sp)
                 0xFFA40008,   # sd a0,8(sp)
                 0xFFA50010,   # sd a1,0x10(sp)
                 0xFFA60018,   # sd a2,0x18(sp)
                 0x44880000,   # mtc1 t0,f0
                 0x44890800,   # mtc1 t1,f1
                 0xC4820150,   # lwc1 f2,0x150(a0)
                 0xC4830158,   # lwc1 f3,0x158(a0)
                 0x46001100,   # add.s f4,f2,f0        where the step lands
                 0x46011940,   # add.s f5,f3,f1
                 0xE7A40030,   # swc1 f4,0x30(sp)
                 0xE7A50034,   # swc1 f5,0x34(sp)
                 0x3C014180,   # lui at,0x4180         16.0
                 0x44813000,   # mtc1 at,f6
                 0x46060002,   # mul.s f0,f0,f6        look sixteen steps ahead for a wall
                 0x46060842,   # mul.s f1,f1,f6
                 0x46001080,   # add.s f2,f2,f0
                 0x460118C0,   # add.s f3,f3,f1
                 0xE7A20020,   # swc1 f2,0x20(sp)
                 0xE7A30028,   # swc1 f3,0x28(sp)
                 0x8C880154,   # lw t0,0x154(a0)
                 0xAFA80024,   # sw t0,0x24(sp)
                 0x8C88015C,   # lw t0,0x15C(a0)
                 0xAFA8002C,   # sw t0,0x2C(sp)
                 0x24840150,   # addiu a0,a0,0x150
                 0x27A50020,   # addiu a1,sp,0x20
                 0x0C042484,   # jal 0x109210          the map test the game uses before a step
                 0x00003021,   # move a2,zero
                 0xDFA40008,   # ld a0,8(sp)
                 0x3C0B060A,   # lui t3,0x060A
                 0x3042003E,   # andi v0,v0,0x3E
                 0x1440000A,   # bnez v0,blocked
                 0x8FA80030,   # lw t0,0x30(sp)
                 0x8FA90034,   # lw t1,0x34(sp)
                 0xAC880150,   # sw t0,0x150(a0)       take the step
                 0xAC890158,   # sw t1,0x158(a0)
                 0xAC880050,   # sw t0,0x50(a0)
                 0xAC890058,   # sw t1,0x58(a0)
                 0x8D6C3F00,   # lw t4,0x3F00(t3)      count: steps taken
                 0x258C0001,   # addiu t4,t4,1
                 0x10000004,   # b done
                 0xAD6C3F00,   # sw t4,0x3F00(t3)
                 0x8D6C3F04,   # lw t4,0x3F04(t3)      count: steps a wall stopped
                 0x258C0001,   # addiu t4,t4,1
                 0xAD6C3F04,   # sw t4,0x3F04(t3)
                 0xDFBF0000,   # ld ra,0(sp)
                 0xDFA50010,   # ld a1,0x10(sp)
                 0xDFA60018,   # ld a2,0x18(sp)
                 0x27BD0040,   # addiu sp,sp,0x40
                 0x27BDFFB0,   # addiu sp,sp,-0x50     the two instructions the jump replaced
                 0x0806093E,   # j 0x1824F8
                 0xFFBF0030],  # sd ra,0x30(sp)
}
# Minimap dots, enemy on top. The map draws one dot per unit, army 0's 255 units and then army 1's
# (0x1615A0; the list of units to show is at HUD +0x3660, 8 bytes a unit), each over the ones before.
# When the player is in army 1, the allies' blue dots are drawn last, and in a melee they cover the
# red dots of the very enemies the player is fighting (with twice the squads on the map there are
# twice the dots to cover them). The loop now takes the player's own army first and the other army
# after it, so the enemy's dots are always the ones on top. The player's unit is at HUD +0x14C60.
# NOT APPLIED by default: on the stages tried the player is in army 0, where this changes nothing
# (frames identical), so the army-1 path has never been seen working. Build with DW3_MINIMAP_ORDER=1 to try it.
MINIMAP_ORDER_CODE = {
    0x001615F0: [0x09819CE0],                              # j 0x06067380       (was addiu s5,s0,0x3660; the lw after it is its delay slot)
    0x001616A0: [0x09819CF0, 0x00000000],                  # j 0x060673C0; nop  (was addiu s1,s1,1; slti v0,s1,2)
    0x06067380: [0x3C080001,    # lui t0,1
                 0x02084021,    # addu t0,s0,t0
                 0x8D084C60,    # lw t0,0x4C60(t0)      the player's own unit
                 0x26153660,    # addiu s5,s0,0x3660    (the instruction the jump replaced)
                 0x11000006,    # beqz t0,+6 -> none: as before
                 0x00000000,    # nop
                 0x91080034,    # lbu t0,0x34(t0)       its army
                 0x31080001,    # andi t0,t0,1
                 0x11000002,    # beqz t0,+2 -> army 0: start at the top
                 0x00000000,    # nop
                 0x26B507F8,    # addiu s5,s5,0x7F8     army 1: start at its 255 entries
                 0x0805857E,    # j 0x1615F8
                 0x00000000],   # nop
    0x060673C0: [0x26310001,    # addiu s1,s1,1
                 0x2A220002,    # slti v0,s1,2
                 0x14400003,    # bnez v0,+3 -> the other army
                 0x00000000,    # nop
                 0x080585AC,    # j 0x1616B0: both done
                 0x00000000,    # nop
                 0x3C080001,    # lui t0,1
                 0x02084021,    # addu t0,s0,t0
                 0x8D084C60,    # lw t0,0x4C60(t0)
                 0x11000006,    # beqz t0,+6 -> carry on down the list
                 0x00000000,    # nop
                 0x91080034,    # lbu t0,0x34(t0)
                 0x31080001,    # andi t0,t0,1
                 0x11000002,    # beqz t0,+2 -> army 0 came first: army 1 follows it
                 0x00000000,    # nop
                 0x26153660,    # addiu s5,s0,0x3660    army 1 came first: back to the top for army 0
                 0x08058588,    # j 0x161620
                 0x00009021],   # move s2,zero
}
# A dot for every soldier on the local (zoomed) map. That map shows one dot per character near
# the player. Every frame the game lists the characters from the squads' member lists (0x1636E0)
# into 128 slots of 12 bytes in the HUD (+0x4710), the size of the original soldier pool; it stops
# at 128, so with 480 people on the field most soldiers had no dot, enemies in front of the player
# included. The list moves to expanded RAM (0x060E4000, player 2's at 0x060E8000: 0x4000 each, room
# for 1365 people; the block at 0x060E0000 is the pool flags' own) and holds the whole pool; the
# three loops over it run to the pool size. The dots themselves go into a buffer
# of 510 a frame that the unit dots and officer marks share, so the soldiers' share stops at 340.
LOCAL_MAP_CODE = {
    0x001636E4: [0x09819D00],                              # j 0x06067400       (was addiu a2,a0,0x4710)
    0x0015F878: [0x09819D10],                              # j 0x06067440       (was addiu s0,s3,0x4710)
    0x00160068: [0x09819D20],                              # j 0x06067480       (was addiu s2,s5,0x4710)
    0x00160074: [0x09819D30, 0x00000000],                  # j 0x060674C0; nop  (was lbu v0,9(s2); beqz v0,0x1600DC)
    0x06067400: [0x3C030033,    # lui v1,0x33
                 0x34634B40,    # ori v1,v1,0x4B40      player 1 HUD (0x334B40)
                 0x00831826,    # xor v1,a0,v1
                 0x0003182B,    # sltu v1,zero,v1       1 for player 2
                 0x00031B80,    # sll v1,v1,14          its list is 0x4000 further on
                 0x3C06060E,    # lui a2,0x060E
                 0x34C64000,    # ori a2,a2,0x4000
                 0x08058DBB,    # j 0x1636EC
                 0x00C33021],   # addu a2,a2,v1
    0x06067440: [0x3C030033,    # lui v1,0x33
                 0x34634B40,    # ori v1,v1,0x4B40      player 1 HUD (0x334B40)
                 0x02631826,    # xor v1,s3,v1
                 0x0003182B,    # sltu v1,zero,v1       1 for player 2
                 0x00031B80,    # sll v1,v1,14          its list is 0x4000 further on
                 0x3C10060E,    # lui s0,0x060E
                 0x36104000,    # ori s0,s0,0x4000
                 0x08057E20,    # j 0x15F880
                 0x02038021],   # addu s0,s0,v1
    0x06067480: [0x3C030033,    # lui v1,0x33
                 0x34634B40,    # ori v1,v1,0x4B40      player 1 HUD (0x334B40)
                 0x02A31826,    # xor v1,s5,v1
                 0x0003182B,    # sltu v1,zero,v1       1 for player 2
                 0x00031B80,    # sll v1,v1,14          its list is 0x4000 further on
                 0x3C12060E,    # lui s2,0x060E
                 0x36524000,    # ori s2,s2,0x4000
                 0x0805801C,    # j 0x160070
                 0x02439021],   # addu s2,s2,v1
    0x060674C0: [0x92420009,    # lbu v0,9(s2)          shown?
                 0x10400007,    # beqz v0,+7 -> next
                 0x00000000,    # nop
                 0x8EA24D10,    # lw v0,0x4D10(s5)      dots so far
                 0x28420154,    # slti v0,v0,340
                 0x10400003,    # beqz v0,+3 -> full: next
                 0x00000000,    # nop
                 0x0805801F,    # j 0x16007C: draw it
                 0x00000000,    # nop
                 0x08058037,    # j 0x1600DC: next
                 0x00000000],   # nop
}
# slti ...,0x80 -> the pool size: address: original word
LOCAL_MAP_COUNTS = {0x00163734: 0x29210080, 0x00163784: 0x29210080, 0x001637A4: 0x29230080, 0x0015F954: 0x2A230080, 0x001600E4: 0x2A220080}
# Far soldiers are posed every other frame. Posing everyone on screen (the bone matrices, routine
# 0x14C940) is about a third of the game's own work per frame. Its last loop (0x14D6F0, one pass
# per draw slot) builds the world matrices of the skeleton (0x14E1E0). The game keeps two copies
# of every matrix, one per frame buffer (number at 0x70003FFC, pointers at node +0x80 / +0x84), so
# a skipped frame cannot just be left alone: it would show the pose of two frames ago. For a slot
# the runtime marks as far (a byte per slot at 0x060AA000, settings.cpp pose_lod), on every other
# frame the cave copies last frame's matrices into this frame's buffers instead of computing
# them. Animation time, the AI and movement are untouched; only the drawn pose of far soldiers
# updates 30 times a second instead of 60.
POSE_LOD_CODE = {
    0x0014D6FC: [0x09819D40],                              # j 0x06067500       (was lw v0,0x20(s0); the addiu after it is its delay slot)
    0x06067500: [0x3C08060A,    # lui t0,0x060A
                 0x3508A000,    # ori t0,t0,0xA000        the "far" table, a byte a slot
                 0x01134021,    # addu t0,t0,s3           s3 = the slot number
                 0x91080000,    # lbu t0,0(t0)
                 0x1100002E,    # beqz t0,normal          near: pose it every frame
                 0x3C017000,    # lui at,0x7000
                 0x8C293FFC,    # lw t1,0x3FFC(at)        this frame's buffer number (0 or 1)
                 0x01335026,    # xor t2,t1,s3
                 0x314A0001,    # andi t2,t2,1
                 0x11400029,    # beqz t2,normal          this slot's turn: pose it
                 0x00000000,    # nop
                 0x8E0B0014,    # lw t3,0x14(s0)          the model instance
                 0x11600024,    # beqz t3,next
                 0x00000000,    # nop
                 0x8D6B0008,    # lw t3,8(t3)             its skeleton: nodes of 0x90 bytes
                 0x11600021,    # beqz t3,next
                 0x00094880,    # sll t1,t1,2
                 0x8E0C0024,    # lw t4,0x24(s0)          the model entry of the slot
                 0x8D8C0008,    # lw t4,8(t4)             the model file
                 0x8D8C0004,    # lw t4,4(t4)             its skeleton section
                 0x958C0000,    # lhu t4,0(t4)            how many nodes (57, 76 or 78; was a fixed 34, which left the rest two frames old)
                 0x01696821,    # addu t5,t3,t1
                 0x8DAE0080,    # lw t6,0x80(t5)          this frame's matrix of the node
                 0x392F0004,    # xori t7,t1,4
                 0x016F6821,    # addu t5,t3,t7
                 0x8DAF0080,    # lw t7,0x80(t5)          the other frame's: the pose made last frame
                 0x11C00013,    # beqz t6,skip
                 0x00000000,    # nop
                 0x11E00011,    # beqz t7,skip
                 0x00000000,    # nop
                 0xDDF80000,    # ld t8,0x0(t7)
                 0xFDD80000,    # sd t8,0x0(t6)          copy the 64-byte matrix
                 0xDDF80008,    # ld t8,0x8(t7)
                 0xFDD80008,    # sd t8,0x8(t6)
                 0xDDF80010,    # ld t8,0x10(t7)
                 0xFDD80010,    # sd t8,0x10(t6)
                 0xDDF80018,    # ld t8,0x18(t7)
                 0xFDD80018,    # sd t8,0x18(t6)
                 0xDDF80020,    # ld t8,0x20(t7)
                 0xFDD80020,    # sd t8,0x20(t6)
                 0xDDF80028,    # ld t8,0x28(t7)
                 0xFDD80028,    # sd t8,0x28(t6)
                 0xDDF80030,    # ld t8,0x30(t7)
                 0xFDD80030,    # sd t8,0x30(t6)
                 0xDDF80038,    # ld t8,0x38(t7)
                 0xFDD80038,    # sd t8,0x38(t6)
                 0x258CFFFF,    # addiu t4,t4,-1
                 0x1580FFE5,    # bnez t4,loop
                 0x256B0090,    # addiu t3,t3,0x90
                 0x08053627,    # j 0x14D89C: next slot
                 0x00000000,    # nop
                 0x080535C1,    # j 0x14D704
                 0x8E020020],   # lw v0,0x20(s0)          (the instruction the jump replaced)
}
# Near soldiers keep the full models, far ones get the game's lighter (2-player) models. Both
# files of a soldier type are loaded when MODEL_WORD has 0x800 (settings.cpp, soldier_models=2):
#  - the two load routines queue the light file (type table +0xF6) into a shadow of the game's
#    model entry table (0x303C00, 0xC8 an entry; shadow at 0x060AB000, same layout);
#  - once the files are in, the entry's set-up loop copies the entry to its shadow, puts the light
#    model in (+8) and runs the game's own model set-up (0x113B60: relocates the file, builds the
#    parts table at +0xC0) on the shadow;
#  - freeing an entry frees the shadow's model and parts table first;
#  - a draw slot reaches its model only through its entry pointer (slot +0x24), so drawing the
#    other model is a matter of pointing the slot at the entry or at its shadow. That is done at
#    one fixed point of the frame, in the pose loop (0x14D6FC, per slot in use), from a byte per
#    slot the runtime fills in (0x060AA400: 1 = wants the light model). The skeleton instance
#    (slot +0x14) is built from the normal model and kept; the runtime only asks for the light
#    model where both files have the same skeleton.
# DW3_NO_MODEL_LOD=1 leaves all of it out.
MODEL_LOD_CODE = {
    0x001135A4: [0x09819DA0],                              # j: after the model file is queued (was nop)
    0x0011382C: [0x09819DC0],                              # j: the same in the second load routine (was nop)
    0x0011311C: [0x09819DE0],                              # j: end of an entry's set-up after loading (was nop)
    0x0011287C: [0x0D819E00],                              # jal: freeing an entry (was jal 0x1129B0)
    0x06067680: [0x8C087F28,    # lw t0,MODEL_WORD(zero)
                 0x3C0905DA,    # lui t1,0x05DA
                 0x35297400,    # ori t1,t1,0x7400
                 0x01304821,    # addu t1,t1,s0           the entry's shadow
                 0xAD2000C0,    # sw zero,0xC0(t1)
                 0x31080800,    # andi t0,t0,0x800        both models wanted?
                 0x1100000D,    # beqz t0,out
                 0xAD200008,    # sw zero,8(t1)           no light model yet
                 0x00131900,    # sll v1,s3,4
                 0x00731821,    # addu v1,v1,s3
                 0x00031900,    # sll v1,v1,4             type * 0x110
                 0x3C020025,    # lui v0,0x25
                 0x2442B170,    # addiu v0,v0,-0x4E90     the type table
                 0x00431021,    # addu v0,v0,v1
                 0x844400F6,    # lh a0,0xF6(v0)          the light model's file
                 0x844300F4,    # lh v1,0xF4(v0)          the normal one
                 0x10830003,    # beq a0,v1,out           the same file: this type has one model
                 0x00000000,    # nop
                 0x0C0415A4,    # jal 0x105690            queue the file
                 0x25250008,    # addiu a1,t1,8
                 0x08044D6B,    # j 0x001135AC
                 0x00131100],   # sll v0,s3,4             (the instruction after the hook)
    0x06067700: [0x8C087F28,    # lw t0,MODEL_WORD(zero)
                 0x3C0905DA,    # lui t1,0x05DA
                 0x35297400,    # ori t1,t1,0x7400
                 0x01304821,    # addu t1,t1,s0           the entry's shadow
                 0xAD2000C0,    # sw zero,0xC0(t1)
                 0x31080800,    # andi t0,t0,0x800        both models wanted?
                 0x1100000D,    # beqz t0,out
                 0xAD200008,    # sw zero,8(t1)           no light model yet
                 0x00131900,    # sll v1,s3,4
                 0x00731821,    # addu v1,v1,s3
                 0x00031900,    # sll v1,v1,4             type * 0x110
                 0x3C020025,    # lui v0,0x25
                 0x2442B170,    # addiu v0,v0,-0x4E90     the type table
                 0x00431021,    # addu v0,v0,v1
                 0x844400F6,    # lh a0,0xF6(v0)          the light model's file
                 0x844300F4,    # lh v1,0xF4(v0)          the normal one
                 0x10830003,    # beq a0,v1,out           the same file: this type has one model
                 0x00000000,    # nop
                 0x0C0415A4,    # jal 0x105690            queue the file
                 0x25250008,    # addiu a1,t1,8
                 0x08044E0D,    # j 0x00113834
                 0x00121100],   # sll v0,s2,4             (the instruction after the hook)
    0x06067780: [0x3C0805DA,    # lui t0,0x05DA
                 0x35087400,    # ori t0,t0,0x7400
                 0x01104021,    # addu t0,t0,s0           the entry's shadow
                 0x8D090008,    # lw t1,8(t0)             the light model
                 0x1120000F,    # beqz t1,out
                 0x8E0A0008,    # lw t2,8(s0)
                 0x1140000D,    # beqz t2,out
                 0x240B0019,    # addiu t3,zero,25        copy the entry (0xC8 bytes)
                 0x02006021,    # addu t4,s0,zero
                 0x01006821,    # addu t5,t0,zero
                 0xDD8E0000,    # ld t6,0(t4)
                 0x258C0008,    # addiu t4,t4,8
                 0xFDAE0000,    # sd t6,0(t5)
                 0x256BFFFF,    # addiu t3,t3,-1
                 0x1560FFFB,    # bnez t3,loop
                 0x25AD0008,    # addiu t5,t5,8
                 0xAD090008,    # sw t1,8(t0)             its own model
                 0xAD0000C0,    # sw zero,0xC0(t0)
                 0x0C044ED8,    # jal 0x113B60            the game's own set-up of a model entry
                 0x01002021,    # addu a0,t0,zero
                 0x08044C49,    # j 0x00113124
                 0x00000000],   # nop
    0x06067800: [0x27BDFFF0,    # addiu sp,sp,-16
                 0xFFBF0000,    # sd ra,0(sp)
                 0x3C0805DA,    # lui t0,0x05DA
                 0x35087400,    # ori t0,t0,0x7400
                 0x01104021,    # addu t0,t0,s0           the entry's shadow
                 0x8D040008,    # lw a0,8(t0)             a light model here?
                 0x1080000D,    # beqz a0,done
                 0x00000000,    # nop
                 0x0C070038,    # jal 0x1C00E0            free it
                 0x00000000,    # nop
                 0x3C0805DA,    # lui t0,0x05DA
                 0x35087400,    # ori t0,t0,0x7400
                 0x01104021,    # addu t0,t0,s0           the entry's shadow
                 0x0C070038,    # jal 0x1C00E0            and its parts table (takes 0)
                 0x8D0400C0,    # lw a0,0xC0(t0)
                 0x3C0805DA,    # lui t0,0x05DA
                 0x35087400,    # ori t0,t0,0x7400
                 0x01104021,    # addu t0,t0,s0           the entry's shadow
                 0xAD000008,    # sw zero,8(t0)
                 0xAD0000C0,    # sw zero,0xC0(t0)
                 0xDFBF0000,    # ld ra,0(sp)
                 0x27BD0010,    # addiu sp,sp,16
                 0x08044A6C,    # j 0x001129B0            the game's own free of the entry
                 0x02002021],   # addu a0,s0,zero
}
MODEL_LOD_SWAP = {
    0x06067600: [0x3C08060A,    # lui t0,0x060A
                 0x3508A400,    # ori t0,t0,0xA400        "wants the light model", a byte a slot
                 0x01134021,    # addu t0,t0,s3
                 0x91080000,    # lbu t0,0(t0)
                 0x8E090024,    # lw t1,0x24(s0)          the slot's model entry
                 0x3C0A0030,    # lui t2,0x0030
                 0x354A3C00,    # ori t2,t2,0x3C00
                 0x012A5823,    # subu t3,t1,t2
                 0x2D6C1450,    # sltiu t4,t3,0x1450       one of the game's entries?
                 0x3C0D05DA,    # lui t5,0x05DA
                 0x1180000A,    # beqz t4,notreal
                 0x35AD7400,    # ori t5,t5,0x7400
                 0x1100000F,    # beqz t0,done            normal model wanted and in place
                 0x012D7021,    # addu t6,t1,t5           its shadow
                 0x8DCF0008,    # lw t7,8(t6)
                 0x11E0000C,    # beqz t7,done            no light model for this type
                 0x8DCF00C0,    # lw t7,0xC0(t6)
                 0x11E0000A,    # beqz t7,done            not set up
                 0x00000000,    # nop
                 0x10000008,    # b done
                 0xAE0E0024,    # sw t6,0x24(s0)          draw the light model
                 0x016D5823,    # subu t3,t3,t5
                 0x2D6C1450,    # sltiu t4,t3,0x1450       a shadow entry?
                 0x11800004,    # beqz t4,done
                 0x00000000,    # nop
                 0x15000002,    # bnez t0,done            light model wanted and in place
                 0x012D7023,    # subu t6,t1,t5
                 0xAE0E0024,    # sw t6,0x24(s0)          back to the normal model
                 0x09819D40,    # j 0x06067500            on to the half-rate posing cave
                 0x00000000],   # nop
}
MODEL_LOD_SWAP_ALONE = {
    0x06067600: [0x3C08060A,    # lui t0,0x060A
                 0x3508A400,    # ori t0,t0,0xA400        "wants the light model", a byte a slot
                 0x01134021,    # addu t0,t0,s3
                 0x91080000,    # lbu t0,0(t0)
                 0x8E090024,    # lw t1,0x24(s0)          the slot's model entry
                 0x3C0A0030,    # lui t2,0x0030
                 0x354A3C00,    # ori t2,t2,0x3C00
                 0x012A5823,    # subu t3,t1,t2
                 0x2D6C1450,    # sltiu t4,t3,0x1450       one of the game's entries?
                 0x3C0D05DA,    # lui t5,0x05DA
                 0x1180000A,    # beqz t4,notreal
                 0x35AD7400,    # ori t5,t5,0x7400
                 0x1100000F,    # beqz t0,done            normal model wanted and in place
                 0x012D7021,    # addu t6,t1,t5           its shadow
                 0x8DCF0008,    # lw t7,8(t6)
                 0x11E0000C,    # beqz t7,done            no light model for this type
                 0x8DCF00C0,    # lw t7,0xC0(t6)
                 0x11E0000A,    # beqz t7,done            not set up
                 0x00000000,    # nop
                 0x10000008,    # b done
                 0xAE0E0024,    # sw t6,0x24(s0)          draw the light model
                 0x016D5823,    # subu t3,t3,t5
                 0x2D6C1450,    # sltiu t4,t3,0x1450       a shadow entry?
                 0x11800004,    # beqz t4,done
                 0x00000000,    # nop
                 0x15000002,    # bnez t0,done            light model wanted and in place
                 0x012D7023,    # subu t6,t1,t5
                 0xAE0E0024,    # sw t6,0x24(s0)          back to the normal model
                 0x080535C1,    # j 0x14D704
                 0x8E020020],   # lw v0,0x20(s0)          (the instruction the jump replaced)
}
# Posing on several cores. The pose routine (0x14C940) walks the draw slots four times; its first
# loop (0x14C980, local bone transforms) and its last (0x14D6EC, world matrices) do nothing but
# maths on one soldier's own skeleton, and together they are about a third of the game's work per
# frame in a big battle. Each loop gets a hook with a BREAK the runtime answers (dw3_parallel.cpp):
# it runs the loop's body for every slot on several host threads, each with its own registers and
# stack, and sets s3 so the loop here is over; when it declines (s3 untouched) the game's own loop
# runs as before. The bodies are copied word for word into functions the threads can call for one
# slot (s0 = slot, s3 = slot number): every branch in them stays inside the copy. In the copy of
# the last loop the instruction the far-soldier caves replaced is the game's own again; the
# runtime does what those caves do before it hands the slots out.
# DW3_NO_PARALLEL_POSE=1 leaves all of it out.
PARALLEL_POSE_BREAK1, PARALLEL_POSE_BREAK4 = 0x06069000, 0x06069040
PARALLEL_POSE_BODY1, PARALLEL_POSE_BODY4 = 0x06069100, 0x06069400
PARALLEL_POSE_HOOKS = {0x0014C978: (0x10000081, 0x08000000 | (PARALLEL_POSE_BREAK1 >> 2)),   # b 0x14CB80 (into the first loop's test) -> j
                       0x0014D6E4: (0x10000070, 0x08000000 | (PARALLEL_POSE_BREAK4 >> 2))}   # b 0x14D8A8 (into the last loop's test) -> j
PARALLEL_POSE_CODE = {
    PARALLEL_POSE_BREAK1: [0x0000000D,                                   # break: the runtime's cue (s0 = top slot, s3 = its number)
                           0x06610009, 0x00000000,                       # bgez s3,serial: not taken over
                           0x16730003, 0x00000000,                       # bne s3,s3,calls: never; only so the two functions count as called
                           0x08000000 | (0x0014CB84 >> 2), 0x00000000,   # j 0x14CB84: after the loop
                           0x0C000000 | (PARALLEL_POSE_BODY1 >> 2), 0x00000000,   # calls: jal body 1
                           0x0C000000 | (PARALLEL_POSE_BODY4 >> 2), 0x00000000,   # jal body 4
                           0x08000000 | (0x0014CB80 >> 2), 0x00000000],  # serial: j 0x14CB80: the game's own loop
    PARALLEL_POSE_BREAK4: [0x0000000D,                                   # break (s0 = first slot, s3 = 0)
                           0x12600003, 0x00000000,                       # beqz s3,serial: not taken over
                           0x08000000 | (0x0014D8B4 >> 2), 0x00000000,   # j 0x14D8B4: after the loop
                           0x08000000 | (0x0014D8A8 >> 2), 0x00000000],  # serial: j 0x14D8A8
}


# Room between bodies, done by the runtime. Between its first and second loops the pose routine
# calls 0x14DC20 (from 0x14CBA0), which moves every character with a draw slot out of the other
# bodies it stands in: for each slot, the first overlapping body in slot order, straight out of it
# by up to 49 units, only the one character moving. That is a pass over every pair of the 619 draw
# slots, and in a crowd it throws people about by up to five running steps a frame, out of one
# neighbour and into the next and back again (dw3_crowd.cpp). The call goes through the cave below:
# a BREAK the runtime answers, doing the pass itself and setting v0 to 1; when it declines (v0
# still 0) the game's own pass runs as before. DW3_NO_BODY_PUSH=1 leaves it out.
BODY_PUSH_CAVE = 0x06069A00
BODY_PUSH_HOOK = {0x0014CBA0: (0x0C053708, 0x0C000000 | (BODY_PUSH_CAVE >> 2))}   # jal 0x14DC20 -> jal the cave (a0 = the draw slots, set in the delay slot)
BODY_PUSH_CODE = {
    BODY_PUSH_CAVE: [0x27BDFFF0,    # addiu sp,sp,-0x10
                     0xFFBF0000,    # sd ra,0(sp)
                     0x0000102D,    # daddu v0,zero,zero
                     0x0000000D,    # break: the runtime's cue (a0 = the draw slots); v0 = 1 when it did the pass
                     0x14400003,    # bnez v0,done
                     0x00000000,    # nop
                     0x0C053708,    # jal 0x14DC20: the game's own pass
                     0x00000000,    # nop
                     0xDFBF0000,    # done: ld ra,0(sp)
                     0x03E00008,    # jr ra
                     0x27BD0010],   # addiu sp,sp,0x10
}


# Soldiers who hold back. A soldier within reach of its enemy (fight behaviour 0x186920, state
# +0x23C = 0) first asks 0x18A140 whether a squadmate is in its way; if so it puts its guard up and
# walks round the enemy (0x18A520) instead of going in. The test counts every squadmate within 20
# degrees of where the soldier faces (10 for some types) at any distance, so one standing on the far
# side of the enemy holds it back too. With 9 to a squad that is now and then; with 20 or 40 to a
# squad nearly always, and most of a squad circles and waits. With ENGAGE_WORD set (the runtime sets
# it from soldier_activity: 0 = the game's rule) only a squadmate nearer than the enemy holds a
# soldier back, unless that enemy is a player: soldiers going for a player keep the game's rule (with
# the new one for everybody the AI-played player was hit three times as often at original squads).
# The cave takes over the test's "in the way" exit (0x18A28C: b 0x18A3C4 with s1 = 1);
# s5 = the soldier, s2 = the squadmate, f21 = the enemy's squared distance. DW3_NO_ENGAGE=1 leaves it out.
#
# And how many may go for one man. Every frame the AI loop zeroes each character's +0x22F
# (0x181ED4) and each one that has an enemy adds one to the enemy's (0x182DA4, after its own move).
# In the fight behaviour, a soldier facing its enemy whose count is already 5 or more (0x186BC0; not
# for a player) puts its guard up and circles or waits for 80 frames instead: so about five men per
# enemy fight and the rest of a big squad walks round them. The cap is read from ATTACKERS_WORD
# instead (the runtime writes it; 0 there = the game's 5).
ENGAGE_WORD = 0x7F30
ATTACKERS_WORD = 0x7F34
ENGAGE_CAVE = 0x06069A40
ENGAGE_POOL_BYTES = 1360 * 0x290   # POOL_RECORDS records (checked where POOL_RECORDS is set)
ATTACKERS_CAVE = 0x06069B00
ENGAGE_HOOK = {0x0018A28C: (0x1000004D, 0x08000000 | (ENGAGE_CAVE >> 2)),   # b 0x18A3C4 -> j the cave
               0x0018A290: (0x24110001, 0x00000000),                         # addiu s1,zero,1 -> nop
               0x00186BC4: (0x28630005, 0x08000000 | (ATTACKERS_CAVE >> 2)), # slti v1,v1,5 -> j the cave (v1 = the enemy's count)
               0x00186BC8: (0x1460005F, 0x00000000)}                         # bnez v1,0x186D48 -> nop
ENGAGE_CODE = {
    ENGAGE_CAVE: [0x8C010000 | ENGAGE_WORD,   # lw at,ENGAGE_WORD(zero)
                  0x1020002B,    # beqz at,in_the_way: the game's rule
                  0x00000000,    # nop
                  # A soldier going for a player keeps the game's rule (the player's fights stay as they
                  # were): its enemy, as the think routine finds it (0x182D58), is the list entry at
                  # (gp-0x7B20) + squad (+0x236) * row + place (+0x235) * 4. The member limit and the row
                  # (written here for 40 members, 0xC0) are set per build from 0x182D6C/0x182D8C in main().
                  0x92A20236,    # lbu v0,0x236(s5)    the enemy's squad
                  0x2C43004A,    # sltiu v1,v0,0x4A
                  0x10600018,    # beqz v1,check
                  0x00000000,    # nop
                  0x92A30235,    # lbu v1,0x235(s5)    its place in the squad
                  0x2C640028,    # sltiu a0,v1,0x28
                  0x10800014,    # beqz a0,check
                  0x00000000,    # nop
                  0x00022040,    # sll a0,v0,1
                  0x00822021,    # addu a0,a0,v0
                  0x00042180,    # sll a0,a0,6         squad * 0xC0
                  0x8F8284E0,    # lw v0,-0x7B20(gp)   the squads' member lists
                  0x00822021,    # addu a0,a0,v0
                  0x00031880,    # sll v1,v1,2
                  0x00832021,    # addu a0,a0,v1
                  0x8C840000,    # lw a0,0(a0)         the enemy
                  # Only a record of the soldier pool counts: the enemy fields can be stale where this
                  # test is called, and past a squad's members the list holds leftovers (unmapped reads).
                  0x3C01002D,    # lui at,0x2D
                  0x8C210640,    # lw at,0x640(at)     the pool
                  0x00811023,    # subu v0,a0,at
                  0x3C030000 | (ENGAGE_POOL_BYTES >> 16),     # lui v1,hi(pool bytes)
                  0x34630000 | (ENGAGE_POOL_BYTES & 0xFFFF),  # ori v1,v1,lo
                  0x0043102B,    # sltu v0,v0,v1
                  0x10400004,    # beqz v0,check       not a pool record (null included): not a player
                  0x00000000,    # nop
                  0x90820232,    # lbu v0,0x232(a0)    its kind: 0 = a player
                  0x10400010,    # beqz v0,in_the_way
                  0x00000000,    # nop
                  0xC6A00150,    # check: lwc1 f0,0x150(s5)   the soldier's x
                  0xC6410150,    # lwc1 f1,0x150(s2)   the squadmate's
                  0x46010001,    # sub.s f0,f0,f1
                  0x46000002,    # mul.s f0,f0,f0
                  0xC6A10158,    # lwc1 f1,0x158(s5)   z
                  0xC6420158,    # lwc1 f2,0x158(s2)
                  0x46020841,    # sub.s f1,f1,f2
                  0x46010842,    # mul.s f1,f1,f1
                  0x46010000,    # add.s f0,f0,f1      the squadmate's squared distance
                  0x46150034,    # c.olt.s f0,f21      nearer than the enemy?
                  0x00000000,    # nop
                  0x45010003,    # bc1t in_the_way
                  0x00000000,    # nop
                  0x080628ED,    # j 0x18A3B4: not in the way, the next squadmate
                  0x00000000,    # nop
                  0x080628F1,    # in_the_way: j 0x18A3C4 (the test's end)
                  0x24110001],   # addiu s1,zero,1
    ATTACKERS_CAVE: [0x8C010000 | ATTACKERS_WORD,   # lw at,ATTACKERS_WORD(zero)
                     0x14200002,    # bnez at,compare
                     0x00000000,    # nop
                     0x24010005,    # addiu at,zero,5: the game's cap
                     0x0061182A,    # compare: slt v1,v1,at
                     0x14600003,    # bnez v1,go_in
                     0x00000000,    # nop
                     0x08061AF4,    # j 0x186BD0: enough men on that enemy already
                     0x00000000,    # nop
                     0x08061B52,    # go_in: j 0x186D48
                     0x00000000],   # nop
}


# ORIGINAL at start-up. The main menu's ORIGINAL (main loop state 21, 0x23F5D0) asks for the
# Dynasty Warriors 3 disc and waits for it (0x23F770, a0 = 0: tray, then \SLUS_202.77), sets the
# disc word gp-0x7CF8 to 0 and finds DW3's \LINKDATA.BNS (0x105E40), reads what it needs from it
# (0x110D60: one entry of LINKDATA.BNS at a time, 1 KB of each into the tables at 0x2D6470 and
# 0x2E4470; it sets the word gp-0x7B44, "ORIGINAL loaded"), opens the music and films of DW3 for listening and watching (0x212E60: not its officers, as was written here), then
# asks for the Xtreme Legends disc back, sets the disc word to 1 and finds XL's own files again
# (0x23F770 with a0 = 1, which ends in 0x105E40). The runtime shows the game both discs as one
# (disc.cpp), so the asking can go: the main loop's call of the main menu (0x15759C, jal 0x1D7260)
# goes through the cave below, which does that loading itself, once, before the first main menu,
# when the runtime says the DW3 files are on the disc (AUTO_ORIGINAL_WORD = 1) and ORIGINAL is not
# loaded yet. DW3_NO_AUTO_ORIGINAL=1 leaves it out.
AUTO_ORIGINAL_WORD = 0x7F2C
AUTO_ORIGINAL_CAVE = 0x06069800
AUTO_ORIGINAL_HOOK = {0x0015759C: (0x0C075C98, 0x0C000000 | (AUTO_ORIGINAL_CAVE >> 2))}   # jal 0x1D7260 (the main menu) -> jal the cave


def auto_original_code():
    def jal(target):
        return 0x0C000000 | (target >> 2)
    words, fixups = [], []

    def branch(op_rs_rt, label):
        fixups.append((len(words), label))
        words.append(op_rs_rt)
    labels = {}
    words += [0x27BDFFD0,            # addiu sp,sp,-0x30
              0xFFBF0020,            # sd ra,0x20(sp)
              0xFFA40000,            # sd a0,0(sp)        the main menu's arguments
              0xFFA50008,            # sd a1,8(sp)
              0x8C080000 | AUTO_ORIGINAL_WORD]   # lw t0,AUTO_ORIGINAL_WORD(zero)
    branch(0x11000000, 'menu')       # beqz t0,menu       not wanted, or no DW3 files on the disc
    words += [0,
              0x8F8884BC]            # lw t0,-0x7B44(gp)  ORIGINAL loaded already
    branch(0x15000000, 'menu')       # bnez t0,menu
    words += [0,
              0xAF808308,            # sw zero,-0x7CF8(gp)   the DW3 disc is in
              jal(0x00105E40), 0,    #   its \LINKDATA.BNS
              jal(0x00110D60), 0,    #   what ORIGINAL reads from it
              jal(0x00212E60), 0,    #   its music and films
              0x24080001,            # li t0,1
              0xAF888308,            # sw t0,-0x7CF8(gp)     the XL disc is back
              jal(0x00105E40), 0]    #   its own files
    labels['menu'] = len(words)
    words += [0xDFA40000,            # menu: ld a0,0(sp)
              0xDFA50008,            # ld a1,8(sp)
              jal(0x001D7260), 0,    # the main menu
              0xDFBF0020,            # ld ra,0x20(sp)
              0x03E00008,            # jr ra
              0x27BD0030]            # addiu sp,sp,0x30
    for at, label in fixups:
        words[at] |= (labels[label] - (at + 1)) & 0xFFFF
    return {AUTO_ORIGINAL_CAVE: words}


def parallel_pose_body(first, last, original_word, restore):
    """The game's words from first to last (the nop the body's "next slot" branches land on) as a
    function: its own frame of the routine's size, the body, return."""
    words = [0x27BDFEE0, 0xFFBF0070]                    # addiu sp,sp,-0x120 / sd ra,0x70(sp)
    for a in range(first, last + 4, 4):
        w = restore.get(a, original_word(a))
        op, rs, rt = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        branch = op in (1, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or (op in (0x11, 0x12) and rs == 8)
        if branch:
            to = a + 4 + 4 * ((w & 0xFFFF) - (0x10000 if w & 0x8000 else 0))
            assert first <= to <= last, 'a branch at %08X leaves the pose loop body (to %08X)' % (a, to)
        assert op != 2 and not (op == 0 and (w & 0x3F) in (8, 9)), 'a jump at %08X in the pose loop body' % a
        words.append(w)
    assert words[-1] == 0, 'the pose loop body should end on its nop'
    return words + [0xDFBF0070, 0x03E00008, 0x27BD0120]  # ld ra,0x70(sp) / jr ra / addiu sp,sp,0x120


MEMBER_SPREAD_WAS = {0x0018466C: 0x0000982D, 0x00184678: 0x0000A02D, 0x001846B4: 0x26730001, 0x001846BC: 0x1460FFF0, 0x001846C0: 0x26940004}
# Soldier pool. The Soldier Pool sections make room for 240 people (native 128) and hard-code the
# budgets. Here the pool grows to POOL_RECORDS records and the 1-player budgets come from settings
# words, so the runtime's settings page decides how many people are on the field, up to the pool.
#  - The game counts the people in the pool in a byte (gp-0x7B39); the nine instructions that use it
#    now use a 16-bit word instead. Army counts follow it at 0x7F1A and 0x7F1C.
#  - The per-frame recount's flag array (one byte per record) moves to its own 64 KB.
# 1,000 of them for battle_size, the others for squads far away (dw3_squads.cpp).
POOL_RECORDS = 1360
assert POOL_RECORDS * 12 <= 0x4000  # local map list per player (LOCAL_MAP_CODE)
assert POOL_RECORDS * 8 <= 0x3F00   # body room steps, below its counters (BODY_ROOM_CODE)
assert POOL_RECORDS <= 0x4000       # pool flags, below the local map lists
assert ENGAGE_POOL_BYTES == POOL_RECORDS * 0x290
assert ENGAGE_CAVE + 4 * len(ENGAGE_CODE[ENGAGE_CAVE]) <= ATTACKERS_CAVE
ARMY_COUNTS = {
    # Reset at battle start and recount. The two army IDs index halfwords now.
    0x10DDE0: (0xA38084C5, 0xA4007F1C), 0x10DDE8: (0xA38084C4, 0xA4007F1A),
    0x10F5F4: (0xA38084C5, 0xA4007F1C), 0x10F5F8: (0xA38084C4, 0xA4007F1A),
    0x10E0FC: (0x00642021, 0x00042040), 0x10E100: (0x90830004, 0x94837F1A),
    0x10E108: (0xA0830004, 0xA4837F1A), 0x10F67C: (0x00652821, 0x00052840),
    0x10F680: (0x90A30004, 0x94A37F1A), 0x10F688: (0xA0A20004, 0xA4A27F1A),
    # Spawn test and increment: v1 = army * 2, a3 = &counts[army].
    0x1BC9AC: (0x00741821, 0x00141840), 0x1BC9B0: (0x24670004, 0x24677F1A),
    0x1BC9B4: (0x90630004, 0x94637F1A), 0x1BCA0C: (0x90E50000, 0x94E50000),
    0x1BCA18: (0xA0E20000, 0xA4E20000),
}
POOL_BUDGET_WORD = 0x7F10   # u16 total budget, u16 at +2 per-army budget ("pool only" section)
POOL_COUNT_WORD = 0x7F18    # u16: people in the pool (was the byte at gp-0x7B39)
POOL_FLAGS = 0x060E0000     # POOL_RECORDS bytes
POOL_SIZE_SITES = (0x0010E938, 0x0010E944)                    # lui v0,hi / ori a1,v0,lo: records x 0x290 bytes
POOL_LOOP_SITES = (0x0010E968, 0x001BCB00, 0x001BCCB4, 0x0010E144, 0x0010E17C, 0x0010E1B4, 0x0010E1EC)  # slti reg,reg,N
POOL_FLAG_SITES = (0x0010E0CC, 0x0010E15C, 0x0010E194, 0x0010E1CC)                                      # lui reg,0x060D
# address -> the original instruction (lbu/sb reg,-0x7B39(gp)); it becomes lhu/sh reg,POOL_COUNT_WORD(zero)
POOL_COUNT_SITES = {0x0010DDDC: 0xA38084C7, 0x0010E0E8: 0x938484C7, 0x0010E0F4: 0xA38484C7, 0x0010F5F0: 0xA38084C7, 0x0010F664: 0x938584C7,
                    0x0010F670: 0xA38284C7, 0x001BC994: 0x938384C7, 0x001BC9EC: 0x938984C7, 0x001BCA08: 0xA38284C7}
# "+ wider active area" sections keep their budgets in a table; the runtime writes these entries
# (full budget total/army, wide-ring budget total/army, the army count that starts eviction).
POOL_TABLE_WORDS = (0x060C0130, 0x060C0134, 0x060C0140, 0x060C0144, 0x060C0118)


def hook_pool(patches, word_at):
    """Rewrites a Soldier Pool section's patches for POOL_RECORDS and the settings words.
    patches: [(place, address, size, value)]; word_at(address) reads the original executable."""
    at = {a: k for k, (_, a, size, _) in enumerate(patches) if size == 4}
    if POOL_SIZE_SITES[0] not in at:
        return patches, None

    def put(address, value):
        patches[at[address]] = (patches[at[address]][0], address, 4, value)

    size = POOL_RECORDS * 0x290
    for address, (old, new) in ARMY_COUNTS.items():
        assert word_at(address) == old and address not in at, hex(address)
        patches.append((2, address, 4, new))
    put(POOL_SIZE_SITES[0], 0x3C020000 | (size >> 16))
    put(POOL_SIZE_SITES[1], 0x34450000 | (size & 0xFFFF))
    for a in POOL_LOOP_SITES:
        assert (patches[at[a]][3] >> 26) == 0x0A, 'slti expected at %08X' % a
        put(a, (patches[at[a]][3] & 0xFFFF0000) | POOL_RECORDS)
    for a in POOL_FLAG_SITES:
        assert (patches[at[a]][3] >> 26) == 0x0F, 'lui expected at %08X' % a
        put(a, (patches[at[a]][3] & 0xFFFF0000) | (POOL_FLAGS >> 16))
    for a, original in POOL_COUNT_SITES.items():
        assert word_at(a) == original, 'unexpected instruction at %08X: %08X' % (a, word_at(a) or 0)
        assert a not in at, 'a section already patches %08X' % a
        wide = 0x94000000 if (original >> 26) == 0x24 else 0xA4000000  # lhu / sh, base register zero
        patches.append((1, a, 4, wide | (original & 0x001F0000) | POOL_COUNT_WORD))
    if 0x001BC94C in at and 0x001BC950 in at and patches[at[0x001BC94C]][3] == 0x241000F0:
        # pool only: li s0,240 / li s1,120 -> lhu s0,BUDGET(zero) / lhu s1,BUDGET+2(zero)
        put(0x001BC94C, 0x94100000 | POOL_BUDGET_WORD)
        put(0x001BC950, 0x94110000 | (POOL_BUDGET_WORD + 2))
        return patches, 'pool only'
    assert all(a in at for a in POOL_TABLE_WORDS), 'soldier pool section of an unknown kind'
    assert patches[at[0x1BFD00]][3] == 0x931884C4
    put(0x1BFCFC, 0x0018C040)  # sll t8,t8,1
    put(0x1BFD00, 0x97187F1A)  # lhu t8,0x7F1A(t8)
    # with the wider active area: the table entries are the runtime's to write, not the patch list's
    patches = [p for p in patches if p[1] not in POOL_TABLE_WORDS]
    return patches, 'wider active area'


EXTENDED = {0: 1, 1: 2, 2: 4}


def elf_reader(elf):
    phoff, = struct.unpack_from('<I', elf, 28)
    phentsize, phnum = struct.unpack_from('<HH', elf, 42)
    segs = []
    for i in range(phnum):
        kind, offset, vaddr, _, filesz, _ = struct.unpack_from('<6I', elf, phoff + i * phentsize)
        if kind == 1 and filesz:
            segs.append((vaddr & 0x1FFFFFFF, offset, filesz))

    def half(address):
        for vaddr, offset, filesz in segs:
            if vaddr <= address and address + 2 <= vaddr + filesz:
                return struct.unpack_from('<H', elf, offset + address - vaddr)[0]
        return None
    return half


def parse(path, wanted, half):
    patches, skipped, found = [], [], set()
    section = None
    skip_lines = 0
    for number, raw in enumerate(open(path, encoding='utf-8', errors='replace'), 1):
        line = raw.split('//', 1)[0].strip()
        if line.startswith('[') and line.endswith(']'):
            section = line[1:-1].strip()
            skip_lines = 0
            if section in wanted:
                found.add(section)
            continue
        if section not in wanted or not line.lower().startswith('patch='):
            continue
        if skip_lines:
            skip_lines -= 1
            continue
        fields = [f.strip() for f in line[6:].split(',')]
        if len(fields) != 5 or fields[1].upper() != 'EE':
            skipped.append('%d: %s' % (number, line))
            continue
        place, _, address, kind, value = fields
        place, address, value = int(place), int(address, 16), int(value, 16)
        if kind.lower() == 'extended' and (address >> 24) == 0xE0:
            # E0nnvvvv 0aaaaaaa: if the halfword at a equals v, run the next nn lines. Evaluated
            # against the original executable: these guard that the code is the expected version.
            count, expect, target = (address >> 16) & 0xFF, address & 0xFFFF, value & 0x0FFFFFFF
            actual = half(target)
            if actual != expect:
                skipped.append('%d: guard at %08X wants %04X, finds %s: skipping %d lines'
                               % (number, target, expect, 'nothing' if actual is None else '%04X' % actual, count))
                skip_lines = count
            continue
        if kind.lower() == 'extended':
            size = EXTENDED.get(address >> 28)
            if not size:
                skipped.append('%d: conditional/unsupported code type %X' % (number, address >> 28))
                continue
            address &= 0x0FFFFFFF
        elif kind.lower() in ('byte', 'short', 'word'):
            size = {'byte': 1, 'short': 2, 'word': 4}[kind.lower()]
        else:
            skipped.append('%d: %s' % (number, kind))
            continue
        patches.append((place, address & 0x1FFFFFFF, size, value & ((1 << (8 * size)) - 1), section))
    return patches, skipped, found


# Squads of up to 100 (profile 100, --squad-100). One program for 50 to 100 a squad: the lists and
# formations hold 100, and how many a squad gets is a byte the runtime writes (squad_size 5-10 =
# 50-100) that the section's battle-start pass (0x06060074 loop) reads instead of its fixed 20. A row
# of 100 pointers and the squad's 12 bytes after them does not fit 3 << 7 (384), and 3 << 8 (768)
# puts squads 72/73 (0xD800) past the 16-bit offsets the code uses for them, so rows are 7 << 6 =
# 448 bytes: every squad * 3 before a row shift (sll a,x,1; addu d,a,x, checked in all 49 places to
# be used for nothing else) becomes squad * 7 (sll a,x,3; subu d,a,x). Squads 72/73 then start at
# 0x7E00/0x7FC0; the lists' allocation (74 rows, 0x8180) becomes an ori.
SQUAD_COUNT_WORD = 0x7F3C   # byte: members a squad, 0 = as many as the stage gives each, as in the original


def wide_members(patches, members):
    """Widen just the 20-member section to 40 or 100. Other sections share some immediate values.
    Returns the patches and the row-shift sites (squad * 3 << 5 in the section)."""
    assert members in (40, 100)
    big = members == 100
    row = 0x1C0 if big else 0xC0          # 7 << 6 or 3 << 6
    meta = members * 4                     # the squad's own bytes follow its member pointers
    result, row_sites = [], []
    for place, addr, size, w, section in patches:
        if section.startswith('Squad Size (Claude)') and size == 4:
            op, imm = w >> 26, w & 0xffff
            # 74 squad records of 96 bytes become 192 (40) or 448 (100). The final two
            # records start at 72 * row.
            if addr == 0x060600AC:
                assert w == 0x240C0014
                w = 0x900D0000 | SQUAD_COUNT_WORD if big else 0x240C0028   # lbu t5,COUNT(zero) / addiu t4,zero,40
            elif big and 0x060600B0 <= addr <= 0x060600BC:
                assert w == 0, 'unexpected word in the squad count pass at %08X' % addr
                w = {0x060600B0: 0x01AD600B}.get(addr, 0)   # movn t4,t5,t5: the runtime's count, or the stage's own (t4)
            elif 0x100000 <= addr < 0x300000:
                if op == 0 and (w & 0x7ff) == 5 << 6:
                    w += 1 << 6  # squad * 3 << 6, or squad * 7 << 6 (main() makes the 7)
                    row_sites.append(addr)
                elif addr in (0x18A4A4, 0x1BCF80):
                    w += (3 if big else 1) << 6  # formation * 5 << 9 (2560 bytes: 160 spots) or << 7 (40)
                elif addr in (0x18A4A0, 0x1BCF8C):
                    w += 0x1000  # clear of occupancy code at 0x060B0400
                elif op in (9, 10) and imm == 20:
                    w += members - 20
                elif addr == 0x18A028:
                    w += members - 20
                elif op == 9 and imm == 0x60:
                    w += row - 0x60
                elif op == 9 and imm == 0x1BC0:
                    total = 74 * row
                    if total < 0x8000:
                        w += total - imm
                    else:
                        assert (w >> 21) & 31 == 0, 'the member lists\' size is not addiu rt,zero,size at %08X' % addr
                        w = 0x34000000 | (w & 0x001F0000) | total   # ori rt,zero,size
                elif op in (9, 35) and imm in (0x1B00, 0x1B04):
                    w += 72 * row - 0x1B00
                elif op in (9, 35, 36, 40, 43, 49, 57) and 0x50 <= imm <= 0x5B:
                    w += meta - 0x50
                elif addr in CELL_HEADCOUNT_SITES:
                    # people counters are bytes; with 100 a squad the runtime turns the cell test off
                    w = (w & ~0xffff) | (0xFF if big else {72: 144, 96: 192, 119: 238}[imm])
        result.append((place, addr, size, w, section))
    return result, row_sites


def squad_times_seven(row_sites, original_word):
    """For each row shift, the squad * 3 just before it (sll a,x,1; addu d,a,x) -> squad * 7."""
    out = []
    for site in row_sites:
        t3 = (original_word(site) >> 16) & 31
        found = None
        for back in range(1, 24):
            a = site - 4 * back
            u = original_word(a)
            if (u >> 26) == 0 and (u & 63) == 0x21 and ((u >> 11) & 31) == t3:
                p, q = (u >> 21) & 31, (u >> 16) & 31
                for back2 in range(1, 12):
                    b = a - 4 * back2
                    v = original_word(b)
                    if (v >> 26) == 0 and (v & 0x7FF) == 1 << 6 and ((v >> 11) & 31) == p and ((v >> 16) & 31) == q:
                        found = (b, v, a, u)
                        break
                break
        assert found, 'no squad * 3 before the row shift at %08X' % site
        b, v, a, u = found
        out += [(b, v + (2 << 6)), (a, u + 2)]   # sll a,x,3; subu d,a,x
    return out


def main():
    args = sys.argv[1:]
    if len(args) < 6 or '--section' not in args:
        sys.exit(__doc__)
    pnach, src, out_elf, out_list = args[:4]
    wanted = {args[i + 1] for i in range(4, len(args) - 1) if args[i] == '--section'}
    elf = bytearray(open(src, 'rb').read())
    half = elf_reader(bytes(elf))
    patches, skipped, found = parse(pnach, wanted, half)
    for name in sorted(wanted - found):
        sys.exit('no section named [%s]' % name)
    row_sites = []
    if '--squad-40' in args:
        patches, row_sites = wide_members(patches, 40)
    if '--squad-100' in args:
        patches, row_sites = wide_members(patches, 100)
    # Sections listed later win where two write the same bytes (e.g. the Soldier Pool's wider
    # active-area hooks over the scenery option's every-frame restore of the native ranges).
    order = [args[i + 1] for i in range(4, len(args) - 1) if args[i] == '--section']
    ranked = sorted(range(len(patches)), key=lambda k: (order.index(patches[k][4]), k))
    owner = {}
    for k in ranked:
        place, address, size, value, _ = patches[k]
        for b in range(address, address + size):
            owner[b] = k
    kept = [k for k in ranked if any(owner[b] == k for b in range(patches[k][1], patches[k][1] + patches[k][2]))]
    overridden = len(patches) - len(kept)
    if overridden and os.environ.get('DW3_SHOW_OVERRIDDEN'):
        for k in sorted(set(range(len(patches))) - set(kept)):
            winner = patches[owner[patches[k][1]]]
            print('   %08X %08X (%s) under %08X (%s)' % (patches[k][1], patches[k][3], patches[k][4][:40], winner[3], winner[4][:40]))
    patches = [patches[k][:4] for k in kept]
    if overridden:
        print('%d patches overridden by later sections' % overridden)

    hooked = 0
    for k, (place, address, size, value) in enumerate(patches):
        reg = UNIT_LIMIT_SITES.get(address)
        if reg is not None and size == 4 and (value >> 16) == (0x2400 | reg):  # addiu reg, zero, N
            patches[k] = (place, address, size, 0x8C000000 | (reg << 16) | UNIT_LIMIT_WORD)
            hooked += 1
    # View distance: if the doubling code is present, swap in the adjustable version.
    view = 0
    present = {a for _, a, _, _ in patches}
    for base, words in VIEW_DISTANCE_CODE.items():
        if base in present:
            patches = [p for p in patches if not (base <= p[1] < base + 4 * len(words))]
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
            view += 1

    for base, words in DEMO_CODE.items():
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]

    def original_word(address):
        lo, hi = half(address), half(address + 2)
        return None if lo is None or hi is None else lo | (hi << 16)
    patches, pool = hook_pool(patches, original_word)
    if '--squad-100' in args:
        sevens = squad_times_seven(row_sites, original_word)
        assert len(sevens) == 2 * 49, 'expected 49 member-list lookups, found %d' % (len(sevens) // 2)
        for address, word in sevens:
            assert not any(q[1] == address for q in patches), 'a section already patches %08X' % address
            patches.append((2, address, 4, word))
    at = {q[1]: k for k, q in enumerate(patches)}
    at = {q[1]: k for k, q in enumerate(patches)}
    if '--squad-100' in args:
        for address in CELL_HEADCOUNT_SITES:
            was = original_word(address)   # slti at,rs,n -> slt at,rs,the register with the cap
            assert (was >> 26) == 0x0A and (was >> 16 & 31) == 1 and (was & 0xFFFF) in CELL_CAP_REGISTERS, 'unexpected cell limit at %08X: %08X' % (address, was)
            patches[at[address]] = (2, address, 4, (was >> 21 & 31) << 21 | CELL_CAP_REGISTERS[was & 0xFFFF] << 16 | 1 << 11 | 0x2A)
        for address, (was, now) in CELL_SQUADS.items():
            assert original_word(address) == was and address not in at, 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
    assert original_word(0x0018BCCC) == 0x10600010 and original_word(0x0018BCD0) == 0, 'unexpected code where a hit sets the squad order'
    for base, words in PLAYER_HIT_CODE.items():
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    assert original_word(0x001615F0) == 0x26153660 and original_word(0x001616A0) == 0x26310001 and original_word(0x001616A4) == 0x2A220002, 'unexpected code in the minimap dot loop'
    for base, words in (MINIMAP_ORDER_CODE if os.environ.get('DW3_MINIMAP_ORDER') else {}).items():   # off unless DW3_MINIMAP_ORDER=1: see the note at MINIMAP_ORDER_CODE
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    assert original_word(0x001636E4) == 0x24864710 and original_word(0x0015F878) == 0x26704710 and original_word(0x00160068) == 0x26B24710, 'unexpected code at the local map list'
    assert original_word(0x00160074) == 0x92420009 and original_word(0x00160078) == 0x10400018, 'unexpected code in the local map dot loop'
    for base, words in LOCAL_MAP_CODE.items():
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    for address, was in LOCAL_MAP_COUNTS.items():
        assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
        patches.append((2, address, 4, (was & ~0xFFFF) | POOL_RECORDS))
    assert original_word(0x0014D6FC) == 0x8E020020 and original_word(0x0014D700) == 0x27A40110, 'unexpected code in the pose loop'
    for base, words in ({} if os.environ.get('DW3_NO_POSE_LOD') else POSE_LOD_CODE).items():   # DW3_NO_POSE_LOD=1: for comparisons
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_MODEL_LOD'):
        assert (original_word(0x001135A4), original_word(0x001135A8), original_word(0x0011382C), original_word(0x00113830)) == (0, 0x00131100, 0, 0x00121100), 'unexpected code after the model load'
        assert (original_word(0x0011311C), original_word(0x00113120), original_word(0x0011287C)) == (0, 0x26520001, 0x0C044A6C), 'unexpected code in the model set-up / free loops'
        posed = any(q[1] == 0x0014D6FC for q in patches)
        patches = [q for q in patches if q[1] != 0x0014D6FC] + [(2, 0x0014D6FC, 4, 0x08000000 | (0x06067600 >> 2))]
        for base, words in list(MODEL_LOD_CODE.items()) + list((MODEL_LOD_SWAP if posed else MODEL_LOD_SWAP_ALONE).items()):
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_PARALLEL_POSE'):
        code = dict(PARALLEL_POSE_CODE)
        assert not any((0x0014C980 <= q[1] <= 0x0014CB74) or (0x0014D6EC <= q[1] <= 0x0014D89C and q[1] != 0x0014D6FC) for q in patches), 'a section patches the pose loops'
        code[PARALLEL_POSE_BODY1] = parallel_pose_body(0x0014C980, 0x0014CB74, original_word, {})
        code[PARALLEL_POSE_BODY4] = parallel_pose_body(0x0014D6EC, 0x0014D89C, original_word, {0x0014D6FC: 0x8E020020})
        for address, (was, now) in PARALLEL_POSE_HOOKS.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in code.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_BODY_PUSH'):
        for address, (was, now) in BODY_PUSH_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in BODY_PUSH_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_ENGAGE'):
        for address, (was, now) in ENGAGE_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        # The member lists' row size and the member limit differ per build (9 members and 0x30 a squad
        # originally, 20 and 0x60 with the 20-member section, 40 and 0xC0 widened): the cave copies
        # them from the think routine's own lookup as this build has it (0x182D6C slti at,v1,N and
        # 0x182D8C sll a1,a1,S, the squad * 3 << S).
        def final_word(address):
            hits = [q[3] for q in patches if q[1] == address and q[2] == 4]
            return hits[-1] if hits else original_word(address)
        limit_word, shift_word = final_word(0x00182D6C), final_word(0x00182D8C)
        assert (limit_word & 0xFFFF0000) == 0x28610000 and (shift_word & 0xFFFFF83F) == 0x00052800, 'unexpected squad lookup at 0x182D6C/0x182D8C: %08X %08X' % (limit_word, shift_word)
        members, shift = limit_word & 0xFFFF, (shift_word >> 6) & 0x1F
        # squad * 3 (sll a0,a1,1; addu a1,a0,a1) or * 7 in the 100 build (sll a0,a1,3; subu a1,a0,a1)
        double_word, add_word = final_word(0x00182D7C), final_word(0x00182D84)
        assert (double_word & 0xFFFFF83F) == 0x00052000 and add_word in (0x00852821, 0x00852823), 'unexpected squad * 3 at 0x182D7C/0x182D84: %08X %08X' % (double_word, add_word)
        times = (1 << ((double_word >> 6) & 0x1F)) + (1 if add_word == 0x00852821 else -1)
        engage = dict(ENGAGE_CODE)
        cave = list(engage[ENGAGE_CAVE])
        assert cave[8] == 0x2C640028 and cave[11] == 0x00022040 and cave[12] == 0x00822021 and cave[13] == 0x00042180, 'the engage cave changed: update the indices'
        cave[8] = 0x2C640000 | members        # sltiu a0,v1,members
        cave[11] = 0x00022000 | (double_word & 0x7C0)                 # sll a0,v0,1 or 3
        cave[12] = 0x00822021 if add_word == 0x00852821 else 0x00822023   # addu / subu a0,a0,v0
        cave[13] = 0x00042000 | (shift << 6)  # sll a0,a0,shift: squad * 3 (or 7) << shift = the row
        engage[ENGAGE_CAVE] = cave
        print('engage cave: %d members a squad, rows of 0x%X bytes' % (members, times << shift))
        for base, words in engage.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_AUTO_ORIGINAL'):
        # The routines the cave calls, as the ORIGINAL screen calls them (0x23F61C..0x23F634) and as
        # the disc check ends (0x23FAF8).
        assert (original_word(0x0023F624), original_word(0x0023F62C), original_word(0x0023FAF8)) == (0x0C044358, 0x0C084B98, 0x0C041790), 'unexpected code in the ORIGINAL load'
        assert original_word(0x00110D8C) == 0xAF8284BC and original_word(0x00105E54) == 0x8F828308, 'unexpected use of the ORIGINAL words'
        for address, (was, now) in AUTO_ORIGINAL_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in auto_original_code().items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    assert original_word(0x001824F0) == 0x27BDFFB0 and original_word(0x001824F4) == 0xFFBF0030, 'unexpected code at the top of the think routine'
    for base, words in ({} if os.environ.get('DW3_NO_BODY_ROOM') else BODY_ROOM_CODE).items():   # DW3_NO_BODY_ROOM=1: for comparisons
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    assert original_word(0x00184694) == 0x0C0624EC and original_word(0x00184698) == 0, 'unexpected code in the member walk'
    for base, words in PLAYER_REACH_CODE.items():
        assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
        patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    # The walk is as long as a squad: 9 in the game, 20 where the Squad Size section widened it.
    at = {q[1]: k for k, q in enumerate(patches)}
    members = (patches[at[0x001846B8]][3] if 0x001846B8 in at else original_word(0x001846B8)) & 0xFFFF
    assert members in (9, 20, 40, 100) and original_word(0x001846B8) == 0x2A630009, 'unexpected squad size in the member walk'
    for address, was in MEMBER_SPREAD_WAS.items():
        assert original_word(address) == was, 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
    for base, words in ({} if os.environ.get('DW3_NO_SPREAD') else MEMBER_SPREAD_CODE).items():   # DW3_NO_SPREAD=1: for comparisons
        words = [(w & ~0xFFFF) | members if w == 0x2A630014 else (w & ~0xFFFF) | (members << 8) if w == 0x2A431400 else w for w in words]
        for i, w in enumerate(words):
            if base + 4 * i in at:
                patches[at[base + 4 * i]] = (2, base + 4 * i, 4, w)
            else:
                patches.append((2, base + 4 * i, 4, w))
    if not os.environ.get('DW3_NO_TARGET'):
        for address, (was, now) in TARGET_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        assert original_word(0x00184680) == 0, 'the member walk no longer starts with a nop (the hook delay slot)'
        for base, words in TARGET_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    for address, (was, now) in SPAWN_IN_FORMATION.items():
        assert original_word(address) == was, 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
        assert address not in {q[1] for q in patches}, 'a section already patches %08X' % address
        patches.append((2, address, 4, now))
    if not os.environ.get('DW3_NO_CELL_FREE'):
        assert original_word(0x00111394) == 0x24030003, 'unexpected code at the start of the cell test'
        for address, (was, now) in CELL_FREE_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in CELL_FREE_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_THINK'):
        assert original_word(0x001832BC) == 0x90830036 and original_word(0x0018A524) == 0x3C030800, 'unexpected code at the think and step hooks'
        for address, (was, now) in THINK_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in THINK_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_SQUADS'):
        assert original_word(0x001BFA44) == 0x3C010033 and original_word(0x001BC1A4) == 0x8E630000 and original_word(0x00224D50) == 0x2841004A and original_word(0x001F2874) == 0, 'unexpected code at the squad hooks'
        assert not any(SQUADS_RESERVE <= q[1] < SQUADS_RESERVE + 510 * 4 for q in patches), 'a section uses the memory of the reserves'
        for address, (was, now) in SQUADS_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in SQUADS_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_SLOTS'):
        assert (original_word(0x00116644) & 0xFFFFFFFF) in (0x0000482D, 0x00004821) and (original_word(0x0011664C) & 0xFFFFFFFF) in (0x0220402D, 0x02204021), 'unexpected code at the draw slot list'
        for address, (was, now) in SLOTS_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in SLOTS_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_AGAIN'):
        assert original_word(0x00180830) == 0x38440001, 'unexpected code at the second drawing'
        assert not any(AGAIN_LIST <= q[1] < AGAIN_LIST + 128 for q in patches), 'a section uses the memory of the copy list'
        for address, (was, now) in AGAIN_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in AGAIN_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_KEYS'):
        assert original_word(0x00116EC4) == 0x3C100030, 'unexpected code ahead of the walk over the animated models'
        for address, (was, now) in KEYS_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in KEYS_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_SKIPS'):
        for address, (was, now) in SKIP_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in SKIP_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_LAND'):
        for address, (was, now) in LAND_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in LAND_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_EARN'):
        for address, (was, now) in EARN_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in EARN_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    patches += kinds_patches(original_word, patches)
    asked = [i for i, q in enumerate(patches) if q[1] == SLOTS_ASKED]
    if asked:
        assert len(asked) == 1 and patches[asked[0]][3] == 0x0C070080, 'unexpected code where the draw slots are asked for'
        patches[asked[0]] = (*patches[asked[0]][:3], 0x3C020000 | (SLOTS_PLACE >> 16))   # jal 0x1C0200 -> lui v0
        for address, (was, now) in SLOTS_FREE_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X' % address
            patches.append((2, address, 4, now))
        for base, words in SLOTS_FREE_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    elf_only = set()   # words the runtime need not write again every frame
    if not os.environ.get('DW3_NO_DRAWLIST'):
        assert original_word(DRAW_PEOPLE_HOOK) == 0x2663FFFF and original_word(DRAW_PEOPLE_HOOK + 4) == 0x0003082A, 'unexpected code ahead of the sort of the draw slots'
        assert original_word(DRAW_SHADOWS_HOOK) == 0x0000882D and original_word(DRAW_SHADOWS_HOOK + 4) == 0, 'unexpected code ahead of the walk for the shadows'
        copied = [(a, b) for a, b, _ in DRAW_COPIES] + [(0x0015C910, 0x0015CBB4), (0x0015CCB4, 0x0015CD60)]
        assert not any(a <= q[1] <= b for q in patches for a, b in copied), 'a section patches a routine of the drawing list'
        patches.append((2, DRAW_PEOPLE_HOOK, 4, 0x08000000 | (DRAW_PEOPLE_CAVE >> 2)))
        patches.append((2, DRAW_SHADOWS_HOOK, 4, 0x08000000 | (DRAW_SHADOWS_CAVE >> 2)))
        assert not any(DRAW_BASE <= q[1] < DRAW_END for q in patches), 'a section uses the memory of the drawing list copies'
        for base, words in draw_code(original_word).items():
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
            elf_only.update(base + 4 * i for i in range(len(words)))
    think = [i for i, q in enumerate(patches) if q[1] == 0x001824F0]
    assert len(think) == 1 and patches[think[0]][3] == 0x08000000 | (0x06067240 >> 2), 'unexpected hook at the start of the think routine'
    patches[think[0]] = (*patches[think[0]][:3], 0x08000000 | (MOOD_CAVE >> 2))
    for hook, code in ((LOCAL_PICK_HOOK, LOCAL_PICK_CODE), (SOUND_HOOK, SOUND_CODE), ({}, MOOD_CODE), (LANDS_HOOK, LANDS_CODE), (CAMERA_HOOK, CAMERA_CODE), (CONTROLS_HOOK, CONTROLS_CODE), (MORALE_HOOK, {})):
        for address, (was, now) in hook.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in code.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_EFFECTS'):
        assert original_word(0x001475BC) == 0x30620004 and original_word(0x001475B0) == 0x0C058E50, 'unexpected code between the picture and the HUD'
        assert original_word(0x001474CC) == 0x34423FFC
        for address, (was, now) in {**EFFECTS_HOOK, **VIEW_HOOK}.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        for base, words in {**EFFECTS_CODE, **VIEW_CODE}.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_MENU'):
        for base, words in MENU_CODE.items():
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    if not os.environ.get('DW3_NO_MENU_ART'):
        for address, (was, now) in MENU_ART_CODE.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
    if not os.environ.get('DW3_NO_LEASH'):
        set_now = {q[1]: q[3] for q in patches if q[1] == LEADER_PLACE}
        place = set_now.get(LEADER_PLACE, original_word(LEADER_PLACE))
        place = place & 0xFFFF if place > 0xFFFF else place
        assert place >= 0x2D and (place - 9) % 4 == 0, 'unexpected leader place %X' % place
        for address, word in leash_words((place - 9) // 4).items():
            assert original_word(address) == LEASH_CODE[address] and not any(q[1] == address for q in patches), 'unexpected instruction at %08X' % address
            patches.append((2, address, 4, word))
    if not os.environ.get('DW3_NO_FORM_CHECK'):
        for address, (was, now) in FORM_HOOK.items():
            assert original_word(address) == was and not any(q[1] == address for q in patches), 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
            patches.append((2, address, 4, now))
        at = {q[1]: k for k, q in enumerate(patches)}
        compare = patches[at[0x0018A4E4]][3] if 0x0018A4E4 in at else original_word(0x0018A4E4)
        assert (compare & 0xFFFF0000) == 0x2A230000 and original_word(0x001BCFD8) == 0x30420001, 'unexpected code after the formation spots'
        for base, words in FORM_CODE.items():
            words = [compare if w is None else w for w in words]
            assert not any(base <= q[1] < base + 4 * len(words) for q in patches), 'a section already patches %08X' % base
            patches += [(2, base + 4 * i, 4, w) for i, w in enumerate(words)]
    at = {q[1]: k for k, q in enumerate(patches)}
    if 0x060B0090 in at:
        for formation, spots in FORMATION_EXTRA.items():
            for n, (x, z) in enumerate(spots):
                base = 0x060B0000 + (formation * 20 + 9 + n) * 16
                for offset, value in ((0, x), (8, z)):
                    word = struct.unpack('<I', struct.pack('<f', float(value)))[0]
                    assert base + offset in at, 'formation table entry missing at %08X' % (base + offset)
                    patches[at[base + offset]] = (patches[at[base + offset]][0], base + offset, 4, word)
    if members in (40, 100):
        # Preserve both original formations. Add wider ranks behind each one: two ranks of ten for
        # 40, five of sixteen for 100 (formation tables 5 << 7 or 5 << 9 bytes apart).
        stride, rank = (40 * 16, 10) if members == 40 else (5 << 9, 16)
        assert 0x060B1000 + 2 * stride <= SQUADS_RESERVE, 'the formation tables reach past the free block'
        for formation in range(2):
            start = 0x060B1000 + formation * stride
            for off in range(0, 20 * 16, 4):
                old = 0x060B0000 + formation * 20 * 16 + off
                patches.append((2, start + off, 4, patches[at[old]][3]))
            for i in range(members - 20):
                wide, k, row = rank, i, 0
                if members == 100:   # the first five in the middle of a rank of their own: squads of 25
                    wide, k, row = (5, i, 0) if i < 5 else (rank, i - 5, 1)
                for axis, v in enumerate(((k % wide - (wide - 1) / 2) * 225, 0, -825 - 225 * (row + k // wide), 0)):
                    patches.append((2, start + (20 + i) * 16 + 4 * axis, 4, struct.unpack('<I', struct.pack('<f', v))[0]))
    # Soldier model detail as a setting. Two routines pick a character type's model file when a
    # stage loads (0x113540 and 0x1137D0): the 2-player flag (0x400 of the mode word) decides
    # between the file ids at +0xF4 and +0xF6 of the type's entry in the table at 0x24B170 (0x110
    # bytes a type). Only the generic units (types 41 to 56: the soldiers) have a second, lighter
    # file; officers and player characters have one model. Both routines now read the flag from
    # MODEL_WORD, which the runtime sets from the game's own flag and the soldier_models setting.
    for address in (0x00113540, 0x001137D0):
        assert original_word(address) == 0x8F828590, 'unexpected instruction at the model choice %08X: %08X' % (address, original_word(address) or 0)
        patches.append((2, address, 4, 0x8C020000 | MODEL_WORD))   # lw v0,MODEL_WORD(zero) (was lw v0,-0x7A70(gp))
    for address, (was, now) in VIEW_OPTIONS.items():
        assert original_word(address) == was, 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
        assert address not in {q[1] for q in patches}, 'a section already patches %08X' % address
        patches.append((2, address, 4, now))
    for address, (was, now) in {**TERRAIN_LISTS, **BODY_SOUND}.items():
        assert original_word(address) == was, 'unexpected instruction at %08X: %08X' % (address, original_word(address) or 0)
        assert address not in {q[1] for q in patches}, 'a section already patches %08X' % address
        patches.append((2, address, 4, now))

    # The natural-scale HUD section's five settings words (size factors and its "on" flag at
    # 0xF3F00..0xF3F1C) are left out: the patch list is re-applied every frame, which would undo
    # the runtime's choice (settings.cpp turns the code on in 16:9 and off in 4:3).
    patches = [q for q in patches if q[1] not in (0x000F3F00, 0x000F3F04, 0x000F3F08, 0x000F3F18, 0x000F3F1C)]

    phoff, = struct.unpack_from('<I', elf, 28)
    phentsize, phnum = struct.unpack_from('<HH', elf, 42)
    main_ph = None
    for i in range(phnum):
        kind, offset, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from('<8I', elf, phoff + i * phentsize)
        if kind == 1 and filesz:
            main_ph = (phoff + i * phentsize, offset, vaddr & 0x1FFFFFFF, filesz, memsz)
            break
    ph_at, offset, vaddr, filesz, memsz = main_ph
    end = max(a + s for _, a, s, _ in patches if vaddr <= a < vaddr + memsz)
    need = (max(filesz, end - vaddr) + 15) & ~15
    if need > filesz:
        # Move the segment's file image to the end of the file, extended with zeros.
        image = bytes(elf[offset:offset + filesz]) + bytes(need - filesz)
        elf.extend(bytes(-len(elf) % 16))
        new_offset = len(elf)
        elf.extend(image)
        struct.pack_into('<I', elf, ph_at + 4, new_offset)
        struct.pack_into('<I', elf, ph_at + 16, need)
        offset, filesz = new_offset, need
    in_elf = 0
    outside = {}
    for _, address, size, value in patches:
        if vaddr <= address and address + size <= vaddr + filesz:
            at = offset + address - vaddr
            elf[at:at + size] = value.to_bytes(size, 'little')
            in_elf += 1
        elif not (vaddr <= address < vaddr + memsz):
            for k, byte in enumerate(value.to_bytes(size, 'little')):
                outside[address + k] = byte
    # Code placed outside every segment (e.g. in RAM above 32 MB) becomes new loadable segments,
    # so it is loaded at boot and translated with the rest.
    blocks = []
    for address in sorted(outside):
        if blocks and address <= blocks[-1][0] + len(blocks[-1][1]) + 16:
            start, data = blocks[-1]
            data.extend(bytes(address - start - len(data)))
            data.append(outside[address])
        else:
            blocks.append((address, bytearray([outside[address]])))
    if blocks:
        phoff, = struct.unpack_from('<I', elf, 28)
        phentsize, phnum = struct.unpack_from('<HH', elf, 42)
        table = bytearray(elf[phoff:phoff + phentsize * phnum])
        for address, data in blocks:
            data.extend(bytes(-len(data) % 16 + 16))
            elf.extend(bytes(-len(elf) % 16))
            seg_offset = len(elf)
            elf.extend(data)
            table += struct.pack('<8I', 1, seg_offset, address, address, len(data), len(data), 7, 16) + bytes(phentsize - 32)
            print('new code segment %08X..%08X' % (address, address + len(data)))
        elf.extend(bytes(-len(elf) % 4))
        struct.pack_into('<I', elf, 28, len(elf))
        struct.pack_into('<H', elf, 44, phnum + len(blocks))
        elf.extend(table)
    open(out_elf, 'wb').write(elf)
    with open(out_list, 'w') as out:
        for place, address, size, value in patches:
            if address in elf_only:
                continue
            out.write('%d %08X %d %X\n' % (place, address, size, value))
    print('%d patches from %d section(s), %d in the executable, %d onscreen-limit sites hooked to 0x%04X, %d view-distance sites hooked to 0x%04X'
          % (len(patches), len(found), in_elf, hooked, UNIT_LIMIT_WORD, view, VIEW_DISTANCE_WORD))
    if pool:
        print('soldier pool (%s): %d records, budgets from the settings words' % (pool, POOL_RECORDS))
    if need > 0:
        print('main segment file image: 0x%X bytes (covers bss code caves up to 0x%08X)' % (filesz, vaddr + filesz))
    for s in skipped:
        print('skipped', s)


if __name__ == '__main__':
    main()
