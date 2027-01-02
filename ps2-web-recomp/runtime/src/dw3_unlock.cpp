// DW3 XL: EARN CHARACTERS (dw3xl/patch_elf.py EARN_*, the launcher's switch, earn_characters): only the officers Dynasty Warriors 3
// starts with are there, and the others are earned.
//
// Xtreme Legends still has all the rules of Dynasty Warriors 3, number for number (0x22F4E0 when a story of Musou Mode is finished,
// 0x22F100 after each of its battles: compared with SLUS_202.77, 0x254420 on). Only its beginning is another one: of the 41 bytes at
// 0x2B1855 that say who is there, DW3 has nine set (0x326158), Xtreme Legends all. So with this on the question "is he there?"
// (0x240700) is answered as if they had begun like DW3's.
//
// The notes are kept in those bytes themselves, and so in the save: 2 for who is still to be earned. The game's own routines write a 1
// when somebody opens, and only ask whether a byte is 0: whoever turns this off has everybody again, and nothing is lost.
// That a save has begun this way is written twice (3 at the first officer and at the first stage), for the game writes over either.
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/settings.hpp"
#include "ps2/system.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace ps2::unlock {

namespace {
constexpr std::uint32_t kAskBreak = 0x0606C0C0u, kPageBreak = 0x0606C0E0u, kSentinel = 0x0A7FFFE0u;
constexpr std::uint32_t kThere = 0x002B1855u, kStages = 0x002B17F0u, kPeople = 41;
constexpr std::uint32_t kStory = 0x002AFF8Cu, kRecord = 0x18u, kFinished = 10;  // how far an officer's own story is
constexpr std::uint32_t kRules = 0x0022F4E0u, kSound = 0x0016D080u;
constexpr std::uint32_t kAskedByPage = 0x001E5998u;                             // where 0x240700 returns to in the selection of officers
constexpr std::uint8_t kBegun = 3, kToEarn = 2;
// SLUS_202.77, 0x326158: Zhao Yun, Guan Yu, Zhang Fei, Xiahou Dun, Dian Wei, Zhou Yu, Sun Shang Xiang, Zhang He, Huang Gai
constexpr std::uint8_t kFirst[] = {0, 1, 2, 3, 4, 6, 13, 29, 31};
// Who has a story of Xtreme Legends (0x1E5960, 14): Diao Chan, Lu Bu, Dong Zhuo, Yuan Shao, Zhang Jiao, Meng Huo, Zhu Rong
constexpr std::uint8_t kXtreme[] = {9, 12, 17, 18, 27, 35, 36};
constexpr std::uint32_t kXtremePage = 14;
std::uint32_t g_page = 0;

// Without Dynasty Warriors 3 there is no Musou Mode to earn anybody in (gp - 0x7B44: ORIGINAL is loaded).
bool on(const Cpu &c) { return settings::get().earn_characters && ld32(c.r[28].w[0] - 0x7B44u); }
bool open(std::uint32_t who) { return ld8(kThere + who) != 0 && ld8(kThere + who) != kToEarn; }
int there() {
    int n = 0;
    for (std::uint32_t i = 0; i < kPeople; ++i) n += open(i);
    return n;
}
int xtreme() {
    int n = 0;
    for (const std::uint8_t who : kXtreme) n += open(who);
    return n;
}

void call(const Cpu &c, std::uint32_t fn, std::uint32_t a0 = 0, std::uint32_t a1 = 0) {
    Cpu w = c;
    w.budget = 0x40000000;
    set32(w.r[4], a0);
    set32(w.r[5], a1);
    set32(w.r[31], kSentinel);
    w.pc = fn;
    while (w.pc != kSentinel) {
        if (w.pc & kUnwind) halt("the rules for earning officers left the translated code");
        dispatch(w, 0, 0);
    }
}

void begin(const Cpu &c) {
    const bool people = ld8(kThere) == kBegun, stages = ld8(kStages) == kBegun;
    if (!people) st8(kThere, kBegun);
    if (!stages) st8(kStages, kBegun);
    if (people || stages) return;
    for (std::uint32_t i = 1; i < kPeople; ++i) {
        bool first = ld32(kStory + i * kRecord) == kFinished;  // (a save from before: whoever finished his own story stays)
        for (const std::uint8_t who : kFirst) first = first || who == i;
        st8(kThere + i, first ? 1 : kToEarn);
    }
    call(c, kRules);  // the finished stories count; what hung on single battles in them is not known any more
    if (const char *const e = std::getenv("PS2_EARN_GIVE")) st8(kThere + std::atoi(e) % kPeople, 1);  // (test aid)
    std::fprintf(stderr, "[unlock] this save begins with %d of %u officers\n", there(), kPeople);
}
}

// PS2_EARN_TEST=1: at the first question, every rule of the game's once: who opens when stories are finished one after the other, and
// after each battle with everything fulfilled that it may ask for. Nothing of it stays.
static void test(const Cpu &c) {
    static std::uint8_t kept[0x14F20], battle[0x200], noted[4];
    std::memcpy(kept, g_ram + 0x0029C990u, sizeof kept), std::memcpy(battle, g_ram + 0x00334900u, sizeof battle), std::memcpy(noted, g_ram + 0x00587564u, 4);
    const auto fresh = [&] {
        for (std::uint32_t i = 0; i < kPeople; ++i) st32(kStory + i * kRecord, 0), st8(kThere + i, kToEarn);
        for (const std::uint8_t who : kFirst) st8(kThere + who, 1);
        st8(kThere, kBegun), st8(kStages, kBegun);
    };
    const auto news = [&](const char *what, std::uint32_t n) {
        static bool was[kPeople];
        std::fprintf(stderr, "[earn-test] %s %u:", what, n);
        for (std::uint32_t i = 0; i < kPeople; ++i) {
            if (open(i) && !was[i]) std::fprintf(stderr, " +%u", i);
            if (!open(i) && was[i]) std::fprintf(stderr, " -%u", i);
            was[i] = open(i);
        }
        std::fprintf(stderr, " (%d)\n", there());
    };
    fresh(), news("start", 0);
    for (std::uint32_t i = 0; i < kPeople; ++i) st32(kStory + i * kRecord, kFinished), call(c, kRules), news("story", i);
    fresh(), news("start", 1);
    for (std::uint32_t stage = 0; stage < 0x2B; ++stage)
        for (const std::uint32_t notes : {0u, ~0u}) {
            st8(0x0033497Cu, 1);                                                // the first player takes part
            for (std::uint32_t k = 0; k < 0x14; ++k) st8(0x00334930u + k, 0);  // whom he has defeated
            st32(0x00334944u, 1000), st32(0x00587564u, notes);
            std::uint32_t k = 0;
            for (const std::uint8_t who : {9, 10, 12, 21, 22, 23, 25, 50, 51, 55, 56}) st8(0x00334930u + k++, who);
            call(c, 0x0022F100u, stage);
            news(notes ? "battle, all noted" : "battle", stage);
        }
    std::memcpy(g_ram + 0x0029C990u, kept, sizeof kept), std::memcpy(g_ram + 0x00334900u, battle, sizeof battle), std::memcpy(g_ram + 0x00587564u, noted, 4);
}

bool on_break(Cpu &c, std::uint32_t pc) {
    if (pc == kAskBreak) {  // a0: who
        const std::uint32_t who = c.r[4].w[0];
        bool answer = ld8(kThere + who) != 0;
        if (who < kPeople && on(c)) {
            begin(c);
            static bool tested = !std::getenv("PS2_EARN_TEST");
            if (!std::exchange(tested, true)) test(c);
            answer = open(who);
            static int last = -1;
            if (const int n = there(); n != last) {
                if (last >= 0 && n > last) {
                    std::fprintf(stderr, "[unlock] %d of %u officers now:", n, kPeople);
                    for (std::uint32_t i = 0; i < kPeople; ++i)
                        if (open(i)) std::fprintf(stderr, " %u", i);
                    std::fprintf(stderr, "\n");
                }
                last = n;
            }
            // (a second player in a story of Xtreme Legends with only one officer open for it)
            if (g_page == kXtremePage && c.r[31].w[0] == kAskedByPage && c.r[6].w[0] == 1 && xtreme() == 1) answer = true;
        }
        c.r[2].d[0] = answer ? 1 : 0;
        return true;
    }
    if (pc == kPageBreak) {  // the selection of officers opens; a0: for which mode. at = 1: it does not (v0 = 0, as after Triangle)
        g_page = c.r[4].w[0];
        c.r[1].d[0] = 0;
        if (g_page != kXtremePage || !on(c)) return true;
        begin(c);
        if (xtreme()) return true;
        call(c, kSound, 5, 0x7F);
        c.r[1].d[0] = 1;
        c.r[2].d[0] = 0;
        return true;
    }
    return false;
}

}
